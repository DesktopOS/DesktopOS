/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   NVMe controllers
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/channel.h>
#include <base/device.h>
#include <base/executor.h>
#include <base/interrupt.h>
#include <base/pageset.h>
#include <cstddef>
#include <cstdint>
#include <device.capnp.h>
#include <device.rpc.h>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// What every NVMe driver shares: the controller, its queues and the disk they serve. How a
// controller is reached is an Attachment's, of which each driver has its own. See
// drivers/README.md#nvme.
namespace desktop::nvme {
// The pool a driver's manifest requests.
constexpr size_t kDmaPoolSize = 4 * 1024 * 1024;

// Admin and NVM command opcodes.
constexpr uint8_t kDeleteSubmissionQueue = 0x00;
constexpr uint8_t kCreateSubmissionQueue = 0x01;
constexpr uint8_t kGetLogPage = 0x02;
constexpr uint8_t kDeleteCompletionQueue = 0x04;
constexpr uint8_t kCreateCompletionQueue = 0x05;
constexpr uint8_t kIdentify = 0x06;
constexpr uint8_t kSetFeatures = 0x09;
constexpr uint8_t kGetFeatures = 0x0a;
constexpr uint8_t kFlush = 0x00;
constexpr uint8_t kWrite = 0x01;
constexpr uint8_t kRead = 0x02;
constexpr uint8_t kDatasetManagement = 0x09;

// A submission queue entry (NVM Express Base Specification 2.0, 4.2).
struct Command {
  uint32_t dword0;
  uint32_t namespaceId;
  uint64_t reserved;
  uint64_t metadata;
  uint64_t prp1;
  uint64_t prp2;
  uint32_t dword10;
  uint32_t dword11;
  uint32_t dword12;
  uint32_t dword13;
  uint32_t dword14;
  uint32_t dword15;

  uint8_t opcode() const { return static_cast<uint8_t>(dword0); }
  uint16_t identifier() const { return static_cast<uint16_t>(dword0 >> 16); }
};
static_assert(sizeof(Command) == 64);

// Where a controller departs from what the specification has every one do, or from what is usual.
struct Traits {
  // The most I/O queues, how many commands each may have outstanding, and how many entries it and
  // the admin queue have.
  size_t queues = 4;
  size_t slots = 7;
  uint16_t entries = 32;
  uint16_t adminEntries = 16;

  // The identifier of an I/O queue's first command, which the others count up from. Not zero for a
  // controller that confuses commands of the same identifier in different queues.
  uint16_t firstIdentifier = 0;

  // Whether a command goes to the entry of its identifier rather than to the queue's tail, and is
  // handed over by Attachment::submit.
  bool linear = false;

  // Whether its one interrupt is a line, raised for as long as a completion is unread, rather than
  // a message.
  bool line = false;

  // Whether it takes only what a disk needs, and none of what lists namespaces, asks for a number
  // of queues, discards blocks or sets how it saves power. It has namespace 1 and one I/O queue.
  bool plain = false;

  // Whether its queues have to be deleted before it is shut down, and it disabled after.
  bool orderly = false;
};

// Memory of the pool's that the queues do not use, for the attachment's own.
struct Spare {
  uint8_t *memory = nullptr;
  uint64_t address = 0;
  size_t size = 0;
};

// What bind hands over besides the memory the queues are in, which the controller keeps. The
// description lasts until the bind returns.
struct Bound {
  ::Device::Reader description;
  base::Pageset registers;
  base::Interrupt interrupt;
  base::Channel transport;

  // The controller's, for as long as the attachment lasts.
  const base::Device &access;
  Spare spare;
  const std::string &name;

  // What the attachment calls when the controller has stopped answering for good.
  std::function<void()> failed;
};

// `count` blocks of the disk from `first`, or nothing if they could not be read or are more than
// one command moves. For a controller with one I/O queue, which is on the controller's thread.
using ReadBlocks = std::function<base::Async<std::vector<uint8_t>>(uint64_t first, uint32_t count)>;

// One controller's registers and interrupts. Used on the controller's thread.
class Attachment {
public:
  virtual ~Attachment() = default;

  // Constant, and asked before anything else.
  virtual Traits traits() const { return {}; }

  // Maps the controller's registers, which registers() is from then on. False declines the device,
  // for `reason`.
  virtual base::Async<bool> attach(Bound bound, rpc::DeviceManager::Client &manager,
                                   const char *&reason) = 0;
  volatile uint8_t *registers() const { return registers_; }

  // How many interrupts the controller can raise, at least one, each for the completions of the
  // queues given it.
  virtual size_t interrupts() const = 0;

  // The next interrupt, delivered to `processor`, or none if no more can be had.
  virtual std::optional<base::Interrupt> addInterrupt(uint32_t processor) = 0;

  // Tells the controller of the interrupts added so far, numbered from zero as they were added:
  // after adding any, and after the machine wakes, since a controller without power forgets them.
  virtual bool programInterrupts(const char *&reason) = 0;

  // Has the controller ready to be enabled: before it first is, and again after each release.
  virtual base::Async<bool> prepare(const char *&) { co_return true; }

  // Whether anything may be written to the disk, asked once, when it can be read and before anyone
  // else can open it. An attachment that allows some writes refuses the others in submit.
  virtual base::Async<bool> mayWrite(uint32_t, uint64_t, const ReadBlocks &) { co_return true; }

  // The controller has been shut down and will not be used before the next prepare.
  virtual base::Async<bool> release() { co_return true; }

  // For a linear controller: hands over a command that has been written to its entry of queue
  // `queue`. Returns false, having done nothing, for one that may not be sent. Called on the
  // queue's thread.
  virtual bool submit(uint16_t, const Command &) { return false; }

  // For a linear controller: that queue's command `identifier` has completed.
  virtual void completed(uint16_t, uint16_t) {}

protected:
  volatile uint8_t *registers_ = nullptr;
};

// Makes the attachment of a controller, whose thread is the executor's.
using Attach = std::function<std::unique_ptr<Attachment>(base::Executor &executor)>;

// Runs a driver, which has an attachment of its own made for each controller it is offered.
// Returns only on failure, with what main returns.
int run(const Attach &attachment);
} // namespace desktop::nvme

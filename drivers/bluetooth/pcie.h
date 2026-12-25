/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HCI over Intel's PCIe transport
 *   Desktop Drivers
 **********************************************************/
#pragma once

#include "intel.h"
#include "pw_bluetooth/controller.h"

#include <base/async.h>
#include <base/device.h>
#include <base/executor.h>
#include <base/interrupt.h>
#include <base/pageset.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <chrono>
#include <cstdint>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <functional>
#include <memory>
#include <optional>
#include <pci/pci.h>
#include <string>
#include <vector>

namespace desktop::bluetooth {
// A controller integrated in an Intel chipset from BlazarI on, reached over PCIe as Linux's
// btintel_pcie reaches it, whose layouts and sequences this follows
// (drivers/bluetooth.md#the-pcie-transport). The host gives the controller a context naming a ring
// each way in host memory, and rings a doorbell for each packet it sends and each buffer it gives
// back; each packet carries a four-byte type before it. One MSI-X vector says the controller took
// or sent something, and its alive interrupt that it reached a boot stage or power state, which
// Intel Reset, HCI Reset and the host's power requests wait for.
//
// Like UsbController, it is the Intel loader's link before Sapphire and Sapphire's transport
// after, keeps events for the loader while no transport is lent it, and outlives each transport
// lent it. Packets go out one at a time, each once the controller took the one before, as Linux
// sends them.
class PcieController final : public pw::bluetooth::Controller, public IntelLink {
public:
  PcieController(base::Executor &executor, std::string name);
  ~PcieController() override;

  // Maps the function's configuration and registers, programs its interrupt, allocates the rings
  // and resets the controller, which leaves it stopped. False for a function this cannot reach.
  base::Async<bool> open(base::Pageset configuration, size_t offset, size_t size,
                         base::Device access, rpc::DeviceManager::Client &manager);

  // Resets the controller and starts it in its ROM's bootloader, ready for the loader. False if it
  // did not get there.
  base::Async<bool> start();

  // Whether operational firmware runs and nothing has gone wrong since, so that bringing the
  // controller up again needs no start().
  bool running() const;

  // The machine is about to suspend: to idle, which asks the controller into D3hot, or else to
  // RAM, D3cold. Packets wait until wake. False if the controller did not answer.
  base::Async<bool> sleep(bool idle);

  // The machine woke: the MSI-X vector programmed again and the controller asked back into D0.
  // False if it did not enter D3hot when the machine slept, or does not come back, when only
  // start() brings it back.
  base::Async<bool> wake();

  // Called when the controller reports a fault it does not recover from by itself: a hardware
  // exception, an abort or lockdown in its boot stage, an HCI Hardware Error, or a packet it did
  // not take. Only start() brings it back.
  void setFaulted(std::function<void(const char *)> faulted) { onFault_ = std::move(faulted); }

  // IntelLink. Intel Reset and booted() wait for the alive interrupts that follow them.
  const std::string &name() const override { return name_; }
  base::Async<bool> send(std::vector<uint8_t> packet, bool secure) override;
  base::Async<std::optional<std::vector<uint8_t>>> event(std::chrono::milliseconds limit) override;
  base::Async<bool> boot(std::vector<uint8_t> packet) override;
  base::Async<bool> booted(bool operational) override;

  // pw::bluetooth::Controller.
  void SetEventFunction(DataFunction function) override { event_ = std::move(function); }
  void SetReceiveAclFunction(DataFunction function) override { acl_ = std::move(function); }
  void SetReceiveScoFunction(DataFunction function) override { sco_ = std::move(function); }
  void SetReceiveIsoFunction(DataFunction function) override { iso_ = std::move(function); }

  void Initialize(pw::Callback<void(pw::Status)> complete,
                  pw::Callback<void(pw::Status)> error) override;
  void Close(pw::Callback<void(pw::Status)> callback) override;

  void SendCommand(pw::span<const std::byte> command) override;
  void SendAclData(pw::span<const std::byte> data) override;
  void SendScoData(pw::span<const std::byte> data) override;
  void SendIsoData(pw::span<const std::byte>) override {}

  void ConfigureSco(ScoCodingFormat, ScoEncoding, ScoSampleRate,
                    pw::Callback<void(pw::Status)> callback) override;
  void ResetSco(pw::Callback<void(pw::Status)> callback) override;
  void GetFeatures(pw::Callback<void(FeaturesBits)> callback) override;
  void
  EncodeVendorCommand(pw::bluetooth::VendorCommandParameters parameters,
                      pw::Callback<void(pw::Result<pw::span<const std::byte>>)> callback) override;

private:
  struct Outgoing {
    uint32_t type = 0;
    std::vector<uint8_t> bytes;
  };

  uint32_t read(uint32_t offset) const;
  void write(uint32_t offset, uint32_t value);
  void setBits(uint32_t offset, uint32_t bits);
  void clearBits(uint32_t offset, uint32_t bits);

  base::Async<bool> pause(std::chrono::milliseconds length);
  base::Async<bool> resetFunction();
  void configureCauses();
  bool programVector();
  void writeContext();
  void resetIndexes();
  void giveBuffers();
  void giveBuffer();

  // Queues one of Sapphire's packets for `writePackets`.
  void send(uint32_t type, pw::span<const std::byte> packet);

  // Sends a packet of `type`, waits for the controller to take it and, for a command that resets
  // the controller, for its alive interrupt after. False if either did not come.
  base::Async<bool> transmit(uint32_t type, std::vector<uint8_t> bytes);
  base::Async<bool> transmitOne(uint32_t type, const std::vector<uint8_t> &bytes);

  // Waits until `done` holds, for at most `limit`, rechecking whenever `waiters` are woken.
  base::Async<bool> waitFor(base::Waiters &waiters, std::function<bool()> done,
                            std::chrono::milliseconds limit);
  base::Async<bool> waitAlive(uint64_t since, std::chrono::milliseconds limit);
  base::Async<bool> setPower(uint32_t state);

  base::Task pump();
  base::Task writePackets();
  void handleAlive();
  void handleMailbox();
  void takeCompletions();
  void takeReceived();
  void deliver(const uint8_t *bytes, size_t length);
  void fault(const char *why);
  void wakeAll();

  base::Executor &executor_;
  std::string name_;

  base::Device access_;
  base::Pageset configurationPages_;
  base::Vmar configurationMapping_;
  volatile uint8_t *configuration_ = nullptr;
  pci::Function pci_;
  std::vector<base::Pageset> regions_;
  std::vector<base::Vmar> regionMappings_;
  volatile uint8_t *bars_[6] = {};
  volatile uint8_t *registers_ = nullptr;
  base::Interrupt interrupt_;
  uint64_t messageAddress_ = 0;
  uint32_t messageData_ = 0;

  // What the controller reaches: a page of descriptors, index arrays and the context, then a page
  // for each transmit and each receive buffer, with the device address of each page.
  base::Pageset memoryPages_;
  base::Vmar memoryMapping_;
  uint8_t *memory_ = nullptr;
  std::vector<uint64_t> addresses_;

  // The host's own indexes: the next transmit descriptor, and the next receive buffer it gives.
  uint16_t transmitHead_ = 0;
  uint16_t receiveHead_ = 0;

  // What the next alive interrupt answers. After a reset, and on the way back from D3, the
  // controller starts its rings afresh, and the alive handler gives it its receive buffers again
  // before anything waiting runs.
  enum class Expecting { kNothing, kIntelReset, kHciReset, kD0 };
  Expecting expecting_ = Expecting::kNothing;

  // The boot stage the last alive interrupt read, and how many there have been; transmit
  // completions taken.
  uint32_t bootStage_ = 0;
  uint64_t alives_ = 0;
  uint64_t completions_ = 0;
  base::Waiters changed_;

  // Started: the bootloader reached and the receive ring given. Asleep: suspended, with packets
  // held. Dozing: in D3hot since the last sleep, which wake brings back.
  bool started_ = false;
  bool asleep_ = false;
  bool dozing_ = false;
  bool faulted_ = false;
  bool transmitting_ = false;
  base::Waiters transmitted_;

  DataFunction event_;
  DataFunction acl_;
  DataFunction sco_;
  DataFunction iso_;
  pw::Callback<void(pw::Status)> error_;
  std::function<void(const char *)> onFault_;
  bool running_ = false;

  // Events for the loader, and the packets waiting to go out, sent by writePackets in order.
  std::deque<std::vector<uint8_t>> kept_;
  base::Waiters arrived_;
  std::deque<Outgoing> outgoing_;
  base::Waiters queued_;

  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};
} // namespace desktop::bluetooth

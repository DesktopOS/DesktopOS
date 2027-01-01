/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A PCI function an OpenBSD driver drives
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "bsd/bsd.h"

#include <base/async.h>
#include <base/device.h>
#include <base/executor.h>
#include <base/interrupt.h>
#include <base/pageset.h>
#include <base/port.h>
#include <base/vmar.h>
#include <cstdint>
#include <device.rpc.h>
#include <functional>
#include <pci/pci.h>
#include <string>
#include <vector>

// What every driver of a real radio does before and after OpenBSD's: claim the function the Device
// Manager binds, map its registers, program its one message interrupt, and run the OpenBSD driver's
// handler for each message. See drivers/wireless.md#the-compatibility-layer.
namespace desktop::wireless {

// Runs the driver's interrupt handler on a thread of its own, for each message the function sends.
// Not on the executor, which must never wait on the kernel lock for long, and not on the layer's
// threads, which sleep in firmware commands waiting for what the handler wakes.
//
// The interrupt is acknowledged before the handler runs. A driver masks the function's interrupts
// as it starts and unmasks them as it finishes, so a message sent after that must count as a new
// one; an acknowledgment after the handler could consume it, and nothing would ever unmask again.
class Interrupts {
public:
  Interrupts(base::Interrupt interrupt, bsd_pci &pci)
      : interrupt_(std::move(interrupt)), pci_(pci), port_(base::Port::create()) {}

  void start(const std::string &name);

  // Has `also` run after the handler each time, holding the kernel lock. Set holding it.
  void after(std::function<void()> also) { after_ = std::move(also); }

private:
  static constexpr uintptr_t kInterruptKey = 1;

  void run(const std::string &name);

  base::Interrupt interrupt_;
  bsd_pci &pci_;
  base::Port port_;
  std::function<void()> after_;
};

// One function and what the layer holds of it. Never destroyed once its interrupt thread starts,
// since that thread and the layer's keep reaching it.
class Function {
public:
  enum class Messages { kAny, kMsi };

  // Takes what bind was given, maps the function's configuration space and the register windows
  // `windows` has a bit for, besides the one its MSI-X table is in, and programs its message
  // interrupt, which is MSI alone for a driver that knows only that. False, having said why, if any
  // of it cannot be had.
  base::Async<bool> claim(base::Executor &executor, const std::string &name,
                          const ::Device::Reader &description, base::Pageset registers,
                          base::Device device, base::Channel manager, unsigned windows,
                          Messages messages = Messages::kAny);

  // Starts the interrupt thread, from when on this must be kept.
  void start(const std::string &name);

  // Programs the message interrupt again, which waking from suspend clears.
  bool restoreInterrupt();

  // The kernel's record of the function, through which its message interrupt and DMA memory are
  // allocated.
  base::Device access;

  volatile uint8_t *configuration = nullptr;
  pci::Function pci;
  bsd_pci layer = {};
  std::unique_ptr<Interrupts> interrupts;

private:
  base::Pageset configurationPages_;
  base::Vmar configurationMapping_;
  std::vector<base::Pageset> regions_;
  std::vector<base::Vmar> regionMappings_;
  volatile uint8_t *bars_[6] = {};
  base::Interrupt interrupt_;
  uint64_t messageAddress_ = 0;
  uint32_t messageData_ = 0;
};
} // namespace desktop::wireless

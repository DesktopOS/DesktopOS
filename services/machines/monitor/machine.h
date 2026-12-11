/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A Linux guest
 *   Desktop Machines Service
 **********************************************************/
#pragma once
#include "decode.h"
#include "ioapic.h"
#include "memory.h"
#include "sockets.h"
#include <atomic>
#include <base/system/guest.h>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace desktop::machines::monitor {

// What the Machines service gives a monitor to start: see MachineHost.start.
struct Configuration {
  GuestHandle guest;
  VmarHandle memory;
  PagesetHandle kernel;
  uint64_t kernelSize = 0;
  PagesetHandle image;
  uint64_t imageSize = 0;
  uint32_t processors = 1;
  uint64_t bytes = 0;
};

// A Linux guest on x86-64: its memory, its devices, and a thread for each of its processors. Linux
// is entered at its 64-bit entry point with boot parameters, as a boot loader would leave it, and
// finds its processors and interrupt routes in a multiprocessor table and its devices on its
// command line. See services/machines.md#the-guest.
class Machine {
public:
  explicit Machine(const Configuration &configuration);

  // Builds the guest and starts its first processor. Logs why and returns false if it cannot.
  bool start();

  virtio::Sockets &sockets() { return *sockets_; }

  // Ends the monitor, and with it the guest.
  [[noreturn]] static void stop(int status);

private:
  struct Processor;

  // Copies the kernel's image into memory, and keeps its entry point.
  bool load();
  // Writes what a boot loader leaves for Linux.
  bool build();
  std::string commandLine() const;

  // The thread of a processor: the first enters Linux, and the others start in real mode at the
  // page `vector` names, as a start-up interrupt starts one.
  void run(uint32_t number, uint8_t vector);
  void identify(Processor &processor);
  void modelRegister(Processor &processor);
  void port(Processor &processor);
  void device(Processor &processor);
  void command(Processor &processor);
  size_t fetch(Processor &processor, uint8_t *code);
  bool translate(const VcpuSystemState &system, uint64_t linear, uint64_t &physical) const;
  uint64_t read(uint64_t address, unsigned size);
  void write(uint64_t address, unsigned size, uint64_t value);
  void serial(uint8_t byte);
  void deliver(uint32_t processor, uint8_t vector);

  Configuration configuration_;
  Memory memory_;
  uint64_t imageAddress_ = 0;
  uint64_t entry_ = 0;
  bool early_ = false;

  // Held for the devices, the I/O APIC and the registers kept below.
  std::mutex lock_;
  std::unique_ptr<IoApic> ioApic_;
  std::vector<std::unique_ptr<virtio::Device>> devices_;
  virtio::Sockets *sockets_ = nullptr;
  std::map<uint32_t, uint64_t> registers_;
  std::string serialLine_;

  // Each processor's handle, once its thread has made it.
  std::atomic<uint64_t> processors_[kGuestMostVcpus] = {};
  std::atomic<bool> started_[kGuestMostVcpus] = {};
  std::atomic<uint32_t> running_ = 0;

  // The host's time stamp counter when the first processor's counter was zero, which the others'
  // are set from.
  uint64_t zeroTime_ = 0;
};
} // namespace desktop::machines::monitor

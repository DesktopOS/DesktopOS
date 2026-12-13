/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A Linux guest
 *   Desktop Machines Service
 **********************************************************/
#pragma once
#include "balloon.h"
#include "files.h"
#include "hotplug.h"
#include "memory.h"
#include "sockets.h"
#include "window.h"
#include <atomic>
#include <base/system/guest.h>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#if defined(__x86_64__)
#include "decode.h"
#include "ioapic.h"
#elif defined(__aarch64__)
#include "distributor.h"
#endif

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
  // The memory Linux starts with, and the most it may grow to (virtio::HotplugMemory).
  uint64_t bytes = 0;
  uint64_t most = 0;
  std::string user;

  // Linux's disk, open to read and write, and its length; -1 without one. `holes` is a File channel
  // on it, invalid where none are punched (virtio::Disk).
  int disk = -1;
  uint64_t diskSize = 0;
  ChannelHandle holes = ChannelHandle();

  // The folders shared with Linux, which this process's view holds (virtio::Files).
  std::vector<virtio::SharedFolder> folders;

  // What Linux may reach through the host, as the agent's Network flags (virtio::Sockets).
  uint32_t network = 0;
};

// A Linux guest: its memory, its devices, and a thread for each of its processors. Linux is entered
// as a boot loader would leave it. On x86_64 that is its 64-bit entry point with boot parameters,
// and it finds its processors and interrupt routes in a multiprocessor table and its devices on its
// command line; on aarch64 it is the start of its image with a devicetree, which describes it all.
// machine.cpp has what is common, and x86_64.cpp and aarch64.cpp each architecture's part. See
// services/machines.md#the-guest.
class Machine {
public:
  explicit Machine(const Configuration &configuration);

  // Builds the guest and starts its first processor. Logs why and returns false if it cannot.
  bool start();

  virtio::Sockets &sockets() { return *sockets_; }

  // Shares `folders` with Linux in place of those shared before (virtio::Files::share).
  void share(std::vector<virtio::SharedFolder> folders) { files_->share(std::move(folders)); }

  // Stops every processor's thread from running the guest, and returns once none does. The guest's
  // time stands still until resume goes on from where it stopped, and sends Linux the time of day.
  // From the monitor's main thread.
  void pause();
  void resume();
  bool paused() const { return pausing_.load(); }

  // Asks the agent to reclaim up to `most` bytes, or as many as it can with zero, and says whether
  // it could ask: not before the agent is ready. `reclaimed` is called on a processor's thread with
  // what the agent answers, the bytes its free memory grew by.
  bool reclaim(uint64_t most);
  std::function<void(uint64_t freed)> reclaimed;

  // Asks the agent for its list of Linux's processes, and says whether it could. `listed` is
  // called on a processor's thread with the ProcessList message's payload.
  bool listProcesses();
  std::function<void(std::string_view payload)> listed;

  // The balloon (balloon.h): what Linux last said of its memory, asking it to say again, and the
  // pages it is to give up.
  virtio::Balloon::Statistics statistics();
  void refresh();
  void balloon(uint32_t pages);
  uint32_t ballooned();

  // Linux's memory: what it started with and what it has plugged in since (hotplug.h), and the
  // most it may grow to.
  uint64_t bytes();
  uint64_t most();

  // Asks Linux to unplug what it does not need of the memory it plugged in, keeping kKeep of what
  // it has free, and says whether it asked. shrinking says whether it has more to unplug, and
  // settle stops it trying to.
  bool shrink();
  bool shrinking();
  void settle();

  // Ends the monitor, and with it the guest.
  [[noreturn]] static void stop(int status);

private:
  struct Processor;

  // The interrupt controller the devices raise their interrupts through, and the function that
  // raises the `index`th device's.
  void makeInterruptController();
  std::function<void()> line(unsigned index);

  // Copies the kernel's image into memory, and keeps its entry point.
  bool load();
  // Writes what a boot loader leaves for Linux.
  bool build();
  std::string commandLine() const;
  // Starts the first processor's thread.
  void startFirst();

  void device(Processor &processor);
  // Takes an access the guest could not make at `address` in the window Linux maps files into,
  // and says whether it did: then the instruction is to run again.
  bool windowFault(uint64_t address, SystemCallError error);
  // Waits a second, or until the guest is to pause, for room on the volume of a file Linux stores
  // to.
  void waitForRoom();
  // A device's register, which the devices and the interrupt controller have; under lock_.
  uint64_t read(uint64_t address, unsigned size);
  void write(uint64_t address, unsigned size, uint64_t value);
  // One that is not a virtio device's: the interrupt controller's, or nothing.
  uint64_t readOther(uint64_t address, unsigned size);
  void writeOther(uint64_t address, unsigned size, uint64_t value);
  // A processor stopped for good; the guest stops with the last.
  void stopped();
  // Waits while the guest is paused, and then sets the processor's time going again.
  void park(Processor &processor);
  // The host's count the guest's time is kept against: the time stamp counter on x86_64 and the
  // virtual count on aarch64. Each processor's reads this less zero_.
  static uint64_t hostCount();
  void setCount(Processor &processor);
  // A byte Linux wrote to its serial port, logged a line at a time; under lock_.
  void serial(uint8_t byte);
  // Asks Linux to plug in more memory, up to the most it may have, as the agent says it runs
  // short; under lock_.
  void grow();

#if defined(__x86_64__)
  // The thread of a processor: the first enters Linux, and the others start in real mode at the
  // page `vector` names, as a start-up interrupt starts one.
  void run(uint32_t number, uint8_t vector);
  void identify(Processor &processor);
  void modelRegister(Processor &processor);
  void stealTime(Processor &processor);
  void port(Processor &processor);
  void command(Processor &processor);
  size_t fetch(Processor &processor, uint8_t *code);
  bool translate(const VcpuSystemState &system, uint64_t linear, uint64_t &physical) const;
  void deliver(uint32_t processor, uint8_t vector);
#elif defined(__aarch64__)
  // The thread of a processor, which starts at `entry` with `argument` in x0, as PSCI's CPU_ON
  // starts one.
  void run(uint32_t number, uint64_t entry, uint64_t argument);
  // PSCI and the rest of the SMC Calling Convention, by hvc. False for PSCI's CPU_OFF, which ends
  // the processor.
  bool call(Processor &processor);
  void systemRegister(Processor &processor);
  void deliver(uint32_t processor, uint32_t id, uint8_t priority);
#endif

  Configuration configuration_;
  Memory memory_;
  uint64_t imageAddress_ = 0;
  uint64_t entry_ = 0;
  bool early_ = false;

  // Held for the devices, the interrupt controller, the serial line and the registers kept below.
  std::mutex lock_;
  std::string serialLine_;
  std::vector<std::unique_ptr<virtio::Device>> devices_;
  virtio::Sockets *sockets_ = nullptr;
  virtio::Balloon *balloon_ = nullptr;
  virtio::Files *files_ = nullptr;
  virtio::HotplugMemory *hotplug_ = nullptr;
  std::unique_ptr<Window> window_;
  std::atomic<uint64_t> roomLogged_ = 0;

  // Each processor's handle, once its thread has made it.
  std::atomic<uint64_t> processors_[kGuestMostVcpus] = {};
  std::atomic<bool> started_[kGuestMostVcpus] = {};
  std::atomic<uint32_t> running_ = 0;

  // The host's count when the first processor's was zero, which the others' are set from, moved
  // on by each pause.
  std::atomic<uint64_t> zero_ = 0;

  // Pausing: whether the processors are to stop, how many have, and when they all had.
  std::mutex pauseLock_;
  std::condition_variable pauseChanged_;
  std::atomic<bool> pausing_ = false;
  uint32_t parked_ = 0;
  uint64_t pausedAt_ = 0;

#if defined(__x86_64__)
  std::unique_ptr<IoApic> ioApic_;
  std::map<uint32_t, uint64_t> registers_;
#elif defined(__aarch64__)
  std::unique_ptr<Distributor> distributor_;

  // The end of the kernel's image in memory, and where the devicetree is after it.
  uint64_t end_ = 0;
  uint64_t deviceTree_ = 0;
#endif
};
} // namespace desktop::machines::monitor

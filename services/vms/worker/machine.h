/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A Linux guest
 *   Desktop VM Manager
 **********************************************************/
#pragma once
#include "aperture.h"
#include "balloon.h"
#include "files.h"
#include "hotplug.h"
#include "memory.h"
#include "sockets.h"
#include "state.h"
#include "window.h"
#include <atomic>
#include <base/channel.h>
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
#include "identity.h"
#include "ioapic.h"
#elif defined(__aarch64__)
#include "distributor.h"
#endif

namespace desktop::vms::worker {
class HostGpu;
namespace virtio {
class Disk;
class Gpu;
class Sound;
} // namespace virtio

// What VmManager gives a worker to start: see VmHost.start.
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

  // The computer's GPU, null where it has none Linux's programs can use (virtio::Gpu).
  std::shared_ptr<HostGpu> gpu;

  // The folders shared with Linux, which this process's view holds (virtio::Files).
  std::vector<virtio::SharedFolder> folders;

  // What Linux may reach through the host, as the agent's Network flags (virtio::Sockets).
  uint32_t network = 0;

  // The Zone message the agent is sent (agentZone).
  std::string zone;
};

// A Linux guest: its memory, its devices, and a thread for each of its processors. Linux is entered
// as a boot loader would leave it. On x86_64 that is its 64-bit entry point with boot parameters,
// and it finds its processors and interrupt routes in a multiprocessor table and its devices on its
// command line; on aarch64 it is the start of its image with a devicetree, which describes it all.
// machine.cpp has what is common, and x86_64.cpp and aarch64.cpp each architecture's part. See
// services/vms.md#the-guest.
class Machine {
public:
  explicit Machine(const Configuration &configuration);

  // Builds the guest and starts its first processor, or with `saved`, resumes the guest saved there
  // (openSaved). Logs why and returns false if it cannot. A guest started anew is asked to ready
  // Linux to be saved as the agent first says Hello, before it mounts anything, in place of letting
  // it go on: `saving` says when it is, and answer() then lets it go on.
  bool start(SavedGuest *saved = nullptr);

  // Saved guests (services/vms.md#saved-guests). openSaved opens the guest saved at `path`
  // and checks it was saved with `component`, the worker's and the Linux component's files as
  // VmHost.start names them, with the memory and processors `configuration` gives, on a computer
  // whose processors have this one's features and whose GPU is this one's, and with `disk`, from
  // the disk it has, unchanged since; and says whether it was.
  static bool openSaved(const char *path, const Configuration &configuration, uint64_t component,
                        bool disk, SavedGuest &saved);

  // Writes the paused guest to `path`, through a file beside it that replaces it, and says whether
  // it did, logging why not. From the worker's main thread.
  bool save(const char *path, uint64_t component);

  // Asks the agent to ready Linux to be saved, which writes what Linux has not yet written to its
  // disk, and says whether it could ask: not before the agent is ready. `saving` is called on a
  // processor's thread once Linux is ready.
  bool askSave(bool terminals);
  // Whether Linux has only connections a saved guest can do without (Sockets::saveable), and no
  // program using the GPU.
  bool saveable();
  // Whether Linux gave the GPU work since this was last asked, or it has some of Linux's left.
  bool drew();
  // Whether Linux plays sound.
  bool playing();
  // The ports Linux's servers listen on.
  std::vector<uint32_t> ports();
  std::function<void()> saving;

  // After the agent was asked to ready Linux to be saved as it first said Hello: lets it go on.
  void answer();

  virtio::Sockets &sockets() { return *sockets_; }

  // Shares `folders` with Linux in place of those shared before (virtio::Files::share).
  void share(std::vector<virtio::SharedFolder> folders) { files_->share(std::move(folders)); }

  // Stops every processor's thread from running the guest, and returns once none does. The guest's
  // time stands still until resume goes on from where it stopped, and sends Linux the time of day.
  // From the worker's main thread.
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

  // Called under the guest's lock with what the agent says for the desktop, and its payload: Hello,
  // as it connects, Home, each Application and Applications, and OpenLink (services/vms/agent.md).
  // linkOpened answers OpenLink `request`.
  std::function<void(agent::Type type, std::string_view payload)> told;
  void linkOpened(uint32_t request, bool opened);

  // Called under the guest's lock with a channel to a connection the window bridge made
  // (virtio::Sockets::bridged), and whether programs in Linux have windows open or icons on the
  // bar, which count as a session.
  std::function<void(ChannelHandle channel)> bridged;
  void windows(bool open);

  // Called under the guest's lock with a channel to a connection for a command of the host's
  // (virtio::Sockets::commanded).
  std::function<void(ChannelHandle channel)> commanded;

  // Calls `found` with a channel to the GPU buffer Linux knows as `number`, or an invalid one
  // (virtio::Gpu::share), under the guest's lock.
  void shareBuffer(uint32_t number, std::function<void(base::Channel)> found);

  // Sends the agent another Zone message, and from then on after every Hello.
  void setZone(std::string message);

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

  // The bytes the host would be short of, were Linux to touch all the memory it has been let have:
  // programs on the host have taken them since.
  uint64_t excess();

  // Asks Linux to unplug up to `most` bytes of the memory it plugged in and does not need, keeping
  // kKeep of what it has free, and says whether it asked. shrinking says whether it has more to
  // unplug, and settle stops it trying to.
  bool shrink(uint64_t most);
  bool shrinking();
  void settle();

  // Ends the worker, and with it the guest.
  [[noreturn]] static void stop(int status);

private:
  struct Processor;

  // A processor's state in a saved guest.
  struct SavedProcessor {
    uint32_t number = 0;
    uint32_t unused = 0;
    // x86_64: what Linux last wrote to KVM's steal time and end of interrupt registers. aarch64:
    // whether its stolen time record is in use, and nothing.
    uint64_t stolenTime = 0;
    uint64_t endOfInterrupt = 0;
    VcpuGeneralState general = {};
    VcpuSystemState system = {};
    VcpuVectorState vector = {};
    VcpuInterruptState interrupts = {};
  };

  // Makes the guest as `saved` has it, in place of booting Linux: its devices, its memory and its
  // processors, which then run.
  bool restore(SavedGuest &saved);
  bool readMemory(int file, const StateHeader &header);
  bool writeMemory(int file, StateHeader &header);
  // A number two hosts share only if a guest started on one can go on on the other. Zero on
  // aarch64, where it is not checked.
  static uint64_t hostFeatures(const Configuration &configuration);
  // The interrupt controller's state, the architecture's other registers the worker keeps, and on
  // x86_64 what the processors say they are.
  void saveController(Saved &saved);
  bool loadController(Loaded &loaded);
  // Fills in SavedProcessor's stolenTime and endOfInterrupt.
  void saveShared(uint32_t number, SavedProcessor &state);
  // The thread of a processor of a saved guest, which makes it as it was and runs it.
  void restart(SavedProcessor state);
  // Runs a processor until it stops for good.
  void serve(Processor &processor);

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
  // Takes an access the guest could not make at `address` in the window Linux maps files into or
  // the aperture it maps the GPU's buffers into, and says whether it did: then the instruction is
  // to run again.
  bool windowFault(uint64_t address, SystemCallError error);
  // Waits a second, or until the guest is to pause, for room for what Linux stores, and logs
  // `why`, at most once a minute.
  void waitForRoom(const char *why);
  // A device's register, which the devices and the interrupt controller have; under lock_.
  uint64_t read(uint64_t address, unsigned size);
  void write(uint64_t address, unsigned size, uint64_t value);
  // One that is not a virtio device's: the interrupt controller's, or nothing.
  uint64_t readOther(uint64_t address, unsigned size);
  void writeOther(uint64_t address, unsigned size, uint64_t value);
  // A processor stopped for good; the guest stops with the last.
  void stopped();
  // Waits while the guest is paused, and then sets the processor's time going again. Before it,
  // give hands the processor what the worker left for its next run, by a run that returns at
  // once, so that a save reads its state whole.
  void park(VcpuHandle vcpu);
  static void give(VcpuHandle vcpu, VcpuExit &exit);
  // The guest's count, by which it keeps time: the time stamp counter on x86_64 and the virtual
  // count on aarch64.
  static uint64_t guestCount(const VcpuSystemState &system);
  // Reads the state of a processor, none of which is running, for its count.
  bool readCount(VcpuSystemState &system) const;
  // Gives a processor the count every other has.
  void setCount(VcpuHandle vcpu);
  // Has a saved state's count go on, on a processor made since, from where it was.
  static SystemCallError keepCount(VcpuHandle vcpu, VcpuSystemState &state);
  // A byte Linux wrote to its serial port, logged a line at a time; under lock_.
  void serial(uint8_t byte);
  // What the host is left available, as a divisor of the memory it has. An eighth is what it needs
  // to run well: a sixteenth free, which its kernel keeps, and as much again for the files its
  // programs run from, which it would otherwise drop and read back over and over. That is also
  // where its pressure rises to warning; at a sixth it is normal again. See
  // services/vms.md#what-the-host-can-spare.
  static constexpr uint64_t kLeastLeft = 8;
  static constexpr uint64_t kNormalLeft = 6;

  // Asks Linux to plug in more memory, up to the most it may have and what the host can spare,
  // leaving it `left`: kNormalLeft as the agent says Linux's programs wait for memory, which those
  // writing many files do however much it has, and kLeastLeft as Linux says it has run out, before
  // it kills a process for want of it; under lock_.
  void grow(uint64_t left);
  void exhausted();
  // The bytes the host would have to spare beyond what it is left, were Linux to touch all the
  // memory it has been let have: what more it can have, or where negative, what it is to give
  // back; under lock_.
  int64_t margin(uint64_t left);

#if defined(__x86_64__)
  // The thread of a processor: the first enters Linux, and the others start in real mode at the
  // page `vector` names, as a start-up interrupt starts one.
  void run(uint32_t number, uint8_t vector);
  void identify(Processor &processor);
  void modelRegister(Processor &processor);
  // An access to one of KVM's registers for what the kernel shares with the processor, whose value
  // is kept in `kept`; and giving the kernel both. False where one names what is not memory.
  void sharedRegister(Processor &processor, uint64_t &kept);
  bool share(const Processor &processor);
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
  virtio::Disk *disk_ = nullptr;
  virtio::Gpu *gpu_ = nullptr;
  virtio::Sound *sound_ = nullptr;
  std::unique_ptr<Window> window_;
  std::unique_ptr<Aperture> aperture_;
  uint64_t gpuIdentity_ = 0;
  std::atomic<uint64_t> roomLogged_ = 0;

  // Each processor's handle, once its thread has made it, and its thread's own record of it,
  // while the thread runs it.
  std::atomic<uint64_t> processors_[kGuestMostVcpus] = {};
  std::atomic<Processor *> live_[kGuestMostVcpus] = {};
  std::atomic<bool> started_[kGuestMostVcpus] = {};
  std::atomic<uint32_t> running_ = 0;

  // How far each processor's count is ahead of the host's: the first's as it was made, moved back
  // by each pause.
  std::atomic<uint64_t> countOffset_ = 0;

  // Pausing: whether the processors are to stop, how many have, and when they all had.
  std::mutex pauseLock_;
  std::condition_variable pauseChanged_;
  std::atomic<bool> pausing_ = false;
  uint32_t parked_ = 0;
  // The guest's count when they all had.
  uint64_t pausedCount_ = 0;

#if defined(__x86_64__)
  Identity identity_;
  std::unique_ptr<IoApic> ioApic_;
  std::map<uint32_t, uint64_t> registers_;
#elif defined(__aarch64__)
  std::unique_ptr<Distributor> distributor_;

  // The end of the kernel's image in memory, and where the devicetree is after it.
  uint64_t end_ = 0;
  uint64_t deviceTree_ = 0;
#endif
};
} // namespace desktop::vms::worker

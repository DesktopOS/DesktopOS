/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Statistics client
 *   Desktop C++ Base Library
 **********************************************************/
#pragma once
#include <base/system/system.h>
#include <desktop/export.h>
#include <optional>
#include <stdint.h>
#include <string>
#include <vector>

// Synchronous, structured machine statistics. Each call runs this library's own executor and
// connection on the calling thread, so it runs no unrelated work on the caller's executor. Any
// thread may call; calls from several threads take turns. See services/stats.md.
namespace desktop::stats {

enum class Pressure : uint8_t { kNormal, kWarning, kCritical };
enum class Lifecycle : uint8_t { kRunning, kExiting, kExited };

// Simplified from the scheduler's ten states; see services/stats/stats.capnp.
enum class ThreadState : uint8_t { kStarting, kReady, kRunning, kWaiting, kEnding };

struct Thread {
  uint64_t id = 0;
  uint64_t processorMicroseconds = 0;
  ThreadState state = ThreadState::kWaiting;

  // As the kernel numbers them (signed: idle is -8, critical 8). The absolute priority is what the
  // scheduler runs it at: this adjusted by its process's priority.
  int32_t priority = 0;
  uint8_t absolutePriority = 0;

  // Whether it is handling a pager request, which a thread must never wait on.
  bool servicingPager = false;

  // What pthread_setname_np set, or empty.
  std::string name;
};

struct Memory {
  uint64_t totalPages = 0;
  uint64_t freePages = 0;
  uint64_t cachedPages = 0;

  // Of the cache, what is written and not yet on its volume; see services/stats/stats.capnp.
  uint64_t dirtyPages = 0;

  // What the kernel holds for itself, and its parts; see services/stats/stats.capnp.
  uint64_t kernelPages = 0;
  uint64_t kernelHeapPages = 0;
  uint64_t kernelHeapBytesInUse = 0;
  uint64_t kernelStackPages = 0;
  uint64_t kernelTablePages = 0;
  uint64_t kernelDevicePages = 0;

  // Taken at boot and never returned. Part of totalPages, not kernelPages.
  uint64_t reservedPages = 0;
  uint64_t pageSize = 0;
  uint64_t faultReclaims = 0;
  uint64_t compressedPages = 0;
  uint64_t storePages = 0;
  uint64_t compressions = 0;
  uint64_t decompressions = 0;

  // Of those, within 10 s of being compressed; see services/stats/stats.capnp.
  uint64_t quickDecompressions = 0;
  uint64_t incompressiblePages = 0;

  // File pages dropped to make room, and waits for one within 10 s of that; see
  // services/stats/stats.capnp.
  uint64_t drops = 0;
  uint64_t quickRefetches = 0;
  uint64_t unattributedPages = 0;

  // Lazily freed by programs and not yet taken; see services/stats/stats.capnp.
  uint64_t lazyPages = 0;
  Pressure pressure = Pressure::kNormal;
};

struct Processor {
  uint32_t number = 0;
  uint64_t idleMicroseconds = 0;

  // The process whose thread is running; only meaningful when not idle.
  uint64_t runningProcessId = 0;
  bool idle = true;

  // Per idle state used, state 0 first: times entered, and microseconds there (zero for halts,
  // which are not timed). See kernel/idle.md.
  std::vector<uint64_t> idleStateEntries;
  std::vector<uint64_t> idleStateMicroseconds;

  // Calls other processors had this one run by interrupt, such as TLB invalidations.
  uint64_t ipiCalls = 0;

  // The performance state last asked for (0 fastest), or kNoPerformanceState; and busy microseconds
  // per state, as far as the last state used. See kernel/performance.md.
  uint32_t performanceState = 0xffffffff;
  std::vector<uint64_t> performanceStateMicroseconds;

  // Where the processor chooses its own frequency (Intel's HWP), the low 32 bits of its request:
  // minimum performance in bits 7:0, maximum in 15:8, energy/performance preference in 31:24.
  // Zero otherwise.
  uint32_t hardwareRequest = 0;

  // The levels it offers now, where it chooses its own frequency and readPerformanceLevels asked.
  std::optional<SystemPerformanceLevels> levels;

  // Cycles run since boot at the frequency the processor ran and at `referenceMegahertz`, counted
  // only while it runs; all zero without the counters. See kernel/performance.md.
  uint32_t referenceMegahertz = 0;
  uint64_t activeCycles = 0;
  uint64_t referenceCycles = 0;

  // On a hybrid machine, the processor's kind and its capacity, comparable across its kinds;
  // kUnknown and zero elsewhere. See kernel/scheduling.md#placement.
  SystemCoreKind coreKind = SystemCoreKind::kUnknown;
  uint32_t capacity = 0;
};

// One core's energy since boot, listed by the lowest-numbered processor on it.
struct CoreEnergy {
  uint32_t processor = 0;
  uint64_t microjoules = 0;
};

// The processor's own count of the energy it and the parts of the machine it watches used since
// boot. Unavailable where it has no energy counters: everywhere but AMD family 17h and later and
// Intel processors with RAPL. See kernel/energy.md.
struct Energy {
  bool available = false;
  uint64_t packageMicrojoules = 0;

  // The cores together, the integrated GPU, the memory, and the platform (the whole machine's draw
  // as its power supply sees it), where the processor counts them.
  std::optional<uint64_t> coresMicrojoules;
  std::optional<uint64_t> graphicsMicrojoules;
  std::optional<uint64_t> memoryMicrojoules;
  std::optional<uint64_t> platformMicrojoules;

  // Each core's, where the processor counts them separately.
  std::vector<CoreEnergy> cores;

  // When the package's figure was read, on the uptime's clock.
  uint64_t upMicroseconds = 0;
};

// The processor package's temperature, power limits, what limits its speed and its idle time, as
// the kernel reports them. Unavailable where the processor reports none of it, which is everywhere
// but on Intel's. See kernel/package.md.
struct Package {
  bool available = false;
  SystemPackageInfo info = {};

  // When it was read, on the uptime's clock.
  uint64_t upMicroseconds = 0;
};

// What a set of kLimitedBy* flags says, for people: "temperature, sustained power", or nothing for
// none.
inline std::string limitNames(uint32_t limits) {
  struct Name {
    uint32_t flag;
    const char *name;
  };
  constexpr Name kNames[] = {
      {kLimitedByHotSignal, "hot signal"},
      {kLimitedByTemperature, "temperature"},
      {kLimitedByAverageTemperature, "average temperature"},
      {kLimitedByRegulatorTemperature, "regulator temperature"},
      {kLimitedByRegulatorCurrent, "regulator current"},
      {kLimitedBySustainedPower, "sustained power"},
      {kLimitedByBurstPower, "burst power"},
      {kLimitedByTurbo, "highest turbo"},
      {kLimitedByOther, "other"},
  };
  std::string names;
  for (const auto &each : kNames) {
    if (limits & each.flag) {
      names += (names.empty() ? "" : ", ") + std::string(each.name);
    }
  }
  return names;
}

// What a reading measures, and in what unit; see SensorKind in drivers/sensors.capnp.
enum class SensorKind {
  kTemperature,
  kFan,
  kDuration,
  kCount,
  kState,
  kPower,
};

struct SensorReading {
  // For people, and unique within the device.
  std::string name;
  SensorKind kind = SensorKind::kTemperature;

  // In the kind's unit, or for kState in words.
  int64_t value = 0;
  std::string text;

  // Where the device does something about it, or a fan's top speed; and where it turns itself or
  // the machine off.
  std::optional<int64_t> high;
  std::optional<int64_t> critical;
};

// One device and what it measures; see drivers/sensors.md.
struct SensorDevice {
  // "sensors/0" and its driver's service name, or "processor" and nothing.
  std::string name;
  std::string driver;

  // What to call it.
  std::string device;
  std::vector<SensorReading> readings;
};

struct Process {
  uint64_t id = 0;
  uint64_t parentId = 0;
  std::string name;
  Lifecycle state = Lifecycle::kRunning;
  uint8_t priority = 0;
  bool system = false;
  uint32_t threads = 0;

  // Already corrected for the process's current quantum by the service, so callers need not know
  // the kernel only charges a thread when it gives up the processor.
  uint64_t processorMicroseconds = 0;

  // When it was created, on the uptime's clock (Snapshot::upMicroseconds), which is the C library's
  // CLOCK_MONOTONIC.
  uint64_t createdMicroseconds = 0;
  uint64_t residentPages = 0;
  uint64_t privatePages = 0;
  uint64_t tablePages = 0;
  uint64_t compressedPages = 0;
  uint64_t pagesetPages = 0;
  uint64_t pagesetCompressedPages = 0;

  // What a page limit counts; see ProcessMemoryInfo in <base/system/process.h>.
  uint64_t ownedPages = 0;
  uint64_t kernelBytes = 0;

  // Lazily freed and not yet taken, and part of none of the figures above.
  uint64_t lazyPages = 0;
};

// One mount, as the namespace made it.
struct Mount {
  // An absolute path: "/Desktop", "/Volumes/Work".
  std::string target;

  // The volume, as the partition layer names it, or the literal "archive".
  std::string source;

  // The format's name, and the service that implements it.
  std::string format;
  std::string service;

  // The st_dev value stat() reports.
  uint64_t device = 0;
  bool readOnly = false;
  std::string label;
  std::string identifier;
};

// Volume space, in the format's blocks.
struct Space {
  // The format's block size, not the device's: a FAT volume reports clusters.
  uint64_t blockSize = 0;
  uint64_t totalBlocks = 0;

  // Not the number of writable bytes, and on a copy-on-write volume not close to it: writing to an
  // existing file uses blocks for the data, for each pointer node above it and for the object
  // table, and blocks a snapshot still holds are not freed when the file using them is deleted.
  // This says how full the volume is, not whether the next write fits. See services/storage.md.
  uint64_t freeBlocks = 0;

  // Objects in use, or zero if the format does not count them.
  uint64_t files = 0;

  // Free blocks the device has been told it need not keep since mount. See services/storage.md.
  uint64_t discardedBlocks = 0;
};

// One device bound by the Device Manager.
struct Device {
  // The manager's name for it, used to open it: "block/0", "keyboard/0".
  std::string name;
  std::string deviceClass;

  // The firmware's name for it, and its identifiers. The name plays no part in matching.
  std::string firmwareName;
  std::vector<std::string> identifiers;

  // The service name of the driver bound to it.
  std::string driver;

  uint64_t registerAddress = 0;
  uint64_t registerSize = 0;
  uint32_t interruptNumber = 0;
  bool hasInterrupt = false;
};

// One region of physical memory as the page allocator holds it.
struct Region {
  uint64_t base = 0;
  uint64_t pages = 0;
  uint64_t freePages = 0;
  uint64_t reservedPages = 0;

  // Free blocks per order, index zero being one page. Distinguishes a machine short of memory from
  // one short of contiguous memory.
  std::vector<uint32_t> freeBlocks;
};

struct Pool {
  uint64_t pages = 0;
  uint64_t freePages = 0;
  std::vector<uint32_t> freeBlocks;
};

struct Allocator {
  uint64_t pageSize = 0;
  std::vector<Region> regions;
  Pool pool;

  // Pages cached in processor magazines, which is why the regions' free pages and readMemory
  // disagree.
  uint64_t magazinePages = 0;
};

// One network interface's traffic since the network service created it.
struct NetworkInterface {
  // The device's name: "ethernet/0".
  std::string name;
  uint64_t receivedFrames = 0;
  uint64_t receivedBytes = 0;

  // Frames the network service discarded: received ones its stack refused, and outgoing ones with
  // no transmit buffer to hand.
  uint64_t receiveDrops = 0;
  uint64_t sentFrames = 0;
  uint64_t sentBytes = 0;
  uint64_t sendDrops = 0;
};

// One protocol's packets across every interface: "arp", "ipv4", "icmp", "udp", "tcp", "ipv6",
// "icmpv6" or "nd". The service counts in 32 bits, so these wrap.
struct NetworkProtocol {
  std::string name;
  uint64_t sent = 0;
  uint64_t received = 0;
  uint64_t forwarded = 0;
  uint64_t dropped = 0;
  uint64_t errors = 0;
};

struct Network {
  std::vector<NetworkInterface> interfaces;
  std::vector<NetworkProtocol> protocols;
};

// A process in a Linux guest, by Linux's figures: services/vms/agent.md.
struct GuestProcess {
  uint32_t id = 0;
  uint32_t parent = 0;
  std::string name;
  uint64_t processorMicroseconds = 0;
  uint64_t residentBytes = 0;
};

// A Linux guest, what it holds and its processes; see services/vms.md#memory.
struct Guest {
  // Its worker's process identity.
  uint64_t worker = 0;
  // Linux for the guest every command shares, and otherwise the isolated one's name.
  std::string name;
  bool paused = false;
  uint32_t processors = 0;

  // The memory it was given, and what the balloon took back of it.
  uint64_t bytes = 0;
  uint64_t ballooned = 0;

  // What Linux last said of its memory: zero until it has.
  uint64_t total = 0;
  uint64_t free = 0;
  uint64_t available = 0;
  uint64_t caches = 0;
  std::vector<GuestProcess> processes;
};

// How many submissions one program made to a GPU's ring since its driver started, and the
// microseconds they held it, each counted once it retires. The program is named as the driver knows
// the maker of its context, or empty for the driver's own work.
struct GpuWork {
  std::string application;
  uint64_t submissions = 0;
  uint64_t microseconds = 0;
};

// One ring a GPU's clients' work runs on: "graphics ring", "video decode ring".
struct GpuRing {
  std::string name;
  uint32_t pending = 0;

  // How long it has sat empty, zero while it holds work.
  uint64_t idleMicroseconds = 0;
  std::vector<GpuWork> work;

  // What every program's submissions held it for, in all.
  uint64_t workMicroseconds() const {
    uint64_t total = 0;
    for (const auto &each : work) {
      total += each.microseconds;
    }
    return total;
  }
};

// One GPU and what its driver reports of its use; see services/stats/stats.capnp.
struct Gpu {
  // "gpu/0", the driver's service name, and what the driver calls the device.
  std::string name;
  std::string driver;
  std::string device;

  // Whether the driver gave a reading; without one the rest is zero and there are no rings.
  bool reports = false;

  // MHz, zero where unknown.
  uint32_t graphicsClock = 0;
  uint32_t fabricClock = 0;

  // The percent of recent time the graphics engine was busy, by the GPU's own firmware, or -1.
  int busy = -1;
  bool graphicsOn = false;
  std::vector<GpuRing> rings;

  // When the reading was taken, on the uptime's clock.
  uint64_t upMicroseconds = 0;
};

// Everything one screen needs, read as close together in time as separate calls allow.
//
// One struct rather than several calls because most callers want more than one part, and all want
// the uptime, which every ratio is computed against.
struct Snapshot {
  Memory memory;
  std::vector<Processor> processors;
  std::vector<Process> processes;
  std::vector<Mount> mounts;
  std::vector<Device> devices;
  Allocator allocator;
  Network network;
  Energy energy;
  Package package;
  std::vector<Gpu> gpus;
  std::vector<SensorDevice> sensors;
  std::vector<Guest> guests;
  uint64_t upMicroseconds = 0;
};

// Each returns false if the service could not be reached or refused, after logging why. There is no
// error code, since callers could not act differently: the data is simply unavailable.
Export bool readMemory(Memory &into);
Export bool readProcessors(std::vector<Processor> &into, uint64_t &upMicroseconds);

// Fills in `levels` for each of `into`, which readProcessors listed. Wakes every processor, so for
// when someone is looking at the answer. True where the processors have none.
Export bool readPerformanceLevels(std::vector<Processor> &into);
Export bool readProcesses(std::vector<Process> &into);
Export bool readMounts(std::vector<Mount> &into);

// Every device, or every device of one class. An empty class means all.
Export bool readDevices(std::vector<Device> &into, const char *deviceClass = "");
Export bool readAllocator(Allocator &into);
Export bool readNetwork(Network &into);

// True with `available` false where the processor has no energy counters.
Export bool readEnergy(Energy &into);

// True with `available` false where the processor does not report its package.
Export bool readPackage(Package &into);

// Every GPU, with what its driver reports of its use.
Export bool readGpus(std::vector<Gpu> &into);

// Everything the processor and the devices measure. Wakes every processor and some devices, so for
// when someone is looking at the answer.
Export bool readSensors(std::vector<SensorDevice> &into);

// Every Linux guest and its processes. Wakes a guest that is not paused.
Export bool readGuests(std::vector<Guest> &into);

// The threads of one process. False if no live process has that ID, including one that exited since
// it was listed.
Export bool readThreads(uint64_t process, std::vector<Thread> &into);

// Space on the volume mounted at `target`. False if nothing is mounted there or the format cannot
// say.
Export bool readSpace(const char *target, Space &into);

// All parts at once. `wanted` selects which to fill, so printing memory does not cost a process
// list.
struct Wanted {
  bool memory = true;
  bool processors = true;

  // Only with `processors` or `processes`, whose list it adds to.
  bool performanceLevels = true;
  bool processes = true;
  bool mounts = true;
  bool devices = true;
  bool allocator = true;
  bool network = true;
  bool energy = true;
  bool package = true;
  bool gpus = true;
  bool sensors = true;
  bool guests = true;
};

Export bool read(Snapshot &into, const Wanted &wanted = {});
} // namespace desktop::stats

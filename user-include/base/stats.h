/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Statistics client
 *   Desktop C++ Base Library
 **********************************************************/
#pragma once
#include <desktop/export.h>
#include <stdint.h>
#include <string>
#include <vector>

// What the machine says about itself, decoded into plain structures.
//
// A namespace of its own under desktop rather than desktop::base, the way the namespace walk in
// this library is desktop::vfs: what these answer about is the machine, not the C library.
//
// Everything below is synchronous and holds an executor of its own, for the reason the descriptor
// table in this library holds one -- a program asking what the machine is doing should not have to
// run a coroutine to find out, and running the caller's executor to answer would run the caller's
// other work inside the answer.
//
// **These structures are the interface and the text is not.** A program rendering them is one
// program's rendering; see services/stats.md for why there is no tree of generated files to read
// instead.
namespace desktop::stats {

enum class Pressure : uint8_t { kNormal, kWarning, kCritical };
enum class Lifecycle : uint8_t { kRunning, kExiting, kExited };

// Collapsed from the scheduler's own ten; see services/stats/stats.capnp.
enum class ThreadState : uint8_t { kStarting, kReady, kRunning, kWaiting, kEnding };

struct Thread {
  uint64_t id = 0;
  uint64_t processorMicroseconds = 0;
  ThreadState state = ThreadState::kWaiting;

  // As the kernel numbers them, which is signed: idle is -8 and critical is 8. The absolute one is
  // what the scheduler runs it at, being this adjusted by its process's.
  int32_t priority = 0;
  uint8_t absolutePriority = 0;

  // Whether it is answering a pager request, which is the one thing a thread must not wait for.
  bool servicingPager = false;
};

struct Memory {
  uint64_t totalPages = 0;
  uint64_t freePages = 0;
  uint64_t cachedPages = 0;
  uint64_t kernelPages = 0;
  uint64_t pageSize = 0;
  uint64_t faultReclaims = 0;
  uint64_t compressedPages = 0;
  uint64_t storePages = 0;
  uint64_t decompressions = 0;
  bool compression = false;
  Pressure pressure = Pressure::kNormal;
};

struct Processor {
  uint32_t number = 0;
  uint64_t idleMicroseconds = 0;

  // The process whose thread it is running, meaningful only when it is not idle.
  uint64_t runningProcessId = 0;
  bool idle = true;
};

struct Process {
  uint64_t id = 0;
  uint64_t parentId = 0;
  std::string name;
  Lifecycle state = Lifecycle::kRunning;
  uint8_t priority = 0;
  bool system = false;
  uint32_t threads = 0;

  // Already corrected for the quantum this process is in the middle of. The service does that, so
  // that every caller does not have to know the kernel charges a thread only when it gives a
  // processor up.
  uint64_t processorMicroseconds = 0;
  uint64_t residentPages = 0;
  uint64_t privatePages = 0;
  uint64_t tablePages = 0;
};

// One mount, as the namespace made it.
struct Mount {
  // An absolute path: "/Desktop", "/Volumes/Work".
  std::string target;

  // The volume, as the partition layer names it, or the literal "archive".
  std::string source;

  // What the format calls itself, and the service that answered for it.
  std::string format;
  std::string service;

  // The st_dev half of the pair stat() reports.
  uint64_t device = 0;
  bool readOnly = false;
  std::string label;
  std::string identifier;
};

// How much room a volume has, in the format's own blocks.
struct Space {
  // The format's own block, not the device's: a FAT volume reports clusters.
  uint64_t blockSize = 0;
  uint64_t totalBlocks = 0;

  // **Not how many bytes can be written**, and on a copy-on-write volume not close: writing a byte
  // of an existing file spends blocks for the data, for every pointer node above it and for the
  // object table, and a block a snapshot still holds is not free after the file that used it is
  // gone. It answers "how full is this volume" and promises nothing about the next write. See
  // services/storage.md.
  uint64_t freeBlocks = 0;

  // Objects in use, and zero for a format that does not count them.
  uint64_t files = 0;
};

// One device the Device Manager has bound.
struct Device {
  // What the manager calls it, which is what opening one takes: "block/0", "keyboard/0".
  std::string name;
  std::string deviceClass;

  // What the firmware called it, and what it answers to. The first means nothing to a match.
  std::string firmwareName;
  std::vector<std::string> identifiers;

  // The service name of the driver that took it.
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

  // Free blocks of each order, index zero being one page. What tells a machine short of memory from
  // one merely short of contiguous memory.
  std::vector<uint32_t> freeBlocks;
};

struct Pool {
  uint64_t base = 0;
  uint64_t pages = 0;
  uint64_t freePages = 0;
  std::vector<uint32_t> freeBlocks;
};

struct Allocator {
  uint64_t pageSize = 0;
  std::vector<Region> regions;
  Pool pool;

  // Pages parked in a processor's magazine, which is why the regions' free pages and what
  // readMemory reports do not agree.
  uint64_t magazinePages = 0;
};

// Everything one screen needs, taken as close together as separate calls allow.
//
// A struct rather than three calls at each site because most callers want more than one of them and
// all of them want the uptime: every ratio worth printing is taken against it.
struct Snapshot {
  Memory memory;
  std::vector<Processor> processors;
  std::vector<Process> processes;
  std::vector<Mount> mounts;
  std::vector<Device> devices;
  Allocator allocator;
  uint64_t upMicroseconds = 0;
};

// Each of these answers false when the service could not be reached or refused, having said why
// through the log. There is no error code, because there is nothing a caller could do differently:
// what it wanted to print is not available.
Export bool readMemory(Memory &into);
Export bool readProcessors(std::vector<Processor> &into, uint64_t &upMicroseconds);
Export bool readProcesses(std::vector<Process> &into);
Export bool readMounts(std::vector<Mount> &into);

// Every device, or every device of one class. An empty class names all of them.
Export bool readDevices(std::vector<Device> &into, const char *deviceClass = "");
Export bool readAllocator(Allocator &into);

// The threads of one process. False for an identity no live process has, which includes one that
// ended since it was listed.
Export bool readThreads(uint64_t process, std::vector<Thread> &into);

// How much room the volume mounted at `target` has. False for a target nothing is mounted at, and
// for a format that cannot say.
Export bool readSpace(const char *target, Space &into);

// All three. `wanted` says which parts to fill, so that a program printing memory does not pay for
// a process list.
struct Wanted {
  bool memory = true;
  bool processors = true;
  bool processes = true;
  bool mounts = true;
  bool devices = true;
  bool allocator = true;
};

Export bool read(Snapshot &into, const Wanted &wanted = {});
} // namespace desktop::stats

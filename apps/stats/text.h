/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Rendering what the machine says
 *   Desktop Statistics Utilities
 **********************************************************/
#pragma once
#include <base/stats.h>
#include <functional>
#include <optional>
#include <string>

// Formatting of the figures in <base/stats.h>, in one place.
//
// `free` and `sysctl` report the same memory, and if they disagreed about what "used" means, one
// would be wrong, so shared arithmetic lives here. Each program keeps only its own column layout.
//
// It uses no services and makes no system calls, so it is tested on the build machine; see
// text_test.cpp, and services/vfs/naming.cpp for the same arrangement.
namespace desktop::stats::text {

// Bytes at human scale: "512 B", "1.5 KB", "128 MB". One decimal below 100 of a unit and none
// above, since a memory figure's third digit is noise.
//
// Uses powers of two: 1 KB is 1024 bytes, 1 MB is 1024 KB, and so on.
std::string formatBytes(uint64_t bytes);

// Elapsed time at its natural scale: "1.23s", "4:05", "1:04:05", "2d 3:04:05".
//
// Only seconds show hundredths. A process that has used 0.12 seconds has barely run, which is worth
// seeing, while an uptime of days to the hundredth is noise.
std::string formatDuration(uint64_t microseconds);

// A percentage of `whole`, to one decimal: "42.3%". Zero when `whole` is zero, and capped at 100,
// since two counters read a moment apart can exceed it by rounding error.
std::string formatPercent(uint64_t part, uint64_t whole);

// Processor usage over an interval, to one decimal. 100% means one processor fully busy;
// concurrent threads can use more than 100%. See services/stats.md for top's accounting contract.
// Zero when there is no interval or the counter did not advance, including approximate samples
// whose in-flight corrections make the total go backwards.
std::string formatShare(uint64_t before, uint64_t after, uint64_t elapsedMicroseconds);

// The forms POSIX gives ps's -o fields, which scripts parse. Times are in whole seconds, truncated:
// processor time as "[dd-]hh:mm:ss" and time since creation as "[[dd-]hh:]mm:ss". A share of one
// processor is a bare percentage to one decimal, "12.3", uncapped as formatShare's is.
std::string formatPosixTime(uint64_t microseconds);
std::string formatPosixElapsed(uint64_t microseconds);
std::string formatPosixShare(uint64_t part, uint64_t whole);

// A processor's average frequency while busy between two readings, in MHz, from its cycle
// counters: nothing without them, or if it did not run in between. See kernel/performance.md.
std::optional<uint32_t> busyMegahertz(const Processor &before, const Processor &after);

// Adds a line to `into`, formatted as printf does.
void addLine(std::string &into, const char *format, ...) __attribute__((format(printf, 2, 3)));

// Memory figures, computed once.
//
// `used` is memory neither free nor reclaimable. The cache and lazily freed memory are counted
// separately, since the machine can reclaim all of either on demand, and counting them as used
// makes a healthy machine look out of memory.
struct MemorySummary {
  uint64_t totalBytes = 0;
  uint64_t usedBytes = 0;
  uint64_t freeBytes = 0;
  uint64_t cachedBytes = 0;

  // The part of the cache written and not yet on its volume, which cannot be reclaimed until it is.
  uint64_t dirtyBytes = 0;

  // What programs have lazily freed and the system has not yet taken: free in all but name, since
  // the system takes it before anything else.
  uint64_t lazyBytes = 0;

  // What the kernel holds for itself, part of usedBytes, and what that is made of; the parts sum to
  // kernelBytes. heapInUseBytes is the part of the heap allocated, not a further part.
  uint64_t kernelBytes = 0;
  uint64_t heapBytes = 0;
  uint64_t heapInUseBytes = 0;
  uint64_t stackBytes = 0;
  uint64_t tableBytes = 0;
  uint64_t deviceBytes = 0;

  // Taken at boot for the kernel image, the page database and the boot archive. Also part of
  // usedBytes, and not of kernelBytes.
  uint64_t reservedBytes = 0;

  // Memory held compressed, as its uncompressed size and as what it actually occupies. Both are
  // shown, since each alone misleads: the first is what programs think they have, the second what
  // it costs, and the difference is the point.
  //
  // storeBytes is part of usedBytes, not separate: the store's pages come from the allocator, so
  // they are neither free nor cache; naming them separately shows where that memory went.
  uint64_t compressedBytes = 0;
  uint64_t storeBytes = 0;
};

MemorySummary summarise(const Memory &memory);

// A pressure level's name, as the kernel's log uses it.
const char *pressureName(Pressure pressure);
const char *lifecycleName(Lifecycle state);

// The named values, which scripts read.
//
// The names are defined here rather than in the schema or the service. A schema enumerating them
// would add a second, string-keyed, unversioned interface over the typed one, and a table in the
// service would be read only by this code, across a channel.
//
// A numeric component indexes a list: `cpu.1.idle` is the second processor and `process.0.name` the
// first listed process. The index is a position, not an identity, and changes as processes come and
// go; `process.N.id` identifies one. Values are raw, so scripts need not parse "1.5 KB".

// Which parts of a snapshot a name or prefix needs, so reading one value does not fetch the process
// list. An unrecognized name needs nothing.
Wanted wantedFor(const char *name);

// One value, or false if no value has the name, including an index past the end of its list.
bool namedValue(const Snapshot &from, const char *name, std::string &into);

// Every name starting with `prefix`, in table order; an empty prefix matches all. The prefix
// matches whole components: "cpu" matches "cpu.0.idle", and "memory" does not match "memoryfoo".
void eachNamedValue(const Snapshot &from, const char *prefix,
                    const std::function<void(const std::string &, const std::string &)> &to);
} // namespace desktop::stats::text

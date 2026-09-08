/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Rendering what the machine says
 *   Desktop Statistics Utilities
 **********************************************************/
#pragma once
#include <base/stats.h>
#include <functional>
#include <string>

// How the numbers in <base/stats.h> are turned into text, in one place.
//
// One place because otherwise there would be several. `free` and `sysctl` report the same memory,
// and a machine where the two disagree about what "used" means is a machine where one of them is
// wrong; the arithmetic that could differ is therefore here rather than in either of them. What
// each program keeps to itself is its column layout, which is what those programs *are*.
//
// It reaches no service and makes no system call, so what it decides can be exercised on the build
// machine -- see text_test.cpp, and services/vfs/naming.cpp for the same arrangement.
namespace desktop::stats::text {

// Bytes at human scale: "512 B", "1.5 KB", "128 MB". One decimal below a hundred of a unit and
// none above it, because the third digit of a memory figure is noise and the first two are not.
//
// Powers of two, and the abbreviations everything already uses for them. Naming them KiB and MiB
// would be more accurate about the base and less accurate about what a reader expects.
std::string formatBytes(uint64_t bytes);

// Elapsed time, at the scale it happens to be: "1.23s", "4:05", "1:04:05", "2d 3:04:05".
//
// Seconds carry hundredths and nothing longer does. A process that has used twelve hundredths of a
// second is a process that has barely run, which is worth being able to see; an uptime of three
// days to the hundredth is a figure with six digits nobody reads.
std::string formatDuration(uint64_t microseconds);

// A percentage of `whole`, to one decimal: "42.3%". Zero when `whole` is zero, and never above a
// hundred -- a ratio of two counters read a moment apart can exceed it by a rounding error, and a
// utilisation of 100.4% is a bug report about arithmetic rather than about the machine.
std::string formatPercent(uint64_t part, uint64_t whole);

// How much of the machine the movement of a counter between two readings represents, to one
// decimal.
//
// Of the *machine*, so a hundred per cent is every processor busy: an unambiguous denominator, and
// the one a reader adding up a column expects to come to a hundred. The per-core reading a
// traditional top prints has no such property and needs a footnote about numbers above a hundred.
//
// Zero for a pair that did not move forward. A counter read twice can go backwards here -- the two
// samples are a moment apart and a position in a list can hold a different process in the second --
// and a negative share is a bug report about arithmetic rather than about the machine.
std::string formatShare(uint64_t before, uint64_t after, uint64_t elapsedMicroseconds,
                        size_t processors);

// What the memory figures come to, worked out once.
//
// `used` is what is neither free nor reclaimable. The cache is counted apart from it because a
// machine can have all of it back for the asking, and calling that memory in use is what makes
// people believe a healthy machine is out of memory.
struct MemorySummary {
  uint64_t totalBytes = 0;
  uint64_t usedBytes = 0;
  uint64_t freeBytes = 0;
  uint64_t cachedBytes = 0;
  uint64_t kernelBytes = 0;

  // What the machine is holding compressed, as it would be if it were pages, and what it actually
  // occupies. Both, because either alone is misleading: the first is what a program thinks it has
  // and the second is what it costs, and the whole question is the distance between them.
  //
  // storeBytes is part of usedBytes rather than beside it. The store's pages come from the
  // allocator like anything else, so they are already neither free nor cache -- what naming them
  // separately buys is being able to say where that memory went.
  uint64_t compressedBytes = 0;
  uint64_t storeBytes = 0;
};

MemorySummary summarise(const Memory &memory);

// What a pressure level is called, which is the word the kernel's own log uses for it.
const char *pressureName(Pressure pressure);
const char *lifecycleName(Lifecycle state);

// The named values, which are what a script reads.
//
// Names live here and not in the schema, and not in the service. A schema that enumerated them
// would be a second, string-keyed, unversioned interface laid over the typed one -- which is the
// thing this whole arrangement exists instead of. A table in the service would be a table nothing
// but this reads, sitting on the far side of a channel from the program that renders it.
//
// A component that is a number indexes a list: `cpu.1.idle` is the second processor and
// `process.0.name` the first process in the listing. **The index is a position and not an
// identity** -- it changes as processes come and go -- so `process.N.id` is what names one.
// Values are raw: a script should not have to parse "1.5 KB" back into a number.

// Which parts of a snapshot a name or prefix needs, so that reading one value does not cost a
// process list. An unrecognised name asks for nothing.
Wanted wantedFor(const char *name);

// One value, or false for a name nothing answers to -- which includes an index past the end of the
// list it names.
bool namedValue(const Snapshot &from, const char *name, std::string &into);

// Every name beginning with `prefix`, in table order. An empty prefix is all of them. The prefix
// matches whole components: "cpu" reaches "cpu.0.idle" and "memory" does not reach "memoryfoo".
void eachNamedValue(const Snapshot &from, const char *prefix,
                    const std::function<void(const std::string &, const std::string &)> &to);
} // namespace desktop::stats::text

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   System information system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <desktop/types.h>
#include <stdint.h>

namespace desktop {

// Memory totals and usage.
//
// A struct rather than out parameters, so fields can be added without changing the call.
struct SystemMemoryInfo {
  // Pages the page database describes: what the firmware reported as available. Includes
  // reservedPages.
  uint64_t totalPages;

  // Pages currently free in the page allocator.
  //
  // A snapshot, not a promise: the system overcommits, so this can drop at any time without
  // anything being wrong. It also understates, since pages cached in processor magazines count as
  // allocated.
  uint64_t freePages;

  // The page size, so programs need not know it separately.
  uint64_t pageSize;

  // Pages the kernel holds for its own use, which memory pressure cannot recover: the sum of the
  // four below. Excludes reservedPages, and the user page tables, pagesets and compressed store
  // that processes are charged for.
  uint64_t kernelPages;

  // The kernel heap's pages, and the bytes of live allocations in them. The difference is space in
  // slabs not currently allocated, and allocation headers.
  uint64_t kernelHeapPages;
  uint64_t kernelHeapBytesInUse;

  // Thread kernel stacks, including each processor's boot and fault stacks.
  uint64_t kernelStackPages;

  // Page tables for the kernel's half of the address space, which are never freed, and pagesets'
  // slot tables.
  uint64_t kernelTablePages;

  // Tables the kernel gives to hardware or user space: the device table, interrupt translation.
  uint64_t kernelDevicePages;

  // Pages taken out of the allocator at boot and never returned: the kernel image, the page
  // database describing memory, and the boot archive. Constant once the kernel has started.
  uint64_t reservedPages;

  // Pages held by the file cache, which the system can reclaim except for the dirty ones: written
  // since their pager last collected them, and kept until it does.
  uint64_t cachedPages;
  uint64_t dirtyPages;

  // Pages programs have lazily freed (vmarLazyFree) that the system has not yet taken: free in all
  // but name, since the system takes them before anything else when it needs memory. Like the
  // cache, the pressure level counts them as available. See "Lazily freed memory" in
  // kernel/memory/memory.md.
  uint64_t lazyPages;

  // Pages free or that can be at once: freePages, the clean ones of cachedPages, and lazyPages.
  // What `pressure` is judged by, and lower than they come to while a shortage is simulated.
  uint64_t availablePages;

  // Logical pages held compressed (anonymous memory that could not be dropped because nothing could
  // refetch it), and the physical pages holding them. Their ratio shows whether compression is
  // paying for itself; see kernel/memory/compression.md.
  uint64_t compressedPages;
  uint64_t storePages;

  // Pages compressed since boot, including pages that have since been decompressed or freed.
  uint64_t compressions;

  // Pages decompressed since boot. The counterpart of faultReclaims: if pages are rarely
  // decompressed, the sweep is choosing unused pages as intended; decompressing as fast as
  // compressing means paying for the same pages twice.
  uint64_t decompressions;

  // Of those, pages decompressed within 10 s of being compressed: ones the sweep took while they
  // were in use.
  uint64_t quickDecompressions;

  // Pages the sweep tried to compress since boot that did not compress to half a page, and so
  // stayed as they were.
  uint64_t incompressiblePages;

  // File pages dropped to make room since boot, and how often a program then waited for one within
  // 10 s of its being dropped: ones the sweep took while they were in use.
  uint64_t drops;
  uint64_t quickRefetches;

  // Memory pressure level, measured from free memory plus the clean cache and lazily freed pages.
  // See the enumeration for what programs should do at each level.
  MemoryPressure pressure;

  // Page faults since boot that had to reclaim from the file cache before they could be satisfied.
  // Zero on a machine that never runs short; it rises steadily on a machine running out of its
  // cache.
  uint64_t faultReclaims;

  // Resident pages of pagesets no process is charged for: ones whose process exited while nothing
  // else mapped them, kept alive by a handle. No process's ownedPages includes them. See "Pageset
  // charges" in kernel/memory/memory.md.
  uint64_t unattributedPages;
};

// Number of page allocator orders, from one page at index zero, doubling, so the largest block is
// 2^(kAllocatorOrderCount - 1) pages. The kernel pool, a buddy allocator over address space, is
// described below.
inline constexpr unsigned kAllocatorOrderCount = 11;
inline constexpr unsigned kPoolOrderCount = 19;

// Maximum regions per systemRegionInfo call, bounding the kernel stack buffer entries are staged
// in.
inline constexpr size_t kMaxRegionInfoCount = 16;

// One region of physical memory, as the page allocator holds it.
struct SystemRegionInfo {
  uint64_t base;
  uint64_t pages;
  uint64_t freePages;

  // Pages in the region never given to the allocator: firmware reservations and page database
  // metadata.
  uint64_t reservedPages;

  // Free block counts per order, index zero being one page.
  //
  // This distinguishes a machine short of memory from a fragmented one: a third of pages free with
  // nothing above order two means the next large allocation fails, which the free page count alone
  // does not show.
  uint32_t freeBlocks[kAllocatorOrderCount];
};

// The kernel's address space allocator. Not where its addresses are, which boot chooses at random
// (kernel/layout.md).
struct SystemPoolInfo {
  uint64_t pages;
  uint64_t freePages;
  uint32_t freeBlocks[kPoolOrderCount];

  // Pages cached in processor magazines: taken from the page allocator but not handed out.
  //
  // Reported so the gap between the regions' free pages and systemMemoryInfo can be explained. It
  // belongs to the physical allocator rather than the pool, but is reported here as the other
  // figure needed when adding up memory.
  //
  // The kernel heap's per-processor magazines need no such figure: they cache objects inside slabs
  // whose pages are committed regardless.
  uint64_t magazinePages;
};

// Power actions for systemPower.
enum class SystemPowerAction : uint32_t {
  kOff = 0,
  kReset = 1,

  // The machine is about to power off or reset through firmware the kernel does not drive, such as
  // ACPI's: the kernel stops its hardware watchdog, which could otherwise reset a machine that had
  // powered off. Returns kSuccess. See kernel/watchdog.md.
  kStopping = 2,
};

// Reported as the running process for an idle processor. All real IDs are lower (the kernel is
// zero), so it cannot be mistaken for one.
inline constexpr uint64_t kIdleProcessor = ~uint64_t{0};

// Maximum processors per systemProcessorInfo call, bounding the kernel stack buffer entries are
// staged in. No machine here comes close.
inline constexpr size_t kMaxProcessorInfoCount = 64;

// A processor's kind on a machine with two: big (Intel's performance cores) or little (its
// efficient cores). See kernel/scheduling.md#placement.
enum class SystemCoreKind : uint8_t { kUnknown = 0, kBig = 1, kLittle = 2 };

// One processor's time since boot.
struct SystemProcessorInfo {
  // The kernel's processor number, as used by the boot log and pcb().
  uint32_t number;

  // Microseconds spent in the idle thread. Busy time is the uptime minus this.
  //
  // Never greater than the uptime reported with it, so the subtraction cannot underflow.
  uint64_t idleMicroseconds;

  // The process whose thread is running, or kIdleProcessor when idle. Kernel threads report zero,
  // the kernel's ID.
  uint64_t runningProcessId;

  // Start of the running quantum on the upMicroseconds clock. Add the elapsed time to
  // runningProcessId's charged CPU time. The fields are sampled separately, so the ID and start
  // time may come from different scheduling states.
  //
  // Never later than the reported uptime, so `upMicroseconds - quantumStart` cannot underflow. A
  // quantum that started during the call, or was timed by a processor whose clock runs slightly
  // ahead, is reported as starting at the uptime, giving zero elapsed time.
  uint64_t quantumStart;

  // Per idle state given by systemIdleStates, in the order given: how often the processor entered
  // it, and the microseconds it spent there. Time in a kHalt state is not measured, so is zero. A
  // processor never given states counts its halts as state 0. Totals since boot; replacing the
  // states does not reset them.
  uint64_t idleStateEntries[kMaxIdleStates];
  uint64_t idleStateMicroseconds[kMaxIdleStates];

  // Calls other processors had this one run by interrupt (ipiCall), such as TLB invalidations,
  // since boot. Each wakes an idle processor.
  uint64_t ipiCalls;

  // The performance state the processor last asked for, as an index into what
  // systemPerformanceStates gave it (0 fastest), or kNoPerformanceState if it was given none. Per
  // state, the microseconds it was busy there since boot.
  uint32_t performanceState;
  uint64_t performanceStateMicroseconds[kMaxPerformanceStates];

  // Where the processor chooses its own frequency (Intel's HWP), the low 32 bits of the request it
  // was last given: the minimum performance in bits 7:0, the maximum in 15:8 and the
  // energy/performance preference in 31:24. Zero otherwise. See kernel/performance.md.
  uint32_t hardwareRequest;

  // The cycles the processor ran since boot, by its APERF counter (`activeCycles`, at the frequency
  // it ran) and MPERF counter (`referenceCycles`, at `referenceMegahertz`), which count only while
  // it runs. Over an interval, referenceMegahertz times the active over the reference cycles is its
  // average frequency while busy. Read as it starts and stops being busy, so a processor busy
  // throughout reports them as of its last switch. All zero where it has no such counters.
  uint32_t referenceMegahertz;
  uint64_t activeCycles;
  uint64_t referenceCycles;

  // On a hybrid machine, the processor's kind and capacity: how fast it runs in the processor's own
  // units, comparable across its kinds (Intel's highest HWP performance), which the scheduler
  // places threads by. kUnknown and zero elsewhere. See kernel/scheduling.md#placement.
  SystemCoreKind coreKind;
  uint32_t capacity;
};

// One core's energy since boot, from the processor's own counter. Processors sharing a core share
// its counter, so a core is listed once, by the lowest-numbered processor on it.
struct SystemCoreEnergy {
  uint32_t processor;
  uint64_t microjoules;
};

// SystemEnergyInfo::domains: which of its figures the processor counts.
inline constexpr uint32_t kEnergyPackage = 1;
inline constexpr uint32_t kEnergyCores = 2;
inline constexpr uint32_t kEnergyGraphics = 4;
inline constexpr uint32_t kEnergyMemory = 8;
inline constexpr uint32_t kEnergyPlatform = 16;

// The energy since boot of each part of the machine the processor counts, in microjoules. A figure
// whose bit is clear in `domains` is zero. See kernel/energy.md for what each covers.
struct SystemEnergyInfo {
  uint32_t domains;

  // The processor package; its cores together; the integrated GPU; the memory; and the platform,
  // which on Intel's processors that count it is the whole machine's draw as its power supply sees
  // it.
  uint64_t package;
  uint64_t cores;
  uint64_t graphics;
  uint64_t memory;
  uint64_t platform;
};

// SystemPackageInfo::known: which of the figures zero cannot mark as absent the processor has.
inline constexpr uint32_t kPackageTemperature = 1;
inline constexpr uint32_t kPackageLimitReasons = 2;
inline constexpr uint32_t kPackageThrottledTime = 4;

// SystemPackageInfo::limitedBy and wasLimitedBy: what keeps the cores slower than they were asked
// to run. Several can hold at once.
//
// The hot signal is the one parts of the machine raise to slow the processor, such as its voltage
// regulator or the board's controller, as well as the processor itself.
inline constexpr uint32_t kLimitedByHotSignal = 1;
inline constexpr uint32_t kLimitedByTemperature = 2;
inline constexpr uint32_t kLimitedByAverageTemperature = 4;
inline constexpr uint32_t kLimitedByRegulatorTemperature = 8;
inline constexpr uint32_t kLimitedByRegulatorCurrent = 16;
inline constexpr uint32_t kLimitedBySustainedPower = 32;
inline constexpr uint32_t kLimitedByBurstPower = 64;
// The fastest it goes with as many cores busy as there are, which is no fault.
inline constexpr uint32_t kLimitedByTurbo = 128;
inline constexpr uint32_t kLimitedByOther = 256;

// An average draw the processor keeps under by slowing down, and how long it is averaged over. Zero
// milliwatts where there is no such limit or it is off.
struct SystemPowerLimit {
  uint32_t milliwatts;
  uint32_t windowMilliseconds;
};

// How long the whole package has been in one of its idle states, which it enters only while every
// core and the GPU are idle: C10 is deeper than C2.
struct SystemPackageIdleState {
  uint32_t state;
  uint64_t microseconds;
};

inline constexpr size_t kMaxPackageIdleStates = 8;

// The processor package as a whole: how hot it is, what it may draw, what holds it back and how
// long it has slept. See kernel/package.md.
struct SystemPackageInfo {
  uint32_t known;

  // In degrees Celsius: now, and where the processor starts slowing itself down.
  int32_t celsius;
  int32_t limitCelsius;

  // kLimitedBy* flags: now, and since the processor was last powered on.
  uint32_t limitedBy;
  uint32_t wasLimitedBy;

  // How long the package's power limits have held it back.
  uint64_t throttledMicroseconds;

  // What the processor is built to sustain, or zero where it does not say.
  uint32_t baseMilliwatts;

  // The package's limits, over seconds and over milliseconds, and the platform's, which cover the
  // whole machine as SystemEnergyInfo::platform does.
  SystemPowerLimit sustained;
  SystemPowerLimit burst;
  SystemPowerLimit platformSustained;
  SystemPowerLimit platformBurst;

  // The most the package may draw even for an instant, or zero where there is no such limit.
  uint32_t peakMilliwatts;

  // The idle states the package has been in, shallowest first. One it has never entered is left
  // out. The figures count from power on, and may start again after suspending to RAM.
  uint32_t idleStateCount;
  SystemPackageIdleState idleStates[kMaxPackageIdleStates];
};

// One processor's temperature, and where it starts slowing itself down, in degrees Celsius.
// Processors sharing a core can share a sensor.
struct SystemProcessorTemperature {
  uint32_t processor;
  int32_t celsius;
  int32_t limitCelsius;
};

// The performance levels a processor that chooses its own frequency (Intel's HWP) offers now, in
// the units of SystemProcessorInfo::capacity: the most it reaches, and the most it sustains. Heat
// and power limits can move both. See kernel/performance.md.
struct SystemPerformanceLevels {
  uint32_t processor;
  uint32_t highest;
  uint32_t guaranteed;

  // Whether the processor has reported each moving since boot, even if it is back where it was.
  bool highestChanged;
  bool guaranteedChanged;
};

// The most wired lines systemSuspendToIdle can be asked to leave unmasked.
inline constexpr size_t kMaxWakeLines = 16;

// SystemIdleWake::line when the interrupt that ended the sleep came from no wired line, such as a
// device's message interrupt.
inline constexpr uint32_t kNoWakeLine = ~uint32_t{0};

// SystemIdleWake::shallowestProcessor when the processors do not count their cores' idle time.
inline constexpr uint32_t kNoProcessor = ~uint32_t{0};

// The firmware variables that say what the machine starts, which bootVariableRead and
// bootVariableWrite reach. They reach no others.
enum class BootVariable : uint32_t {
  // `Boot####`, an EFI_LOAD_OPTION, by its number.
  kEntry,

  // `BootOrder`, the numbers of the entries the firmware tries, in order, two bytes each.
  kOrder,
};

// The most a boot variable can hold.
constexpr size_t kMaxBootVariable = 4096;

// What ended a suspend to idle, and how it slept. See systemSuspendToIdle.
struct SystemIdleWake {
  // The vector raised, and the wired line it is, or kNoWakeLine.
  uint32_t vector;
  uint32_t line;

  // How long the machine slept.
  uint64_t sleptMicroseconds;

  // How much of that the package spent in each of its idle states, shallowest first. Those it has
  // not entered since it was powered on are left out, so there are none where the processor does
  // not count them, as only Intel's do.
  uint32_t packageStateCount;
  SystemPackageIdleState packageStates[kMaxPackageIdleStates];

  // The processor that spent the least of it with its core powered down, in core C6 or deeper, and
  // how long it did, or kNoProcessor where the processors do not count it. The package can go no
  // deeper than its shallowest core, so this says whether a core or a device kept it up.
  uint32_t shallowestProcessor;
  uint64_t shallowestMicroseconds;
};

// SystemBootSource::triesLeft when the loader is not counting this build's boots.
inline constexpr uint32_t kBootUncounted = ~uint32_t{0};

// SystemBootSource::flags: this build was started by the loader of the build installed after it,
// whose boots ran out.
inline constexpr uint32_t kBootFellBack = 1;

// Where the boot loader was read from, and its count of this build's boots, as systemBootSource
// reports them. See kernel/boot.md#falling-back.
struct SystemBootSource {
  // The unique GUID of the GPT partition, in the byte order the partition entry stores it, and the
  // loader's directory there with '/' separators, such as "/EFI/DesktopOS", NUL-terminated. Both
  // zero for a network boot.
  uint8_t partition[16];
  char directory[64];

  // Boots this build has left to reach the desktop before the loader starts the previous build
  // instead, or kBootUncounted.
  uint32_t triesLeft;
  uint32_t flags;
};

} // namespace desktop

namespace desktop::base {

// Reports memory totals and usage.
//
// Unprivileged: memory size is not secret, and programs sizing themselves to the machine need it.
SystemCall SystemCallError systemMemoryInfo(desktop::SystemMemoryInfo *info);

// Returns a handle to the memory pressure object, which objectWaitAsync can watch.
//
// Every caller gets the same object. Its signals are the level: exactly one of
// kSignalPressureNormal, kSignalPressureWarning and kSignalPressureCritical (object.h). To hear of
// every change, bind all three with kWaitEdge: the binding persists across packets, reports each
// level entered, and reports nothing while the level stays put or for the level it was bound at. A
// packet's observed signals hold the level when it was queued; objectSignals or systemMemoryInfo
// read the current one, so a watcher woken late sees the current state.
//
// Unprivileged, like systemMemoryInfo: a program willing to free memory under pressure should not
// need a right to be told.
SystemCall SystemCallError systemPressureObject(desktop::PressureHandle *pressure);

// Reports each processor's time since boot, and the uptime.
//
// `count` is in and out (see systemcall.h), at most kMaxProcessorInfoCount; on return it is the
// processor count if the capacity was large enough. The uptime is returned alongside because
// callers compute ratios against it and reading it separately would take it at a different moment.
// It is read after the counters and is never earlier than any of them, so subtractions cannot
// underflow.
//
// Unprivileged, like systemMemoryInfo.
SystemCall SystemCallError systemProcessorInfo(desktop::SystemProcessorInfo *entries, size_t *count,
                                               uint64_t *upMicroseconds);

// Reports the energy the parts of the machine the processor counts have used since boot, in
// microjoules, each core's where the processor counts cores separately, and the uptime they were
// read at.
//
// `count` is in and out (see systemcall.h), at most kMaxProcessorInfoCount; on return it is the
// count of separately counted cores if the capacity was large enough, zero where the processor
// counts its cores only together. The figures in `info` are read during the call. A core's is as of
// the last time one of its processors went idle, woke or took a timer interrupt, at most 10 ms ago
// while it is busy; an idle core's is as of when it went idle. The uptime is read after them.
//
// What each figure covers is the processor's to say. See kernel/energy.md.
//
// Returns kNoCall where the processor has no energy counters: everywhere but AMD family 17h and
// later and Intel processors with RAPL, so on every virtual machine here.
//
// Unprivileged, like systemProcessorInfo. A fine-grained power reading is a side channel, which
// security.md leaves out of scope.
SystemCall SystemCallError systemEnergyInfo(desktop::SystemEnergyInfo *info,
                                            desktop::SystemCoreEnergy *cores, size_t *count,
                                            uint64_t *upMicroseconds);

// Reports the processor package's temperature, power limits, what limits its speed, and its idle
// time, all read during the call, and the uptime, read after them.
//
// Returns kNoCall where the processor reports none of these: everywhere but Intel processors with a
// package temperature sensor, so on every virtual machine here. See kernel/package.md.
//
// Unprivileged, like systemEnergyInfo.
SystemCall SystemCallError systemPackageInfo(desktop::SystemPackageInfo *info,
                                             uint64_t *upMicroseconds);

// Reports each processor's temperature. `count` is in and out (see systemcall.h), at most
// kMaxProcessorInfoCount.
//
// Only a processor itself can read its sensor, so the call interrupts every one of them, waking
// those idle. Ask only while someone is looking at the answer; systemPackageInfo gives the hottest
// point of the whole package without that.
//
// Returns kNoCall where the processors have no such sensor, as systemPackageInfo does.
//
// Unprivileged, like systemProcessorInfo.
SystemCall SystemCallError systemProcessorTemperatures(desktop::SystemProcessorTemperature *entries,
                                                       size_t *count);

// Reports the performance levels each processor offers now. `count` is in and out (see
// systemcall.h), at most kMaxProcessorInfoCount.
//
// Interrupts every processor, like systemProcessorTemperatures.
//
// Returns kNoCall where the processors do not choose their own frequency.
//
// Unprivileged, like systemProcessorInfo.
SystemCall SystemCallError systemPerformanceLevels(desktop::SystemPerformanceLevels *entries,
                                                   size_t *count);

// Reports each region of physical memory and its free blocks. `count` is in and out (see
// systemcall.h), at most kMaxRegionInfoCount.
//
// Unprivileged, like systemMemoryInfo.
SystemCall SystemCallError systemRegionInfo(desktop::SystemRegionInfo *entries, size_t *count);

// Reports the kernel's pool; there is only one.
SystemCall SystemCallError systemPoolInfo(desktop::SystemPoolInfo *info);

// Returns the boot command line, which lets whoever boots the machine choose logging and tracing
// without rebuilding. See library/commandline.md for the words it accepts.
//
// `length` is in and out (see systemcall.h), counting bytes with the terminator. A buffer too
// small for the whole line receives nothing, and `length` is set to the size it needs; a capacity
// of zero only asks for that, and `buffer` may then be null.
//
// Unprivileged: the boot configuration is not secret from programs on the machine.
SystemCall SystemCallError systemCommandLine(char *buffer, size_t *length);

// Says where the boot loader was read from and whether it is counting this build's boots, which
// sysinstall --confirm clears once the desktop is up. Returns kNotFound on a machine whose loader
// does not say, which is every one but the PC.
//
// Unprivileged, like the command line.
SystemCall SystemCallError systemBootSource(desktop::SystemBootSource *source);

// Makes the kernel behave as if `pages` fewer pages were free, returning the previous value through
// `previous`. Zero turns it off.
//
// The reclaim sweep and pressure level are computed from one number (free pages, plus the cache for
// the level), and this is subtracted from it. Compression, reclamation and pressure then behave as
// under a real shortage, but no allocation is ever refused because of it.
//
// This lets tests exercise those paths without starving running services; a real shortage makes
// allocations fail in every process at once, including code not hardened for it.
//
// Test builds only. Production kernels return kNoCall; the call exists in both so later call
// numbers do not shift.
SystemCall SystemCallError systemSimulateShortage(uint64_t pages, uint64_t *previous);

// Sets the states processor `firmwareId` may enter when it has nothing to run, as the firmware
// describes them: on a PC, the ACPI processor ID or UID from the MADT, and _CST's states.
//
// `states` are ordered shallowest first, with exit latencies that do not decrease. The first is the
// one the processor uses when it cannot predict a long enough idle period, and must be kHalt or
// kMwait. The kernel chooses a deeper state when the processor's next timer is at least twice that
// state's exit latency away and its recent idle periods were mostly that long; see
// kernel/idle.md. A count of zero returns the processor to halting.
//
// Returns kAccessDenied without SystemRights::kProcessorPower, kNotFound for a processor the kernel
// is not running, kInvalid for a malformed table or an entry kind this processor cannot use (MWAIT
// without interrupt break events, or a state past the first without a local timer that keeps
// running in it), and kNoCall on a machine with no firmware processor IDs.
SystemCall SystemCallError systemIdleStates(SystemHandle system, uint32_t firmwareId,
                                            const desktop::IdleState *states, size_t count);

// Sets the frequencies processor `firmwareId` may run at, as the firmware describes them: on a PC,
// the ACPI processor ID or UID from the MADT, _PCT's control register and _PSS's states, fastest
// first. `limit` is _PPC: the fastest state the platform currently allows, as an index. The kernel
// then picks a state by how busy the processor has been; see kernel/performance.md. Calling again
// with the same states and a new limit applies the limit. A count of zero leaves the processor at
// whatever it last asked for and stops choosing.
//
// Returns kAccessDenied without SystemRights::kProcessorPower, kNotFound for a processor the kernel
// is not running, kInvalid for a register the kernel does not write for this processor (only the
// vendor's performance control register: AMD's P-state control MSR, Intel's IA32_PERF_CTL), a
// control value it would not accept, states out of order or a limit past the last, and kNoCall on
// a machine with no firmware processor IDs or whose processors choose their own frequency (HWP).
SystemCall SystemCallError systemPerformanceStates(SystemHandle system, uint32_t firmwareId,
                                                   uint32_t controlRegister,
                                                   const desktop::PerformanceState *states,
                                                   size_t count, uint32_t limit);

// Sets how every processor trades speed for power, from kPerformance to kEfficiency. Where the
// processor chooses its own frequency (Intel's HWP), this is its energy/performance preference,
// except on a processor running an interactive thread, which asks for performance. Where the kernel
// chooses from systemPerformanceStates' table, kPerformance keeps every processor at the fastest
// allowed state and the others leave the choice to the kernel. Applies at once, and to tables given
// later. The kernel starts at kBalancedPerformance. See kernel/performance.md.
//
// Returns kAccessDenied without SystemRights::kProcessorPower, kInvalid for an unknown preference,
// and kNoCall where the kernel sets no frequencies, as on aarch64.
SystemCall SystemCallError systemPerformancePreference(SystemHandle system,
                                                       desktop::PerformancePreference preference);

// Powers off or restarts the machine immediately.
//
// Covers only what the kernel can do itself: register writes and firmware calls that need no AML
// interpreter. Does not return on success.
//
// Returns kAccessDenied without SystemRights::kPowerOff, kInvalid for an unknown action, and
// kNoCall if the kernel has no way to do it: powering off a PC needs \_S5_ from the DSDT, which
// needs the AML interpreter in the Acpi service. See services/acpi/acpi.md.
//
// Does not end programs, flush volumes or notify anyone; this is the last step of the Power
// service's sequence. See services/power.md.
SystemCall SystemCallError systemPower(SystemHandle system, desktop::SystemPowerAction action);

// Suspends the machine to RAM, and returns kSuccess once it has woken.
//
// The values are written to the firmware's PM1 control registers to enter the sleep state, its
// sleep type and the enable bit included. They come from \_S3_ in the DSDT, which needs the AML
// interpreter, so the Acpi service computes them and calls this from ACPICA's last step before the
// write; the kernel stops every processor, keeps what each needs to carry on, points the firmware's
// waking vector at itself and writes the registers. Monotonic time does not advance while asleep,
// so no timer fires early for it; the realtime clock does, at the CMOS clock's one-second
// resolution.
//
// Returns kAccessDenied without SystemRights::kPowerOff, kNoCall on a machine without ACPI sleep
// registers (every aarch64 board), kBusy if a suspend is already in progress, kTimedOut if a
// processor would not stop, and kUnexpected if the write did not put the machine to sleep.
//
// Devices are not prepared here and nothing is notified; this is the middle of the Power service's
// suspend. See services/power.md.
SystemCall SystemCallError systemSuspend(SystemHandle system, uint32_t pm1aControl,
                                         uint32_t pm1bControl);

// Suspends the machine to idle and returns once an interrupt from a device ends the sleep: stops
// every processor but the boot one in its deepest idle state, masks every wired line but
// `wakeLines`, and has the boot processor wait in its own for an interrupt from a wired line left
// unmasked or a device's message interrupt. Nothing loses power, so nothing needs restoring. As
// for systemSuspend, monotonic time does not advance while asleep; the realtime clock does, by the
// time stamp counter. `wake` says what ended the sleep and how long it lasted. See
// kernel/suspend.md#suspending-to-idle.
//
// `count` is at most kMaxWakeLines. Returns kAccessDenied without SystemRights::kPowerOff, kInvalid
// for too many lines, kNoCall on a machine that cannot (every aarch64 board), kBusy if a suspend is
// already in progress and kTimedOut if a processor would not stop.
//
// Devices are not prepared here and the firmware is not told; the Acpi service does both. See
// services/acpi/acpi.md#suspending.
SystemCall SystemCallError systemSuspendToIdle(SystemHandle system, const uint32_t *wakeLines,
                                               size_t count, desktop::SystemIdleWake *wake);

// Reads one of the firmware's boot variables into `buffer`, which holds `size` bytes, and sets
// `actual` to its size. `number` is which entry, from 0 to 0xffff, and zero for the order.
//
// Calls the firmware, which may stop every processor for as long as it takes.
//
// Returns kAccessDenied without SystemRights::kBootVariables, kInvalid for an unknown variable or
// number, kNotFound if the firmware has no such variable, kBufferTooSmall if it holds more than
// `size` or kMaxBootVariable, kBusy while the firmware is being called, and kNoCall on a machine
// whose firmware cannot be called (every aarch64 board). See kernel/boot.md#runtime-services.
SystemCall SystemCallError bootVariableRead(SystemHandle system, desktop::BootVariable variable,
                                            uint32_t number, void *buffer, size_t size,
                                            size_t *actual);

// Writes one, which lasts across a restart. An entry written with no bytes is deleted.
//
// Returns what bootVariableRead does, and kNoMemory if the firmware has no room, kAccessDenied if
// it refuses, kOutOfBounds for more than kMaxBootVariable, and kInvalid for an empty order.
SystemCall SystemCallError bootVariableWrite(SystemHandle system, desktop::BootVariable variable,
                                             uint32_t number, const void *buffer, size_t size);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/system.calls.h>

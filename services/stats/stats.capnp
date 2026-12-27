@0xa4efce7c847355c6;

using Sensors = import "/sensors.capnp";
using Vms = import "/vms.capnp";

# Typed system statistics collected from the kernel and owning services.
# Connections are reused, but results are not cached. Clients that refresh own their timers;
# device and volume membership watches remain in their respective registries.
# See services/stats.md for accounting semantics.
interface Stats {
  # Total memory and what remains.
  memory @0 () -> (memory :MemoryInfo);

  # Each processor's time use since boot, and the uptime.
  processors @1 () -> (upMicroseconds :UInt64, processors :List(ProcessorInfo));

  # Every process, oldest first.
  #
  # Returned in batches, like a directory listing: the list may not fit in one message, and a
  # consistent snapshot is impossible anyway, since processes start and end during the read.
  # `cursor` starts at zero and is then the previous reply's `next`.
  processes @2 (cursor :UInt64) -> (processes :List(ProcessInfo), next :UInt64, more :Bool);

  # Every mount the namespace has made, in order. Relayed from Vfs, which owns the table.
  mounts @3 () -> (mounts :List(MountInfo));

  # Every device the Device Manager has bound, with details. An empty class lists all devices.
  devices @4 (class :Text) -> (devices :List(DeviceInfo));

  # Where the page allocator's and kernel pool's memory has gone.
  allocator @5 () -> (allocator :AllocatorInfo);

  # The threads of one process, oldest first.
  #
  # A separate call rather than a ProcessInfo field, since a process list fills a screen while a
  # thread list is a requested detail; including every thread of every process would mostly be
  # discarded.
  #
  # kNotFound for an identity no live process has, including one that exited since the caller listed
  # it, so callers walking a process list must expect it.
  threads @6 (process :UInt64, cursor :UInt64) ->
      (threads :List(ThreadInfo), next :UInt64, more :Bool);

  # Free space on the volume mounted at `target`.
  #
  # A separate call rather than a MountInfo field, since some formats must scan the whole allocation
  # table, and listing mounts should not pay for a question only df asks.
  #
  # Read the note on SpaceInfo before printing a percentage. kNotFound if nothing is mounted at
  # `target`; kNoCall if the format cannot report it.
  space @7 (target :Text) -> (space :SpaceInfo);

  # What each network interface and protocol has carried. Relayed from the network service, which
  # counts them; see services/network.md.
  network @8 () -> (interfaces :List(NetworkInterfaceInfo), protocols :List(NetworkProtocolInfo));

  # The energy the parts of the machine the processor counts used since boot, from the processor's
  # own counters, each core's where it counts them separately, and the uptime they were read at.
  # `domains` holds SystemEnergyInfo's bits (base/system/system.h) for the figures counted; the
  # others are zero. kNoCall where the processor has no counters, which is everywhere but AMD family
  # 17h and later and Intel processors with RAPL. See kernel/energy.md.
  energy @9 () -> (domains :UInt32, packageMicrojoules :UInt64, coresMicrojoules :UInt64,
                   graphicsMicrojoules :UInt64, memoryMicrojoules :UInt64,
                   platformMicrojoules :UInt64, cores :List(CoreEnergy), upMicroseconds :UInt64);

  # Every GPU the Device Manager has bound, and what its driver says of its use: the clocks and load
  # now, and what each ring its clients' work runs on has done since the driver started, by program.
  # Relayed from the drivers (Gpu.powerSample in drivers/gpu.capnp), which count them; a GPU whose
  # driver has nothing to report, as the virtual one's has not, is listed with `reports` false.
  gpus @10 () -> (gpus :List(GpuInfo));

  # The processor package's temperature, power limits, what limits its speed and its idle time, and
  # the uptime they were read at. kNoCall where the processor reports none of it, which is
  # everywhere but on Intel's. See kernel/package.md.
  package @11 () -> (package :PackageInfo, upMicroseconds :UInt64);

  # Everything the processor and the devices measure, a device at a time: temperatures, fans and
  # what else drivers/sensors.md describes. Relayed from the kernel and the drivers.
  #
  # Reading wakes every processor and some devices, and can stall the machine for a moment, so ask
  # only while someone is looking at the answer.
  sensors @12 () -> (devices :List(SensorDevice));

  # Each Linux guest, what it holds, and its processes. Relayed from VmManager, which
  # asks each guest's worker, which asks the guest's agent for its processes, waking it unless it
  # is paused; see services/vms.md#what-runs-in-a-guest.
  guests @13 () -> (guests :List(Vms.GuestInfo));

  # The performance levels each processor that chooses its own frequency offers now. kNoCall where
  # none does. See kernel/performance.md.
  #
  # Reading wakes every processor, so ask only while someone is looking at the answer.
  performanceLevels @14 () -> (processors :List(PerformanceLevels));
}

# SystemPerformanceLevels (base/system/system.h).
struct PerformanceLevels {
  processor @0 :UInt32;
  highest @1 :UInt32;
  guaranteed @2 :UInt32;
  highestChanged @3 :Bool;
  guaranteedChanged @4 :Bool;
}

# One device and what it measures.
struct SensorDevice {
  # The Device Manager's name for it, "sensors/0", and the service of its driver; or "processor" and
  # nothing.
  name @0 :Text;
  driver @1 :Text;

  # What to call it.
  device @2 :Text;
  readings @3 :List(Sensors.SensorReading);
}

# SystemPackageInfo (base/system/system.h), whose flags these hold too.
struct PackageInfo {
  known @0 :UInt32;
  celsius @1 :Int32;
  limitCelsius @2 :Int32;
  limitedBy @3 :UInt32;
  wasLimitedBy @4 :UInt32;
  throttledMicroseconds @5 :UInt64;
  baseMilliwatts @6 :UInt32;
  sustained @7 :PowerLimit;
  burst @8 :PowerLimit;
  platformSustained @9 :PowerLimit;
  platformBurst @10 :PowerLimit;
  peakMilliwatts @11 :UInt32;
  idleStates @12 :List(PackageIdleState);

  struct PowerLimit {
    milliwatts @0 :UInt32;
    windowMilliseconds @1 :UInt32;
  }

  struct PackageIdleState {
    state @0 :UInt32;
    microseconds @1 :UInt64;
  }
}

# One GPU and what its driver reports of its use.
struct GpuInfo {
  # The Device Manager's name for it, "gpu/0", the service of the driver that took it, and what the
  # driver calls the device.
  name @0 :Text;
  driver @1 :Text;
  device @2 :Text;

  # Whether the driver gave a reading. Without one the figures below are zero and there are no
  # rings.
  reports @3 :Bool;

  # The clocks now, in MHz, zero where unknown.
  graphicsClock @4 :UInt32;
  fabricClock @5 :UInt32;

  # The percent of recent time the graphics engine was busy, as the GPU's own firmware reports it,
  # or -1 where it does not.
  busy @6 :Int8;

  # Whether the graphics engine is powered, rather than gated off to save power.
  graphicsOn @7 :Bool;
  rings @8 :List(GpuRingInfo);

  # When the reading was taken, on the uptime's clock, to difference the rings' times against.
  upMicroseconds @9 :UInt64;
}

# One ring a GPU's clients' work runs on: what the driver calls it, "graphics ring" or "video decode
# ring"; how many submissions it holds; how long it has sat empty, zero while it holds work; and
# what each program's submissions held it for.
struct GpuRingInfo {
  name @0 :Text;
  pending @1 :UInt32;
  idleMicroseconds @2 :UInt64;
  work @3 :List(GpuWorkInfo);
}

# How many submissions one program made to a ring since its driver started, and how long they held
# it, each from reaching the head of the ring to retiring, which is when the driver learns it
# completed, so a submission still running counts nothing yet. The program is named as the driver
# knows the maker of its context, or is empty for the driver's own work.
struct GpuWorkInfo {
  application @0 :Text;
  submissions @1 :UInt64;
  microseconds @2 :UInt64;
}

# One core's energy since boot. Processors sharing a core share its counter, so a core is listed once,
# by the lowest-numbered processor on it.
struct CoreEnergy {
  processor @0 :UInt32;
  microjoules @1 :UInt64;
}

# Remaining memory, in pages of pageSize, as the kernel counts them.
struct MemoryInfo {
  totalPages @0 :UInt64;

  # A snapshot, not a guarantee. The system overcommits, so this is what remains rather than what is
  # unclaimed, and it may drop immediately without anything being wrong.
  freePages @1 :UInt64;

  # The file cache's size, which the machine can reclaim without asking anyone but for dirtyPages.
  cachedPages @2 :UInt64;

  # Memory the kernel holds for itself, which memory pressure cannot recover: the sum of the heap,
  # stack, table and device pages below. See SystemMemoryInfo.
  kernelPages @3 :UInt64;
  pageSize @4 :UInt64;
  pressure @5 :PressureLevel;

  # Page faults since boot that had to reclaim cache before completing. Zero on a machine that never
  # runs short; steadily rising on one running out of its cache.
  faultReclaims @6 :UInt64;

  # Anonymous memory held compressed, and the pages holding it. Their ratio shows whether
  # compression is worthwhile: below about 2:1 it is not, since every access costs a decompression.
  compressedPages @7 :UInt64;
  storePages @8 :UInt64;

  # Pages decompressed since boot, the counterpart of faultReclaims: a machine decompressing as fast
  # as it compresses is paying for the same pages twice.
  decompressions @9 :UInt64;

  # Pageset pages no process is charged for; see SystemMemoryInfo.unattributedPages.
  unattributedPages @10 :UInt64;

  # What kernelPages is made of: the heap, and the bytes allocated from it; kernel stacks; page tables
  # for the kernel's half of the address space; and tables given to hardware or user space, such as
  # the device table.
  kernelHeapPages @11 :UInt64;
  kernelHeapBytesInUse @12 :UInt64;
  kernelStackPages @13 :UInt64;
  kernelTablePages @14 :UInt64;
  kernelDevicePages @15 :UInt64;

  # Pages reserved at boot and never returned: the kernel image, the page database and the boot
  # archive. Part of totalPages, and not of kernelPages.
  reservedPages @16 :UInt64;

  # Pages programs have lazily freed that the system has not yet taken; see
  # SystemMemoryInfo.lazyPages. Free in all but name: the system takes them before anything else.
  lazyPages @17 :UInt64;

  # Of the decompressions, pages decompressed within 10 s of being compressed: ones the sweep took
  # while they were in use.
  quickDecompressions @18 :UInt64;

  # Pages the sweep tried to compress that did not compress to half a page, since boot.
  incompressiblePages @19 :UInt64;

  # Pages compressed since boot, including pages since decompressed or freed.
  compressions @20 :UInt64;

  # File pages dropped to make room since boot, and how often a program then waited for one within
  # 10 s of its being dropped: ones the sweep took while they were in use.
  drops @21 :UInt64;
  quickRefetches @22 :UInt64;

  # Of cachedPages, those written since their file system last wrote them back, which stay until it
  # does.
  dirtyPages @23 :UInt64;
}

enum PressureLevel {
  normal @0;
  warning @1;
  critical @2;
}

struct ProcessInfo {
  id @0 :UInt64;
  parentId @1 :UInt64;
  name @2 :Text;
  state @3 :Lifecycle;

  # Kernel numbering: idle is zero and critical is eight.
  priority @4 :UInt8;

  # Whether this is the kernel, identity zero.
  system @5 :Bool;
  threads @6 :UInt32;

  # Microseconds this process's threads have run, including threads that have ended, corrected for
  # quanta in progress. The kernel charges a thread when it gives up a processor, so a program
  # running unpreempted on an idle machine would show no time; this service adds each processor's
  # in-flight time so callers need not.
  processorMicroseconds @7 :UInt64;

  # When it was created, on the clock `processors` reads the uptime from, which is the monotonic
  # clock; the difference is how long it has existed.
  createdMicroseconds @16 :UInt64;

  # As processMemoryInfo reports them, and zero for a process far enough through exiting to have
  # released its address space.
  residentPages @8 :UInt64;
  privatePages @9 :UInt64;
  tablePages @10 :UInt64;
  compressedPages @11 :UInt64;
  pagesetPages @12 :UInt64;
  pagesetCompressedPages @13 :UInt64;

  # What a page limit counts, and what the out-of-memory killer ranks by; see ProcessMemoryInfo.
  ownedPages @14 :UInt64;

  # Kernel memory held on its behalf, in bytes; see ProcessMemoryInfo.kernelBytes.
  kernelBytes @15 :UInt64;

  # Pages it lazily freed that the system has not yet taken, counted in none of the figures above;
  # see ProcessMemoryInfo.lazyPages.
  lazyPages @17 :UInt64;

  enum Lifecycle {
    running @0;
    exiting @1;
    exited @2;
  }
}

# One processor's time use since boot.
struct ProcessorInfo {
  number @0 :UInt32;

  # Microseconds in the idle thread, corrected for the quantum in progress if the processor is idle
  # now. The rest of the uptime is busy time, so utilization is a subtraction rather than a second
  # counter.
  idleMicroseconds @1 :UInt64;

  # The process whose thread is running. Zero is the kernel's identity, reported for a kernel
  # thread; `idle` distinguishes that from a processor running nothing.
  runningProcessId @2 :UInt64;
  idle @3 :Bool;

  # Per idle state the kernel was given, in its order (state 0 first): times entered, and
  # microseconds spent there, which is zero for halting since halts are not timed. Only as many as
  # the processor has used. See kernel/idle.md.
  idleStateEntries @4 :List(UInt64);
  idleStateMicroseconds @5 :List(UInt64);

  # Calls other processors had this one run by interrupt, such as TLB invalidations, since boot.
  # Each wakes an idle processor.
  ipiCalls @6 :UInt64;

  # The performance state last asked for, as an index (0 fastest), or 0xffffffff if the processor
  # was given none; and per state, the microseconds it was busy there, as far as the last state it
  # used. See kernel/performance.md.
  performanceState @7 :UInt32;
  performanceStateMicroseconds @8 :List(UInt64);

  # Where the processor chooses its own frequency (Intel's HWP), the low 32 bits of its request:
  # minimum performance in bits 7:0, maximum in 15:8, energy/performance preference in 31:24. Zero
  # otherwise.
  hardwareRequest @9 :UInt32;

  # The cycles it ran since boot at the frequency it ran (APERF) and at `referenceMegahertz`
  # (MPERF), both counted only while it runs; all zero without the counters. Their ratio over an
  # interval gives its average frequency while busy. See kernel/performance.md.
  referenceMegahertz @10 :UInt32;
  activeCycles @11 :UInt64;
  referenceCycles @12 :UInt64;

  # On a hybrid machine, the processor's kind and capacity: how fast it runs in the processor's own
  # units, comparable across its kinds (Intel's highest HWP performance). `unknown` and zero
  # elsewhere. See kernel/scheduling.md#placement.
  coreKind @13 :CoreKind;
  capacity @14 :UInt32;

  enum CoreKind {
    unknown @0;
    big @1;
    little @2;
  }
}

# One mount, as services/vfs/vfs.capnp reports it. Redefined rather than shared, so callers need not
# import the namespace's schema to read what this relays, and so this interface controls its own
# naming.
struct MountInfo {
  # An absolute path: "/Desktop", "/Volumes/Work".
  target @0 :Text;

  # The volume, as the partition layer names it, or "archive".
  source @1 :Text;

  # The format's name, and the service that serves it.
  format @2 :Text;
  service @3 :Text;

  # The st_dev half of stat()'s identity.
  device @4 :UInt64;
  readOnly @5 :Bool;
  label @6 :Text;
  identifier @7 :Text;
}

# One device, as the Device Manager describes it.
struct DeviceInfo {
  # The manager's name for it, which opening it takes: "block/0", "keyboard/0".
  name @0 :Text;
  class @1 :Text;

  # The firmware's name for the device, for diagnostics; it does not affect matching.
  firmwareName @2 :Text;
  identifiers @3 :List(Text);

  # The service name of the driver that took it.
  driver @4 :Text;

  registerAddress @5 :UInt64;
  registerSize @6 :UInt64;
  interruptNumber @7 :UInt32;
  hasInterrupt @8 :Bool;
}

# Memory use at the two levels with an allocator.
struct AllocatorInfo {
  pageSize @0 :UInt64;

  # Physical memory, one region at a time.
  regions @1 :List(RegionInfo);

  # The kernel's address space, managed by a buddy allocator over addresses rather than memory: a
  # block is an unreserved range, and committing it takes pages.
  pool @2 :PoolInfo;

  # Pages taken from the page allocator and held in a processor's magazine.
  #
  # This is why the regions' free pages and memory() disagree: a held page counts as allocated but
  # is available, so a caller summing the regions needs this to account for the difference.
  magazinePages @3 :UInt64;
}

struct RegionInfo {
  base @0 :UInt64;
  pages @1 :UInt64;
  freePages @2 :UInt64;

  # Pages in this region the allocator never managed: firmware reservations and the page database's
  # metadata.
  reservedPages @3 :UInt64;

  # Free blocks of each order; index zero is one page.
  #
  # This distinguishes a machine short of memory from a fragmented one. With a third of pages free
  # but nothing above order two, the next large allocation fails, which the free page count alone
  # does not show.
  freeBlocks @4 :List(UInt32);
}

struct PoolInfo {
  pages @0 :UInt64;
  freePages @1 :UInt64;
  freeBlocks @2 :List(UInt32);
}

# One thread of one process.
struct ThreadInfo {
  # Drawn from the same counter as process identities, so a thread and a process never share one.
  id @0 :UInt64;

  # Microseconds it has run, corrected for the quantum in progress, as for a process.
  processorMicroseconds @1 :UInt64;

  state @2 :ThreadState;

  # Kernel numbering, signed: idle is -8 and critical is 8. `absolutePriority` is what the scheduler
  # actually uses, this value adjusted by its process's priority.
  priority @3 :Int32;
  absolutePriority @4 :UInt8;

  # Whether it is servicing a pager request, the one thing a thread must never wait on.
  servicingPager @5 :Bool;

  # What the thread was named with threadSetName (pthread_setname_np), or empty.
  name @6 :Text;
}

# The scheduler's ten states collapsed to the distinctions callers need; three of them are variants
# of being about to stop running.
enum ThreadState {
  starting @0;
  ready @1;
  running @2;
  waiting @3;
  ending @4;
}

# Volume space, in the format's own blocks.
struct SpaceInfo {
  # The format's block, not the device's: FAT reports clusters.
  blockSize @0 :UInt64;
  totalBlocks @1 :UInt64;

  # Blocks nothing reachable references.
  #
  # This is not how many bytes can be written, and on a copy-on-write volume it is far from it.
  # Writing one byte of an existing file uses a new block for the data, one for each pointer node on
  # the path to it, and one for an object table page, so df showing 100 MB free and a 100 MB write
  # then failing is expected. Blocks a snapshot still references are not freed when the file using
  # them is deleted either.
  #
  # It is reported because how full a volume is remains a real question, and this answers it
  # accurately. It is not a guarantee about the next write. See services/storage.md.
  freeBlocks @2 :UInt64;

  # Objects in use, or zero for formats that do not count them. FAT has no file table (a directory
  # is a chain of records like any file), so counting would mean walking the whole tree.
  files @3 :UInt64;

  # Free blocks the device has been told it need not keep since the volume was mounted, which an
  # SSD can then stop preserving. Zero for a device or format that does not discard.
  discardedBlocks @4 :UInt64;
}

# One network interface's counters, as services/network/network.capnp reports them, redefined for
# the reason MountInfo is.
struct NetworkInterfaceInfo {
  # The device's name: "ethernet/0".
  name @0 :Text;
  receivedFrames @1 :UInt64;
  receivedBytes @2 :UInt64;

  # Frames the network service discarded: received ones its stack refused, and outgoing ones with no
  # transmit buffer to hand.
  receiveDrops @3 :UInt64;
  sentFrames @4 :UInt64;
  sentBytes @5 :UInt64;
  sendDrops @6 :UInt64;
}

# One protocol's packets across every interface: "arp", "ipv4", "icmp", "udp", "tcp", "ipv6",
# "icmpv6" or "nd". The service's counters are 32 bits wide and wrap.
struct NetworkProtocolInfo {
  name @0 :Text;
  sent @1 :UInt64;
  received @2 :UInt64;
  forwarded @3 :UInt64;
  dropped @4 :UInt64;
  errors @5 :UInt64;
}

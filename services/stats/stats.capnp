@0xa4efce7c847355c6;

# What the machine says about itself.
#
# Every answer here already exists somewhere -- in the kernel, in the namespace, in the Device
# Manager, in a file system -- and this is the one place that knows where. Without it, each of those
# would grow a method meaning nearly the same thing as one of these, and a program printing one
# screen would be written against four schemas.
#
# **It is typed rather than textual, and that is the whole of why there is no /System to read.** A
# mounted tree of generated files is an unversioned interface: the first script to take the third
# column becomes the reason the third column cannot move. Here the fields are the interface, capnp's
# ordinals are the compatibility rule, and text is one program's rendering of them rather than the
# thing being served. A file would also have to say how long it is before anything reads it, so
# listing such a directory would mean generating every file in it.
#
# **Nothing here is cached.** The service holds its channels to the services below it open, which is
# connection reuse, but it holds no answers: a cached answer has an age nobody asked about, and the
# calls a cache would most distort are the expensive ones a caller most wants to be current.
#
# **And there is deliberately no watch.** Nothing here is edge-triggered -- a process's time changes
# continuously, so a watch on it would be a timer with a round trip added -- so a program that
# refreshes holds the timer itself. Membership is the exception, and both DeviceRegistry and
# VolumeRegistry already publish that shape; a mount watch belongs beside those and would be relayed
# through here rather than invented here.
interface Stats {
  # What the machine has and what is left of it.
  memory @0 () -> (memory :MemoryInfo);

  # What each processor has done with the time since boot, and how long that is.
  processors @1 () -> (upMicroseconds :UInt64, processors :List(ProcessorInfo));

  # Every process on the machine, oldest first.
  #
  # A batch at a time, the way a directory is listed: the list is larger than one message should be,
  # and a caller that wanted a consistent whole could not have one -- processes start and end while
  # it reads. `cursor` is zero to begin and afterwards whatever the last answer's `next` was.
  processes @2 (cursor :UInt64) -> (processes :List(ProcessInfo), next :UInt64, more :Bool);

  # Every mount the namespace has made, in the order it made them. Relayed from Vfs, which is where
  # the table is.
  mounts @3 () -> (mounts :List(MountInfo));

  # Every device the Device Manager has bound, and what each is. An empty class names all of them.
  devices @4 (class :Text) -> (devices :List(DeviceInfo));

  # Where the page allocator's and the kernel pool's memory has gone.
  allocator @5 () -> (allocator :AllocatorInfo);

  # The threads of one process, oldest first.
  #
  # A call of its own rather than a field of ProcessInfo, because a process list is a screen and a
  # thread list is a detail somebody asked for: a listing that carried every thread of every process
  # would be one message per screen either way and most of it thrown away.
  #
  # kNotFound is an identity no live process has, which includes one that ended since the caller
  # listed it -- so a caller walking a process list has to expect it.
  threads @6 (process :UInt64, cursor :UInt64) ->
      (threads :List(ThreadInfo), next :UInt64, more :Bool);

  # How much room the volume mounted at `target` has.
  #
  # A call of its own rather than a field of MountInfo, because on some formats it costs a scan of
  # the whole allocation table -- and listing the mounts should not pay for a question only df asks.
  #
  # **Read the note on SpaceInfo before printing a percentage.** kNotFound is a target nothing is
  # mounted at, kNoCall a format that cannot say.
  space @7 (target :Text) -> (space :SpaceInfo);
}

# How much room the machine has left. Pages, in units of pageSize, as the kernel counts them.
struct MemoryInfo {
  totalPages @0 :UInt64;

  # A moment and not a promise. The system overcommits, so this is what is left rather than what is
  # unclaimed, and it can be lower a moment later without anything having gone wrong.
  freePages @1 :UInt64;

  # What the file cache is holding, which is what the machine can take back without asking anybody.
  cachedPages @2 :UInt64;

  # What the kernel holds behind its own address space, which no pressure can recover.
  kernelPages @3 :UInt64;
  pageSize @4 :UInt64;
  pressure @5 :PressureLevel;

  # Page faults that had to give the cache back before they could be answered, since boot. A machine
  # that never wants for memory leaves this at zero; one working out of its cache raises it steadily,
  # which is the difference between comfortable and coping.
  faultReclaims @6 :UInt64;

  # Anonymous memory the machine is holding compressed rather than as pages, and the pages it is
  # holding it in. The ratio between the two is what says whether that is paying for itself; below
  # about two to one it is not, and a page of it costs a decompression every time it is touched.
  compressedPages @7 :UInt64;
  storePages @8 :UInt64;

  # Pages expanded back out of the store since boot. The counterpart of faultReclaims: a machine
  # expanding as fast as it compresses is paying for the same pages twice.
  decompressions @9 :UInt64;

  # Whether the machine compresses at all, which a boot can turn off. What tells a machine that was
  # asked not to from one where something is wrong.
  compression @10 :Bool;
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

  # As the kernel numbers them: idle is zero and critical is eight.
  priority @4 :UInt8;

  # Whether this is the kernel, which is identity zero.
  system @5 :Bool;
  threads @6 :UInt32;

  # Microseconds this process's threads have had a processor, threads that have since ended
  # included, and **corrected for the quantum it is in the middle of**. The kernel charges a thread
  # where it gives a processor up, so a program alone on a machine with nothing to preempt it is
  # charged nothing however long it runs; this service adds what the processors say is in flight, so
  # that a caller does not have to know that.
  processorMicroseconds @7 :UInt64;

  # As processMemoryInfo reports them, and zero for a process far enough through exiting to have
  # given its address space back.
  residentPages @8 :UInt64;
  privatePages @9 :UInt64;
  tablePages @10 :UInt64;

  enum Lifecycle {
    running @0;
    exiting @1;
    exited @2;
  }
}

# What one processor has done with the time since boot.
struct ProcessorInfo {
  number @0 :UInt32;

  # Microseconds spent in the idle thread, corrected for the quantum in flight when this processor
  # is idle now. What is left of the uptime is what it did instead, so utilisation is a
  # subtraction rather than a second counter.
  idleMicroseconds @1 :UInt64;

  # The process whose thread it is running. Zero is the kernel's own identity and is what a
  # processor running a kernel thread reports; `idle` is what separates that from a processor
  # running nothing.
  runningProcessId @2 :UInt64;
  idle @3 :Bool;
}

# One mount, as services/vfs/vfs.capnp reports it. Said again here rather than shared, because a
# caller of this service should not have to name the namespace's schema to read the one answer it
# relays -- and because what a mount is called here is this interface's business.
struct MountInfo {
  # An absolute path: "/Desktop", "/Volumes/Work".
  target @0 :Text;

  # The volume, as the partition layer names it, or the literal "archive".
  source @1 :Text;

  # What the format calls itself, and the service that answered for it.
  format @2 :Text;
  service @3 :Text;

  # The st_dev half of the pair stat() reports.
  device @4 :UInt64;
  readOnly @5 :Bool;
  label @6 :Text;
  identifier @7 :Text;
}

# One device, as the Device Manager describes it.
struct DeviceInfo {
  # What the manager calls it, which is what opening one takes: "block/0", "keyboard/0".
  name @0 :Text;
  class @1 :Text;

  # What the firmware called it, which means nothing to a match and is what a diagnostic says.
  firmwareName @2 :Text;
  identifiers @3 :List(Text);

  # The service name of the driver that took it.
  driver @4 :Text;

  registerAddress @5 :UInt64;
  registerSize @6 :UInt64;
  interruptNumber @7 :UInt32;
  hasInterrupt @8 :Bool;
}

# Where memory has gone, at the two levels that have an allocator.
struct AllocatorInfo {
  pageSize @0 :UInt64;

  # Physical memory, a region at a time.
  regions @1 :List(RegionInfo);

  # The kernel's own address space, which is a buddy allocator over addresses rather than over
  # memory: a block of it is a range nothing has reserved, and committing one is what takes pages.
  pool @2 :PoolInfo;

  # Pages taken from the page allocator and parked in a processor's magazine.
  #
  # **This is why the regions' free pages and what memory() reports do not agree.** A parked page is
  # spent as far as the free count is concerned and available in fact, so a caller adding the
  # regions up needs this to explain the difference rather than to be nearly right.
  magazinePages @3 :UInt64;
}

struct RegionInfo {
  base @0 :UInt64;
  pages @1 :UInt64;
  freePages @2 :UInt64;

  # Pages inside this region that were never the allocator's: what firmware claimed, and the page
  # database's own metadata.
  reservedPages @3 :UInt64;

  # Free blocks of each order, index zero being one page.
  #
  # What tells a machine that is short of memory from one that is merely fragmented. A third of the
  # pages free with nothing above order two is a machine whose next large allocation fails, and the
  # free page count alone says nothing about it.
  freeBlocks @4 :List(UInt32);
}

struct PoolInfo {
  base @0 :UInt64;
  pages @1 :UInt64;
  freePages @2 :UInt64;
  freeBlocks @3 :List(UInt32);
}

# One thread of one process.
struct ThreadInfo {
  # Comes off the same counter process identities do, so a thread and a process never share one.
  id @0 :UInt64;

  # Microseconds it has had a processor, corrected for the quantum in flight the way a process's is.
  processorMicroseconds @1 :UInt64;

  state @2 :ThreadState;

  # As the kernel numbers them, which is signed: idle is -8 and critical is 8. `absolutePriority` is
  # what the scheduler actually runs it at, being this adjusted by its process's.
  priority @3 :Int32;
  absolutePriority @4 :UInt8;

  # Whether it is answering a pager request, which is the one thing a thread must not wait for.
  servicingPager @5 :Bool;
}

# Collapsed from the scheduler's ten, because the differences between most of them are its own
# business: three of them are ways of being about to stop running.
enum ThreadState {
  starting @0;
  ready @1;
  running @2;
  waiting @3;
  ending @4;
}

# How much room a volume has, in the format's own blocks.
struct SpaceInfo {
  # The format's own block, which is not the device's: a FAT volume reports clusters.
  blockSize @0 :UInt64;
  totalBlocks @1 :UInt64;

  # Blocks nothing currently reachable points at.
  #
  # **This is not how many bytes can be written, and on a copy-on-write volume it is not close.**
  # Writing one byte of an existing file spends a new block for the data, one for every pointer node
  # on the path down to it, and one for a page of the object table -- so a df reporting a hundred
  # megabytes free followed by a write of a hundred megabytes failing is the ordinary case rather
  # than a bug. A block a snapshot still points at is not free after the file that used it is
  # deleted, either.
  #
  # It is reported anyway because "how full is this volume" is a real question and this is the
  # honest answer to it. What it is not is a promise about the next write. See services/storage.md.
  freeBlocks @2 :UInt64;

  # Objects in use, and zero for a format that does not count them. FAT counts nothing: a directory
  # is a chain of records like any other file, so counting would mean walking the whole tree.
  files @3 :UInt64;
}

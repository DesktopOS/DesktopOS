# System statistics

The Stats service combines kernel accounting with information from VFS, Volumes,
the Device Manager, the GPU drivers and the network service. The synchronous client is in `library/base-cpp/stats.cpp`;
`apps/stats` contains `ps`, `top`, `free`, `uptime`, `sysctl`, `mount`, `lsdev` and
`df`, and [Activity](../apps/activity/README.md) shows the same figures in a window. The service reuses connections but does not cache query results.

The typed [Stats interface](stats/stats.capnp) is the shared API. `sysctl` maps its
fields to dotted names in `apps/stats/text.cpp`; those textual names are a command
interface, not a second kernel or service namespace.

## Sensors

`Stats.sensors` lists what the processor and the devices measure, a device at a time.
The processors' temperatures come from the kernel
([kernel/package.md](../kernel/package.md)), under the name `processor`. The rest come
from the devices of the `sensors` class ([drivers/sensors.md](../drivers/sensors.md)),
each asked in turn; one that has no readings or does not answer is left out. `sysctl
sensors` prints them all, as `sensors.N.reading.M.name`, `.unit` and `.value`.

Reading them wakes every processor and can wake a device or stop the machine for a
moment, so ask only while someone is looking.

## Process and CPU accounting

Process and thread listing calls are unprivileged. They return identities and
statistics, not handles or authority over the listed objects. There is no lookup
that turns a listed identity into a process handle. Queries through a process
handle, such as `processMemoryInfo`, still require its observation right.
[`Loader.signal`](../library/loader.md#ending-a-chosen-program) asks a listed program
for attention or ends it by its identity, for a caller given `loader:signal`, without
handing out a handle.

The scheduler charges elapsed quantum time to both the thread and its process.
Process totals retain work done by threads that have exited. Idle time is charged
to the processor separately. Interrupts and deferred work are included in the
interrupted thread's time; there is no user/kernel split.

Stats adds the elapsed part of current processor quanta to reported process and
thread totals. Otherwise an unpreempted CPU-bound thread would show no work until
it yielded. Processor identity and quantum-start fields are sampled separately,
so the correction is approximate under concurrent scheduling.

The elapsed part is the uptime less the quantum start, and `systemProcessorInfo`
reads the uptime after the per-processor counters and clamps them to it, so
neither that subtraction nor uptime less idle time can underflow.

Each processor also reports, per idle state, how often it entered the state and
the microseconds it spent there, as `sysctl cpu.N.stateK.entries` and
`cpu.N.stateK.time`. Only states the processor has used are listed. Time in a
state is not clamped to the uptime, and halts are not timed. `cpu.N.ipis` counts
the calls other processors had it run by interrupt, such as TLB invalidations,
each of which wakes an idle processor. See
[kernel/idle.md](../kernel/idle.md#seeing-what-happened). A processor given
performance states also reports `cpu.N.pstate`, the state it last asked for (0
fastest), and `cpu.N.pstateK.time`, the microseconds it was busy at each; see
[kernel/performance.md](../kernel/performance.md#seeing-what-happened). On a
machine with two kinds of processor, each reports `cpu.N.kind`, `big` or
`little`, and `cpu.N.capacity`, which the scheduler places threads by; see
[kernel/scheduling.md](../kernel/scheduling.md#placement).

`Stats.performanceLevels` relays `systemPerformanceLevels`: the highest and
guaranteed performance each processor that chooses its own frequency offers now, as
`sysctl cpu.N.hwp.highest` and `cpu.N.hwp.guaranteed`. It fails with `kNoCall` where
none does. It is apart from `Stats.processors` because reading the levels wakes every
processor. See [kernel/performance.md](../kernel/performance.md#seeing-what-happened).

`Stats.energy` relays `systemEnergyInfo`: the microjoules used since boot by
the processor package and, where the processor counts them, its cores together,
its GPU, the memory and the platform, as `sysctl energy.package`,
`energy.cores`, `energy.graphics`, `energy.memory` and `energy.platform`; and,
where it counts cores one by one, `energy.core.N.total` and
`energy.core.N.processor`, the lowest-numbered processor on that core. Where
the processor has no counters the call fails with `kNoCall` and `sysctl` lists
no `energy` names. What the
figures cover and how current they are is in
[kernel/energy.md](../kernel/energy.md).

`Stats.package` relays `systemPackageInfo`: the processor package's temperature, its
power limits, what limits its speed and its time in each idle state, as `sysctl
package`. It is on Intel processors only, and fails with `kNoCall` elsewhere. See
[kernel/package.md](../kernel/package.md).

A thread is listed with the name `threadSetName` gave it, which is what
`pthread_setname_np` sets, or none; `ps -t <pid>` shows it. Names are labels
for people: they are not unique, and nothing looks a thread up by one.

Listings are cursor-based, not atomic snapshots. A process alive throughout a walk
appears once, in ascending identity order. Process and thread identities share a
counter and therefore have gaps. `threadList` acquires a process reference before
dropping the live-list lock and inspecting its thread list, avoiding nested locks.

`top` computes CPU usage from successive samples, using the uptime returned with
the processor counters as the interval timestamp. Both individual CPUs and process
rows use one processor as 100%; a process running threads on several processors can
exceed 100%. The sum of process percentages should approximately match the sum of
the individual CPU percentages when all rows are shown. The counters are separate
queries, in-flight corrections are approximate, and processes that exit between
samples are absent from the second listing. Terminal height can hide process rows.
Its first screen has no interval, reports zero usage and sorts by accumulated time;
a newly observed process also reports zero usage until its next sample. When output
is not a terminal, it prints one plain screen.

The C library reports the same accounting as POSIX timing
([sysdeps.cpp](../library/base/mlibc/sysdeps.cpp)). `getrusage`, `times`, `clock` and the
`CLOCK_PROCESS_CPUTIME_ID` and `CLOCK_THREAD_CPUTIME_ID` clocks read a process's or the
calling thread's total through `objectInfo`, which adds the caller's current quantum but not
the current quanta of the process's other running threads. `wait4` reports the collected
child's total, which `objectInfo` still answers through the child's handle after it has left the
process list. With no user/kernel split, all of it is reported as user time, and no other
`rusage` field is counted. `RUSAGE_CHILDREN` and the children's fields of `times` count the
children this process has collected, not their own children.

## ps

`ps` lists running processes, leaving out the kernel and exiting processes unless
`-a` asks for them or `-p` names them. A Terminal draws the usual fields as a
[table](terminal.md#tables), whose button types `kill` and the process chosen. `-p` and `-o`
are POSIX's: `-p` lists only the processes whose IDs it is given, and `ps` exits with 1 when
none of them exists. `-o` writes the fields it names, aligned in columns, in place of the
usual ones; a field named as `field=header` takes the rest of the argument as its header,
and when every header is empty no header line is written, so `ps -o comm= -p $$` prints only
the name. The fields are POSIX's, and some report what this system has rather than what
Unix does:

| Field | Reports |
|---|---|
| `user`, `ruser`, `group`, `rgroup` | The one user and group, as `getuid` and `getgid` report in every process |
| `pgid` | The process's own ID, since each process is its own group |
| `pcpu` | Processor time over the time since the process was created, one processor being 100 |
| `nice` | The niceness its level reports ([scheduling](../kernel/scheduling.md#niceness)) |
| `etime` | The time since it was created, which `sysctl process.N.created` gives on the uptime's clock |
| `vsz` | `-`, since no virtual size is recorded |
| `tty` | `?`, since there are no sessions and nothing records which terminal a process holds |
| `args` | The name, as `comm` does, since arguments are not recorded |

`ps -t <pid>` lists one process's threads instead, and takes neither `-p` nor `-o`.

## Memory and allocators

Free memory is the allocator's current count, not a guarantee for future allocations.
The system overcommits. Cache pages are reported separately. The dirty ones among them,
written and not yet on their volume, cannot be reclaimed until they are: `sysctl` gives
them as `memory.dirty`, and `free` on a line of their own while there are any. See
[memory.md](../kernel/memory/memory.md) and
[files.md](files.md#holding-writers-back), which bounds them.

Lazily freed memory is what programs have given back with `vmarLazyFree`, as the C
library's heap does with every range it frees, and the kernel has not yet taken; it
takes it before anything else when memory runs short
([memory.md](../kernel/memory/memory.md#lazily-freed-memory)). `free` shows it as its
own column, `sysctl` as `memory.lazy`, and Activity and the Meters bar as Lazily
freed; `top` counts it as free, since a column of its own would not fit its line.

Used memory is what is neither free, cache nor lazily freed. Besides what processes
are charged for, it holds the kernel's own memory and the boot reservation, which
`free` lists and `sysctl` names:

| Figure | `sysctl` name | What it is |
|---|---|---|
| Kernel | `memory.kernel` | The sum of the four below |
| Heap | `memory.kernel.heap` | Slab allocator pages; `memory.kernel.heap.used` is the bytes allocated from them |
| Stacks | `memory.kernel.stacks` | Thread kernel stacks, and each processor's boot and fault stacks |
| Tables | `memory.kernel.tables` | Page tables for the kernel's half of the address space |
| Devices | `memory.kernel.devices` | The device table and the interrupt translation tables |
| Reserved | `memory.reserved` | The kernel image, the page database and the boot archive, taken at boot |

The kernel's process row (identity zero, shown by `top` and `ps -a`) reports the
kernel figure as its resident, private and owned memory, and `top` breaks it down
on the line below its memory summary. The reservation is constant, so `top` leaves
it to `free`. The kernel's figures are read separately without a lock, but the
total is computed from the parts as read, so they always add up.

Each process reports its pageset pages and owned pages alongside its resident and
private pages. Pageset pages are those of the pagesets charged to it, whoever maps
them, so they are not a subset of its resident pages; owned pages are what its page
limit counts. Kernel bytes estimate the kernel memory held on its behalf, and are
part of the kernel figure above rather than the process's owned pages. A process's
lazily freed pages are counted in none of its other figures. `ps` and `top` show
resident, private and owned pages as RESIDENT, PRIVATE and OWNED, and `sysctl` names
each figure, the lazily freed pages as `lazy`, along with `memory.unattributed` for
pageset pages no process pays for. The rules are in
[memory.md](../kernel/memory/memory.md#pageset-charges).

`regionInfo` and `poolInfo` supply both user-space statistics and kernel allocator
dumps. Per-order free-block histograms can be checked against each region's free
page count. `magazinePages` accounts for free pages held in processor magazines
rather than the region allocator. Kernel heap magazines contain objects inside
already committed slabs and do not change page accounting when objects move.

## Mounts, devices and space

`Vfs.mounts` owns the mount table; Stats relays it. `/Home` is a link into
the volume mounted at `/User`, and `/Volumes` is served by VFS itself, so neither has a
mount entry. The `mount` command reports mounts; it does not accept mount requests.

`lsdev` reports devices claimed by drivers. Firmware devices with no bound driver
are not listed.

`df` and `statvfs` use the same volume-space information. Path-based queries resolve the path's
symbolic links first, so `/Home` measures the volume it reaches, then select the
longest containing mount path on whole components. Toybox's `statfs` compatibility
wrapper uses `statvfs` as well. A Terminal draws what `df` lists as a
[table](terminal.md#tables), whose button types `cd` and the volume chosen.

| Format | Space accounting |
|---|---|
| desktopfs | Free-map population count; replaced blocks remain unavailable until commit, and snapshot retention can delay reclamation |
| FAT | Allocation-table scan on the first query or allocation, then a maintained count; FSInfo is only a hint |
| Boot archive | Total size with no free space |
| Unsupported format query | `kNoCall`; `df` prints unavailable values |

Free blocks are not a promise about writable file bytes. Copy-on-write metadata
needs additional blocks, and deleting files does not free blocks retained by a
snapshot. `df -v` explains this distinction. See [storage.md](storage.md).

## Network

`Stats.network` relays the [network service](network.md#the-network-service)'s
counters. Each device interface reports frames and bytes received and sent, and
drops: received frames its stack refused, and outgoing frames with no transmit
buffer to hand. These count from when the service created the interface, so they
restart when an interface is disabled and enabled again. Each protocol (`arp`,
`ipv4`, `icmp`, `udp`, `tcp`, `ipv6`, `icmpv6`, `nd`) reports packets sent,
received, forwarded and dropped, and errors, from lwIP's own counters, which are
32 bits wide and wrap. Loopback traffic counts toward the protocols but not as an
interface.

`sysctl` names interfaces by position, `net.interface.N.received.bytes`, and
protocols by name, `net.tcp.errors`. The `net` tool reads configuration from the
network service directly rather than through Stats.

## Guests

`Stats.guests` relays [`VmManager.guests`](vms.md#the-service): each Linux guest's name, its worker,
whether it is paused, its processors and memory, what the balloon took back, what Linux last said
of its memory, and its processes, each with its Linux process ID and parent's, name, processor time
and resident memory. Asking wakes a guest that is not paused, as its agent lists the processes
([What runs in a guest](vms.md#what-runs-in-a-guest)), and starts VmManager if it is
not running.

`sysctl` names a guest by position: `guest.N.name`, `.worker`, `.paused`, `.processors`, `.memory`,
`.ballooned`, `.linux.total`, `.linux.free`, `.linux.available` and `.linux.caches` in bytes, and
each process as `guest.N.process.M.id`, `.parent`, `.name`, `.time` in microseconds and `.resident`
in bytes. `ps` and `top` leave guests out.

## GPUs

`Stats.gpus` lists every device of the `gpu` class the Device Manager bound, by its name and its
driver's service, and relays what each driver says of its use (`Gpu.powerSample` in
[gpu.capnp](../drivers/gpu.capnp)): what the driver calls the device, the graphics and fabric clocks,
the percent of recent time the graphics engine was busy as the GPU's own firmware counts it, whether
the engine is powered, and for each ring clients' work runs on, how many submissions it holds, how
long it has sat empty, and how many submissions each program made to it since the driver started
and how long they held it. Stats opens each GPU through the Device Manager, which its manifest's
`devices:gpu` allows, the first time it is asked and keeps the connection, as it keeps the others,
and stamps each reading with the uptime it was taken at, so a caller differences two readings' ring times against the uptimes between them.

A submission is counted once it retires, so a ring's time trails the work it is running, and a
program is named as the driver knows the maker of its context. The
[AMD](../drivers/amdgpu/README.md#watching-the-gpu) and
[Intel](../drivers/intelgpu/README.md#watching-the-gpu) drivers report; any other GPU is listed
with `reports` false and nothing else, and `gpupower` reads the same accounting from the driver
directly, with each ring's idle stretches as well.

`sysctl` names a GPU by position, `gpu.N.name`, `.driver` and `.device`, and where its driver reports,
`gpu.N.clock.graphics` and `clock.fabric` in MHz, `gpu.N.busy` where the firmware counts it,
`gpu.N.on`, and per ring `gpu.N.ring.M.name`, `.pending`, `.idle`, and `.submissions` and `.time`
summed over its programs, then each program's as `gpu.N.ring.M.program.K.name`, `.submissions` and
`.time`, in microseconds since the driver started.

## Subscriptions

Stats has no subscription API. Refreshing clients own their timers; device and
volume membership watches remain in the services that maintain those collections.

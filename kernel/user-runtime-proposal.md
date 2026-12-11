# Proposal: kernel data mapped into user processes

Status: proposed, except for the clocks. Programs read both clocks without a system
call from the [clock page](time.md#the-clock-page), which each maps the first time it
reads one. Nothing is mapped into a process before it starts, and no process or thread
identity is published.

Provide a small kernel-owned data area in every user process, read-only and
non-executable in user mode. Put the reader functions in libbase. This supplies
the useful part of a vDSO without a kernel-built ELF image, symbol lookup,
relocations or executable kernel pages in user space. Kernel and libraries are
built together; a separately replaceable helper image is not currently needed.
An RX helper image could use the same data/discovery contract if needed later.

## Current behavior and opportunities

[clockGet](syscall/time.cpp) supports realtime and monotonic clocks, returning
nanoseconds with microsecond granularity. Both ports compute
monotonic time by dividing a hardware counter by an integer number of ticks per
microsecond, and realtime by adding an offset, set at boot from the battery-backed
clock and replaced by clockSet: [x86_64](arch/x86_64/time.cpp),
[aarch64](arch/aarch64/time.cpp). The [clock page](time.md#the-clock-page) carries
the divisor and the offsets and follows their changes, and the base library answers
clockGet from it ([clock.cpp](../library/base/clock.cpp)), trapping only where the
page names no counter the program can read.

The [mlibc sysdeps](../library/base/mlibc/sysdeps.cpp) call clockGet. This also
serves libc's clock_gettime, gettimeofday and time through mlibc's clock
implementation. Native users include tracing, mimalloc, the compositor, ACPI
and applications. All of them go through the base entry point, so all read the page.
getpid and getppid currently call objectInfo on every invocation. Creator
identity is stored in Process and is not updated when the creator exits.

| Interface | Proposed treatment | Can the kernel entry be deleted? |
|---|---|---|
| objectInfo(kCurrentProcess), getpid, getppid | Immutable process data | No: objectInfo describes every other handle |
| objectInfo(kCurrentThread), gettid | Thread-local identity supplied at startup | No: objectInfo describes every other handle |
| systemCommandLine | Optional immutable boot-data extent and library copy helper | Yes, after migrating callers; lower priority |
| Uptime from systemProcessorInfo | Monotonic reader where only current time is wanted | Keep the syscall for processor accounting and sampling semantics |
| threadSetPointer | Could be folded into thread creation for prepared threads | Complete removal needs a separate architecture/context-switch contract |

These are reductions in traps, not promises to delete every entry above.
Credentials already return constants in libc; they are not extra syscalls to
eliminate. libc caches thread IDs for lock ownership, but its GetTid sysdep and
native tracing can still make explicit queries.

Keep timers, sleeps, futex waits/wakes, object waits, channel/port operations,
randomRead, and state-changing calls in the kernel. Fresh process/system memory
and processor accounting queries also remain there. Mirroring all diagnostic
counters would introduce update traffic and new snapshot semantics without
evidence those reads are hot. objectSignals requires object-specific handle,
lifetime and notification rules; it is not served by a global page.

## Mapping and ownership

Use existing resident, owned pageset backing: initially one process-information
page and one machine-wide clock page. A one-page contiguous pageset is sufficient;
avoid compressible anonymous backing and a general kernel pager callback facility
for data that is always resident. The clock frame is shared, not copied per
process. Zero all padding and publish no kernel pointers, physical addresses,
capabilities or allocator state.

The kernel installs read-only, NX, write-back mappings with a read-only protection
ceiling and writes through its existing direct map. Give the process no pageset
or reservation handle for this area, preventing unmapping, replacement,
copy-on-write conversion or revocation through those handles. The arena allocator
must see the reservation as occupied. Populate page-table entries before a thread
runs so a normal first read takes no demand fault.

Keep reservation references in Process, not AddressSpace: Vmar owns an
AddressSpace reference, so owning Vmar references in AddressSpace would create a
cycle. Release runtime reservations during process teardown before releasing the
address space. Cover never-started processes and partial creation failures with
the same ownership. Global backing lives for the boot; process backing must
outlive every mapping. Use existing pageset accounting so the shared clock frame
is resident in each mapping but not charged as private memory to every process.

Install the runtime area after initializing each user arena and before exposing
the process for execution. [processCreate](syscall/process.cpp) initializes a
whole-user-space arena; the [kernel bootstrap loader](process/loader.cpp)
initializes a narrower one after loading its image. Factor arena/runtime
initialization so both install the same contract. AddressSpace::setArena is a
one-time operation: do not set an arena in Process::create and then reset it.
Automatic placement in the applicable arena avoids a global fixed address and
collisions with the bootstrap image and stack.

Have processCreate return a result structure containing the process handle,
address-space handle, runtime base and extent. Replacing its separate handle
outputs stays within the syscall's six-argument limit. The user Loader places
the runtime base in a new common auxiliary tag, proposed as kAuxKernelInfo;
the kernel bootstrap loader emits the same tag. Base startup records it before
libc initialization or constructors, for both static and dynamic images. The
child needs no discovery or mapping syscall.

Use an ABI version, byte extent and feature flags. Describe subregions with offsets
and extents rather than absolute pointers in the shared global page. Validate the
descriptor before selecting a reader, falling back if absent or unsupported.
This is a build contract, not a commitment to support old binaries.

## Clock contract

The [clock page](time.md#the-clock-page) does the first part of this. It publishes the
counter the clocks are made of (`ClockSource`, the mode below), the divisor and the
monotonic and realtime offsets under a sequence number, and the generator's
`LibrarySystemCall` marker separates the library's clockGet from the trap,
`__desktop_trap_clockGet`, which is the clockGetSlow below. What it does not do is
still proposed: the x86_64 eligibility checks (the page names the time stamp counter
on every PC), an ordered read there, bounded retries, a version and extent for the
record, and conversion without truncation.

Initially preserve existing arithmetic and epochs: publish the nonzero counter
divisor and realtime offset and use the same conversion helper in kernel and
libbase. Do not introduce a second monotonic epoch: absolute timers and timeout
accounting must agree with the fast reader. Retain microsecond granularity at
this stage. A timestamp counter is not CPU execution time; do not expose raw
counter units as the public clock unit.

Publish an explicit mode: syscall-only, x86 TSC or ARM virtual counter, selected
by the kernel from capabilities and policy. A mode authorizes only its counter
instruction. Do not discover support by executing a possibly trapping instruction
in the client. Implement ordered reads in small architecture helpers, with both
compiler and architecture barriers.

On aarch64, programs may already read CNTVCT_EL0 and CNTFRQ_EL0: each processor
sets CNTKCTL_EL1 to allow EL0 virtual-counter reads and nothing else, no timer
programming and no physical counter (`initializeProcessorTimer` in
[time.cpp](arch/aarch64/time.cpp)), as libraries such as abseil expect. Use
ordered CNTVCT_EL0 reads, matching the kernel's counter. Check firmware and
hypervisor restrictions for supported machine profiles. See Arm's
[Generic Timer guide](https://developer.arm.com/-/media/Arm%20Developer%20Community/PDF/Learn%20the%20Architecture/Generic%20Timer.pdf?revision=c710e7a7-9f52-4901-8c9d-91b19f44f9c7).

On x86_64, establish user counter access on each CPU rather than relying on an
inherited CR4.TSD value. Validate instruction support, stable counter rate and
cross-CPU agreement before enabling fast mode. Invariant TSC alone does not
constitute a cross-CPU synchronization test. Select an ordered read supported by
the machine; RDTSCP is not an unconditional requirement. See the
[Intel architecture manuals](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html).
The current kernel uses RDTSC, its rate from CPUID leaf 0x15 or PIT calibration,
without these eligibility checks. Fallback preserves that implementation but does
not repair an unstable kernel clock. Clocksource correctness is a prerequisite to
broader hardware guarantees. Do not advertise safety across suspend, CPU hotplug
or VM migration until those transitions are supported and tested.

Reserve a sequence number and support coherent snapshots from the outset.
The divisor is set during boot, and the offsets change only when the time is set
and when the machine wakes from sleep; no per-timer-interrupt page update is needed. Future adjustments, mode changes and rebasing must publish
a complete record: serialize writers, make the sequence odd, publish fields,
then make it even. Readers copy the record, read the counter and accept only if
the sequence stayed equal and even across the operation. Bound retries and fall
back on contention. Use aligned lock-free atomics for mutable scalar fields and
explicit ordering; plain or volatile C++ accesses under a sequence counter are
insufficient. Keep writer sections short and non-preemptible. The kernel slow
reader must use the same coherent state. See the
[sequence-counter requirements](https://www.kernel.org/doc/html/latest/locking/seqlock.html).

Separate the public base clock function from the raw syscall declaration. One
concrete approach is a generated clockGetSlow syscall and a handwritten public
clockGet entry point using the existing exported C entry-point convention.
Keep the generator responsible for actual traps and update the system-interface
documentation. The kernel runtime continues using kernel clock helpers.

The library call requires valid writable output storage. Unsupported clocks can
return kInvalid, but cheaply preserving the syscall's kFault behavior for
arbitrary bad pointers is not feasible: a bad library pointer can fault. Document
this boundary and keep bad-pointer tests on clockGetSlow. libc already supplies
local output storage. Missing startup data, disabled modes and exhausted snapshot
retries take the slow path without an unauthorized counter read.

Integer ticks-per-microsecond conversion truncates fractional rates. A separate
clocksource change should use full frequency or bounded-error fixed-point scaling
with counter/time anchors, preserving continuity and proving overflow bounds.
For example, a 62.5 MHz counter divided by 62 has a rate error of about 0.806%.
This is an arithmetic example, not a machine measurement. Change kernel and
userspace conversion together; scheduler/timer deadlines can remain microseconds
even if the public clock gains nanosecond resolution.

## Identity and further syscall removal

Add process ID and creator ID to the process descriptor and route getpid/getppid
and native self-identity users through a base accessor. objectInfo still
answers for other handles: reading one's own page cannot answer those queries.

Supply thread identity at creation rather than through a second query: return
the thread handle and ID in one result. For the initial thread, publish its ID in
the process descriptor when the first user thread is created, before any thread
starts. This field is initialized once; it is not a shared current-thread field.
The kernel bootstrap loader builds the stack before Thread::create, so reading
the descriptor at entry avoids requiring the ID while building that stack.
Later threads receive their creation IDs through startup/TCB setup before
threadStart. Define this first-thread publication rule in the kernel creation
path, including never-started and failed creation cases.

Make libc GetTid read the TCB once available. Before TLS exists, initial startup
uses the descriptor's initial-thread ID; secondary startup uses its supplied ID.
Native tracing uses the same accessor. Avoid a page per thread or a shared current
thread value, since threads run concurrently. Userspace identity is diagnostic
data, never authority for a kernel operation.

Thread-pointer setup is another startup trap worth auditing, but is independent
of the shared data mapping. [Thread::setThreadPointer and context switching](process/thread.cpp)
store and restore the kernel's threadPointer_ value. A direct user register write
alone would be overwritten on a later switch. Passing a prepared TLS pointer at
thread creation can avoid a secondary-thread setup trap; complete removal also
needs initial-thread setup and a save/restore contract for user-written registers,
including x86 instruction eligibility. Keep this outside the first implementation.

objectInfo still answers for arbitrary thread handles, including transferred
ones, so returning IDs at creation only saves the creator a second call.

An optional boot-information extent can publish the command-line string and
length. systemCommandLine is unprivileged and the kernel retains a fixed 512-byte
buffer; see [its contract](../library/commandline.md#kernel-interface). Preserve
the size query and termination behavior in a library copy helper. This is
a complete syscall-removal candidate, but a cold startup read has lower priority
than clocks and self-identity.

## Implementation sequence and validation

Each stage should be separately tested and committed.

1. **Runtime mapping.** Add layout, resident backing, kernel-held reservations,
   creation result and discovery in both loaders. Check static/dynamic startup,
   permissions, explicit-address collisions, partial failure, never-started
   processes and teardown under memory pressure. Check shared global backing
   and distinct process data.
2. **Fast clocks.** The clock page, the public/slow API split and libc routing
   exist, and `useClockPage` in the suite checks that the monotonic clock never goes
   back, a sleep's length on it and that the realtime clock stays the same distance
   ahead. Add eligibility/access setup and ordered reads on x86_64. Check fast
   monotonic readings bracketed by slow reads, second rollover, unsupported clocks,
   early startup and forced fallback. Exercise readers across CPUs and synthetic
   sequence changes. Use arithmetic tests for conversion boundaries. Permission
   fault tests belong in children so they cannot end the suite.
3. **Process identity.** Migrate self-identity users; check creator-exit behavior
   and independent child identities. Keep remote queries and handle errors covered.
4. **Thread identity.** Return IDs at creation, initialize first/later threads,
   migrate native callers and verify concurrent IDs and libc lock ownership.
5. **Optional extensions.** Correct fractional conversion and consider command-line
   syscall removal independently. Add RX helpers only for a concrete requirement.

Exercise both architectures and the `--hardware` device profiles, since counter
setup differs between them.

Benchmark batched public reads against the explicit slow syscall with tracing
disabled in the timed loop. Report batch time, operations, per-read time and
distributions over repeated batches. Also measure a representative tracing or
compositor workload. Record date, architecture, machine/hypervisor, CPU count and
exact runner command. QEMU timing is useful for regressions, not hardware latency
guarantees. Verify that enabled public reads execute without a syscall, rather
than accepting improved timing alone as evidence.

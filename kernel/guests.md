# Guests

The kernel can run a virtual machine: a *guest*, whose processors a program runs a turn at a time.
That program is its *monitor*. The kernel runs the guest's instructions on the processor, fills in
its memory, and keeps each of its processors' local interrupt controller and timer. Everything else
a guest does returns to the monitor, which is where devices are: the kernel emulates none and
decodes no instruction. The sections below hold for both architectures except where they name one;
[aarch64](#aarch64) has what differs there. [VmManager](../services/vms.md)'s worker, VmWorker, runs Linux this
way, and `GuestTest` ([apps/guesttest](../apps/guesttest/guesttest.cpp)), in the test media, tests
the calls.

The calls are in [guest.h](../common-include/base/system/guest.h), which says what each takes and
refuses. `guestCreate` needs `SystemRights::kVms`, which a system manifest grants with
`"system": ["vms"]`.

## Where it runs

x86_64 with AMD's SVM and nested paging, or Intel's VMX with extended page tables and guests in
real mode ([Intel](#intel)). The boot processor takes SVM if it has it and VMX if not, and each
processor then says whether it can run guests as it starts (`initializeGuests` in
[guest.cpp](arch/x86_64/guest.cpp)). One that cannot, or a 65th processor, turns guests off for the
machine: `guestCreate` is then `kNoCall`. The boot log has a line starting `Guests:` that gives the
number of address space identifiers for SVM, or whether VMX has virtual processor identifiers;
whether guests' memory is mapped in [2 MB pages](#large-pages); and for VMX whether the processor
[delivers interrupts](#delivery-by-the-processor). Or it says `off` and why. Firmware can turn either
off, which no operating system can undo; the line then says so.

aarch64 when the kernel leaves a part of itself at EL2 ([aarch64](#aarch64)). Its `Guests:` line
gives the number of list registers, the guest addresses' width, the VMIDs' width and whether memory
is mapped in 2 MB pages, or says `off`.

## Objects

A `Guest` ([guest.h](include/kernel/guest.h)) is its memory and up to `kGuestMostVcpus` processors.
A `Vcpu` is one processor, and belongs to the thread that created it: only that thread runs it, so
there is one thread for each, and the scheduler treats them as it does any other. A processor holds
its guest, and the guest only finds its processors, so closing a processor's handle removes it.

`vcpuRun` runs the guest until something needs the monitor, then fills in a `VcpuExit` with the
reason and the general registers. The monitor changes the registers in place, or asks for an
exception, and passes the record back. An instruction the monitor has to finish, such as a read of a
device, has not run when the call returns: the monitor puts the result in the registers and moves
the program counter past it. `nextInstruction` is where that is, except for an x86_64 memory access,
whose instruction the monitor has to decode.

An instruction that only says something, such as `hlt`, a write of the interrupt command register or
`hvc`, is finished before the call returns.

A service can create a guest for a monitor that has no right to, as VmManager does
([services/vms.md](../services/vms.md#other-monitors)): `guestCreate` takes the process that
pays, and the handles it returns can be sent on. A monitor taken over by its guest can then create no
other.

The other registers are read and written apart, by `vcpuReadState` and `vcpuWriteState`, while the
processor is not running. One thread at a time has a processor's state, and another that asks for it
is told `kBusy`.

A monitor moves a processor to another guest, or saves it to start later, by reading each kind of
state and writing it back: the system state first, then the general and vector state, and the
interrupt state (`VcpuInterruptState`) last. The interrupt state is what the kernel keeps of the
processor's interrupt controller ([Interrupts](#interrupts)), whether the processor is halted, and on
x86_64 an interrupt or exception it is in the middle of delivering. Its timer is kept against the
time stamp counter or virtual counter that the system state sets, and a general state write ends a
halt. On aarch64 the list registers and active priorities are as the processor holds them, so they
move only to a processor with as many.

## Memory

A guest's physical memory is an `AddressSpace` of its own (`AddressSpace::createGuest`) whose tables
the processor walks a second time, after the guest's own. `guestCreate` returns its one reservation,
which covers every address from zero, and the monitor maps pagesets into it with `vmarMap` at any
time. Nothing needs to be pinned or present: an access to a page that is not there leaves the guest
and is resolved as a program's page fault is, so a guest's memory is paged in from a file and shared
like any other, and compressed once the guest has stopped running
([compression.md](memory/compression.md#guests)). Where nothing is mapped, or the mapping forbids
the access, the monitor is told. That is how it sees a device.

What differs from a program's address space:

- Every address is named. A requested start of zero is address zero.
- Pagesets are all it takes. `vmarAlloc` and image mappings are `kInvalid`.
- Mapping memory executable does not need the pageset's `kExecute`, since no program of this system
  can run the page.
- Its pages are the pageset payer's, as anywhere. Its tables are kernel bytes of the process
  that pays for the guest ([memory.md](memory/memory.md#kernel-memory-charges)), and an access that
  finds that process over its kernel limit fails with `kNoMemory`.
- A guest's access that finds its monitor over its page limit ends the monitor, as the monitor's own
  would, if the monitor pays for the guest.

A translation the kernel takes back is gone from every processor before the call that took it
returns. `Svm::run` and `Vmx::run` name the guest's tables in the processor's control block and then
read how often their translations have been invalidated; an invalidation is counted first and then
looks for processors using the tables. So either the processor is seen and interrupted, which makes
it leave the guest, or it sees the count. On AMD's processors a changed count gives the guest a new
address space identifier (ASID), under which nothing is cached. ASIDs are each processor's own, given
out in order; when they run out the processor flushes them all and starts again. On Intel's a
changed count, or a guest processor that last ran on another processor, drops what the processor
cached of the guest's memory with `invept`.

AMD's nested tables have the format of the processor's own, which is why the kernel's page table code
serves both. Intel's extended page tables share the intermediate entries' format and a leaf's frame,
and a leaf's permissions and memory type differ. aarch64's stage 2 tables differ only in a leaf's
attributes and permissions. On both the same code writes a guest's leaves (`Pte::eptPage` in
[x86_64's pte.h](arch/x86_64/include/arch/pte.h), `Pte::guestPage` in
[aarch64's](arch/aarch64/include/arch/pte.h)).

### Large pages

A guest's memory is mapped in 2 MB pages, *blocks*, where it can be
([guest_blocks.h](include/kernel/guest_blocks.h)). The processor walks up to four of the guest's own
tables to translate one of its addresses, and the kernel's for each of those and for the page, so a
translation costs far more than a program's, and one that covers 2 MB is needed far less often. One
access also takes the place of up to 512 that leave the guest for a page that is not there.

A block is one entry in the tables, so its 2 MB have to be contiguous in physical memory, and that is
settled as they are produced. A pageset that a guest maps with its addresses and the pageset's offsets
aligned alike (`Pageset::preferBlocks`) produces 2 MB at a time, the first time anything touches any
of it: the guest, or its monitor, whose own mapping still has an entry for each page. It produces one
page at a time, as any pageset does, where no 2 MB of memory is free and contiguous, and while
[memory pressure](memory/memory.md#volatile-memory-and-pressure) is not normal, when what a guest
never uses of a block would cost too much. A pageset whose pages were there before, such as a GPU's
buffer, is mapped in blocks as far as its pages are contiguous and aligned.

Pages stay the unit of everything else. Compressing, discarding or revoking one page of a block, or
unmapping or protecting it, takes the whole entry away. The rest of its pages are still there, and are
mapped again as the guest touches them: as a block if all of it is present and contiguous, and one by
one if not. Splitting the entry instead would need memory for a table, which taking a page back for
want of memory must not. A block that has lost a page becomes one again only when all of it has been
given up, as Linux gives it up: its free page reporting names free memory in blocks of 2 MB or more.

Blocks are not used:

- For a file's pages, which its pager supplies and is asked to write one by one.
- For write-combining memory on AMD's processors, whose large entries keep that type in another bit.
- On an Intel processor that raises a machine check when the size of a page it runs code from
  changes, which a guest could arrange to stop the machine. Those that do not say they are free of it
  (`PSCHANGE_MC_NO` in `IA32_ARCH_CAPABILITIES`) are taken not to be.
- With `guestlarge=0` on the [boot command line](../library/commandline.md).

There are no 1 GB pages: the allocator's largest block is 4 MB. Nothing gathers scattered pages into a
block.

On x86_64 under KVM on a Core i9-9980XE, with QEMU 11.0.3 (`tools/run.py test x86_64 --headless
--tests guests,linux --memory 4G`, with and without `--command-line guestlarge=0`, December 20, 2026):

| | 4 KB pages | Blocks |
|---|---|---|
| First use of memory, for each MB | 844 µs | 97 to 112 µs |
| A read anywhere in 256 MB | 104 ns | 88 to 90 ns |
| Linux's start | 298 and 316 ms | 225 and 251 ms |
| Memory the suite's nine Linux guests held as they ended, together | 1263 MB | 1316 MB |

Blocks save more of a read where the machine is not itself a guest, as the host under this one
translates every address once more.

## Interrupts

On x86_64, each guest processor has a local APIC in x2APIC mode
([guest_apic.h](arch/x86_64/include/arch/guest_apic.h)), whose registers the guest reaches as
model-specific registers, so using it needs no instruction decoded. The kernel keeps it, because
interrupts between processors and the timer are too frequent to go through the monitor. A monitor
that emulates a whole PC [keeps it itself](#a-monitor-that-keeps-the-controller) instead.

- `vcpuInterrupt` raises an interrupt from any thread, as a device's message does.
- A guest's ordinary interrupts to its own processors are delivered by the kernel, as a command for
  one, or [a call for several](#the-paravirtual-interface). Any other command, such as the pair that
  starts a processor, returns to the monitor as `kInterruptCommand`.
- A guest cannot move its controller, turn it off through its base register, or take it out of x2APIC
  mode. There is no memory-mapped one at `0xfee00000`.

The kernel's controller has no level-triggered interrupts, non-maskable interrupts or I/O APIC.

Unless [the processor does it](#delivery-by-the-processor), an interrupt is injected as the guest is
entered if the guest would take it then. If its interrupts are off, or its task priority holds the
vector back, the processor is asked to leave the guest as soon as that changes.

A halted guest with its interrupts on blocks inside `vcpuRun`, as any thread does, until an
interrupt, its timer or a kick. Nothing polls. With its interrupts off nothing the kernel knows of
would wake it, and the monitor is told.

`vcpuKick` makes `vcpuRun` return, for a monitor that wants the processor for something else. One that
comes while the processor is not running ends its next run. Signals, ending the process, and anything
else that stops a thread on its way back to user mode end a run the same way.

### A monitor that keeps the controller

A guest created with `kGuestMonitorInterrupts` has no interrupt controller or timer of the kernel's.
That is for a monitor such as QEMU, which emulates a PC with everything its firmware and any
operating system expect: a local APIC reached through memory, level-triggered interrupts, an 8259,
non-maskable interrupts. x86_64 only, and every processor of the guest is so.

- The controller's registers are the monitor's, as any the kernel does not keep, and so are the
  addresses from `0xfee00000`, where nothing is mapped.
- A halt returns to the monitor, whether or not interrupts are on.
- The monitor delivers an interrupt with the next `vcpuRun`, by any vector (`kVcpuInterrupt`), or a
  non-maskable one (`kVcpuNonMaskable`). The guest has to be able to take it, which the last exit
  said (`accepts`), and otherwise the run is refused.
- Where it cannot, the monitor asks to be told when it can (`kVcpuInterruptWindow` and
  `kVcpuNonMaskableWindow`). The run then ends with `kInterruptWindow` between two of the guest's
  instructions.
- The guest changes its task priority through `cr8` without an exit. The monitor finds it in each
  exit and can set it, and `windowPriority` has the window open only once the priority is low enough
  for the interrupt that waits. Windows changes the priority all the time.
- `vcpuInterrupt` is refused, and so are the paravirtual interface's calls and end of interrupt byte.
  Stolen time is not.

A second non-maskable interrupt is held back until the `iret` that ends the first. Intel's
processors keep track of that. On AMD's the kernel intercepts the `iret`, and the next is let in
once the guest is past it, so its window can open late in a guest with interrupts off that never
leaves.

### Delivery by the processor

Interrupts cost a guest mostly the exits they take: one for a processor that runs to be told of an
interrupt, one when the guest can take an interrupt it could not before, and one to end it. Intel's
processors with APICv and posted interrupts need none of the three, and the kernel uses them where
all of it is there (`canDeliverInterrupts` in [vmx.cpp](arch/x86_64/vmx.cpp)):

- While the guest runs, the processor keeps the part of its interrupt controller that chooses and
  ends interrupts: those raised, those in service and the task priority. They are in a page that
  `GuestApic::lend` fills in before each entry and `takeBack` reads after each exit, so that
  everything else here, such as a halt or a saved state, finds the controller as it always is. The
  guest reads those registers, sets its task priority, ends an interrupt and interrupts itself
  without an exit.
- An interrupt from another thread or processor is posted (`PostedInterrupts` in
  [guest_cpu.h](arch/x86_64/include/arch/guest_cpu.h)): its bit is set, and if the guest runs, its
  processor is sent `kGuestVector`. That processor takes every interrupt posted and goes on with the
  guest. Posting comes before the look at whether the guest runs, and entering it says that it runs
  before it looks at what is posted, so one of the two always sees the other. Whoever posts sends the
  vector only if nobody has since the processor last looked.
- Posting needs the exit for a host's interrupt to take it from the host's controller. The kernel
  then runs the interrupt's handler where it would have turned interrupts on (`allowInterrupts`).

An interrupt a guest sends to another of its processors still leaves the guest, as does setting the
timer and the timer's expiry. Newer Intel processors can send the first with no exit (IPI
virtualization), which the kernel does not use.

On x86_64 under KVM on a Core i9-9980XE, with QEMU 11.0.3 (`tools/run.py test x86_64 --headless
--tests guests`, with and without `--command-line guestapic=0`, December 20, 2026):

| | By the kernel | By the processor |
|---|---|---|
| An interrupt a guest's processor sends itself | 29.7 to 31.4 µs | 0.3 µs |
| An interrupt to another that runs, and one back | 70.3 to 72.9 µs | 21.1 to 21.9 µs |
| An exit to the monitor and back | 16.0 to 16.2 µs | 17.2 to 18.5 µs |

The ranges are of three runs and of four. An exit costs far more there than where the machine is not itself a
guest, and so does what delivery saves of them and what it adds to each.

The kernel delivers interrupts itself:

- On AMD's processors. Their counterpart, AVIC, works on a controller reached through memory until
  x2AVIC, which came with Zen 4, and a guest here has only the x2APIC's registers. The end of an
  interrupt takes no exit without it ([the paravirtual interface](#the-paravirtual-interface)).
- On an Intel processor that lacks any of it, and with `guestapic=0` on the
  [boot command line](../library/commandline.md).

aarch64's processors deliver and end interrupts themselves from the list registers
([Interrupts](#interrupts-1)). Telling a processor that runs of a new one takes an exit, which only a
GICv4 could save.

## Time

On x86_64, a guest's time stamp counter starts from zero when its processor is created. It runs at the
rate of the machine's, and the guest can set it. It is kept as an offset from a count of the host's
that carries on over a suspend to RAM ([suspend.md](suspend.md)), so a guest sees the time that
passed, not a counter that restarted.

`vcpuReadState` gives the counter and the offset, and `vcpuWriteState` sets the offset. A monitor
gives every processor the first's, and they read the same time, however long each call takes.

The local APIC's timer counts at 1 GHz before the guest's divisor, or fires at a value of the time
stamp counter. While the guest runs, the processor's own timer is set for it; while it is halted, the
thread's wait has a timeout, with the slack any thread's has ([time.md](time.md)). A periodic timer
runs at 100 µs or longer, whatever period the guest asks for, and one that falls behind skips the
expiries it missed.

## The paravirtual interface

A guest that knows it is one can be told what a processor of its own could not say, and asked for
less. The monitor says what the kernel shares with each processor through `vcpuWriteState`'s
`kParavirtual` (`VcpuParavirtualState` in [guest.h](../common-include/base/system/guest.h)), in the
form the architecture defines: KVM's on x86_64, and on aarch64 Arm's stolen time, which is all there
is there. The records are in the monitor's memory, which it shares with the guest.

**Stolen time** is how long the processor's thread has waited for a host processor while it had the
guest to run, which Linux leaves out of the time it gives its tasks. The scheduler counts each
thread's waits, from when it is queued to run until it runs (`Thread::delayMicroseconds`). Before
each entry in which the wait has grown, the kernel writes the time. It starts from what the record
holds, so a saved guest's goes on from where it was. A wait in a halt, with nothing to run, is not
counted.

**A processor that has lost the host's** is marked in KVM's record, as the scheduler switches away
from its thread (`unloadGuest`) between two of the guest's instructions. Another of the guest's
processors that changes page tables then asks in the record for the translations to be dropped, in
place of an interrupt and a wait for a processor that is not running. They are, before it next runs.
One that loses the host's processor in the middle of an instruction the kernel or the monitor
completes is not marked, since an address translated for it may still be used.

**The end of an interrupt** is a byte the kernel sets as it enters the guest with one interrupt in
service and none waiting. The guest clears it in place of writing its interrupt controller's
register, which would leave the guest. The kernel takes the byte back at each exit. It sets none where
[the processor delivers interrupts](#delivery-by-the-processor), since the register is no exit there.

The scheduler's mark and this byte are written with interrupts off, through the kernel's mapping of
the page (`monitorByte` in [paging.cpp](arch/x86_64/paging.cpp)). Where the page is not there, the
processor is not marked, and the guest ends its interrupt by the register.

**One call interrupts several processors** (`KVM_HC_SEND_IPI`, with `kVcpuCalls`), where the
interrupt controller takes a command, and so an exit, for each. Any other call is refused as KVM
refuses one it does not know.

**A processor that spins** gives way to whatever thread waits for the host's processor, if any does.
Often that is another of the guest's processors, which has what this one waits for: Linux wakes a
task on another processor with a lock held, and the host may run that processor at once in place of
the one with the lock. The processor counts `pause` instructions that come close together, and
leaves the guest after too many (pause filtering on AMD's processors, pause-loop exiting on Intel's,
which is for the guest's kernel alone). QEMU's emulator does neither. The guest is not asked about
this.

What KVM has and this does not:

- Its clock, since Linux uses the time stamp counter ([Time](#time)).
- Waking a processor halted for a lock (`KVM_HC_KICK_CPU`), and giving way to one that has lost the
  host's (`KVM_HC_SCHED_YIELD`). Under QEMU, with four guest processors on one of the host's and
  spinning made to give way, neither changed how fast Linux woke tasks, took a contended lock or
  changed page tables. The first also makes Linux release every lock with a slower instruction.
- Page faults that the guest is told of, so that it can run something else meanwhile.

## The switch

On AMD's processors, `svmSwitch` ([svm.S](arch/x86_64/svm.S)) runs with all interrupts held off by
`clgi`, non-maskable ones included, and the guest with them on: one for the host ends the guest's
turn and is taken as soon as the host's registers are back. On Intel's, `vmxSwitch`
([vmx.S](arch/x86_64/vmx.S)) runs with interrupts off and the guest with its own: one for the host
ends the guest's turn and waits until the kernel turns interrupts on, or until it would have where
[the processor delivers interrupts](#delivery-by-the-processor), and a non-maskable one is passed to
the host's handler at once. The host takes a machine check raised in a guest as its own.

Two of a guest's exceptions leave it and are given back: the debug exception and the alignment check.
Delivering either can raise it again, and a guest can arrange for that never to end. The processor
takes no interrupt meanwhile, so the guest would hold it for good.

The guest's x87, SSE and AVX registers are loaded at every entry. No other extended state is switched,
so a monitor must not offer a guest a feature that adds some, such as protection keys. `cpuid` always
returns to the monitor, which decides what the guest is told it has.

The guest reaches a few model-specific registers without leaving: those the switch loads, for system
calls and the segment bases, and those of the interrupt controller that
[the processor keeps](#delivery-by-the-processor). The kernel keeps its page attribute table, `EFER`,
time stamp counter and APIC, and on Intel's processors `CSTAR`, and every other returns to the
monitor. Every port does. The debug registers are switched only for a guest that uses them.

Nothing is done against side channels between a guest and the host, or between guests.

A processor that refuses to enter a guest, because its registers do not fit together, ends the run
with `kInvalidState`, and a triple fault ends it with `kShutdown`. Either way the guest's processor is
put back as after a reset. SVM does not say what it leaves in the control block after a refusal: QEMU
leaves some of the host's registers and drops the setting that lets a host interrupt end the turn of a
guest that has its own off, which the reset puts back.

The processor can be told which parts of a guest's control block have not changed since it last ran
it. The kernel does not say: QEMU ignores it, so a mistake would show only on a real machine.

## Intel

Intel's VMX ([vmx.h](arch/x86_64/include/arch/vmx.h), [vmx.cpp](arch/x86_64/vmx.cpp)) runs the
same guests behind the same calls. The loop in [guest.cpp](arch/x86_64/guest.cpp) runs either
extension's class, and each turns its exits into the same few kinds (`GuestExit` in
[guest_cpu.h](arch/x86_64/include/arch/guest_cpu.h)). What differs:

- A processor enters VMX operation the first time it runs a guest, and leaves it before a suspend.
  At boot each enters and leaves it once, to know that it can.
- A guest processor's control structure is loaded on one processor at most, as VMX requires. It
  stays loaded between runs. A processor clears the one it holds when it switches threads, and a
  thread on another processor that reads or writes the guest processor's state has it cleared first
  with an interrupt.
- An exit leaves the descriptor tables' limits at their largest and the task register's short of the
  I/O permission bitmap. The tables are loaded again after every exit, and the task register when
  the process holds ports (`reloadTaskRegister` in [descriptor.cpp](arch/x86_64/descriptor.cpp)).
- The processor keeps the task priority in memory, where `cr8` reaches it. Where it does not
  [deliver interrupts](#delivery-by-the-processor), the guest leaves once the priority falls below
  the class of an interrupt that waits for it.
- `cr0`'s cache disable and not-write-through bits read as the guest wrote them but stay clear
  while it runs: the host's memory types decide how its memory is cached. The guest may not set
  `cr4`'s VMX or SMX bit.
- `invpcid` runs in the guest where the processor has it, as it always does on AMD's processors.
- A memory access gives the monitor no instruction bytes (`instructionLength` is zero), and it reads
  the instruction itself.
- A task switch through a task gate or to a TSS is refused: the run ends with `kInvalidState`, as for
  a guest whose registers do not fit together.
- With 32-bit PAE paging the processor holds the four page directory pointers, which it read as the
  guest loaded `cr3`. They are part of the system state (`pageDirectoryPointers`), and a monitor that
  makes up a state with such paging on gives them. AMD's processors read memory instead.
- An exit the kernel does not expect, or a refusal it does not take, is reported in the log, at most
  16 times after boot, and ends the run with `kInvalidState`.

QEMU's emulator has no VMX, so `guests` and `linux` test this only on a real Intel processor
([Testing](#testing)).

## aarch64

The kernel runs at EL1 whether or not it was entered at EL2. When it was, it leaves a small part at
EL2 ([hyp.S](arch/aarch64/hyp.S), [hyp.h](arch/aarch64/include/arch/hyp.h)) that it calls with
`hvc`: the switch between itself and a guest, and TLB maintenance under a guest's VMID, which only
EL2 may do. That part has an identity map of memory and a page of its own on each processor, and
names everything by its physical address. This is the arrangement Linux calls nVHE, and the only one
HVF allows, which gives its guests no VHE. With EL2 present the kernel's timer is the physical one,
and guests have the virtual one.

Apple's processors outside a virtual machine have VHE and cannot turn it off: `HCR_EL2.E2H` reads
back set whatever is written. hyp.S does not support that, so on such a processor
[start.S](arch/aarch64/start.S) leaves only its stub at EL2, and there are no guests. It lets EL1 and EL0
use pointer authentication first, since a trap would have nothing to take it.

The stub has one use there. The fast cores of an M1 Pro prefetch nothing from memory for EL1 or EL0
unless stage 2 translation is on, and then read it at a fifth of the speed. The efficient cores
prefetch either way. So the first processor builds stage 2 tables that map every address to itself, in
32 MB blocks, and each fast core turns them on through the stub as it starts (`initializeIdentity` in
[hyp.cpp](arch/aarch64/hyp.cpp)). The kernel's log says `Stage 2: on for the fast cores`. An address the
TLB does not hold then takes longer to find. On a 16-inch MacBook Pro with an M1 Pro, a production build
on 2027-01-01, one run of each:

| | Stage 2 off | On for the fast cores |
|---|---|---|
| `memcpy` of 16 MB (`memspeed 40`) | 9.7 GB/s | 25.9 GB/s |
| `memcmp` of 16 MB (`memspeed 40`) | 2.2 GB/s | 24.7 GB/s |
| Reading the GPU's memory (`vkspeed 200`) | 5.2 GB/s | 25.5 GB/s |
| A read at an unpredictable address in 512 MB (`memspeed latency 40`) | 140 ns | 167 ns |
| Starting `toybox true` 200 times | 686 ms | 702 ms |

### Memory

A guest's addresses have 39 bits or the processor's physical address width, whichever is less. EL2
starts its walk at the table below the root's first entry, which stays for as long as the guest
does. Each guest has a VMID, given when it first runs and taken back when it is destroyed, once
every processor has dropped what it cached under it. Taking a page back invalidates it by address
through EL2, and with it everything the guest's own translation cached, since which of the guest's
addresses led to the page is not known.

A guest reads its memory uncached until it turns its translation on. A page whose contents the
kernel wrote, or the monitor wrote before the guest first used it, is therefore cleaned to memory
before it is mapped, and an executable one is cleared from the instruction caches.

### Exits

What returns to the monitor:

- `kMemoryAccess`: an access where nothing is mapped, or that the mapping forbids. For most loads
  and stores the processor describes the access, and `size`, `target` and `nextInstruction` say
  what it was; for the rest, such as a pair, the monitor decodes the instruction. A cache
  maintenance instruction that stage 2 stops is skipped: one at a device, at a page the guest has
  not used, or at one it may only read, such as an invalidation of the system image.
- `kReadRegister` and `kWriteRegister`: a system register the guest may not use directly, named by
  its encoding. These are the performance monitors, the debug registers, `ACTLR_EL1`, the
  implementation's own registers, LORegions, the RAS error records, and the physical timer.
- `kHypervisorCall`: `hvc`, as PSCI is called. Its arguments are in the guest's registers.

The kernel finishes the rest itself. `wfi` blocks inside `vcpuRun` until an interrupt the guest would
take, whatever it has masked, so there is no `kHalted`. `smc`, and instructions for features the
switch does not save, such as SVE, SME, the activity monitors and trace, raise an undefined
instruction in the guest. So does a pointer authentication instruction on a processor without it.
Set/way cache maintenance is skipped: the caches it would clean are coherent with everything the
guest reaches.

The guest reads the processor's ID registers as they are. A processor with a feature the switch
neither saves nor traps would show it to a guest that could not use it; the Apple M4 has none.

A monitor's exception is taken at EL1 as a synchronous one, with the class and syndrome the monitor
gives. An undefined instruction is class 0 with no syndrome.

### Interrupts

The GIC's CPU interface is the guest's own through the processor's virtual interface, which the
kernel fills from a list of pending interrupts. Each processor's redistributor is the kernel's, at
the address `VcpuSystemState::redistributors` gives, 128 KB for each processor: it keeps the
processor's own interrupts, the 16 software ones and the 16 private ones. The distributor is the
monitor's, which delivers a shared interrupt with `vcpuInterrupt`, giving its priority. A software
interrupt from `ICC_SGI1R_EL1` goes to the processors it names in the same guest.

The guest's virtual timer, interrupt 27, is a level. It stays in a list register until the guest
has handled it, and the guest then leaves to have the timer looked at again. While it runs, the
timer firing brings the guest out to be given the interrupt. While it waits in `wfi`, its thread
waits with a timeout for the timer.

### Time

The virtual counter starts from zero when the processor is created, and `vcpuWriteState` sets its
offset from the machine's, as [on x86_64](#time). It runs at the rate of the machine's counter. The
physical counter can be read, and the physical timer returns to the monitor.

### The switch

`hypRun` saves the kernel's EL1 registers, its floating point registers and pointer authentication
keys, and loads the guest's; `guestExit` does the reverse. The guest's keys are in
`VcpuSystemState`. A processor that last ran another guest
processor under the same VMID first drops what that one cached. Interrupts are masked at EL1 around
the call, and an interrupt for the host ends the guest's turn and is taken once the kernel is back.

## Testing

The suite's `guests` starts `GuestTest`, which runs guests that `vms.guests` creates for it. Its
guests compute, take timer interrupts running and halted, read and write a device, use ports on
x86_64 and system registers on aarch64, interrupt each other, and have memory taken away while they
use it, and single pages of [2 MB ones](#large-pages) emptied, taken away and made read-only. On
x86_64 one finds in its interrupt controller what it should as its task priority holds an interrupt
back, one is run by a monitor that [keeps the controller](#a-monitor-that-keeps-the-controller), and
one starts at the reset vector as firmware does. On aarch64 they also clean and invalidate the caches of a page they may only read. It checks
the state a monitor reads and writes, moves a halted processor with an interrupt raised and its
timer counting to a copy of its guest, and measures an exit to the monitor and back, and prints it.
On x86_64 it measures the first use of memory, reads all over it and interrupts as well, and checks what a guest is [told and asked](#the-paravirtual-interface): that a
processor is marked as it loses the host's, that its stolen time goes on from what it was, that it
ends interrupts in memory only where it may, and what the call answers and interrupts. QEMU drops a
guest's translations at every entry, so that the kernel does when asked shows only on a real
machine. The suite's `linux` checks that Linux sees stolen time
([services/vms.md](../services/vms.md#testing)). On a machine that cannot run guests it checks only
that `guestCreate` says so.

```bash
tools/run.py test <arch> --headless --tests guests
```

`guests` runs with every processor, and a whole run includes it, on these machines:

- On aarch64, where QEMU gives the machine EL2: under TCG, and under HVF on an M3 or later with macOS
  15 or later, where it is nested in Apple's hypervisor ([meson.build](../meson.build)). On an M4 Mac
  mini with QEMU 11.1.4, an exit to the monitor and back took 23 µs (December 11, 2026).
- On x86_64 under KVM, where the host nests guests (`/sys/module/kvm_intel/parameters/nested`, or
  `kvm_amd`'s). The machine then has the processor's own VMX or SVM, so an Intel PC tests the Intel
  back end and an AMD one the AMD back end. Where the processor
  [delivers interrupts](#delivery-by-the-processor), for which KVM has to
  (`/sys/module/kvm_intel/parameters/enable_apicv`), `--command-line guestapic=0` tests the kernel's
  delivery. On a Core i9-9980XE with Linux 7.3 and QEMU 11.0.3, an
  exit to the monitor and back took 16 µs (December 17, 2026).

On x86_64 under TCG, `guests` needs one processor, and the suite skips it with more. In QEMU 11.1.4
any processor that loads x87 state rewrites processor 0's internal flags without a lock
(`cpu_clear_ignne`, from `cpu_set_fpus`). Those flags say whether a guest is running and whether its
memory is translated twice, so with other processors running, a guest on processor 0 goes wrong at
random and can take the kernel with it. `-accel tcg,thread=single` avoids it too, but is too slow
for the kernel's own scheduling tests at boot. What needs a second processor, a kick or a change of
memory that interrupts a running guest, is therefore not tested on x86_64 under TCG.

The PC TCG emulates is an AMD model with SVM ([meson.build](../meson.build)), which TCG emulates without some of
what real processors have: the length of an instruction that exits, the bytes of one that faults, and
flushing one ASID. The kernel needs none of them. TCG has no VMX, so the Intel back end runs only
under KVM on an Intel PC or on a real machine.

TCG does not hold a guest in. In 11.1.4 a guest that sets the upper half of rcx reads and writes the
host's model-specific registers, its interrupt controller's among them, since QEMU looks in the wrong
place for whether the guest may (`cpu_svm_check_intercept_param`). A processor ignores that half.
`guests` checks so under KVM and on a real machine.

It also ends, with a failed assertion, when a guest writes a value to `cr8` that lets an interrupt
through which the priority held back, since it raises that without its lock (`helper_write_crN`, seen
in 11.0.3). `guests` lowers the priority by the interrupt controller's register there.

Nor does it hold any program in. In 11.1.4 an x87 instruction that stores ten bytes or more (`fstp`
of an 80-bit value, `fnstenv`, `fnsave`) with its first part across the end of a page writes the
rest to the physical page that follows (`access_ptr`), whoever has that, in place of the page mapped
next. From a guest or a program of the host's, that can be the kernel's memory. A store to an
aligned address does not cross.

x86_64's interrupt controller touches no hardware, and is tested on the build machine as well: its
priorities and timer, what it lends a processor that delivers interrupts, and then registers written
at random ([guest_apic_test.cpp](arch/x86_64/guest_apic_test.cpp)).

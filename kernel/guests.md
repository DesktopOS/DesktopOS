# Guests

The kernel can run a virtual machine: a *guest*, whose processors a program runs a turn at a time.
That program is its *monitor*. The kernel runs the guest's instructions on the processor, fills in
its memory, and keeps each of its processors' local interrupt controller and timer. Everything else
a guest does returns to the monitor, which is where devices are: the kernel emulates none and
decodes no instruction. The [Machines service](../services/machines.md)'s monitor runs Linux this
way, and `GuestTest` ([apps/guesttest](../apps/guesttest/guesttest.cpp)), in the test media, tests
the calls.

The calls are in [guest.h](../common-include/base/system/guest.h), which says what each takes and
refuses. `guestCreate` needs `SystemRights::kMachines`, which a system manifest grants with
`"system": ["machines"]`.

## Where it runs

x86_64 with AMD's SVM and nested paging. Each processor says whether it can as it starts
(`Svm::initializeProcessor` in [svm.cpp](arch/x86_64/svm.cpp)), and one that cannot, or a 65th
processor, turns guests off for the machine: `guestCreate` is then `kNoCall`. The boot log has a
line starting `Guests:` that gives the number of address space identifiers, or says `off` and why.
Firmware can turn SVM off, which no operating system can undo; the line then says so.

Intel's VMX and aarch64's EL2 are not supported, and `guestCreate` is `kNoCall` on both.

## Objects

A `Guest` ([guest.h](include/kernel/guest.h)) is its memory and up to `kGuestMostVcpus` processors.
A `Vcpu` is one processor, and belongs to the thread that created it: only that thread runs it, so
there is one thread for each, and the scheduler treats them as it does any other. A processor holds
its guest, and the guest only finds its processors, so closing a processor's handle removes it.

`vcpuRun` runs the guest until something needs the monitor, then fills in a `VcpuExit` with the
reason and the general registers. The monitor changes the registers in place, or asks for an
exception, and passes the record back. An instruction the monitor has to finish, such as a read of a
device, has not run when the call returns: the monitor puts the result in the registers and moves
`rip` past it. `nextInstruction` is where that is, except for a memory access, whose instruction the
monitor has to decode.

An instruction that only says something, `hlt` or a write of the interrupt command register, is
finished before the call returns.

A service can create a guest for a monitor that has no right to: `guestCreate` takes the process that
pays, and the handles it returns can be sent on. A monitor taken over by its guest can then create no
other.

The other registers are read and written apart, by `vcpuReadState` and `vcpuWriteState`, while the
processor is not running. One thread at a time has a processor's state, and another that asks for it
is told `kBusy`.

## Memory

A guest's physical memory is an `AddressSpace` of its own (`AddressSpace::createGuest`) whose tables
the processor walks a second time, after the guest's own. `guestCreate` returns its one reservation,
which covers every address from zero, and the monitor maps pagesets into it with `vmarMap` at any
time. Nothing needs to be pinned or present: an access to a page that is not there leaves the guest
and is resolved as a program's page fault is, so a guest's memory is compressed, paged in from a
file and shared like any other. Where nothing is mapped, or the mapping forbids the access, the
monitor is told. That is how it sees a device.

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
returns. `Svm::run` names the guest's tables in the processor's control block and then reads how
often their translations have been invalidated; an invalidation is counted first and then looks for
processors using the tables. So either the processor is seen and interrupted, which makes it leave
the guest, or it sees the count. A changed count gives the guest a new address space identifier
(ASID), under which nothing is cached. ASIDs are each processor's own, given out in order; when they
run out the processor flushes them all and starts again.

AMD's nested tables have the format of the processor's own, which is why the kernel's page table code
serves both. Intel's and aarch64's do not.

## Interrupts

Each guest processor has a local APIC in x2APIC mode
([guest_apic.h](arch/x86_64/include/arch/guest_apic.h)), whose registers the guest reaches as
model-specific registers, so using it needs no instruction decoded. The kernel keeps it, because interrupts between processors and the timer are too frequent to
go through the monitor.

- `vcpuInterrupt` raises an interrupt from any thread, as a device's message does.
- A guest's ordinary interrupts to its own processors are delivered by the kernel. Any other command,
  such as the pair that starts a processor, returns to the monitor as `kInterruptCommand`.
- A guest cannot move its controller, turn it off through its base register, or take it out of x2APIC
  mode. There is no memory-mapped one at `0xfee00000`.

There are no level-triggered interrupts, non-maskable interrupts or I/O APIC, and the controller's
state cannot be read or written by the monitor.

An interrupt is injected as the guest is entered if the guest would take it then. If its interrupts
are off, or its task priority holds the vector back, the processor is asked to leave the guest as
soon as that changes.

A halted guest with its interrupts on blocks inside `vcpuRun`, as any thread does, until an
interrupt, its timer or a kick. Nothing polls. With its interrupts off nothing the kernel knows of
would wake it, and the monitor is told.

`vcpuKick` makes `vcpuRun` return, for a monitor that wants the processor for something else. One that
comes while the processor is not running ends its next run. Signals, ending the process, and anything
else that stops a thread on its way back to user mode end a run the same way.

## Time

A guest's time stamp counter starts from zero when its processor is created, and can be set through
`vcpuWriteState` or by the guest. It runs at the rate of the machine's. It is kept against a count
that carries on over a suspend to RAM ([suspend.md](suspend.md)), so a guest sees the time that
passed, not a counter that restarted.

The local APIC's timer counts at 1 GHz before the guest's divisor, or fires at a value of the time
stamp counter. While the guest runs, the processor's own timer is set for it; while it is halted, the
thread's wait has a timeout, with the slack any thread's has ([time.md](time.md)). A periodic timer
runs at 100 µs or longer, whatever period the guest asks for, and one that falls behind skips the
expiries it missed.

## The switch

`svmSwitch` ([svm.S](arch/x86_64/svm.S)) runs with all interrupts held off by `clgi`, non-maskable ones
included, and the guest with them on: one for the host ends the guest's turn and is taken as soon as
the host's registers are back. The host takes a machine check raised in a guest as its own.

Two of a guest's exceptions leave it and are given back: the debug exception and the alignment check.
Delivering either can raise it again, and a guest can arrange for that never to end. The processor
takes no interrupt meanwhile, so the guest would hold it for good.

The guest's x87, SSE and AVX registers are loaded at every entry. No other extended state is switched,
so a monitor must not offer a guest a feature that adds some, such as protection keys. `cpuid` always
returns to the monitor, which decides what the guest is told it has.

The guest reaches a few model-specific registers without leaving: those the switch loads, for system
calls and the segment bases. The kernel keeps its page attribute table, `EFER`, time stamp counter and
APIC, and every other returns to the monitor. Every port does. The debug registers are switched only
for a guest that uses them.

Nothing is done against side channels between a guest and the host, or between guests.

A processor that refuses to enter a guest, because its registers do not fit together, does not say what
it leaves in the control block. QEMU leaves some of the host's registers and drops the setting that
lets a host interrupt end the turn of a guest that has its own off. The guest's processor is therefore
put back as after a reset, the interrupt setting included, as it is after a triple fault.

The processor can be told which parts of a guest's control block have not changed since it last ran
it. The kernel does not say: QEMU ignores it, so a mistake would show only on a real machine.

## Testing

The suite's `guests` starts `GuestTest`, which runs guests that `TestService` creates for it. Its
guests compute, take timer interrupts running and halted, read and write a device, use ports,
interrupt each other, and have memory taken away while they use it. It measures an exit to the
monitor and back, and prints it. On a machine that cannot run guests it checks only that
`guestCreate` says so.

```bash
tools/run.py test x86_64 --headless --tests guests --command-line smp=1
```

Under QEMU that needs one processor, and the suite skips `guests` with more. In QEMU 11.1.4 any
processor that loads x87 state rewrites processor 0's internal flags without a lock
(`cpu_clear_ignne`, from `cpu_set_fpus`). Those flags say whether a guest is running and whether its
memory is translated twice, so with other processors running, a guest on processor 0 goes wrong at
random and can take the kernel with it. `-accel tcg,thread=single` avoids it too, but is too slow for
the kernel's own scheduling tests at boot. What needs a second processor, a kick or a change of memory
that interrupts a running guest, is therefore tested only on a real machine.

QEMU's PC is an AMD model with SVM ([meson.build](../meson.build)), which TCG emulates without some of
what real processors have: the length of an instruction that exits, the bytes of one that faults, and
flushing one ASID. The kernel needs none of them.

QEMU does not hold a guest in. In 11.1.4 a guest that sets the upper half of rcx reads and writes the
host's model-specific registers, its interrupt controller's among them, since QEMU looks in the wrong
place for whether the guest may (`cpu_svm_check_intercept_param`). A processor ignores that half.
`guests` checks so on a real machine.

The interrupt controller touches no hardware, and is tested on the build machine as well: its
priorities and timer, and then registers written at random
([guest_apic_test.cpp](arch/x86_64/guest_apic_test.cpp)).

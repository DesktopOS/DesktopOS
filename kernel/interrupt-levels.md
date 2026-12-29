# Interrupt protection levels

A processor runs at an interrupt protection level (`Irql` in
[processor.h](include/kernel/processor.h)): `kNormal` for threads, `kDispatch` for the
scheduler, deferred procedure calls and every spinlock by default, `kDevice` and up for
device interrupts, then `kSync`, `kTimer`, `kIpi` and `kHigh`. An interrupt is taken only
above the current level, and code raises the level to keep out the interrupts whose
handlers would take a lock it holds.

## Where the level is kept

The level is a byte in the processor's control block (`ProcessorControlBlock::irql`), not
the hardware's interrupt mask. The mask matters only from `kDevice` up, and masks nothing
below it. Taking and releasing a spinlock, which moves between `kNormal` and `kDispatch`,
therefore writes memory rather than the mask. Writing the mask is slow: on the HP laptop's
Ryzen 5 PRO 3500U, 9.5% of the samples of a cold Chromium launch landed on the instruction
after a CR8 write (an x86_64 production build, `sample -t 10 -c sched,power`, 2026-11-21),
and under HVF `setIrql` was about a third of the samples of system-call-heavy benchmarks
(2026-10-30), for reasons not established.

`getIrql` reads the byte and `swapIrql` replaces it. Each is one step that neither an
interrupt nor a migration divides: on x86-64 every access is a single `gs`-relative
instruction, and aarch64, which needs two instructions to reach the control block, masks
interrupts around them.

From `kDevice` up the two architectures differ:

- x86-64 writes CR8 for every change to or from such a level.
- aarch64 writes nothing until an interrupt arrives at one. `dispatchInterrupt` then has
  the interrupt controller hold out what the level does (`InterruptController::hold`),
  takes whatever is still allowed in, and returns; what is held stays pending in the
  controller, and `swapIrql` lets it in as the level drops (`release`). The GIC holds with
  its priority mask, `ICC_PMR_EL1`. [Apple's controller](arch/aarch64/README.md#apples-interrupt-controller)
  has none, so its driver masks IRQs in the `PSTATE` the interrupted code is returned to, and
  holds what arrives as a FIQ at its source. Interrupt handlers run with both masked
  and never go below the level they interrupted, so what is held always belongs to the
  code that lowers the level.

Below `kDevice` only two interrupts remain, the scheduler's and the deferred procedure
call's, both at dispatch level. The mask cannot hold them, so software does:

- One arriving while the processor is at `kDispatch` or above marks itself in
  `ProcessorControlBlock::deferredDispatch`, ends the interrupt, and returns
  (`dpcInterrupt` and `schedulerInterrupt` in [kernel.S](arch/x86_64/kernel.S),
  `dispatchInterrupt` in [interrupt_controller.cpp](arch/aarch64/interrupt_controller.cpp)).
- A processor at `kDispatch` or above asking for either itself (`invokeScheduler`,
  `invokeDpc`) marks it the same way rather than interrupting itself.
- Whatever drops the level below `kDispatch`, `swapIrql` or the return from an interrupt,
  sends the processor what is marked as interrupts to itself
  (`deliverDeferredDispatch`), which it takes as soon as its interrupts are enabled. A
  wait that commits and then lowers its level costs one interrupt, as it did when the mask
  held the request.

Every interrupt saves the level it interrupted in its frame and puts it back on return,
which is how a context switch inside the scheduler's interrupt carries each thread's
level, and what the lockup watchdog reads. On x86-64 it puts back the mask derived from
the level too, and raising and lowering both write the level before the mask, so an
interrupt that comes between the two restores a mask that agrees with the level it saved.
On aarch64 there is nothing to put back: a thread is switched out only from below
`kDispatch`, where nothing is held.

## Before a control block

Every lock reads and writes the level in the control block, and the boot processor takes
the heap's lock to allocate its own block. So each processor's control block register (`gs`,
`TPIDR_EL1`) points at a zeroed stand-in, `EarlyControlBlock`, from its entry
([startup.S](arch/x86_64/startup.S), [start.S](arch/aarch64/start.S)) until it publishes
its own, which takes over the level and anything deferred. An x86-64 application
processor publishes its block before taking any lock and never uses the stand-in.

## Limitations

- The NMI stub saves and restores CR8 and leaves the level alone, since an NMI can arrive
  before `swapgs` with the user's `gs`. A panic's NMI snapshot reads the level from the
  control block instead.
- A migration between lowering the level and checking what is deferred leaves the
  processor it left holding its marks until it next drops below `kDispatch`, which its
  scheduler interrupt, the one that moved the thread, does on return.

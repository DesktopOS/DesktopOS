# Watchdogs

Two watchdogs keep a stuck machine from staying stuck. The lockup watchdog, in
the kernel, notices a processor that has stopped scheduling and panics, saying
which and where, and a panic [restarts the machine](#restarting-after-a-panic)
once its report is kept. The machine's hardware watchdog resets a machine that
has stopped altogether, including one whose panic could not finish. On a PC
whose memory survives the reset, the [kept log](boot.md#the-kept-log) carries
the last boot's text across it, so after it `logview -p` shows the panic or the
last lines before the hang. Where memory does not survive, a panic's
[text](#the-panics-text) still does, through firmware variables.

[`kernel/lockup.cpp`](kernel/lockup.cpp) is the lockup watchdog and
[`machine/pc/watchdog.cpp`](machine/pc/watchdog.cpp) and
[`machine/arm64/watchdog.cpp`](machine/arm64/watchdog.cpp) the machines' hardware ones.

## Processors that stop scheduling

A processor is checked only while it is doing something: while it runs a thread,
and while it runs deferred calls from its idle thread. Starting either arms a
check two seconds away, every check arms the next, and going back to idle
withdraws it. So an idle processor is never woken for this: a laptop that sleeps
between interrupts sleeps as long as it did without it. A busy processor takes
one more timer interrupt every two seconds, and an idle one running deferred
calls rewrites its timer twice.

- **A soft lockup** is a processor that keeps taking timer interrupts but never
  schedules. The check reads the level the interrupted code ran at and the time
  of the processor's last switch. Ten checks in a row at dispatch level or above,
  with no switch between them, at least eighteen seconds, are a spin at a raised
  level or a deferred call that never returns, and the check panics with the
  interrupted frame, which says where.
- **A hard lockup** is a checked processor that takes no interrupts at all: one
  spinning with interrupts masked, or at timer level or above. Its own check
  cannot run, so the others look for it. Every check also reads when each other
  checked processor last checked itself, and one silent for twenty seconds
  panics the machine. And a kernel thread at the highest priority looks at every
  processor every ten to fifteen seconds, a window so its wake can share an
  interrupt with another timer's: a checked processor whose check count and last
  switch have both stood still across two looks panics the machine from the
  thread. That finds one that stopped while every other processor was idle.

Checks are counted rather than timed, a processor only judges the others when
its own check came on time, and the thread takes two looks rather than one, so a
machine paused under a debugger or by its host, whose clock jumps when it
resumes, is not taken for a stuck one.

A panic for either names what the stuck processor was running, and asks every
other processor, by NMI, for the frame it was running; `stopOtherProcessors`
prints each, so the report shows what the stuck processor was doing, or what was
holding whatever it waited for. That is x86-64 only: aarch64 stops its other
processors with an interrupt a masked processor does not take. A processor
stalled on a device access that never completes takes no NMI either, so its
report has no frame, only the process and thread it was running, and the panic
[leaves the firmware alone](#the-panics-text).

Each kind is warned about partway to its panic, in a line through the debug port
starting `Lockup watchdog:`: a soft lockup after three checks, at least four
seconds, with where the processor was and its thread and process; a silent
processor after eight seconds, or at the thread's first look that finds it
stopped, with its process. The rest of the machine may still be running then,
so a [log kept on disk](../services/output.md#kept-logs) can hold the warning
where the panic's report is never seen (see below). The stuck processor warns
about itself from its timer interrupt, reading the names of the thread it runs
without their locks, which that level cannot take. A silent one is warned about
from a deferred call on the processor that noticed, or from the thread, since
another processor's thread and process can end while they are read; that names
its process by the ID it publishes, from the list of live processes, and the
panic repeats what the warning found.

Two gaps remain:

- **An idle processor's interrupt handler.** A processor whose idle thread was
  interrupted, and whose handler for anything but deferred calls then hung,
  counts as idle, so nothing looks at it. It is noticed when another processor
  needs it, since that one then waits on it with a check running.
- **The timer queue's next look.** One processor at a time has promised the
  machine's timer queue its next look, and only it wakes for it
  ([time.md](time.md#the-timer-queue)). A lockup there stops every timer, the
  thread's included, unless another processor is awake to look. Its own check
  still finds a soft lockup, and other busy processors a hard one, but with every
  other processor idle a hard lockup there is left to the hardware watchdog,
  whose reset the last boot's log then shows no panic for.

## A stopped user space

A machine whose programs all stop while the kernel goes on scheduling, such as
one where every service waits on one that waits on something that never comes,
trips none of this: each processor switches threads or sleeps, and the watchdog
thread runs and pets the hardware watchdog. The pointer and the keyboard stop,
nothing answers on the network, and the kept log on disk stops with the logger
that writes it, so nothing says why.

For that, a person can have the kernel watch user space. Booted with
`debughang=1`, `logview --watch [program ...]` runs each program every ten
seconds, with its output thrown away and what logview's launcher could give it
([`loader:delegate`](../library/loader.md#bounded-launches)), and then calls
`debugHang` with `kWatch`, which puts a deadline thirty seconds away. A program
that waits on a service that stopped holds the next call back, so the programs
to give are ones that ask the services that might stop, such as `gpumemory` the
compositor, `net` the network and `ps` the statistics service. When the watchdog
thread finds the deadline passed, it writes what every thread was doing
(`Process::reportThreads`, in [process.cpp](process/process.cpp)) and panics
with `User space stopped calling in`, so on a PC the report reaches the next
boot through [the panic's text](#the-panics-text). The watch ends when the
process that last called ends, as `logview --watch` does on Control-C, or with
`kUnwatch`.

The report has a line for each process, with a token for each thread in the
order the process made them, a run of equal ones written once with its count,
such as `W3x4`:

- `R` running, `Qn` ready to run for `n` seconds.
- `Wk` waiting, and `Sk` suspended, with `k` the kernel stack it is on. A thread
  that has none to read has no number.
- `C` starting, and `E` ending.

Then each kernel stack once: the address the thread was switched out at, then
the return addresses above it, as `Kernel.dbg` names them, with the high half
the line before them gives left off to fit more in the 16 KB a panic keeps.
Then free and cached pages and the memory pressure level. A thread can start
running while its stack is read, which only makes that stack wrong. On x86-64
the panic then gives each other processor's frame and process, as a lockup's
does, which says what the threads shown running were doing. `tools/panic.py`
names the code in all of it ([layout.md](layout.md#debugging)).

## Restarting after a panic

A panic ends by restarting the machine, once it has written the
[panic record](#the-panic-record) and [its text](#the-panics-text): on the PC
through the reset port `0xcf9`, then the keyboard controller, then a triple
fault, as `machineReset` in [power.cpp](machine/pc/power.cpp) does, on the virt
board through PSCI's `SYSTEM_RESET`, and on a Mac by having its hardware watchdog
expire at once. It takes no lock to do it, since a
processor the panic stopped may hold one, so it leaves the hardware watchdog
running, which the reset stops. The next boot says that the last one panicked
and `logview -p` shows why.

`panicrestart=0` on the command line has the panic halt instead, with its
report on the screen where the display shows it, as for a debugger to look at
the machine. The hardware watchdog then resets it, where there is one.

A panic draws its report into the framebuffer firmware handed the loader
([console.cpp](kernel/console.cpp)), so it is on the screen until the restart
only while the display shows that framebuffer. A display driver that scans out
buffers of its own, as the [AMD GPU driver](../drivers/amdgpu/README.md#the-display-engine),
the Intel one and [a Mac's](../drivers/README.md#a-macs-built-in-display) do once they present, leaves the report where nothing shows
it, and the screen keeps the last frame the display was given. Before panics
restarted the machine, that hid every panic on the XPS 13 DX13260, whose
hardware watchdog does not count: the machine froze for good, with nothing on
the screen (2026-12-14).

## The hardware watchdog

The watchdog thread also pets the machine's hardware watchdog, which resets the
machine if it goes sixty seconds without. So it resets a machine whose watchdog
thread cannot run, whatever the reason, and one whose panic did not finish,
such as in firmware that never returned.

On the EliteBook 745 G6, whose memory does not survive a reset, a hang and a
panic that did not finish look the same: a frozen picture, a reset a minute
later, and a `Last reset:` that names the watchdog. The
[panic record](#the-panic-record) tells them apart, and
[the panic's text](#the-panics-text) says why it panicked.

`watchdog=` sets the timeout in seconds, and `watchdog=0` leaves it off. It is
never less than 45, longer than the thread's longest interval plus the time a
soft lockup takes to find, so that a lockup on the processor holding the timer
queue's next look, which stops the thread, is still reported before the reset.

On the PC the kernel drives it itself, rather than a driver, since it stands for
the kernel's own ability to schedule, and a driver process could go on petting a
machine whose kernel had stopped. It finds the chipset by the PCI function that
carries the timer, read before user space starts:

| Chipset | Found by | Timer |
|---|---|---|
| Intel ICH9, which is QEMU's q35 | the LPC bridge at 00:1f.0, `8086:2918` | The TCO timer, 0x60 into the ACPI I/O block. Two expiries make a reset, so each is half the timeout, in 0.6-second ticks. Its `NO_REBOOT` bit, in the chipset configuration window (RCBA), must be clear; QEMU's firmware leaves that window off, and the kernel turns it on at `0xfed1c000`, where firmware puts it on every other ICH machine |
| Intel since Cannon Lake, which is the XPS 13's | the SMBus function at 00:1f.4, one of the IDs [watchdog.cpp](machine/pc/watchdog.cpp) lists, which are Linux's `i2c-i801`'s for this kind of timer | The same TCO timer, at the ports that function's configuration space gives. `NO_REBOOT` is in the timer's own control register, and a strap or firmware can hold it set, which leaves the machine without one. See [the first expiry](#the-first-expiry) and [a timer that does not count](#a-timer-that-does-not-count) |
| AMD FCH since Zen, which is the EliteBook's | the SMBus function at 00:14.0, `1022:790b` revision `0x51` or later | The FCH watchdog, in the ACPI MMIO block at `0xfed80b00` or its own window at `0xfeb00000`, counting seconds, set to reset rather than power off. Firmware can disable it for good, which leaves the machine without one |

The boot log says which it found, and whether that timer's reset ended the last
boot. A machine with none says
`Watchdog: there is none to restart the machine, so if it hangs it stays hung.`,
after a line saying so where there is a timer and firmware keeps it from
resetting the machine.

The drivers follow Linux's `iTCO_wdt` and `sp5100_tco`. On the EliteBook 745 G6
the FCH timer starts (2026-11-02), and it reset the machine when it froze on
2026-11-18. On the XPS 13 DX13260 the kernel finds the timer of Intel's later
chipsets at port `0x400`, as Linux does, but it never counts (see below).

### A timer that does not count

A TCO timer can take its settings and leave its halt bit clear, and still never
count down. The XPS 13 DX13260's does: read every few seconds for 150 seconds
after a panic, its count stayed where the last reload put it, and its first
expiry never came (2026-12-14). So each pet of a TCO timer first reads the
count, and two pets in a row that find it within a tick of the reload, at least
two seconds after it, stop the timer and say
`Watchdog: the PCH TCO timer does not count, so if the machine hangs it stays hung.`
That comes about twenty seconds after the line that said the timer was started.
A panic still [restarts the machine](#restarting-after-a-panic); only a hang
that keeps the panic from finishing, or from coming at all, stays.

### The first expiry

The TCO timer's first expiry resets nothing. It sets a bit and counts again, and
the second expiry resets the machine if that bit is still set. Firmware can have
the first raise a system management interrupt, and on Intel's later chipsets the
kernel leaves that as it finds it, since firmware hears of other things through
the same interrupt, such as writes to its flash. What its handler does with the
expiry is firmware's: it may reset the machine then, leave the bit for the second
expiry, or clear it, after which the machine is never reset.

So where the chipset raises that interrupt (the global and TCO bits of `SMI_EN`),
each expiry is the whole timeout away: the reset comes after one timeout or two,
and never before the lockup watchdog has had its time. The boot log says
`Watchdog: firmware takes the timer's first expiry, and if it does nothing then, the restart comes after twice the time.`
Otherwise each expiry is half the timeout, as on the ICH9. Which of the three the
XPS 13's firmware does is not known, since its timer never expires.

### Stopping it

It is stopped before the machine stops on purpose, since it could otherwise
reset a machine that powered off: the kernel stops it before its own reset or
power-off, and the Acpi service asks the kernel to with
`systemPower(kStopping)` before it resets or powers off through the firmware. A
suspend stops it and sets it up again on waking, since nothing pets it meanwhile
and sleeping to RAM resets the chipset.

A Mac's is the watchdog of its chip, `apple,wdt` in the devicetree. It resets the
machine in one expiry once its counter reaches a limit, which a pet sets back to
zero. Nothing says at the next boot that it did. The virt board has none the
kernel drives.

## Why the machine last reset

Before starting the timer, the kernel prints `Last reset:` with what the hardware
or firmware recorded ([chipset.cpp](machine/pc/chipset.cpp)). That matters on a
machine whose [kept log](boot.md#the-kept-log) does not survive a reset.

- **AMD's FCH** records every cause: the power button, a thermal trip, a triple
  fault, the watchdog, a write to port `0xcf9` and others. The kernel prints each
  and clears the record, so the next boot reads only what ended this one. On the
  EliteBook 745 G6 it names a restart as the write to `0xcf9` (2026-11-02), and
  named the watchdog after the freeze of 2026-11-18.
- **Firmware** may give one reason and one source in the ACPI Platform Health
  Assessment Table (PHAT), in its reset reason record (ACPI 6.5, 5.2.31.5), with
  bytes of the vendor's own, which the kernel prints as they are:
  `Last reset: a warm reset (firmware's reason 3, source unknown, vendor data …).`
  The XPS 13 DX13260's has the record. Read from Linux three times, it gave a cold
  reset once and a warm reset twice, always from an unknown source, and the vendor
  data differed. What it says after a watchdog's reset or a held power button is
  not known.

## The panic record

On the PC each boot also says whether the last one panicked, from a record kept
in the real-time clock's alarm registers, which the clock's battery keeps
through any reset ([panic_record.cpp](machine/pc/panic_record.cpp)). Before
user space starts, the kernel prints the record the last boot left, then
replaces it with one saying this boot is running and has not panicked. A
panic, once it has stopped the other processors, replaces that with its kind
(a soft or hard lockup, a machine check, or any other) and the processor it is
about: the stuck one for a lockup, otherwise the one that panicked. So the line
after a hang reads one of:

- `Panic record: the last boot panicked, a hard lockup of processor 3.`, with
  `Panic record: a processor took no NMI, so the panic wrote no firmware variables.`
  after it where one did not stop for the panic. A processor in a loop with
  interrupts masked still takes an NMI, so that points at one stalled on the
  hardware.
- `Panic record: the last boot ended without a panic.`: the kernel never
  noticed anything, or noticed but could not finish its panic.
- `Panic record: none kept, so whether the last boot panicked is not known.`:
  the clock lost its contents, firmware rewrote the alarm, or the last boot ran
  a kernel without the record.

The record is a valid alarm time (23:50 plus the kind, and five more where a
processor did not stop, with the processor's number as the seconds), in the
clock's own BCD or binary form, since EDK2's clock driver, which QEMU's firmware
and the EliteBook's are built on, rewrites an alarm that is off and does not hold
a valid time at every boot. The alarm itself is never turned on, and a clock
whose alarm interrupt is on, or which keeps a 12-hour clock, keeps no record. The
kernel writes the clock's ports only while nothing else can: at boot before user
space, whose ACPI service's AML may use them, and in a panic once the other
processors are stopped. The ARM machines keep none.

## The panic's text

The record says that the last boot panicked, not why. Where memory survives the
reset the kept log carries the panic's report; the EliteBook 745 G6's memory
comes back unreadable, and the AMD driver's display hides what a panic draws,
so nothing else would. So on the PC a panic, once it has written the record,
also writes the end of the log, which its report ends, into firmware variables
([panic_variables.cpp](machine/pc/panic_variables.cpp)):

- **What and where.** The last 16 KB of the log, in up to sixteen non-volatile
  variables of 1 KB, `DesktopPanic00` onwards under the loader's vendor GUID.
  `00` holds the newest text, so a variable store that fills part way keeps the
  report.
- **How.** Through the [runtime services'](boot.md#runtime-services)
  `SetVariable`, as the kernel calls them at any other time, but with their address
  space loaded for good and on a 16 KB stack of its own, since the one it panicked on
  may be the stack that overflowed. Where they cannot be called, or the panic came
  during a call, it keeps no text.
- **Not with a processor that did not stop.** `SetVariable` can enter system
  management mode, whose handler may wait for every processor, and one that takes
  no NMI takes no SMI either. So where a lockup's panic asked every processor for
  its frame and one did not answer within a second, the panic writes no variables
  and restarts at once, which leaves the report to memory. A machine whose memory
  does not survive the reset then keeps only the record.
- **The next boot.** The loader reads the variables, deletes them, and hands
  the text to the kernel, which takes it as the last boot's log only where the
  kept log's pages hold none, since those hold the whole megabyte. `logview -p`
  then prints it, under a line saying where it came from. The boot log says
  which it was:
  `Panic text: the last boot's log came from the firmware variables its panic wrote: 16384 bytes.`
  or `Panic text: the last boot's panic wrote 16384 bytes to firmware variables, and memory kept the whole log.`
- **Cost.** Nothing until a panic, beyond the 17 KB of
  stack and buffer. A panic writes at most 16 KB to the variable store, which
  the next boot deletes. It writes them last, after the record and before it
  restarts the machine, so a firmware that never returns from `SetVariable`
  leaves the machine to the hardware watchdog.

On the EliteBook 745 G6 this is how the hangs in Chromium were found to be a
kernel stack overflow (2026-11-25): the variables held a double fault with the
stack pointer in the guard page below a kernel stack.

## Machine checks

A machine that stops without a panic leaves nothing in the kernel's log, but the
processor may have logged why in its machine check banks: a load that never
completed, a timeout in the data fabric, the memory controller or PCI Express.
Their registers keep what they hold across a warm reset, such as the hardware
watchdog's, though firmware may clear them. So each processor, as it starts and
as it wakes from a suspend to RAM, prints every bank that holds an error and
clears it ([machine_check.cpp](arch/x86_64/machine_check.cpp)), and the boot
after such a reset says what the hardware saw, with the bank, its status (whose
low sixteen bits are the error code and bits 16 to 21 its extended code) and the
address it holds. On AMD's scalable machine check architecture each bank also names its
unit, from its IPID as Linux's `smca_hwid_mcatypes` does, and gives its
syndrome and any deferred error. The meaning of a status is the processor's:
Linux's `drivers/edac/mce_amd.c` decodes AMD's by unit and extended code.

It then has every bank report every error it can and turns the exception on
(`CR4.MCE`). Without that, an error the hardware cannot correct shuts the
processor down instead, which stops or resets the machine with nothing said.

Every machine check exception panics: the kernel recovers from none, not even one
whose error touched only a program. Intel's processors all take the exception
together, though only some hold the error, so each records its banks, and the
first one there waits up to a tenth of a second for the others and reports for
all of them. On AMD only the processor with the error takes it. The panic's text
starts with the processor whose error is the worst, and how many took the
exception, then has a line like the boot's for each bank that holds an error, and
its frame is that processor's. This is also how the hardware can report what the
lockup watchdog cannot see into: a processor stuck on a device access takes no NMI,
but one that gives up on the access itself raises this exception, with an internal
timer error (code `0400`) on Intel.

The banks are left as they are, so where the reset that follows keeps them, as
QEMU's does, the next boot prints them again. The banks and the exception are x86-64 only.

## Testing

`tools/run.py test x86_64 --headless --lockup soft` and `--lockup hard` hang a
processor through `debugHang`, which the kernel refuses unless the boot command
line has `debughang=1`, as these runs' does, at dispatch level or with every
interrupt masked, by a deferred call queued to the
highest-numbered processor other than the caller's. Before it hangs, that
processor hands any promise of the timer queue's next look to the caller's, so
the run tests the checks rather than the gap above. The first boot must panic
and then restart the machine itself, with no report from QEMU of its watchdog.
A hard lockup's run boots with `panicrestart=0` instead, so its panic halts and
QEMU must report its watchdog resetting the machine, with `watchdog=45`. A
reset before the panic fails either. The harness then boots again with the
suite's `previous log` test, which requires the lockup's panic in what the first
boot kept, and for a soft lockup the warning before it. A silent processor's
warning is not required, since a processor that turns busy past the twenty
seconds panics before any warning. The second boot of a soft lockup must also
print the panic record the lockup left, as a `--power restart` run's second boot
must print that the first ended without a panic.

`--lockup stack` has the suite's thread overflow its own kernel stack through
`debugHang`, which recurses in the kernel until it reaches the guard page. The
first boot must panic with the double fault the kernel names as a stack overflow
([panic output](../services/output.md#logs)), and the second must find
`Kernel stack overflow:` in what the first kept.

`--lockup check` hangs nothing. The suite says it is ready, and the harness has
QEMU's monitor raise a machine check exception on processor 1 alone, as AMD's
processors do, with an uncorrected error in one of its banks. QEMU refuses unless the kernel has
turned that bank's reporting on, and resets the machine at once unless the
exception is on. The first boot must panic, and the second must find in what it
kept that the exception was processor 1's, with its bank.

A soft lockup's second boot, and a machine check's, is in the same machine, whose
memory QEMU keeps, so it must say that the panic wrote
[its text](#the-panics-text) to firmware variables and memory kept the whole log.
The hard lockup's and the stack overflow's are in a new QEMU, whose memory starts
empty as the EliteBook's comes back unreadable, so the panic's text reaches them
only through the variables, and they must say the last boot's log came from them.
A new QEMU's clock starts without the panic record, so only the soft lockup's and
the machine check's second boots check it.

In a test build, a processor that waits ten seconds for another to answer an
interprocessor interrupt panics, which comes before the twenty seconds a hard
lockup takes to find whenever a program has the hung processor sent one in that
time. The suite waits ten seconds before a hard lockup for the programs starting
to settle, which makes that less likely. A hard lockup run whose first boot panics
with `IPI wait:` has still lost that race; it says nothing about the watchdog.

On a real machine, booted with `debughang=1`, `logview --hang soft`, `hard` or
`stack` does the same as these runs' first boots, so the whole path can be
checked there: the panic, the restart, and the panic's text in `logview -p` on
the next boot. With `panicrestart=0` as well, the hardware watchdog's reset
replaces the restart. Without `debughang=1` the kernel refuses, which the
suite's `hang refused` test checks.

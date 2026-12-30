# Fuzzing and crash points

Randomized testing that looks for what the [system tests](apps/testsuite/README.md) do not: inputs
nobody wrote a test for, and the states a volume is left in when the machine stops at an arbitrary
moment. [security.md](security.md#services-acting-for-clients) requires fuzzing for every interface
a bundle can reach.

Each harness draws everything it does from one seed and prints it, so a failure is repeated by
passing the seed back. Each judges the system by what it promises rather than by an expected
transcript: a volume against what its commits and fsyncs made durable, a service by staying up and
answering. None is guided by coverage; the kernel has no coverage counters.

| Harness | Where it runs | Status |
|---|---|---|
| [desktopfs crash points](#desktopfs-crash-points) | the build machine | Built |
| [Volume mutations](#volume-mutations) | the build machine | Built |
| [Service interfaces](#service-interfaces) | the system, as a bundle | Built |
| [System calls](#system-calls) | the system, as an expendable process | Built |
| [Guests](#guests) | the system, as a monitor | Built |

## desktopfs crash points

`desktopfs-crashpoints` ([crashpoints.cpp](services/desktopfs/crashpoints.cpp)) runs desktopfs's
own format code on the build machine against a device in memory, and checks every volume a stop
could leave behind.

### How it runs

The format's sources build for the build machine as they are. What they need of the base library,
an executor that resumes coroutines, `AsyncMutex`, logging and the clock, comes from
[host.cpp](library/base-cpp/host.cpp), and the `Reader` from
[memoryreader.cpp](library/filesystem/memoryreader.cpp), which reads and writes a
[MemoryDevice](library/filesystem/memorydevice.h) in place of a block driver. That device answers
every request at once and keeps each write, flush and discard in order. Nothing suspends, so every
call into the format has finished when it returns. `DesktopFormat::onMains`, the one part of the
format that asks another service, is in [power.cpp](services/desktopfs/power.cpp), and the harness
answers it instead.

Each workload makes a fresh volume of 2048 blocks and takes a short random sequence of what programs
ask of one: making files and directories, writing, changing lengths, punching holes, writing back,
renaming over others, removing files that something may hold open and letting them go later, fsync
of files and directories, the volume-wide flush, telling the device which free blocks it need not
keep, scrubbing, and stopping with nothing committed and mounting again. The harness turns each into
format calls as [volume.cpp](library/filesystem/volume.cpp) does: `allocate` before a write,
`place`, the transfer and `wrote` a page at a time at writeback, writing back before shrinking,
`orphan` and `release` for a removed file. Its model keeps two things for every file: what the
program wrote, and what the format holds, which only writeback and length changes bring up to date.

After each call the model records what the volume may hold if it stopped once the call returned:

- a commit makes durable what the format held;
- a call that wrote a checkpoint slot committed, and published what the format held before the call
  or after it, and an fsync of a directory may have written a record before that, which holds only
  until the call returns;
- an fsync that wrote a record adds what the format holds of that file, and the names as far as
  records say them: up to the first directory made, removed or renamed since the last commit;
- an fsync that wrote nothing found the file durable already, and promises only its contents;
- any other call that flushed may have made the names durable as far as records say them;
- a stop and a mount leave one of the volumes the call before them could have, and the workload goes
  on from that one, so the stops after it cover a log that was replayed and then written on.

### Stops

A stop is a prefix of the device's record: every request before it reached the device, except that
the device may have kept any subset of the blocks written since the last flush among them, in any
order. The harness checks every prefix. Where a flush or the end follows, it also checks each set
of those blocks with one left out, `--subsets` random subsets, and one block torn after a random
number of 512-byte sectors. Discarded blocks read as a pattern.

A stop's acceptable volumes are those the last call it certainly saw return could have left, and
those of a call it may have stopped part way through. Each stop is checked four ways:

1. It mounts, and every directory lists and every file reads, through `extent`, the device and
   `checkRead`, as a page fill does. What it holds, every name and every byte, must be one of the
   acceptable volumes.
2. It mounts again with nothing committed, as a stop during the first mount's replay leaves it, and
   reads the same.
3. It commits, mounts and reads the same.
4. `DesktopFormat::repair` over a copy finds nothing to do: it falls back to no older checkpoint,
   and frees, claims, renumbers, puts back and makes holes of nothing.

### Running

`meson test -C build/aarch64 'desktopfs crash points'` runs 32 workloads of 40 steps, seeds 1 to
32. For longer runs, call it directly:

```bash
build/aarch64/services/desktopfs-crashpoints --random --workloads 1000 --operations 80
```

Workload k of a run uses seed N + k, which `--seed` gives. A failure prints its workload's seed, the
stop's number and what differs; then, for the first failure only, the workload, its calls with the
requests each made, and the format's log while checking it. `--seed S --workloads 1` repeats the
workload, `--only K` checks stop K alone and shows the format's log as it goes, `--verbose` lists
every request, and `--keep DIRECTORY` writes the first failing stop's image there, for
`tools/mkdesktopfs.py --check` or `--list`, neither of which replays the intent log.

### Sending and receiving

`--send` runs another kind of workload, which checks [streams and
replicas](services/storage.md#sending-and-receiving) instead of stops. Each takes half its steps on
a fresh volume, adds a file three tree levels deep and two small ones beside it in a directory the
workload's names never reach, keeps a snapshot, and sends it to an empty volume; then the other half,
with that file changed in its middle and shortened, a clone and an exchange, keeps a second and
sends what changed since the first. After each, the replica must mount as a replica not part way
through receiving, read as the snapshot sent did, every name with its inode, mode, time, length and
bytes, and repair over a copy of it must find nothing to do. The second stream is also received
again by the replica as a stop after each flush the receive asked for, and after every seventh of
its requests, left it, which must then read the same; and cut short at a random byte, which must be
refused and then received whole.
Streams that must be refused are: everything to a volume holding something, a snapshot a volume
has, and what changed since a snapshot a volume lacks.

`meson test -C build/aarch64 'desktopfs send and receive'` runs 64 such workloads.

### Growing

`--grow` checks a volume [growing](services/storage.md#growing) to fill a larger partition. Each
workload takes its steps on a fresh volume and commits it, and the device is then enlarged: by at
least a root area and to at most four times the volume, or, every fourth workload, to between one and
three blocks of free map, over 32,768 blocks. Its next mount must grow it to the device's size and
read as the workload left it, and every stop of that mount, taken as above, must read the same and
pass the four checks. `--keep DIRECTORY` also writes each grown volume there, for
`tools/mkdesktopfs.py --check`.

`meson test -C build/aarch64 'desktopfs growing'` runs 16 such workloads.

### Sparse files

`--sparse` checks files far longer than the volume, as a virtual machine's disk image is
([block lists in memory](services/storage.md#block-lists-in-memory)). Each workload makes two files
a terabyte long on a fresh volume and takes six phases, each ended by a commit: writing blocks far
apart, side by side, first and last, in more places than a file holds the pointers of after a
commit; punching one and a range over holes and data, then shortening the file part way into a
block it holds and lengthening it again before the commit, then writing past where it was cut;
cloning it into the other; [converting](services/storage.md#converting) the volume to a key, and
back to the clear; and punching the whole of one and shortening the other to nothing. After each
phase, and at every stop of it, taken as above and mounted with the key, both files must read as
the phase left them or as the one before did: their lengths, every block written, the blocks either
side and a few far from any. At the end, repair over a copy must find nothing to do.

`meson test -C build/aarch64 'desktopfs sparse files'` runs 16 such workloads.

### Full volumes

`--full` checks a volume with a few hundred blocks free, a different number in each workload.
Writes to a dense file and a sparse one are accepted until the volume refuses them, and written
back later, among commits, truncations and a snapshot taken and forgotten. Every write accepted
must have a block to go to, as
[Writing a file](services/storage.md#writing-a-file) promises, every commit must succeed, and the
volume must read back once mounted again. It checks no stops.

`meson test -C build/aarch64 'desktopfs full volumes'` runs 2,000 such workloads.

### What it does not cover

- **Interleaving.** A workload makes one call at a time, so the races between a commit and the
  calls running while it awaits, the cause of most desktopfs bugs
  ([services/storage.md](services/storage.md#transactions-and-free-space)), are out of its reach.
  Completing the device's requests out of order through the host executor would bring them in.
- **Drafts and exchanges, clones, snapshots and links**, each of which the model would need to know
  the durability of. `--send` makes clones, exchanges and snapshots, but checks only what a replica
  receives of them.
- **Encryption.** Every workload is in the clear; `Format::sending` and the deciphering paths do not
  run.
- **The library itself.** The harness imitates what [volume.cpp](library/filesystem/volume.cpp)
  asks of a format; a change there that asks something else is not tested until the harness
  follows it.
- **Failing devices.** Every request succeeds, so a commit failing at its checkpoint, which stops
  the volume writing until it is mounted again, is not reached.
- Blocks are the format's 4 KB, so a device with smaller sectors tearing inside a block is covered
  only by the torn stop.

## Volume mutations

`volume-mutations` ([mutations.cpp](library/filesystem/mutations.cpp)) is for the volume a person
plugs in that someone else prepared: it changes a few bytes of a FAT and of a desktopfs volume and
has each format's own code mount, read, change and repair the result, on the build machine, over
the same device in memory as the [crash points](#desktopfs-crash-points).

### How it runs

For each format the harness makes one volume through the format's calls, as
[volume.cpp](library/filesystem/volume.cpp) makes them: folders five deep, a folder of 150 names,
files of no length, part of a block, one block and many, a long name, and on desktopfs a link. The
FAT volume has 72000 blocks of 512 bytes, about the least FAT32 allows, and the desktopfs volume
2048 blocks of 4 KB.

A case copies that volume and makes one to four changes, each to one block: a bit flipped, a byte
or a field of 2, 4 or 8 bytes set to a value at the edge of some range, a field made a little more
or less, bytes copied from another block, a whole block replaced by another, or a run of bytes
cleared or set. Nine changes in ten are to a block the format wrote for itself rather than to a
file's bytes, and most land where the block holds something.

- **Copies change together.** Three times in four, every block holding the same bytes gets the same
  change: FAT's two tables, and a mirrored desktopfs block and its partner. Otherwise only one
  does, which is what a format repairs from the other.
- **desktopfs checks are made true again**, four cases in five, as whoever prepares a volume would
  make them: the changed block's new check replaces the old one wherever a pointer held it, and so
  on upward, and a superblock or checkpoint gets its own check again. The remaining cases leave
  the checks failing.

Each case then mounts the volume; lists every folder and reads every file and link, within a
budget that ends a folder that holds itself; asks for the free space; makes a folder and a file,
writes, renames, shortens, lengthens and removes; commits; reads everything again; and scrubs. On
another copy of the same volume it asks the format to repair, and mounts and reads what that left.

Nothing is compared with an expected answer: a changed volume may refuse to mount or fail any
call. A case fails when its process ends on a signal, exits through a sanitizer, leaves an
operation suspended that nothing can resume, or runs longer than `--seconds`. Each case is a
process of its own, so one failure does not end the run. Where the build machine's compiler has
them, the harness and the formats in it are built with the address and undefined-behavior
sanitizers, and an allocation over 1 GB fails the case.

### Running

`meson test -C build/x86_64 'volume mutations'` runs 300 cases of each format from seed 1. For
longer runs, call it directly:

```bash
build/x86_64/services/volume-mutations --seed 3 --cases 20000
```

A failure prints the command that runs its case alone, in the harness's own process, where a
debugger or the sanitizer's report shows where it went wrong: `--format`, `--seed` and `--case`.
`--verbose` prints the format's log, and `--keep DIRECTORY` writes each changed volume there
before it is tried. `--jobs` sets how many cases run at once, one per processor by default.

### What it does not cover

- **Guidance.** Changes are drawn at random, with no coverage to steer them, so a path that needs
  several fields to agree is found only by luck.
- **Encrypted and sealed volumes, snapshots, clones and streams.** The desktopfs volume is in the
  clear, writable, and has none; `receive`, whose input is a stream from elsewhere, is not run.
- **The intent log.** The volume is committed before it is copied, so its log is empty and replay
  has nothing to read.
- **The library above the format**, as for the crash points: listings and names go no further than
  the format's answers, so what [volume.cpp](library/filesystem/volume.cpp) and a program do with
  a name the volume holds is not seen.
- **Devices.** Every request succeeds, and the device's block size is the one the volume was made
  for.
- **Other formats.** The SMB client's replies and archives are not volumes and have no harness.

## Service interfaces

`Fuzz` ([fuzz.cpp](apps/fuzz/fuzz.cpp)) makes random but well-formed calls to every interface a
sandboxed bundle can reach, as one.

### Generators

[tools/capnpc-fuzz.py](tools/capnpc-fuzz.py) writes `<schema>.fuzz.h` for each schema
`fuzz_schemas` lists in [meson.build](meson.build). It holds a function per struct the schema's
methods take, which fills a builder with values drawn from a [Source](apps/fuzz/fuzzsource.h), and a
table per interface of its methods, each building its parameters and reading which handles a reply
carries. It reads the schema with [capnpc-desktop.py](tools/capnpc-desktop.py)'s own functions, so
the two agree on which fields are handles and in what order a message carries them. Only the fuzzer
includes these headers.

A Source draws values toward their edges: zero, one, all ones, the smallest and largest, powers of
two, page and message sizes. Text comes from words services act on (service names, `..`, `/User`,
format directives, bytes that are not UTF-8, an embedded NUL), paths of them, long runs and random
bytes. Lists are mostly a few long and now and then hundreds; enumerants and union members are now
and then past the last; structs are filled less often the deeper they nest. Most messages stay
under the 64 KB a channel carries.

### Handles

A handle field asks the fuzzer for a handle. One time in 16 it is absent, one in 128 its marker is
neither present nor absent, and otherwise it is one the fuzzer makes: of the declared kind except
one time in eight, and with fewer rights one time in four. The fuzzer makes channels, pagesets,
ports, timers, events, reservations of its address space, and handles to its own process, thread
and address space without the rights to end, change or write them. One call in 32 carries an event
more than its method declares.

`$Rpc.speaks("Interface")` on a channel field ([desktop.capnp](user-include/base/rpc/desktop.capnp))
names the interface its far end serves. A result channel that says so joins the channels the fuzzer
calls, and a parameter channel that says so is, three times in four, another handle to one of those
of that interface, so `Directory.rename` is given a directory and `File.exchange` a file.

### Below the generated code

The fuzzer writes each message's header itself. One call in 64 names another interface, one in 64
is sent one-way when its method is a call or the reverse, one in 128 has flags no message has, and
one in 64 goes to an ordinal past the interface's last. One message in 32 is cut short, padded, or
has a byte changed.

### Reach

The suite's `fuzzServices` ([fuzzing.cpp](apps/testsuite/fuzzing.cpp)) installs the fuzzer as the
bundle `/User/Apps/Fuzzer`, answers its review sheet in advance, and opens it through Open. It
declares windows, audio, network, stats, open, keys and devices:gpu, besides the baseline logger,
vfs, loader and time. Uses a person must approve (network:internet, network:local, network:tunnel,
wireless and devices:hid) are left out, so nothing it sends leaves the machine. It calls each of
those services and every channel a result returns that says what it speaks: the Directory and File
of Vfs, FileLocks, the compositor's Window, the network's Socket, and a GPU's context and resources.
It keeps up to 48 channels, a returned one giving way to a newer one.

### Seeds and what fails a run

Call k draws everything from a generator seeded with the run's seed and k, so a run repeats on a
fresh machine. The fuzzer logs which calls it is making every 256 calls, or every call with
`--verbose`, before they go out. A call not answered within a second is logged and its channel let
go, since many services hold a call until something happens; a call whose header names another
interface, is the wrong kind or has unknown flags is one a server drops without answering, and is
only counted.

`fuzzServices` fails if the fuzzer ends with anything but zero, or if the crash reporter recorded a
crash while it ran (`CrashReporter.recent`). [tools/run.py](tools/run.py) fails a run that panics.

### Running

Every whole run ends with `fuzzSystemCalls` and then `fuzzServices`, at seed 1 and 500 calls.
For a longer run:

```bash
tools/run.py test <arch> --headless --tests fuzzServices --command-line "fuzz.seed=7 fuzz.calls=20000"
```

`fuzz.services=vfs,windows` narrows it to those services.

### What it does not cover

- **Hangs and leaks.** An unanswered call is logged; nothing checks that the service still answers
  others, or what its memory does across the run.
- **Replies.** The kinds of the handles a reply carries are not checked against the schema.
- **Traversal limits.** Nothing builds the deep or wide messages that would test the readers'
  limits, which are capnp's defaults; only random damage reaches them.
- **Interfaces outside a bundle's reach**: those only full-access programs or system services can
  open, the sides a bundle serves (Automation, Stream), the raw messages of Open.claim's openings,
  and the channel DeviceRegistry.open returns, whose interface depends on the device.

## System calls

`Fuzz calls` ([calls.cpp](apps/fuzz/calls.cpp)) makes random system calls, typed by their
declarations, from a process that is expected to die.

### Descriptions

[tools/syscalls.py](tools/syscalls.py) writes `description.h`: every call as an X macro of its name,
number, and each argument's declared type and name. The fuzzer classifies each type with C++'s type
traits rather than the script parsing them: a handle of the kind its `TypedHandle` names or of any
kind, rights, a pointer to so many bytes to read or write, an untyped buffer or text with the length
after it, an enumeration, a boolean, a deadline (by its name), or an integer.

### Arguments

- **Handles** come from a pool the process fills with channels, events, pagesets, ports, timers,
  reservations of its address space and its own process, thread and address space, and adds every
  handle a call writes out to. One draw in 32 is zero, one a random value, one a reserved handle,
  and one a handle the pool has closed; one in 16 is of any kind.
- **Pointers** are, one in 16 each, null, a small number, unmapped memory, read-only memory, the
  first page past user memory, the kernel's half, and 16 bytes before the end of a mapping; the
  rest point into the process's own buffer, mostly zero.
- **Lengths** after a buffer are mostly its own; **deadlines** are mostly now or a few milliseconds
  ahead, and one in 64 never; **integers** are at their edges; enumerations are mostly small.
- One call in 256 goes to number zero or past the last, which must be answered kNoCall.

Calls that would only end, wedge or corrupt the process, or act on the whole machine, are left out
(`kLeftOut` in [calls.cpp](apps/fuzz/calls.cpp)): ending itself, setting its own registers, thread
pointer, memory or limits, `debugHang`, `systemSimulateShortage`, `traceControl`, `debugConsoleRelease`,
and `debugWrite`, which could print the lines [tools/run.py](tools/run.py) judges a run by. Calls
needing a SystemHandle are made, and refused, since the process has none.

### Running

The suite's `fuzzSystemCalls` starts `/Desktop/Apps/Fuzz calls` once per seed, from `fuzz.seed` on,
`fuzz.children` times (4), each making `fuzz.syscalls` calls (1000) on two threads that share the
pool. A child still running after four seconds is killed, which also tests ending threads blocked
in the kernel. A child may crash; the run fails if a call is answered kUnexpected, which dispatch
returns for an exception the kernel did not map to an error, or a number naming no call is answered
anything but kNoCall, either of which ends the child with 3; if a child cannot be ended; or if the
kernel panics, including an undefined behavior trap in a test kernel and a lockup the
[watchdog](kernel/watchdog.md) catches.

```bash
tools/run.py test <arch> --headless --tests fuzzSystemCalls --command-line "fuzz.seed=100 fuzz.children=50"
```

A child's seed is in the log; `Fuzz calls --seed N --verbose` logs each call it makes.

### What it does not cover

- **Leaks.** The kernel's memory and handle counts are not compared before and after a child.
- **Structs.** A pointer to a struct holding handles or pointers, such as `VmarMapRequest` or
  `ChannelCallArguments`, points at bytes that are mostly zero, so the calls behind them mostly
  refuse it early.
- **Privileged calls.** Nothing reaches what a SystemHandle, Device or Interrupt handle allows.
- **Guests.** The pool has no guest or processor of one. The calls on those are made by
  [random guests](#guests), with pointers that are good.
- **Privileged Access Never** is present under the Hypervisor framework but not under TCG's
  `cortex-a72`, so on aarch64 a run under TCG misses the kernel reading user memory directly
  ([hardening.md](hardening.md#the-kernel-and-user-memory)).

## Guests

`GuestTest random` runs [guests](kernel/guests.md) of random code: x86_64's in
[random.cpp](apps/guesttest/random.cpp), and aarch64's in
[aarch64_random.cpp](apps/guesttest/aarch64_random.cpp). What it tests is the boundary a guest would
have to cross to reach the kernel: the handling of each exit, the interrupt controller, and the calls
a monitor makes.

Each guest has two processors, 256 KB of memory, and 16 KB of code drawn mostly from instructions
that leave the guest or change what it is. On x86_64 those are model-specific registers, ports,
control and debug registers, descriptor tables, the flags, halts, KVM's hypercall, and SVM's own. A
processor starts in 64-bit, protected or real mode, one time in four with a few registers changed at
random. Every interrupt gate points somewhere in the code. On aarch64 they are system registers, the
GIC's and the timers' among them, cache, TLB and translation maintenance, loads and stores of every
kind at memory, the redistributors and devices, calls, `wfi` and `eret`. A processor starts at EL1
or EL0, mostly with its translation on, one time in four with a few system registers changed at
random.

The monitor answers each exit at random: a value in a register, the next instruction or any other,
an exception that may not exist, new system registers made by changing the old, or a fresh start.
On x86_64 it also moves the records the kernel shares with a guest
([guests.md](kernel/guests.md#the-paravirtual-interface)) about the guest's memory, and one guest in
three has the monitor
[keep its interrupt controllers](kernel/guests.md#a-monitor-that-keeps-the-controller), which then
delivers interrupts and asks for windows at random. Another thread
meanwhile interrupts and kicks both processors, reads their registers, and unmaps and remaps pages
of their memory.

A run fails if a call returns an error its contract does not allow for what was asked, if an exit
makes no sense, if the guests do not end, or if the kernel panics. The two processors and the other
thread race, so a seed repeats what was asked for and not the order it happened in.

The suite's `fuzzGuests` runs `fuzz.guests` of them (20) from `fuzz.seed` on, where the machine can run
guests:

```bash
tools/run.py test <arch> --headless --tests fuzzGuests --command-line "fuzz.seed=100 fuzz.guests=200"
```

Where QEMU emulates x86_64 it needs `smp=1`, for the reason `guests` does
([guests.md](kernel/guests.md#testing)), and is skipped without.

The rest of this section is x86_64's. QEMU's emulation of SVM has bugs a guest can set off, which
end QEMU, hang it, or damage the host it emulates. Under QEMU the random guests are therefore kept
from breakpoints, from running their page tables, from turning PAE off, from a task segment that
cannot be used, from the upper half of rcx, and from x87's longest stores. `kEmulated` in
`random.cpp` says what each does.
Bytes drawn at random can still come to one, so a failure under QEMU may be QEMU's. `-d int` shows
an interrupt the kernel did not ask for, and QEMU's own end leaves a crash report on the build
machine. A real processor runs everything.

QEMU also checks less of a guest's state than a processor does on entry, and has none of a
processor's own faults.

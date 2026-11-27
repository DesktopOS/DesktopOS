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
| [Service interfaces](#service-interfaces) | the system, as a bundle | Proposal |
| [System calls](#system-calls) | the system, as an expendable process | Proposal |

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

Each workload makes a fresh volume of 2048 blocks and takes a short random sequence of what
programs ask of one: making files and directories, writing, changing lengths, writing back, renaming
over others, removing files that something may hold open and letting them go later, fsync of files
and directories, the volume-wide flush, telling the device which free blocks it need not keep, and
scrubbing. The harness turns each into format calls as
[volume.cpp](library/filesystem/volume.cpp) does: `allocate` before a write, `place`, the transfer
and `wrote` a page at a time at writeback, writing back before shrinking, `orphan` and `release` for
a removed file. Its model keeps two things for every file: what the program wrote, and what the
format holds, which only writeback and length changes bring up to date.

After each call the model records what the volume may hold if it stopped once the call returned:

- a commit makes durable what the format held;
- a call that wrote a checkpoint slot committed, and published what the format held before the call
  or after it;
- an fsync that wrote a record adds what the format holds of that file, and the names as far as
  records say them: up to the first directory made, removed or renamed since the last commit;
- an fsync that wrote nothing found the file durable already, and promises only its contents;
- any other call that flushed may have made the names durable as far as records say them.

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
32, in about ten seconds. For longer runs, call it directly:

```bash
build/aarch64/services/desktopfs-crashpoints --random --workloads 1000 --operations 80
```

Workload k of a run uses seed N + k, which `--seed` gives. A failure prints its workload's seed, the
stop's number and what differs; then, for the first failure only, the workload, its calls with the
requests each made, and the format's log while checking it. `--seed S --workloads 1` repeats the
workload, `--only K` checks stop K alone and shows the format's log as it goes, `--verbose` lists
every request, and `--keep DIRECTORY` writes the first failing stop's image there, for
`tools/mkdesktopfs.py --check` or `--list`, neither of which replays the intent log.

### What it does not cover

- **Interleaving.** A workload makes one call at a time, so the races between a commit and the
  calls running while it awaits, the cause of most desktopfs bugs
  ([services/storage.md](services/storage.md#transactions-and-free-space)), are out of its reach.
  Completing the device's requests out of order through the host executor would bring them in.
- **Drafts and exchanges, clones, snapshots and links**, each of which the model would need to know
  the durability of.
- **Encryption.** Every workload is in the clear; `Format::sending` and the deciphering paths do not
  run.
- **The library itself.** The harness imitates what [volume.cpp](library/filesystem/volume.cpp)
  asks of a format; a change there that asks something else is not tested until the harness
  follows it.
- **Failing devices.** Every request succeeds, so a commit failing at its checkpoint, which stops
  the volume writing until it is mounted again, is not reached.
- Blocks are the format's 4 KiB, so a device with smaller sectors tearing inside a block is covered
  only by the torn stop.

## Service interfaces

**Proposal.** Random but well-formed calls to every interface a sandboxed bundle can reach, as that
bundle.

- **Generators from the schemas.** `tools/capnpc-desktop.py --fuzz` writes `<schema>.fuzz.h` beside
  each `.rpc.h`, which only the fuzzer includes: a function per struct filling a builder from a
  seeded generator, with values drawn toward boundaries (zero, one, the largest, lengths at a page
  and at the 64 KiB message limit, empty and very long text, paths with `..` and NUL bytes, unknown
  enumerants and union members), nesting to a bounded depth; and a table per interface of its
  methods, each building its parameters and saying which fields carry handles of which kind and
  whether it is one-way.
- **Handles.** The fuzzer holds handles of every kind it can make, at full rights and reduced by
  `handleDuplicate`. A handle field gets the declared kind, the declared kind with rights removed
  one at a time, another kind, nothing, or one more handle than the method declares. The generated
  `take()` checks only kinds, so rights are checked by whatever the service does with the handle
  ([security.md](security.md#services-acting-for-clients)).
- **Below the generated code.** Some calls go out through `base::rpc::send` or `channelWrite` with
  a header no generated client writes: an unknown ordinal, another interface's identifier, a call
  to a one-way method, a payload cut short or padded, and payloads near capnp's nesting and
  traversal limits, which no reader sets lower than capnp's defaults.
- **Reach.** The fuzzer is an installed bundle opened through `Open.application`, as
  [opening.cpp](apps/testsuite/opening.cpp)'s tests open theirs, with every use a bundle may
  declare, so it reaches exactly what one does: the baseline, then windows, audio, network, stats,
  open, keys and devices:gpu. It follows the channels results return: a Directory or File from
  Vfs, a Window from the compositor, a Socket from the network service, a GPU context. Knowing
  which interface a returned channel speaks needs the schema to say so, a new annotation on handle
  fields of kind channel.
- **Seeds.** A run's seed and the number of each call are logged before the call goes out, in
  batches, so the last batch logged names the call that broke something. A boot option repeats a
  run, or one call of it, on a fresh machine.
- **What fails a run.** A service ending, which the crash reporter and the Loader log; a kernel
  panic; a call not answered within a deadline; a reply whose handles are not the kinds its schema
  declares; and a service's memory, as Stats reports it, growing across the run past a bound.
- **Running.** A test-suite step that starts nothing unless its boot option is given, run with
  `tools/run.py test aarch64 --headless --tests <step> --command-line <options>`, and a short
  fixed-seed slice of it in every whole run.

## System calls

**Proposal.** Random but well-typed system calls from an expendable process.

- **Descriptions from the declarations.** [tools/syscalls.py](tools/syscalls.py) already parses
  every call's declaration in `common-include/base/system`. It would also write a table giving each
  argument a kind from its C++ type: a handle of the kind its `TypedHandle` names or of any kind, a
  pointer to so many bytes in or out, a buffer and the length after it, option bits, and an enum.
  Required rights are stated only in comments, so the fuzzer tries them all.
- **Arguments.** Handles from a pool the child holds of every kind it can make, at full and reduced
  rights, closed and stale values and the reserved ones; pointers to valid, read-only, unmapped and
  kernel memory and across page edges; lengths at zero, one, page edges and the largest value;
  undefined option bits and enumerants; the high halves of 32-bit arguments set. Raw numbers zero
  and past the last call go through the trap directly.
- **Containment.** A parent starts children with `processCreate`, each running a seeded batch of
  calls on several threads, and ends any that has not finished by a deadline, which also tests
  ending threads blocked in the kernel. Calls that act on the whole machine or that a child could
  not recover from are left out or pinned: `debugHang`, `systemSimulateShortage`, `traceControl`,
  `debugConsoleRelease`, and `debugWrite`, which could print the lines
  [tools/run.py](tools/run.py) judges a run by. A child that kills or corrupts itself is expected.
- **What fails a run.** A kernel panic, including an undefined behavior trap in a test kernel and a
  lockup the [watchdog](kernel/watchdog.md) catches; `kUnexpected`, which dispatch returns for an
  exception the kernel did not map to an error; and the kernel's memory and handle counts not
  returning to where they were once a child has ended.
- **Coverage.** Privileged Access Never is present under the Hypervisor framework but not under
  TCG's `cortex-a72`, so on aarch64 a run under TCG misses the kernel reading user memory directly
  ([hardening.md](hardening.md#the-kernel-and-user-memory)).

# System tests

`TestSuite` runs inside the OS and reports each suite through `runTest` in
[testsuite.cpp](testsuite.cpp). Run it with:

```sh
python3 tools/run.py test aarch64 --headless
python3 tools/run.py test aarch64 --headless --hardware
python3 tools/run.py test x86_64 --headless
python3 tools/run.py test x86_64 --headless --hardware
```

A headless run fails if the suite has not finished within `--timeout` seconds of QEMU
starting, boot included: 480 by default, or 960 where QEMU emulates the processor rather
than running the guest on the host's, as it does for x86_64 on Apple silicon. The limit is
on the whole run, not on each test, so a run that reaches it stops wherever the suite has
got to, and a slower run stops earlier. A passing suite logs how long its tests took in
total and which were slowest, which is where to look when a run approaches that limit.

## Running some tests

`--tests` runs only the tests it names, by the name each is given to `runTest`, and
skips the rest:

```sh
python3 tools/run.py test <arch> --headless --tests "useExecutorQueue,channel calls"
```

It becomes the boot option `tests=`, which the suite reads (see
[commandline.md](../../library/commandline.md)). The options `run.py` adds for the
network, the simulated radio and how the run ends follow it, and a line longer than the
4,095 bytes the machine keeps is refused. Names are compared with case ignored and
everything but letters and digits dropped, since the boot command line ends a word at a
space; `run.py` turns spaces into hyphens. A pass ends with `All selected system tests
passed.`, and a name that matched no test that ran fails the run, so a misspelling or a
test this machine skips cannot pass having run nothing. The machine still boots in full
and the run still ends through the Power service.

The suite stops at the first test that fails. With `keepgoing=1` on the kernel's command line it
runs the rest and ends by naming those that failed, for a machine where some are expected to.
`tools/run.py` stops at the first failure either way.

A test that relies on state an earlier one left can fail when it runs alone. Use this to
iterate. A change is validated by a whole run.

## The fine blocks clip

[hevc-fine-blocks.mp4](media/hevc-fine-blocks.mp4), which `usePreviews` draws, is one HEVC Main 10
picture of 320x200 made for the suite with macOS's `AVAssetWriter`, at an average of 600,000 bits a
second and 10 pictures a second. Its first 192 rows are gray noise of up to 21 either way in ten-bit
samples, and its last 8 are yellow, red, blue and green, 80 columns each, in BT.709. The step from
the noise's quantizer to the colors' is -31, more than
[libhevc takes unpatched](../../ports/libhevc/README.md#the-patch), which leaves the last three gray.

## Coverage boundaries

The RPC tests own the serialization checks: `useRpc` verifies the scalar, text,
enum, 64-bit list, and union fields after a generated RPC round trip.
`useRpcNonsense` sends both a truncated segment and an out-of-bounds root pointer
through the server, checking the returned error and transaction identity.
`useRpcEnvelope` separately exercises envelope and handle validation cases that a
well-formed generated call does not produce.

Every whole run ends with two randomized tests: `fuzzSystemCalls`, random system calls from
expendable processes, and `fuzzServices`, random calls to every interface a bundle reaches, made
by an installed bundle. Each takes its seed from `fuzz.seed`; [fuzzing.md](../../fuzzing.md)
describes them, what fails them, and how to run them longer.

[RPC send ownership tests](rpc.cpp) check that a request keeps its handle after
closed-peer, full-queue and missing-transfer-right failures and closes it with
itself, that a direct `Client::call` leaves the caller's handle alone after an
encoding failure, and that a successful write gives the handle up whether the
service then fails or the call is canceled. On the reply side they check that a
response closes a result handle its caller does not take, and that a reply that
cannot be written closes its handles with the context. A list of handles of any
kind comes back in order with its absent elements, and one longer than a message can
carry is refused before anything is written, leaving the request its handles. The
ownership rules are in [carried.h](../../user-include/base/rpc/carried.h).

The [test service](../../services/testservice/testservice.cpp) exercises service
activation, subsequent connections, and manifest-granted System authority. Both
connections invoke `authority`; the in-process RPC fixture owns the `describe`
encoding checks. Keep the external service: an in-process server cannot verify
Loader startup handles or manifest rights.

[Declared use](declared.cpp) is checked from
[AccessProbe](../accessprobe/accessprobe.cpp), since the suite's own manifest grants
it nearly everything. The probe's system manifest declares `stats` and `devices`; the
test checks that it can open those and the baseline but not another service, a device
class or `rescan`, that a copy at a plain path has its launcher's authority, and that a
copy as a bundle on the data volume gets what its `Manifest.json` declares and fails to
start when that asks for what only the system grants. Each copy is started from the
suite and from AccessProbe (`AccessProbe run`), whose declaration bounds what it starts. `AccessProbe execute` tries every
way to make or write executable memory, all refused without `jit` and all allowed in a
bundle that declares it. See [loader.md](../../library/loader.md#declared-use) and
[executable memory](../../library/loader.md#executable-memory).

[Launch tests](launch.cpp) also start AccessProbe. `useLaunchHandles` gives it a
channel and an event under chosen identifiers, which it takes once each and uses,
checks the lists the Loader refuses, and places a local socket at descriptor 5 with
`posix_spawn`, directly and by way of a number a later action closes. It gives it a file and
`/dev/null` as standard streams, which it finds are a file at the suite's position and a device,
and checks that a here-document's bytes served to `cat` reach it after the suite reuses the
number they had, and that two `cat`s zsh starts with the input the suite serves it read it at
once, each through a channel of its own, every byte once between them. `useRestrictedLaunch` starts it restricted: it
opens exactly what it was given, baseline services included, a restriction asking for
more than its manifest is refused, and the probe's own launches of itself, with and
without a restriction, get no more than it has. See
[handles at launch](../../library/loader.md#handles-at-launch) and
[restricted launch](../../library/loader.md#restricted-launch).

[Remote session tests](remote.cpp) start programs in a
[remote session](../../library/loader.md#remote-sessions), as the SSH server does.
`useRemoteSessions` checks that they, what they start and what they open have no cameras or
microphones, that a program without the scope starts none, and that what a person would be asked is
refused.

[SSH server tests](sshserver.cpp) have the build machine log in to the guest.
`useSshServer` runs commands and a shell on a terminal under two profiles, copies with rsync, scp
and SFTP, forwards ports, opens Text UI on a second terminal, starts programs with `run`, ends a
session, offers a key while a computer is being added, and checks who is refused and what keeps the
machine awake ([testing](../../services/ssh.md#testing)).

[View tests](views.cpp) check [file views](../../services/files.md#file-views).
`useRestrictedDirectories` restricts a directory channel on the data volume and on `/tmp` and
checks that nothing can be changed through it or what it opens. `useFileViews` starts AccessProbe
restricted to a view and has it read, write, remove and list (`AccessProbe read|write|remove|lists`)
inside and outside its grants, launch itself with a narrower and a wider view, write the paths
the namespace protects, and find the key store missing however it is granted; it also checks
private `/tmp` sharing and nesting. `useSandboxProfiles`
writes a profile to the settings and runs AccessProbe under it with `sandbox`, and checks that a
profile launch from the suite, which lacks `loader:profile`, is an ordinary one.

[Hello](../hello/hello.cpp) supplies a distinct executable with a recognizable
exit status. `useLoader` launches it once with default arguments and once with
explicit arguments and environment. Namespace and redirection tests also use it
through their respective launch paths. Repeated timed launches belong to the
[launch benchmark](../../library/trace.md#launch-benchmark).

Higher-level calls do not replace tests of rejected rights, invalid handles,
protection changes, cancellation, or resource ownership. Likewise, POSIX file
operations and raw filesystem RPCs exercise different public contracts, and
`useStandardFilesystem` covers the third over them: `std::filesystem` and the
file streams. It asserts that `create_hard_link` fails with EPERM, so adding hard
links to `Directory` fails that test deliberately. `useSymbolicLinks` covers making
and following links through POSIX calls on a volume and on `/tmp`.
The runtime [plugin](plugin.cpp) and [object tests](objects.cpp) cover dynamic
loading and cross-library symbols and exceptions beyond normal executable startup. The
plugin also hosts the deliberate fault behind the
[fault location](../../library/loader.md#locating-a-fault) check.

[Exception tests](exceptions.cpp) run each scenario in a child launched through
[children.h](children.h), so a handler or debugger set up for one cannot see the
suite's own faults: in-process handling, `sigaction`, suspension and inspection from
another process, a debugger attached before the child starts, and a crash handler the
Loader forwards to. [exceptions.md](../../kernel/exceptions.md#testing) lists what they
cover and what they do not. [Crash tests](crashreporter.cpp) check what the
[crash reporter](../../services/crashreporter.md#testing) records of a child that faults.

Host compositor and UI tests cover local calculations. [Window integration
tests](window.cpp) additionally exercise protocol ordering, buffer leases, and
presentation completion; successful drawing alone does not check those contracts.

`useVulkan` first loads the library each installed Vulkan driver manifest names, so a
driver that cannot be loaded fails on every machine. It, the [GPU threads test](gpu.cpp) and
the [Graphite test](graphite.cpp) then read `graphics=` from the boot command line. With
`tools/run.py --graphics vulkan` they require a working Venus device: a fenced submission
from [vkinfo](../vulkan/vkinfo.cpp), libgpu calls from four threads at once all succeeding,
and Graphite drawing that matches the CPU. vkinfo and Graphite also expect a device where the
AMD GPU driver serves one, for RADV, and vkinfo where the Intel GPU driver serves one, for ANV.
Otherwise they require each to report no device cleanly.
Where the device gives and takes semaphores as sync files, as RADV does and Venus does not,
vkinfo also hands one from a submission on one device to a submission on another, which must
both complete. The [GPU sync files test](gpu.cpp) checks libgpu's sync files on whichever GPU
libgpu opens, without submitting anything. The [GPU memory sharing test](gpusharing.cpp) runs the
[service the AMD and Intel drivers share](../../drivers/gpuservice/README.md) in the suite's own
process, over a backend that only counts buffers, and checks when each is freed.

`useVaapi` loads radeonsi's VA driver on x86-64, the only architecture that installs it, and
runs [vainfo](../video/vainfo.cpp), which must set up decoding with each profile the driver
decodes where the AMD GPU driver serves a GPU, and report no driver anywhere else. Nothing is
decoded; see [drivers/video.md](../../drivers/video.md#phases).

The [amdgpu test](amdgpu.cpp) drives the AMD GPU driver's native-context protocol where one
serves it, and logs its `QUERY_INFO` answers in the format of
[amdgpu-linux-query.c](../../tools/amdgpu-linux-query.c) for comparison with Linux's. Where
no such GPU exists, as in QEMU, it passes without checking anything.

Some older probes only log observed values without making mismatches fail the
suite. Do not treat incidental execution by another test as equivalent coverage:
retain their distinct cases, or move them into explicit checks before removing
the probes. Allocator and process churn also exercise repeated reclamation and
contention, which one successful allocation or launch cannot establish.

Neither memory test exhausts the machine's memory. `purgesVolatileUnderPressure`
simulates a shortage rather than causing one, and checks retention, page contents,
notifications and recovery once the simulation ends. `endsAProcessOverItsLimit`
launches a child that limits itself with `processSetLimit` and then exceeds the
limit, and verifies that the parent can still allocate after the child is ended. It
does so twice: once with private memory, and once with a pageset the child created,
whose pages count against the same limit.
Both are described in [memory.md](../../kernel/memory/memory.md).

Real exhaustion would make every other process's allocations fail at the same time,
on paths not all hardened for it, so a failure would as likely be a service crashing
as a reclamation bug. The cost is that no test covers an allocation that genuinely
cannot be satisfied. `Process::largest()` is covered by
[largest_test.cpp](../../kernel/process/largest_test.cpp).

# Logging and program output

Services and drivers use `logInfo`, `logError` and the other logging functions.
Applications use standard output and standard error for results intended for their
caller. A command-line program writes its usage to standard output when asked for it,
as with `--help`, and to standard error when reminding the caller after a mistake, so a
script reading a mistyped command's output does not take the usage for the result.

```text
kernel diagnostics ------------------------> debug port --> kernel log ring --> Logger --> file (keeplog=<path>)
                                                                                \--> logview stdout
service/driver logs --> Logger -------------> debug port
application stdout --> descriptor --> pseudoterminal --> Terminal window --> Compositor --> Display
                                  \--> file, pipe or Stream, when redirected
                                  \--> debug port, with no stream (services, windowed applications)
```

## Logs

[logger.capnp](logger/logger.capnp) defines the Logger interface. A log record has a
level, tag and message. Writes are one-way; a full logging channel drops the record
instead of waiting for space.

The Logger writes each line under the program that sent it, as the Loader named
the connection ([Provider.connect](loader/service_registry.capnp)): the name it was
installed under in `/Desktop/Apps`, `/Desktop/Tools` or `/Desktop/Services`, or the path it was
started from anywhere else. So a program cannot log as another, and one at a plain
path is told apart from an installed one of the same name. A program's tag
defaults to its `argv[0]`, which for an installed program is that name. A line
from `logTagged` naming something else, as a driver names its device, is written
with that tag after the program's in parentheses, `INFO Shell (Panel): ...`, and
each line of a multi-line message is written as a line of its own under the same
name, so a message cannot start a line that seems to be another program's. Only
the Loader's own lines keep the tag they ask for.

`libbase` declares the logging operations table, and `libbase-cpp` installs the RPC
client. If the client is unavailable, logging writes directly to `debugWrite`.
The Loader uses this fallback during bootstrap. The Logger explicitly selects it
to avoid logging to itself. A program whose Logger ended opens it again with its next
line, which starts it again
([When a service ends](../library/loader.md#when-a-service-ends)), and a line the
Logger cannot take goes to the debug port.

The Logger reads the `system.log` settings; the fallback does not. Both apply
`DESKTOP_LOG` overrides. `system.log.level` defaults to info; the fallback's is
warning.
`system.log` is [read only](../library/settings.md#read-only-domains): the Logger
reads it from the boot archive, so no settings file changes it. See
[commandline.md](../library/commandline.md) for boot-time configuration. The test
suite's `debugf` logs at the debug level, so it is subject to filtering and normally
does not reach the captured console; tests must use `logError` for failures.

The C library's own diagnostics use the same fallback, tagged with the program
name: mlibc panics, unhandled C++ exceptions, and the message printed when a
signal's default action ends a program. They bypass the Logger deliberately,
since `abort()` and escaping exceptions are reached when the RPC stack and the
allocator may be unreliable.

Kernel diagnostics and panic output use the architecture's debug device directly
(PC port `0xe9`, or PL011 on QEMU virt). `debugWrite` is available in production
builds. `DbgPrintf` call sites remain conditional on `DBG`; `reportPrintf` lines are
written in every build. Most report a program the kernel ended: for a page fault or
another exception ([locating a fault](../library/loader.md#locating-a-fault)), or for
want of memory. At boot one says how many
[address space tags](../kernel/memory/memory.md#address-space-tags) are in use. The
panic reason uses a lock-free output path because the panic may occur while a lock is
held.

The first CPU entering panic claims the display and prints the reason before
requesting that other CPUs stop. Concurrent or recursive panics halt without
clearing it again. Every build then dumps the trap frame, when the panic came from a
trap: its instruction pointer, which `llvm-symbolizer` places with
`build/<arch>/kernel/<mode>-Kernel.dbg`, and its stack pointer, among others. Then
`Kernel slide:`, how far boot moved the image from where it was linked
([kernel/layout.md](../kernel/layout.md#debugging)): every code address the report prints
is the linked one, which `Kernel.dbg` names, and any other pointer into the image, such
as one on the stack, is the linked address plus the slide. Debug
builds then attempt a stack trace of at most 16 frames with the unwinder, which starts
on the stack the panic runs on. Every build prints the return addresses from the frame
records on the thread's kernel stack, starting at the trapped code for a trap in the
kernel, and production builds also from panic's caller for a panic that came from no
trap. A run of one address, as recursion leaves, is printed once with its count, so a
recursion that filled the stack still shows the callers that began it. Each is where
a call returns, so give `llvm-symbolizer` the address minus one to name the call. A
panic on any other stack prints none. A blocked CPU-stop request or unwinder can
prevent these later diagnostics from completing. The panic then saves its report and
restarts the machine ([restarting after a panic](../kernel/watchdog.md#restarting-after-a-panic)).

A thread that runs past the end of its kernel stack writes into the unmapped guard
page below it. On x86-64 the page fault cannot push its frame onto that stack, so the
processor raises a double fault, which runs on a stack of its own, and the handler,
finding the stack pointer in the guard page or at its end, panics with
`Kernel stack overflow:` and the thread and process whose stack it was. The return
addresses are walked from the frames above the guard page, so they show what used
the stack. aarch64 takes a kernel exception on the stack it was using, so an
overflow there faults again on entry to the handler and is not reported.

### Changing levels while running

`loglevel` lists the filter, and changes it while the system runs:

```sh
loglevel                    # the default level and each tag's own level
loglevel debug,Vfs=trace    # log='s syntax, applied now
loglevel Vfs=default        # Vfs follows the default again
```

It calls `Logger.levels`, `Logger.setLevel` and `Logger.clearLevel`
([loglevel.cpp](../apps/loglevel/loglevel.cpp)). Changing a level needs the
`logger:levels` scope, which `loglevel`'s manifest declares, so it works from a
full-access terminal and from a profile that grants it. Unlike `log=`, it applies
nothing if any item names no level.

A level is a program's: a tag in a rule is a program's name as the Logger writes
it, and every line a program sends, whatever it is tagged, is kept or dropped by
its program's level. A change reaches every program at once, without a message to
each: the Logger publishes the level for each program in one read-only page that
every program maps. A program asks `Logger.levelOf` for its level the first time it
checks one, and then reads its slot in that page before each line (`Published` in
[filter.h](logger/filter.h); the client is [log.cpp](../library/base-cpp/log.cpp)).

Changes last until the next boot; `log=` and `system.log` remain what a boot
starts with. Two kinds of program do not follow them: the Loader, which logs to
the debug port with the threshold its environment gave it, and a program the
Logger could not give the page to, which keeps the level it was first told. A
Logger started again publishes a new page, which a program running before it does
not map: it keeps the level it last read from the old one.

### The cost of a dropped line

A dropped line is not formatted or sent. Checking a line takes a call into `libbase`, an indirect call to the client, and a load from the
published page, with no lock or message. The format arguments are still evaluated
at the call site, so a line whose arguments are expensive to compute should be
guarded with `logEnabled`.

Debug and trace lines stay in production builds so that a level can be lowered on
a running production system. They are few, and on paths that run once per device
or on failure: as of 2026-10-07, 113 call sites holding about 4 KB of format
strings across the whole system.

## Kept logs

The kernel keeps the most recent 1 MB written to the debug port: its own
diagnostics, every line the Logger kept, and what programs wrote there directly.
`debugLogRead` in [debug.h](../common-include/base/system/debug.h) reads it by
position, and requires the `read-log` right, which only the Logger holds.
`Logger.read` exposes bounded chunks from that ring to clients given the
`logger:read` scope, since the ring holds every program's lines, with a byte
position that advances across reads and reports when older bytes were overwritten.
`logview`, whose manifest declares the scope, prints the retained bytes and exits. `logview -w` prints them and then
polls for new ones about every 100 ms. It reads the live ring regardless of
`keeplog=<path>`. The ring includes kernel diagnostics and direct debug-port writes;
Logger-filtered lines do not enter it. `logview` writes those bytes without a
second formatting or filtering pass. A slow reader can lose bytes when the ring
wraps; `logview` reports the gap on standard error.

`logview -w` writes each read as it arrives, so piped to `netcat` it streams the
log to another machine as it is written, which keeps what led up to a hang
without waiting for a disk: `nc -lk 5140 > laptop.log` there, and
`logview -w | netcat <address> 5140` here. A panic's own report does not make it
out this way, since the panic stops every other processor first.

On a boot whose command line names an absolute file path, such as
`keeplog=/Volumes/USB/log.txt`, the Logger copies that text to the requested file.
It moves an existing file to the same path with `.previous` appended. The Loader
calls `Logger.keep`, which only the Loader's own connection may, once the system
volume is mounted, before its additional drivers and the initial program start.
`keep` answers after opening the file and copying the bytes still in the kernel's
ring, which include the kernel's first line if it has not been overwritten, or
with the errno opening failed with. If it failed, the Loader asks again just
before the initial program starts, after an
[encrypted user volume is unlocked](lock.md#unlocking-at-boot), so a path under
`/Home` or `/User` on one is kept from then on, beginning with what the ring still
holds of the boot so far: a machine that stops before the unlock keeps nothing
there, and a ring that wrapped while the machine waited for its password leaves a
note of the bytes lost. If the second attempt fails too, the Loader reports a
warning and no file is kept. A path that is not absolute is refused with a
warning at once. Without `keeplog=`, the Loader does not request a file.
New text is stored every second, at most 16 MB per boot. Removing the target
volume stops keeping for the rest of the boot.

The file is written on a thread of its own in the Logger,
[keeper.cpp](logger/keeper.cpp), never on the executor's. Every program's first
line waits for the executor's answer, including the file system's, so an executor
waiting on a write could wait on a program waiting on it. The thread answers each
waiting request through a [`Delivery`](../library/executor.md#other-threads), which
resumes the caller on the executor, as the [ACPI service's](acpi/acpi.md) worker does.

`logSync` in [log.h](../user-include/base/log.h) returns after the Logger attempts to
store the caller's earlier lines. It is one `Logger.sync` on the caller's channel:
the Logger handles a channel's messages in order, so accepted lines are stored
by then if writing the file succeeds. Without `keeplog=<path>` the Logger answers
at once. A driver about to do something that may stop the machine calls it first,
since a hang can lose up to a second otherwise. Power calls it before flushing
volumes, so a shutdown's own lines up to that stage can be kept.

Storing the file waits for its disk, so `logSync` must not be called while that
disk is [suspended](power.md#suspending): a suspended disk holds requests until
waking, and the caller would hold up the wake. Drivers bound after the disk
suspend before it and resume after it, so their syncs are safe, and the Acpi
service's `suspend`, which runs once every device is suspended, logs without one.
Its lines, and any others written while the disk sleeps, are stored after waking.

`tools/deploy.py log test --disk /dev/disk4 --log-path /log.txt` prints the loader's
log and a kept log at that path within the stick's data volume;
`tools/mkdesktopfs.py --read` extracts the file from any desktopfs image, such as
QEMU's `Data.img`.

### The last boot's log

On a PC the kernel keeps its ring in memory the next boot finds again, so after a
warm reset the Logger can still read what the boot before wrote, up to a
megabyte, ending with its last line or its panic. That includes a reset by the
[watchdog](../kernel/watchdog.md) after a hang. `logview -p` prints it;
`Logger.read` with `previous` reads it for any program given `logger:read`. It
lasts until the next reset, and is there whether or not `keeplog=` was given,
since it is only memory. After a cold start, or where the firmware clears memory,
there is none, except after a panic, which also writes the last 16 KB of the log
to firmware variables for the next boot to take in its place
([the panic's text](../kernel/watchdog.md#the-panics-text)).
[The kept log](../kernel/boot.md#the-kept-log) explains how the pages are found
again.

## Standard streams

A process's standard streams are each a [Stream](terminal/terminal.capnp) channel, a ring in
shared pages, a descriptor its launcher passed it, such as a file, or nothing. Descriptors 0, 1
and 2 are ordinary entries in `library/base-cpp/files.cpp`; `dup2` can replace them with files or
other streams.

- A terminal is the slave end of a [pseudoterminal](terminal.md#pseudoterminals), a ring the
  C library reads and writes itself, as it does one end of a [pipe](files.md#pipes). The Loader
  passes either as the pages and the end's event through the auxiliary vector, and the C library
  makes that descriptor.
- A Stream is bytes served by another process: a redirected descriptor its launcher could not
  pass, such as a here-document's, or a test's capture. It rejects seeking with `ESPIPE` and is
  never a terminal, so asking costs no message.

Launchers give pipe and pseudoterminal ends and whatever
[passes over a local socket](local-sockets.md#what-can-be-passed), files and devices among them,
as they are, and serve any other redirected descriptor as a stream to their children. `spawn` and
`posix_spawn` pass a descriptor that is still the stream the caller was given as a new channel to
the same service (`Stream.clone`), since two processes calling on one channel could each take the
other's replies, and serve it themselves when its service makes none: a test's capture, say. A file given as itself shares its position with the launcher
([libc descriptors](files.md#libc-descriptors-and-concurrency)).
See the [zsh port](../ports/zsh/README.md) for redirection and pipeline behavior.

A terminal belongs to the program a Terminal started and to whatever that program
passes its slave end on to; nothing else can open it. A program started with no streams,
such as a service or a windowed application launched from the bar, has no terminal:
writes go to the `debugWrite` fallback and so to the log, reads fail with `EIO`, and
terminal mode requests fail with `ENOTTY`. Such a descriptor still reports being a
terminal to `isatty`, the debug port being a serial console, which keeps stdio's output
line buffered there; its window size is the C library's default of 80 by 25.
A launcher that wants a command-line program in a window of its own asks the Loader
for that with `Loader.launch`'s `terminal`; see
[Terminal launches](../apps/shell/README.md#terminal-launches).

A stream whose far end has gone, or a slave end whose master has (closing a Terminal window
ends that Terminal), is a hangup, reported in ways a program can act on:

- A write fails with `EIO`. The debug port is the fallback for a process given no
  stream, not for one whose stream went away, so output is not diverted to the log.
- A read reports end of input rather than an error, since a reader told `EIO`
  retries while a reader told the input ended stops.
- `poll` reports both directions ready, since the read and the write both
  complete immediately; failing `poll` instead would leave a caller that polls
  around a delay spinning without one. See
  [readiness](files.md#readiness-and-poll).

Programs that keep drawing should stop when their terminal does: `top` exits when
its terminal input ends, or on a failed write if the hangup arrives while it is
drawing.

For a Stream, the status distinguishes a hangup from other failures: writing to a closed
channel returns `kPeerClosed`, and a call pending when the far end closes fails
with `kCanceled`. A slave end learns of it from `kSignalPeerClosed` on its event.

Services are started with no streams, so none can wait on a Terminal drawing through the
Compositor, or on itself. The C library asks whether standard output is a terminal before
flushing it at exit, which for any descriptor is answered without a message. The Logger avoids
logging to itself for a related reason: a service cannot answer a request from its own executor
while that executor is blocked on the request.

## Display path

The Terminal renders text into a window. The Compositor owns the display framebuffer
and combines window buffers, decorations and the cursor into it. Display drivers
(VirtioGpu, FirmwareFb and the AMD and Intel drivers) expose
[Display](../drivers/display.capnp): for each output, mode information, a shared
framebuffer pageset, damage flushes and a mode-generation watch. Pixel data stays in
shared memory; `flush` sends the changed rectangles and is required to update scanout.

See [terminal.md](terminal.md) for input and escape sequences,
[windows.md](windows.md) for buffer ownership and presentation, and
[Terminal launches](../apps/shell/README.md#terminal-launches) for independent
windows.

## The kernel console

With the `keepconsole=1` boot option, kernel diagnostics also go to a
framebuffer console when the machine has a framebuffer. The PC's debug port is a
QEMU device; physical machines decode nothing at `0xe9`, so without this console a
fault between kernel entry and a display driver would show nothing. Without the
option the console draws only panics, and the screen keeps the
[boot splash](../artwork/README.md) until the compositor's first frame.

See [console.h](../kernel/include/kernel/console.h). It draws 8x16 glyphs, scaled
for legibility on high-density panels, at the top left of the firmware's scanout.
It allocates nothing and takes no lock of its own, since `panicWrite` calls it.
Reaching the last row wraps to the first rather than scrolling, which would
require reading back write-combining memory or repainting every cell.

Device Manager calls `debugConsoleRelease` before binding a display driver, since
two writers to one scanout would corrupt both. With `keepconsole=1` the kernel
keeps drawing anyway. A panic always draws, over whatever is on screen.

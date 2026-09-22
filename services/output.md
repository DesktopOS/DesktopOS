# Logging and program output

Services and drivers use `logInfo`, `logError` and the other logging functions.
Applications use standard output and standard error for results intended for their
caller. Keeping service diagnostics independent of the Console avoids dependency
cycles while the display and terminal services start.

```text
kernel diagnostics ------------------------> debug port
service/driver logs --> Logger -------------> debug port
application stdout --> descriptor --> Stream --> Console window --> Compositor --> Display
```

## Logs

[logger.capnp](logger/logger.capnp) defines the Logger interface. A log record has a
level, tag and message. The tag defaults to the program name. Writes are one-way;
a full logging channel drops the record instead of waiting for space.

`libbase` declares the logging operations table, and `libbase-cpp` installs the RPC
client. If the client is unavailable, logging writes directly to `debugWrite`.
The Loader uses this fallback during bootstrap. The Logger explicitly selects it
to avoid logging to itself. Boot-storage services also select direct output at a
debug or trace boot threshold; see [storage diagnostics](storage.md#compression-and-sealing).

The Logger reads the `system.log` settings; the fallback does not. Both apply
`DESKTOP_LOG` overrides. The default threshold is info in a test build and
warning in a production build, in `system.log.level` and in the fallback alike.
`system.log` is [read only](../library/settings.md#read-only-domains): the Logger
reads it from the boot archive, so no settings file changes it. See
[commandline.md](../library/commandline.md) for boot-time configuration. `debugf`
is subject to filtering and normally does not reach the captured console; tests
must use `logError` for failures.

The C library's own diagnostics take the same fallback, tagged with the program
name: mlibc's panics, an unhandled C++ exception, and the line a program ends on
when it takes a signal's default action. They bypass the Logger deliberately --
`abort()` and an escaping exception are both reached from places where the RPC
stack and the allocator are the least trustworthy things in the process.

Kernel diagnostics and panic output use the architecture's debug device directly
(PC port `0xe9`, or PL011 on QEMU virt). `debugWrite` is available in production
builds. `DbgPrintf` call sites remain conditional on `DBG`. The panic reason uses
a lock-free output path because the panic may occur while a lock is held.

The first CPU entering panic claims the display and prints the reason before
requesting that other CPUs stop. Concurrent or recursive panics halt without
clearing it again. Debug builds then dump the trap frame and attempt a stack trace
of at most 16 frames; production builds skip unwinding. A blocked CPU-stop request
or unwinder can prevent these later diagnostics from completing.

## Standard streams

[Stream](console/console.capnp) provides byte input/output, terminal modes,
readiness and foreground control. Descriptors 0, 1 and 2 are ordinary entries in
`library/base-cpp/files.cpp`; `dup2` can replace them with files or other streams.
Streams reject seeking with `ESPIPE`, and a stream the process was given is asked
whether it is a terminal with `Stream.mode`.

The Loader passes initial stream channels through the auxiliary vector. A program
without supplied streams connects to the default Console, on the first read, write
or terminal request. Launchers can forward existing channels or serve redirected
descriptors as streams to their children. See the
[zsh port](../ports/zsh/README.md) for redirection and pipeline behavior.

A stream that has gone -- closing a Console window ends that Console -- is a
hangup, and the three operations answer it the way a program can act on. A write
fails with `EIO`: the debug port is the fallback for a console that could never be
reached, not for one that has gone, so output is not diverted to the log for as
long as the program runs. A read reports the end of its input rather than an
error, because a reader told `EIO` asks again and a reader told the input ended
stops. Readiness reports both directions ready, since the read that reports the
end and the write that fails both answer at once; failing `poll` instead leaves a
caller that polls around a delay with no delay left. A program that keeps drawing
is expected to stop when its terminal does: `top` leaves when its terminal input
ends, and on a failed write if the hangup arrives while it is drawing.

A hangup is told from a call that went wrong by the status: writing to a closed
channel answers `kNotFound`, and a call still pending when the far end closes is
failed with `kCanceled`.

Whether a descriptor is a terminal is answered from what the process holds and
never opens anything: a descriptor the process was given a stream for is asked,
and one nobody chose a channel for reports a terminal, because what it would write
through is the Console or the `debugWrite` fallback and both are. stdio asks this
of every stream as a program exits -- it decides how to buffer a stream before
flushing it, whether or not anything was ever written -- so a program with nothing
to say would otherwise start the Console service, window and all, on its way out.

The Loader refuses to open a service for the program that provides it, which is
what keeps the Console from becoming its own terminal; its own output takes the
`debugWrite` fallback, as a service's should. The refusal matters because the
question is asked while a program exits: the C library asks whether standard
output is a terminal before flushing it, and a service answering on the executor
it would be asking from cannot reply until that call returns. The Logger avoids
logging to itself for the same reason.

## Display path

The Console renders text into a window. The Compositor owns the display framebuffer
and combines window buffers, decorations and the cursor into it. The VirtioGpu
driver exposes [Display](../drivers/display.capnp): mode information, a shared
framebuffer pageset, damage flushes and a mode-generation watch.

Pixel data stays in shared memory. `flush` sends the changed rectangle and is
required to update scanout. VirtioGpu supports modern MMIO and PCI transports and
uses scatter-allocated backing for its framebuffer, separate from its command pool.

See [terminal.md](terminal.md) for input and escape sequences, and
[windows.md](windows.md) for buffer ownership and presentation. Logging currently
has only a debug-port target; there is one Console and no pty service.

## The kernel console

Kernel diagnostics also go to a framebuffer console when the machine has a framebuffer and no
driver has claimed it. It exists because the PC's debug port is a QEMU device: a physical machine
decodes nothing at `0xe9`, so without it every fault between kernel entry and a display driver is
a black screen.

[console.h](../kernel/include/kernel/console.h) describes it. It draws 8x16 glyphs, scaled so text
is legible on a high-density panel, into the top left of the firmware's scanout; it allocates
nothing and takes no lock of its own, because `panicWrite` calls it. Reaching the last row wraps to
the first rather than scrolling, which would mean either reading write-combining memory back or
repainting every cell.

The EFI loader fills the same scanout before handing over, so a screen that stays that colour is a
kernel that stopped before it could draw -- distinct from firmware that never ran the loader.

Device Manager calls `debugConsoleRelease` before it binds a display driver, because two writers to
one scanout produce neither picture. A panic draws anyway.

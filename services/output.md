# What output is here

There are two kinds of writing and they are not the same kind.

A **log line** is the system talking about itself. A driver saying which device it declined, a file
system saying which format claimed a volume, the kernel saying a processor came up. Nobody asked for
it, it has a level and a source, and where it goes is a matter of configuration.

A **program's output** is the program's answer. It was asked for, it belongs to whoever ran the
program, and where it goes is a matter of who ran it -- which is what redirecting means.

Today they are one stream. `printf` in a program reaches `Sysdeps<Write>`, which calls the `write`
system call, which calls `console::write`, which on the PC paints VGA text mode and mirrors to
`debugWrite`, and on the virt board *is* `debugWrite`. Kernel `printf`, `DbgPrintf`, ACPICA traces,
and a program's own answer all arrive at the same port through the same lock. A program's standard
output is a kernel system call with a destination compiled into it, so there is nothing to redirect
and nowhere to redirect it to.

This document splits them. The rest of it is what each half becomes, and the table at the end says
which phase owns which part.

## The shape

```
  kernel  printf, DbgPrintf, ACPICA, panic --> debugWrite --> 0xe9 / PL011 --> QEMU stdio
                                                    ^
                                       debugWrite system call
                                                    |
  user    log(level, ...) ---------> Logger --------+        one target today; files later
            ^                     levels, tags, configuration
            | every service, every driver
            |
          printf --> fd 1 --> Stream --> Console --> Window --> Compositor --> Display --> VirtioGpu
            ^                            glyphs      one         places and    framebuffer
            | every app                  scrolling   window      composites    pageset
```

Two streams, two destinations, and on both machines the same code reaches them. The left column is
what a thing is; the arrows are all channels except the one marked as a system call.

## The kernel gives up its console

`desktop::kernel::console` exists to paint VGA text mode at `0xb8000`. Once user space owns the
display nothing else may paint behind it, so the abstraction goes: `kernel::console` disappears, the
kernel's `printf` reaches `debugWrite` directly, and the PC's panic banner loses its framebuffer half
and becomes what the virt board's already was.

That last part is a real loss and it is the right one. **A panic is a log.** It is the system talking
about itself at the highest level there is, and a log belongs on the log port. The white-on-red screen
was worth having when the framebuffer was the only place a panic could be seen; it is not worth
holding a device hostage for. It is also what lets the PC run `-vga none`, which is what stops QEMU
opening a second display nothing draws into.

What survives is the part that mattered: `panicWrite` still takes no locks and shares no state,
because a panic can arrive with any of the machine's state half written.

## The port always works

`debugWrite` compiles to an empty function without `DBG`, which means that today the whole of user
space's output disappears in a build without it. Only the unconditional `-DDBG` in the top-level
build hides that.

So `debugWrite` stops being conditional and `DbgPrintf` stays conditional. The distinction is between
*emitting a byte*, which the system must always be able to do because a panic and a log both need it,
and *tracing by file and line*, which is a debugging aid and compiles away at its call sites.

## Services and drivers log. Apps print.

This is the rule the rest of the design rests on, and it is not a matter of taste.

The Console is a program. It reaches a Display, which is a driver, which the Device Manager bound to
a device, which on the PC it found through the PCI bus driver. If any of those wrote through `printf`
they would be writing through the console they are bringing up -- a program blocking on a service
that is blocked on it. Nothing in the console's dependency graph prints, so there is no cycle, and
the rule is what guarantees that rather than something to check afterwards.

It falls out the same way the design does. A driver declining a device is the system talking about
itself; `apps/test` reporting what it found is the answer somebody asked for. The two were only ever
the same call because there was only ever one stream.

## A log line

```capnp
enum Level { trace; debug; info; warning; error; fatal; }

interface Logger {
  write @0 (level :Level, tag :Text, message :Text) -> () $Rpc.oneWay;
  setLevel @1 (tag :Text, level :Level) -> ();
}
```

A **tag** is who is speaking. It defaults to the program's own name, which is what almost every
existing call site already spells out by hand in its format string -- so the conversion is mostly
deletion. A **level** is how much it matters. What a target does with either is the target's business.

**Logging is one-way.** A log line is fire-and-forget: a caller that waited for an acknowledgement
would be a caller whose speed is set by the logger's, and a service logging inside a request would be
adding a round trip to every one of them. `base::rpc::Client::notify` already sends a `kOneWay`
message and the server loop already lets one through to a handler; what does not exist is a way to
*say so in a schema*, which is a method annotation and a branch in the generator.

**And lossy.** A channel's queue is bounded, and a full one means the line is dropped rather than the
caller blocked. That is the correct trade for a log and the wrong one for everything else, which is
why it is a property of this interface and not of the RPC layer.

### Reaching it from below the RPC stack

The C library's system dependencies live in `libbase`, and the RPC stack is linked above it. A
sysdep cannot reach an executor or a Cap'n Proto client, and neither can anything else in `libbase`.

This is the same obstacle files met, and it takes the same answer: a small table of function pointers
in `<base/log.h>` that `library/base-cpp/log.cpp` installs from a static constructor, and which a program
linking none of it leaves empty.

What is different is the fallback. An empty file table means `ENOSYS` -- a program with no file
library genuinely cannot open a file. But a program with no log library can still *log*, because the
kernel's port is one system call away. So the empty table is not an error here: it formats the line
and calls `debugWrite` itself.

That fallback is load-bearing beyond the layering. The Loader is the service registry: it has no
bootstrap channel to open a service on, being the thing services are opened through, so everything it
says takes the fallback -- as does everything anything says before the Logger has been started, and
everything the Logger says about itself.

**The fallback filters too, and with a threshold of its own.** The Logger's filter cannot answer for
lines that never reach it, so `<base/log.h>` carries a second threshold that defaults to info the way
the Logger's default does.

The two are set from one place. `log=` on the kernel command line reaches the Logger's filter, in
`DESKTOP_LOG` in every process's environment, and reaches this threshold in the same variable read
by `libbase` itself -- so `log=debug,Loader=trace` means the same thing to a line that took the
fallback as to one that went through the Logger. `library/commandline.md` says how it gets there.
What does not reach the fallback is `Log.json`, which is read by the Logger and by nothing else: a
program that never sends it a line never hears about it. Fixing that means the Loader logging to the
Logger through its own `connectTo`, which is a thing it can do and a thing nothing needs yet.

## A console

```capnp
interface Stream {
  write @0 (data :Data) -> (written :UInt32);
}
```

`Stream` is the interface `services/files.md` reserved for the things that are not files: *"A
terminal, a pipe and a socket are not files and are not mappable. When they exist they get a `Stream`
interface, and a `Directory` will hand out either."* This is the first of them.

**The channel a caller gets from opening `"console"` speaks `Stream` directly.** There is no wrapper
interface handing one out, because a channel is already one per caller and a caller is already an
identity -- a second object to ask for a first one would be a second name for the thing the caller is
holding.

A descriptor is then a `Stream` and redirection is which one a process was given. The three a program
starts with arrive the way every other handle does: in the auxiliary vector, put there by whoever
built the process. A program given none opens `"console"` itself and gets the default, which is what
makes the common case cost the Loader nothing.

**Writing stops bypassing the descriptor table.** `Sysdeps<Write>` used to go straight to the
console system call, and the descriptor table used to carve descriptors 0 through 2 out of the
table it answers for. Both existed because the console was not reachable any other way. Once it
was, `FileOperations` grew a `write`; the three descriptors became ordinary entries in phase 7 --
which is the whole of what made `>` possible, and `ports/zsh/README.md` is where the rest of that
is written down. A descriptor is one thing throughout: `dup2` may put a file where standard output
was, and a program launched afterwards is given whatever that descriptor has become.

## A display

The console draws glyphs; it does not drive a device. What it draws into is a `Display`:

```capnp
interface Display {
  mode  @0 () -> (width :UInt32, height :UInt32, stride :UInt32);
  frame @1 () -> (pages :UInt32 $Rpc.handle(pageset), size :UInt64);
  flush @2 (x :UInt32, y :UInt32, width :UInt32, height :UInt32) -> ();
}
```

A pageset and a rectangle. Writing to the screen is writing to memory, and `flush` says which part of
it changed -- which is the same bargain `File.map` makes, for the same reason: the bytes should cross
no channel.

**One driver, both machines.** `virtio-gpu-device` on the virt board's MMIO transport and
`virtio-gpu-pci` on q35, which is exactly the split `VirtioBlock` already spans between
`dt:virtio,mmio` and `pci:1af4:1001`. The transport, the queue and the PCI capability walk are all
written; a GPU is one more device id and one more command set over them.

That choice is worth saying out loud, because the PC has a text mode console already and the virt
board has nothing. Taking VGA text mode on the PC would have been most of a day's work and left the
two machines sharing no code, with the aarch64 console still to write from nothing. The virtio device
is more work once and then it is done twice.

**The framebuffer is scattered memory the driver mints.** `RESOURCE_ATTACH_BACKING` accepts one
physical run after another, so the driver asks the kernel for a fully resident pageset and its page
addresses, combines neighbouring pages into runs, and attaches those. Its manifest carries
`scatter-memory`; the Device Manager's contiguous DMA pool remains the quarter-megabyte command
area rather than being made large enough to hold a screen.

## What is not here

Named so that their absence is a decision rather than an oversight.

**Input.** There is no UART receive path, no keyboard driver, no `read` on a console and no line
discipline anywhere in the tree. Descriptor 0 answers end-of-file, as it already does -- it has an
auxiliary tag and a `Stream` slot of its own, so that adding input is adding a reader rather than
adding a descriptor. An interactive
console is a subsystem of its own and not an extension of this one: it needs an interrupt, a ring
buffer, echo, and a decision about canonical mode, none of which the write path shapes.

**File targets for the log.** The Logger's target list is built to grow and has one entry. A second
one that writes a file needs writing to work, which is `services/files.md` phase 9 and not done.

**Pipes.** `Stream` is the interface a pipe would have, and a pipe is two of them and a buffer. It is
not needed until something can spawn a pipeline.

**More than one console.** One console, one screen. Which window a program's output belongs to is a
question that needs windows, and `services/windows.md` is where the answer is being built: the
console draws into one of them now, and a second console is a second terminal rather than a second
window.

**Terminal control.** No termios, no `ioctl`, no cursor addressing or color from user space. The
kernel's console had color and cursor calls that no system call ever exposed, and they go with it.
What the console becomes when a line editor needs those things back is `services/terminal.md`.

## Phases

| | | |
|---|---|---|
| 0 | This document | done |
| 1 | The system call splits: `debugWrite` replaces the console call, and the kernel's console goes | done |
| 2 | One-way methods; the Logger, its client library and its configuration | done |
| 3 | Every service and every driver logs instead of printing | done |
| 4 | `VirtioGpu` and the `Display` interface, on both machines | done |
| 5 | The Console, `Stream`, and descriptors 0 through 2 | done |
| 6 | Handles at process creation, and redirection through the Loader | done |
| 7 | Descriptors 0 through 2 as ordinary entries, so a shell can redirect | done |

Phase 1 changes nothing anyone can see: the same bytes reach the same port, and only the path they
take is different. That is the point of doing it first -- the seam has to exist before either half
can move, and a phase whose output is identical to its input is a phase that can be checked exactly.

Phase 3 is a prerequisite for phase 5 rather than a cleanup after it, for the reason the rule above
gives: the console cannot come up underneath programs that print.

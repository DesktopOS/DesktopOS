# Attention

A program asks another for attention by posting an event to its attention
object: an interrupt (Ctrl-C at a terminal), a request to terminate, a hang-up
(its terminal went away) or a window change. Every process has exactly one. The
events are `SIGINT`, `SIGTERM`, `SIGHUP` and `SIGWINCH` without asynchronous
delivery: nothing stops a thread to run a handler, so the object holds what was
posted until the process looks, and the kernel itself only ever sets bits, drops
events or ends the process.

The interface is [attention.h](../common-include/base/system/attention.h), with
the event bits in [object.h](../common-include/base/system/object.h). The kernel
side is [object/attention.cpp](object/attention.cpp) and
[syscall/attention.cpp](syscall/attention.cpp).

## Actions

What a posted event does is the target's choice, made with `attentionSetAction`
for each event:

| Action | Effect of a post |
|---|---|
| `kDefault` | An interrupt, a request to terminate or a hang-up ends the process at once with 130, 143 or 129, the exit code a shell reports for the signal; a window change is dropped. |
| `kIgnore` | Dropped. |
| `kCatch` | The event's bit is set on the object until the process takes it. |

The defaults mean a program that never thought about any of this behaves as a
POSIX program with default dispositions does, whatever runs in it and whether
or not it ever reaches a call that could notice: one spinning in a loop still
ends when interrupted.

A caught event is a condition, not a count: posting it again before it is taken
changes nothing, so one take answers any number of posts. `attentionTake`
clears and returns the caught events named, atomically, so of several threads
taking at once exactly one gets each. Ignoring an event that is waiting drops
it, and returning one to `kDefault` takes the default for it then, as POSIX has
a pending signal whose handler is reset.

Ending the process is `processTerminate`'s path, not an exception: nothing is
offered to a handler or the supervisor, and the Loader logs nothing. The parent
learns of it from the exit code.

## Watching and taking

The object's signals are the caught events not yet taken, so a thread waits for
them through a port like any other source: `attentionOpen` returns a handle that
`objectWaitAsync` binds. A handle only watches; taking events and choosing
actions are calls on the calling process's own object, so a handle that left the
process gives no control over it.

## Posting

`attentionPost` takes a process handle, which must carry
`ProcessRights::kAttention`. Since the default for three of the four events ends
the process, the right is given where `kTerminate` is: `Loader.launch` gives both
to whoever launches a program ([loader.capnp](../services/loader/loader.capnp)).
`kCurrentProcess` carries every right, so a process posts to itself, and a post
that ends the caller's own process does not return.

The system process has no attention object.

## Testing

`tools/run.py test <arch> --headless` runs `attention` in
[attention.cpp](../apps/testsuite/attention.cpp), each scenario in a child:
each default, with the exit code it ends with; ignoring; catching, watching
through a port, posting twice before a take, and taking part of what is waiting;
ignoring a waiting event and restoring the default for one; and from the
parent, a post refused without `kAttention`, a caught request to terminate the
child waited for, and an interrupt ending a child that never looks.

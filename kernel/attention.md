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

## The C library

[attention.cpp](../library/base/attention.cpp) builds `SIGINT`, `SIGTERM`,
`SIGHUP` and `SIGWINCH` on the object; [`<base/signal.h>`](../user-include/base/signal.h)
is the contract.

`sigaction` sets the kernel's action: a handler catches the event, `SIG_IGN`
ignores it and `SIG_DFL` restores the default. A caught event waits on the object
until one of the program's threads takes it, at a *dispatch point*, and runs its
handler there, on that thread:

- A blocking call. Every wait the C library makes for something outside the
  process is a port wait, and each binds the attention object beside its
  sources, for the caught events the thread does not hold. When that binding
  reports, the call takes what is waiting, outside every lock it holds, runs the
  handlers and then fails with `EINTR`, or carries on for a handler with
  `SA_RESTART`. `poll`, `select`, `epoll_wait`, `nanosleep`, `sigsuspend`,
  `pause` and `connect` fail with `EINTR` whatever the flag says, as POSIX has
  them; a read or write that moved some bytes reports those instead. The
  blocking calls are reads and writes of pipes, pseudoterminals and sockets,
  `accept`, `connect`, `send` and `recv` and their relatives, `poll`, `select`,
  `epoll_wait`, sleeps, `waitpid`, `sigsuspend`, `pause` and `sigtimedwait`.
- `sigprocmask` releasing a signal that is waiting.
- The attention thread, for a program that starts it with
  `startAttentionThread`: it waits on the object and runs handlers as events
  arrive, beside the program's other threads, so a program busy in a loop that
  only checks a flag its handler sets still hears of them. Every blocking call
  that was waiting when one ran then fails with `EINTR` unless the handler had
  `SA_RESTART`, so a thread blocked in a read learns of it as the thread a
  POSIX kernel chose would.

One thread takes each event, so a handler runs once however many threads were
waiting. While a thread runs a handler nothing more is dispatched on it, as a
signal is held during its own handler.

`sigprocmask` (and `pthread_sigmask`, the same per-thread mask) holds signals:
a thread holding one does not take it. While any thread holds an event the
library tells the kernel to catch it, whatever `sigaction` says, so it waits
instead of taking its default; whoever takes it then runs the handler or, for
`SIG_DFL`, ends the program as the kernel would. `sigpending` reports what is
waiting, `sigtimedwait` and `sigwait` take it without running a handler, and
the masks of `pselect` and `epoll_pwait` are held for the wait.

`raise` and `kill` of the calling process run the handler at once, on the
calling thread. One the thread holds, or one with no handler, is
posted to the process's own object instead, so it waits or takes the kernel's
default. `kill` of a child `posix_spawn` started posts to its object, and
`SIGKILL` ends it ([spawn.cpp](../library/base-cpp/spawn.cpp)); any other
process ID is `ESRCH`, since an ID is not a handle.

Limitations:

- Calls served over a channel, such as reads of regular files and of standard
  streams given as channels, mutex and condition variable waits, and calls to
  services, are not dispatch points.
- A handler must return. One that leaves by `siglongjmp` leaves its thread
  marked as handling and the lock that orders dispatch held.
- A thread that ends holding a signal leaves it caught for the rest of the
  process.
- Threads do not inherit their creator's mask; each starts holding nothing,
  the attention thread included.

## Testing

`tools/run.py test <arch> --headless` runs `attention` in
[attention.cpp](../apps/testsuite/attention.cpp), each scenario in a child:
each default, with the exit code it ends with; ignoring; catching, watching
through a port, posting twice before a take, and taking part of what is waiting;
ignoring a waiting event and restoring the default for one; and from the
parent, a post refused without `kAttention`, a caught request to terminate the
child waited for, and an interrupt ending a child that never looks. Then the
C library: a handler ending a pipe read with `EINTR`, and with `SA_RESTART`
letting it finish; a sleep ended with its remaining time; `poll` and `pause`
ended whatever `SA_RESTART` says; an ignored request to terminate; a held one
waiting without a handler, then run when released, and a raised, held
interrupt; `sigwait`; the attention thread running a handler while the program
spins; and `kill` of a child, refused for any other process, with `waitpid`
interrupted.

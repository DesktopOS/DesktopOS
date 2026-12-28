# Attention

A program asks another for attention by posting an event to its attention
object: an interrupt (Ctrl-C at a terminal), a request to terminate, a hang-up
(its terminal went away), a window change, an alarm, a child that ended or a
request to stop (Ctrl-Z at a terminal). Every process has exactly one. The events
are `SIGINT`, `SIGTERM`, `SIGHUP`, `SIGWINCH`, `SIGALRM`, `SIGCHLD` and `SIGTSTP`
without asynchronous delivery: nothing stops a thread to run a handler, so the object holds what was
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
| `kDefault` | An interrupt, a request to terminate, a hang-up or an alarm ends the process at once as `SIGINT`, `SIGTERM`, `SIGHUP` or `SIGALRM` would (`signalledExitCode` in [process.h](../common-include/base/system/process.h)), which `waitpid()` reports with `WIFSIGNALED` and a shell as 130, 143, 129 or 142; a window change, a child that ended or a request to stop is dropped, as POSIX discards a stop no job-control shell could resume. |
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
`ProcessRights::kAttention`. Since the default for most events ends
the process, the right is given where `kTerminate` is: `Loader.launch` gives both
to whoever launches a program ([loader.capnp](../services/loader/loader.capnp)).
`kCurrentProcess` carries every right, so a process posts to itself, and a post
that ends the caller's own process does not return.

The system process has no attention object.

### Children that ended

The kernel posts a child that ended. `attentionReportExit` names a process, through a
handle with `kObserve`, whose end is posted to the caller's own object once its exit
code can be read; one whose code can already be read is posted at once. Between a
process's last thread ending and then, the kernel frees what the process held, and a
report asked for meanwhile waits too. A process reports to one object, the last named.
The kernel's parent of a program is the Loader, which creates every process, so the
launcher names its children here instead: `posix_spawn` does for each child it starts.

The post follows the wake of the child's waiters, since its exit code can be read only
from then, so a launcher woken by the child's end may run on before the post arrives,
and a handler that collects with `WNOHANG` always finds the child it was posted for.

## The C library

[attention.cpp](../library/base/attention.cpp) builds `SIGINT`, `SIGTERM`,
`SIGHUP`, `SIGWINCH`, `SIGALRM`, `SIGCHLD` and `SIGTSTP` on the object; [`<base/signal.h>`](../user-include/base/signal.h)
is the contract.

`sigaction` sets the kernel's action: a handler catches the event, `SIG_IGN`
ignores it and `SIG_DFL` restores the default. A caught event waits on the object
until one of the program's threads takes it, at a *dispatch point*, and runs its
handler there, on that thread:

- A blocking call. Every wait the C library makes for something outside the
  process is a port wait, and each binds the attention object beside its
  sources, for the caught events the thread does not hold. An epoll set's waits
  share its port, so each thread's binding there stays between them
  (`SharedAttentionWatch` in [`<base/signal.h>`](../user-include/base/signal.h))
  rather than being made and cancelled around every `epoll_wait`. When that binding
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
signal is held during its own handler. The handler runs with its `sa_mask` and,
unless `SA_NODEFER`, its own signal added to the thread's mask, and the mask the
thread had is restored when it returns, whatever the handler changed it to; what
that releases is delivered then.

`sigprocmask` (and `pthread_sigmask`, the same per-thread mask) holds signals:
a thread holding one does not take it. While any thread holds an event the
library tells the kernel to catch it, whatever `sigaction` says, so it waits
instead of taking its default; whoever takes it then runs the handler or, for
`SIG_DFL`, ends the program as the kernel would. `sigpending` reports what is
waiting, `sigtimedwait` and `sigwait` take it without running a handler, and
the masks of `pselect`, `ppoll` and `epoll_pwait` are held for the wait. One of
those whose mask releases a signal that is already waiting runs its handler and
returns `EINTR`, as `sigsuspend` does.

A language runtime that takes attention events itself, on a thread of its own waiting on the
object as Go's does, claims them with `__desktop_claimAttention` ([`<base/signal.h>`](../user-include/base/signal.h)).
A claimed event is caught whatever `sigaction` records, and the library leaves it alone: no
blocking call, release by `sigprocmask` or attention thread takes it, and no thread's mask holds
it. Giving the claim back restores the action `sigaction` records.

`setitimer(ITIMER_REAL)` and `alarm` post `SIGALRM` to the process's own object
from a thread the library starts when one is first armed
([alarm.cpp](../library/base/alarm.cpp)); a kernel timer's expiry runs where ending
a process is not allowed. Periods that pass before the thread looks are one alarm.
`ITIMER_VIRTUAL` and `ITIMER_PROF` count processor time, which nothing measures per
process, and their signals exist to interrupt whatever runs, which nothing here
can, so arming one fails with `ENOSYS`.

`SIGCHLD` arrives for each child `posix_spawn` started, once it can be collected, and as
the caller stops or resumes one. A handler learns only that one or more changed, so it
collects with `waitpid(-1, &status, WNOHANG)` until that finds none, as on any system
that coalesces signals.

Ignoring `SIGCHLD`, or catching it with `SA_NOCLDWAIT`, leaves no child to collect, as
POSIX has it: `waitpid` of a child waits for it to end and fails with `ECHILD`, and of
any child waits until none is left and fails the same way. Nothing watches for ended
children in between, so each keeps its handle until the process next starts, waits
for or signals a child ([spawn.cpp](../library/base-cpp/spawn.cpp)). Restoring the
default collects again, from the children that end after it.

`raise` and `kill` of the calling process run the handler at once, on the
calling thread. One the thread holds, or one with no handler, is
posted to the process's own object instead, so it waits or takes the kernel's
default. A stop signal raised at the caller is discarded, as POSIX discards one
nothing could resume. Each process is its own process group, so `kill(0, …)` and the
negated ID of the caller name it too, and the negated ID of a child names that child.
`kill` of a child `posix_spawn` started posts an attention signal to its object, and
`SIGKILL` ends it ([spawn.cpp](../library/base-cpp/spawn.cpp)). `SIGSTOP`, `SIGTSTP`,
`SIGTTIN` and `SIGTTOU` stop it, suspending its threads whatever its handlers are,
and `SIGCONT` resumes it; `waitpid` reports each to a caller that asks with
`WUNTRACED` or `WCONTINUED`. Any other signal is `EINVAL`. Any other process is reached through
the Loader, which holds every program's handle, for a caller given `loader:signal`, as full
access is: an attention signal is posted to it and `SIGKILL` ends it, while stopping and resuming
it is `EINVAL`. The Loader refuses an essential program, and the caller without the scope, with
`EPERM`; the kernel's process and the Loader's, which it did not start, are `EPERM` too, and an ID
naming no process `ESRCH` ([ending a chosen program](../library/loader.md#ending-a-chosen-program)).

A request to stop (`SIGTSTP`) is posted by a terminal's Ctrl-Z, to its session, as an
interrupt is: a job-control shell catches it and stops its foreground job. Nothing
else posts it, and its default drops it.

Nothing else sends a signal. A handler for any other signal, such as `SIGUSR1`
or `SIGPROF`, runs only when the program raises it. `sigaction` accepts it,
since programs commonly install one cleanup handler for every signal that would
end them, and notes it at debug level. What would wait for one in silence is
refused instead, each refusal logging a warning once per process: `kill` of
a process the Loader did not start or with a signal the process cannot receive, arming a
processor-time timer, and `sigwait` or `sigtimedwait` on a set holding no
attention signal, which is `EINVAL`. `SIGKILL` and `SIGSTOP` cannot be caught
or ignored.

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
- `SIGCHLD` comes only for children `posix_spawn` or zsh started. A program that
  calls `Loader.launch` itself names each child with `attentionReportExit`.
- A handler's `siginfo_t` carries only the signal number: no sender, child or
  status.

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
spins; `kill` of a child, refused for an ID naming no process, with `waitpid`
interrupted; an alarm ending a child, a caught repeating one ending `pause`
twice, `getitimer` and disarming, a profiling timer and a `sigtimedwait` for
`SIGUSR1` refused, by `sigwait` returning the error; `SIGCHLD`
for a spawned child, with `SIGKILL` refused to `sigaction`; and children left
uncollected by ignoring `SIGCHLD` and by `SA_NOCLDWAIT`, then collected again with the
default. Then `kill` from the suite of children it launched through the Loader rather than
`posix_spawn`, which the Loader signals for it: a request to terminate and `SIGKILL` each ending
one, `SIGUSR1` and `SIGSTOP` refused, and DesktopFs refused as essential.

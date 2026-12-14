# Local sockets

`AF_UNIX` sockets are channels between programs. A connected socket holds one end of a
channel and its peer the other; nothing runs between them, so a byte sent is a message
the peer's process reads straight from the kernel. Descriptors passed with
`SCM_RIGHTS` travel as handles in the same messages. A named socket meets its peers
through the file system holding its name, which hands each connection's channel to the
listening socket and then has no further part in it.

The C library implements them in
[localsockets.cpp](../library/base-cpp/localsockets.cpp), beside the network service's
sockets in the same descriptor table ([files.md](files.md#libc-descriptors-and-concurrency)).

## Connections

`socketpair(AF_UNIX, type, 0, fds)` makes a channel and gives each socket an end.
`SOCK_STREAM`, `SOCK_SEQPACKET` and `SOCK_DGRAM` are accepted, with `SOCK_NONBLOCK`;
`SOCK_CLOEXEC` changes nothing, since no program image replaces another. Another family
fails with `EOPNOTSUPP`.

**Streams.** A write is sent as messages of up to the kernel's 64 KB limit, taken
directly from the caller's buffer where one iovec holds a whole message. A read takes
bytes with `channelReceive`'s partial mode (see
[channel.h](../common-include/base/system/channel.h)), which takes as many bytes as
fit from the head message and leaves the rest queued. The C library therefore holds
no bytes back for a socket: the channel end's `kSignalReady` is the truth about whether
there is more to read, a socket passed to another process takes everything unread with
it, and two readers each take separate runs of bytes. A read continues into later
messages while they are already queued and stops at the first wait, except under
`MSG_WAITALL`.

**Records.** `SOCK_SEQPACKET` and `SOCK_DGRAM` send one message per record and read one
whole, truncating it to the buffer and setting `MSG_TRUNC` as Linux does. A record can
hold up to 64 KB less what descriptors sent with it take; a larger one fails with
`EMSGSIZE`. An empty record is a message like any other.

**Waiting.** A blocked send waits for the channel end's `kSignalWritable`, which the
kernel sets while a message of the largest size fits in the peer's queue of up to 1 MB
or 256 messages. A blocked receive waits for `kSignalReady`. Either waits on a port of
its own and holds no lock while it does, and `kSignalPeerClosed` ends both.
`SO_RCVTIMEO` and `SO_SNDTIMEO` bound the waits and then fail with `EAGAIN`.
`O_NONBLOCK` comes from `SOCK_NONBLOCK` or `fcntl`, and `MSG_DONTWAIT` makes one call
nonblocking. A nonblocking send of a stream refused for room it does not have sends
nothing, even when a smaller part would fit.

**The end.** Closing the last descriptor closes the channel end. The peer reads what is
left and then the end of the stream (zero), and its sends fail with `EPIPE`; there is
no `SIGPIPE`. `shutdown(SHUT_WR)` on a stream sends a *mark*, a message with neither
bytes nor handles, which a partial read never takes: every read reaching it returns
zero, and it keeps the peer readable, so the end stays reported as Linux reports it.
Records have no way to tell a mark from an empty record, so shutting one down for
writing only refuses this socket's later sends. `SHUT_RD` makes reads with nothing
queued return zero rather than wait; the peer is not told.

A shutdown is also recorded in the user bits of the socket's own channel end, set
with `channelSignal` ([channel.h](../common-include/base/system/channel.h)), so it
belongs to the socket rather than the process, as on Linux. They are readiness's
bits (see `kShutRead` in [localsockets.h](../library/base-cpp/localsockets.h)): shut
for reading is readable, shut for writing is writable, and both is hung up. So a
thread already waiting to receive on the socket, in this process or another holding
it, wakes and reads zero, a waiting send fails with `EPIPE`, and `poll()` and epoll
report the change. A socket that arrives already shut down is shut down in its new
process too. A send checks the bits only when it would wait, so one sent while
another process shuts the socket down for writing can still go out.

**Readiness.** `poll()` and epoll watch the channel end itself: its
`FileOperations.readinessSource` is a duplicate with only the observe right, and
[readiness.h](../user-include/base/readiness.h) reads `kSignalReady` as readable,
`kSignalWritable` as writable and `kSignalPeerClosed` as all three bits. A socket with
no channel yet (unconnected) has no source and is always ready.

**What a socket reports.** `fstat` reports `S_IFSOCK`; seeking is `ESPIPE`.
`getsockopt` answers `SO_TYPE`, `SO_DOMAIN`, `SO_PROTOCOL`, `SO_ERROR` (always zero),
`SO_ACCEPTCONN`, `SO_RCVBUF` and `SO_SNDBUF` (the 1 MB queue), the two timeouts,
`SO_PEERCRED` and, for a connection to an [application socket](#application-sockets),
`SO_PEERSEC`. There is one user, so a peer's credentials are this process's user and
group; the process is this one for a `socketpair()` and zero, unknown, otherwise.
Setting `SO_RCVBUF`, `SO_SNDBUF`, `SO_PASSCRED` or `SO_REUSEADDR` is accepted and
changes nothing. `FIONREAD` reports the bytes queued for a stream, from `objectInfo`,
and the next record's size for the others.

## Passing descriptors

`sendmsg` with an `SCM_RIGHTS` control message passes up to 64 descriptors in one call,
the kernel's limit on handles in a message, and fewer with files among them, since a file
takes two (`ETOOMANYREFS` past that). Each travels as new handles of its own, so the sender
keeps its descriptor and the two then share what it refers to.

### Messages

A message carrying descriptors begins with a header giving their count and one record
per descriptor (its kind, its socket type, how many handles it took, and a file's or
device's flags and what `fstat` reports of a device), followed by the bytes. Every other message is bytes only. The kernel tells a reader which is which:
only a message carrying descriptors has handles, and a read offering no room for
handles is refused one with `kBufferTooSmall`, so the reader takes it whole into a
buffer of its own and copies its bytes on. See `PassedHeader` in
[localsockets.cpp](../library/base-cpp/localsockets.cpp).

On a stream, the descriptors go in a message with the first byte of the write, which
they arrive with, and the rest of the write follows as ordinary messages. A read that
already holds bytes stops before a message carrying descriptors, so descriptors are
delivered with the first byte after them, as Linux attaches them to the first byte of
the write that sent them. Sent with no bytes, they are dropped, as on Linux. On a
record socket they share the record's one message.

All the descriptors one read takes are reported in one `SCM_RIGHTS` control message.
Those the control buffer has no room for are closed and `MSG_CTRUNC` is set.
`MSG_PEEK` copies the bytes of a message carrying descriptors without the descriptors.

### What can be passed

| Descriptor | Travels as |
|---|---|
| A connected local socket | A duplicate of its channel end |
| A listening local socket | A duplicate of the channel its connections arrive on |
| An unconnected local socket | Nothing: the receiver gets a new unconnected socket of the same type |
| A handle descriptor ([`wrapHandle`](files.md#handle-descriptors)) | A duplicate of its handle, with its rights, and for a [memory file](files.md#memory-files) the page holding its length, position and seals |
| A regular file | A new `File` channel on it (`File.clone` in [filesystem.capnp](filesystem.capnp)) and the page holding its position, with its access mode and `O_APPEND` |
| A device ([`/dev`](files.md#devices)) | A new `Stream` channel to it (`Stream.clone` in [terminal.capnp](terminal/terminal.capnp)), with its access mode and what `fstat` reports of it |

A passed file is a description of the receiver's own, on its own channel to the file
system, which allows what the sender's did: a file opened for reading cannot be written
through it. It shares the sender's position, as Linux's sender and receiver share one open
file description and its offset; see [libc descriptors](files.md#libc-descriptors-and-concurrency).
Its byte-range and whole-file locks are its own. Its bytes and length are the file's, shared
with every other description. A passed device is the device opened again: `/dev`'s devices
keep nothing between calls.

Anything else fails with `EOPNOTSUPP` and sends nothing: directories, pipes,
network sockets, standard streams, memory descriptors such as a here-document's, event
counters and watch sets. A socket bound but not yet listening is refused too.

The same descriptors can be given to a child at a chosen number above standard error
with `posix_spawn`'s `dup2` action, or as its standard input, output or error, which sends
them together, framed the same way, on a channel the child is given at its start
([the C library](../library/README.md#the-c-library)). The child then reads, writes and polls
what it was given itself, with no process between it and the file system, the device's
service or the socket's peer (`base::spawn` in [spawn.h](../user-include/base/spawn.h)).

A passed socket shares the channel end with the sender's, and with it the
[shutdown](#connections) bits, but what the C library keeps beside it is per process:
`O_NONBLOCK`, the timeouts and the names. A socket passed through a handle without
`kSignal` cannot set the bits, so its shutdown stays in its own process.

The kernel refuses to send either end of a channel through that channel, so a socket
cannot be passed over itself or its peer (`EINVAL`). Nothing detects longer cycles,
such as each of two sockets sent through the other: their channels then hold each
other and are never freed, where Linux's garbage collector would find them.

## Names

A named socket's name is a directory entry of kind `socket`
([filesystem.capnp](filesystem.capnp)), and the file system serving that directory is
where its peers meet. Three `Directory` calls carry the meeting, each made on the
directory holding the name, which the C library walks to as it does to create a file:

- `bind()` asks `Directory.bind` to make the name, which nothing listens on yet. A name
  that exists fails with `EADDRINUSE`, as on Linux, including one a socket that has
  since closed left behind; programs remove it first.
- `listen()` makes a channel, keeps one end and gives the other to `Directory.listen`.
  From then on the file system sends each connection down it. The C library walks to
  the name again for this, by the absolute path `bind()` resolved, so a working directory
  changed between the two does not matter.
- `connect()` makes a channel, keeps one end and gives the other to
  `Directory.connect`, which sends it down the listener's channel as a message with no
  bytes and one handle. The connection is complete when `connect()` returns; `accept()`
  takes the message and makes a connected socket of the handle. The file system has no
  further part in it.

So a listening socket's queue of connections not yet accepted is its end of that
channel: it is readable while connections wait, and `listen()`'s backlog is the
channel's limit of 256 messages rather than the number given. `connect()` to a full
queue fails with `EAGAIN` rather than waiting.

`connect()` fails with `ENOENT` for a missing name, `ECONNREFUSED` for a name that is
not a socket or that nothing listens on, and `EPROTOTYPE` when the listener's type
differs. A listener lasts until its socket closes its end of the channel, whatever
becomes of the name: removing the name stops new connections and leaves the listener
and its connections as they were, as on Linux. `stat()` reports a socket's name as
`S_IFSOCK`, `readdir()` as `DT_SOCK`, and `open()` fails with `ENXIO`. If the file
system holding the name exits, its listeners' channels close, and `accept()` fails with
`ECONNABORTED` once the connections already sent are taken.

`getsockname()` reports the path as `bind()` was given it, and a socket that connected
reports the path it connected to as its peer. An accepted socket's peer is unnamed: the
connecting socket's own name is not sent.

### Where names can be made

Only [tmpfs](tmpfs/tmpfs.cpp) holds sockets' names, so they can be made under `/tmp`.
The volumes' formats (desktopfs and FAT) have no kind of entry for them, so `bind()`
there fails with `EOPNOTSUPP`, and the boot archive and the namespace's own
directories are read-only (`EROFS`). `/dev` holds the [service sockets](#service-sockets) and
the [application sockets](#application-sockets). A program that puts its socket beside its other
files, as `gpg-agent` does under `~/.gnupg`, fails there and needs pointing at `/tmp`.
Supporting a volume needs a `socket` object in its format; the listeners would still
live in the memory of the file system service, so a name kept across a boot would refuse
connections until something listened on it again, as a stale name does on Linux.

### Service sockets

A few names in `/dev` are sockets a service answers rather than a listening program:
`/dev/ssh-agent`, the [key agent](keys.md#the-ssh-agent-protocol), and `/dev/docker`, Docker's
engine in [Linux](machines.md#docker). Connecting to one, PosixFs
answers `Directory.connect` with the name of a service and a *facet*, the protocol the connection is
to speak, and drops the channel it was sent; the C library then opens that service itself
(`ServiceRegistry.open` in [service_registry.capnp](loader/service_registry.capnp)) and makes a
connected stream socket of the channel it is given. So the service learns who connected from the
Loader, as it does for any open, and may refuse a program that was not given it: `connect()` then
fails with `EACCES`. A socket listening in `/tmp` could not do this, since a listener learns nothing
of who connects, and each sandbox sees a `/tmp` of its own.

The service reads and writes the channel's bytes as the peer of a stream socket would, so the
program cannot tell the difference. Only streams connect (`EPROTOTYPE` otherwise), and these names
are fixed when PosixFs is built (`Content::kService` in [posixfs.cpp](posixfs/posixfs.cpp)).

### Application sockets

An [installed application](../library/loader.md#installed-bundles) can listen in `/dev` on the name
of its bundle, so that its own command, started from a terminal, and the person's other programs
reach it although it runs in a sandbox with a `/tmp` of its own. Its manifest declares the name:

```json
{"program": "tailscale", "uses": ["sockets:dev/tailscale"]}
```

A manifest that names any other application's socket is refused, so two applications never want one
name. The calls are the usual ones: `bind()`, which makes nothing yet, `listen()`, `accept()`, and
`connect()` from the other side.

The two sides meet as they do at a service socket. PosixFs answers `Directory.listen` and
`Directory.connect` there with a service of its own, `sockets`, and a facet naming the socket
(`listen/tailscale`, `connect/tailscale`), and the C library opens that service as the program it
is in. So PosixFs learns both programs from the Loader and decides by what each was given:

- **Listening** takes the application itself, opened as itself by the system
  (`kept` in [service_registry.capnp](loader/service_registry.capnp)), with the exact scope
  `dev/<name>`. A copy of it started from a terminal, or any other program, gets `EACCES`, so what
  answers on the name is the application.
- **Connecting** takes `sockets:dev/<name>` or `sockets:dev`, which holds every name there.
  [Full access](../library/loader.md#bounded-launches) has the second, so the person's terminals and what
  they start connect, and a confined application without either gets `EACCES`.

The channel the listener's open gives it is the one its connections are sent down, each a message
with one handle and the connecting program's name, and the channel a connecting program's open gives
it is the connection. PosixFs has no further part in either. The listener reads the name with
`getsockopt(SO_PEERSEC)`, which Linux uses for a security label: it is what the Loader calls the
program (`application` in [service_registry.capnp](loader/service_registry.capnp)), a system
program's name or the path of any other, followed by a zero byte. `ERANGE` says the buffer was too small,
with the size needed in its length, and `ENOPROTOOPT` that the socket has none. The name says which
program connected and not who started it.

`/dev/<name>` exists while something listens on it, and goes when the listener's last descriptor
closes. There is nothing to remove first and no stale name to find. A name already listened on, or
that of a device or a service socket, fails `bind()` or `listen()` with `EADDRINUSE`. Only streams
listen (`EOPNOTSUPP`) and connect (`EPROTOTYPE`). `connect()` fails with `ENOENT` when nothing
listens and with `EAGAIN` when 256 connections wait to be accepted.

## Limitations

- Datagram sockets come only in pairs. A named one would receive from every sender
  that names it, which needs a channel from each and a receive waiting on all of them,
  so `bind()` and `connect()` on a `SOCK_DGRAM` socket fail with `EOPNOTSUPP`, and so
  does `sendto()` naming an address from an unconnected socket. A connected socket given
  an address fails with `EISCONN`.
- Linux's abstract names, which begin with a zero byte, are refused with `EOPNOTSUPP`.
  So is autobinding: `listen()` without `bind()` fails with `EINVAL`.
- No `SCM_CREDENTIALS`, and `SO_PEERCRED` reports this process's user and group (see
  [Connections](#connections)).
- Outside `/dev`, anything that can reach a directory can listen on a name bound there that is
  not yet listened on, or connect to one that is: a socket name's mode, 0755 when it is bound, is
  not checked ([permissions](files.md#permissions)).
- An application has one socket in `/dev`, named after its bundle. If PosixFs exits, listeners there
  fail with `ECONNABORTED` and have to listen again.

## Tests

The suite's `localSockets` ([localsockets.cpp](../apps/testsuite/localsockets.cpp))
checks each type of `socketpair()`, a megabyte through a stream read in odd-sized
pieces, nonblocking calls, readiness through `poll()` and an edge-triggered epoll set,
shutting down and closing, a shutdown waking a receive and a `poll()` already
waiting on another thread, truncated records, passing sockets and handle descriptors
with their bytes, a pageset passed as one and mapped on both sides, read-only where its
handle is, a control buffer too small for them, refusing a pipe, files passed sharing
their positions, with their access modes and `O_APPEND`, `/dev/null` passed as a device,
refusing a directory, and a named
socket in `/tmp`: its errors, `stat()`, connecting, accepting, and removing its name.
A child TestSuite connects to a name the suite listens on and writes through a socket
passed to it. `useChannelReceive` in [testsuite.cpp](../apps/testsuite/testsuite.cpp)
covers the kernel's partial reads underneath.

`useOpening` ([opening.cpp](../apps/testsuite/opening.cpp)) installs an application with a socket in
`/dev` and checks that only the application itself listens, and only on its own name, who may
connect, the name the listener is told, and that the socket's name goes with its listener.

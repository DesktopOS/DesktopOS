# Proposal: tracing a program's messages

**Status: proposal.** Nothing here is built yet.

An `strace` for channels: run a program so that every RPC it makes and answers is shown with
its method, decoded parameters and results, status, handles and duration, and follow its
[flows](trace.md#flows) into the services it reaches to show what they did on its behalf.

```sh
tools/drive.py start aarch64 --size 1280x800 --command-line "trace=messages"
# in a terminal on the desktop:   DESKTOP_TRACE_MESSAGES=1 ls /User
tools/drive.py stop aarch64
tools/trace-report.py out/aarch64/production/drive.log --messages
```

An illustrative report, not yet real output:

```
ls (process 212)
   +0.000  Directory.open(path: "User", rights: 3) = (directory: channel #4410) 0.41 ms
             vfs        Directory.open(path: "User", rights: 3) = (directory: channel #4410) 0.33 ms
             desktopfs    Format.lookup(parent: 2, name: "User") = (node: 9, kind: directory) 0.12 ms
   +0.430  Directory.list(after: "") = (entries: [(name: "Home", kind: directory), …]) 0.20 ms
```

## Where decoding happens: on the host

The guest records each message's bytes as they cross the channel; `trace-report.py` decodes
them against the schemas the build compiled.

- **The guest cannot decode.** The target Cap'n Proto runtime is built with `CAPNP_LITE`,
  which has no reflection, and the image carries no schema data. Decoding in the guest would
  mean shipping both, for a debugging tool.
- **The host has everything.** The build already runs every schema through
  [capnpc-desktop.py](../tools/capnpc-desktop.py) with the full `CodeGeneratorRequest`. It
  will also write `build/<arch>/rpc-schemas.json`, describing every interface, struct and enum,
  so the report needs no Cap'n Proto installation and decodes against exactly the build that
  ran, as symbols come from that build's `.dbg` files.
- **The guest's cost stays a copy.** Recording is a `memcpy` of bytes already assembled for the
  channel write, at one place in the RPC library rather than in generated code.
- **The host sees both ends.** Pairing a call with its reply, and a service's calls with the
  call they answered, needs records from several processes, which only the host has together.

Payloads are captured as a prefix (below), so the decoder is written to tolerate truncation:
it decodes what arrived and marks the rest `…`, rather than refusing the message, as
`capnp decode` or pycapnp would.

## What is recorded

One record per message written or read, at the wire layer in
[message.cpp](base-rpc/message.cpp): where `rpc::send`, `rpc::call` and the outbox assemble a
message, and where `Message::receive` and `Message::call` read one. This sees every message,
from generated and hand-written callers alike, with its header already filled in.

A new record kind, `kMessage`, in a new category, `messages`, with the flow as its argument
and no name. Its data is not values but bytes:

| Field | Bytes | |
|---|---|---|
| channel | 8 | The object ID of the channel end written or read ([ChannelInfo](../common-include/base/system/channel.h)) |
| peer | 8 | The far end's ID: the host pairs a message written on one end with its reading at the other |
| length | 4 | The Cap'n Proto payload's whole length |
| direction, flags, handles, described | 4 | Sent or received; withheld; handles carried; handles described |
| header | 32 | The [message header](../user-include/base/rpc/envelope.h) as it is on the wire: interface, ordinal, kind, transaction, flow, status |
| handles | 16 each | Each handle's object type, rights and object ID, up to eight |
| payload | the rest | As much of the payload as fits in the largest record a block holds |

Names are left to the host, which finds the method from the interface ID and ordinal; this
saves the bytes and covers hand-written callers that name nothing. Object IDs make handles
meaningful across processes: a channel passed in a reply is recognized when messages later
cross it, and a reply is paired with its call by channel and transaction.

## What it costs

- **Off:** a test of the category mask and the flow's mark for each message, which is a load
  and a branch beside a system call.
- **Capturing a message:** a clock read, `objectInfo` for the channel end (cached per handle)
  and for each handle carried, before the write gives them away, and a copy into the thread's
  64 KiB buffer.
- **The console** is where the time goes, as for every category: a record is about 100 bytes
  plus the payload prefix, up to the block size, and the debug port moves a byte per register
  write. Measurements will go in [library/trace.md](trace.md) with the command and date.
- **Bounded per record.** A record must fit one transport block, so a payload is captured up to
  about 640 bytes, less for messages carrying many handles. Most calls and replies are a few
  dozen words; directory listings and data are what get cut, and the report says so, as
  `strace` truncates strings.

### Getting records out

Program buffers flush only when full, which for a service could be never. With messages
captured:

- **An executor flushes before it waits** if its thread recorded a message since its last
  flush, so a service's part of a followed flow reaches the console once the service goes
  quiet, not when its buffer fills. A thread that recorded nothing pays one load.
- **The traced program flushes at exit**, so a short command's records are not lost with it.

## How a launch opts in

Two keys, so that following a flow into services needs consent from whoever controls the boot:

- **`messages` granted at boot** (`trace=messages`, or `--trace=messages` to `tools/run.py`,
  or `--command-line` to `tools/drive.py`). This permits a process to record. Alone it records
  nothing.
- **`DESKTOP_TRACE_MESSAGES=1` in a program's environment** makes it the subject: it records
  every message it sends or reads, and marks every flow it starts or adopts by setting the
  flow's top bit. Children inherit the variable with the environment, as `strace -f` follows
  them. A program's own messages are its own data, so the variable grants `messages` to its own
  process without the boot permission.
- **Services follow marks.** A process with `messages` granted records each message whose flow
  is marked, and nothing else. The mark travels in the header with the flow, so every service a
  call reaches, and every call it makes to answer, carries it without anything being told.

`traceSetCapturing` sets the subject state from inside a program, for tests and for a program
tracing one operation of its own.

## Whether payloads are private

Yes, in two ways:

- **Secrets are never recorded.** A new `$secret` annotation in
  [desktop.capnp](../user-include/base/rpc/desktop.capnp), on a method or an interface, makes
  generated code set a `kSecret` header flag on its calls and replies, and a reply also takes
  the flag from its call. A flagged message is recorded with its header, length and handles but
  no payload, by whichever side records it. It applies to `Keys`, `WirelessNetworks.join`,
  `Wireless.join`, `WirelessSim.addAccessPoint` and `BarItem.submit`, whose forms take
  passphrases. A hand-written caller that leaves the flag off sends its own secret unmarked.
- **The boot grants following.** Without `messages` granted at boot, no service records
  anything whatever a program marks, so a program cannot make services spill what they do for
  it. A default install grants no trace categories.

What is recorded goes where every trace record goes: the debug port, and so the kernel's log
ring, which programs given `logger:read` can read, and a kept log when `keeplog=` names one.

## Reporting

`tools/trace-report.py LOG --messages` prints, for each subject process, its messages in the
order it sent or received them:

- **A call it made** is one line: method, decoded parameters, then `=` and the decoded results
  or the status, and the round trip it saw. Handle fields show the handle's type and object ID.
- **Beneath it, indented,** the calls services made on its flow while answering it, each under
  the call it was answering, with the service's name and its own round trip.
- **A call or one-way message it received**, such as a window event, is shown with what it
  answered.

Truncated payloads show what was captured and `…`; withheld ones `<secret>`. `--process` picks
subjects by name.

## Tests

- **Host:** `tools/rpc_messages_test.py` builds messages with pycapnp against the real schemas,
  records them as the guest would, and checks the decoded text: scalars and defaults, text,
  data, lists, nested structs, unions and groups, handle fields, truncation, withheld payloads,
  error replies, and the pairing and nesting of round trips.
- **Guest:** a suite test checks that a capturing thread's flows are marked, that marks survive
  a relaying service, that the `kSecret` flag reaches the service and comes back on the reply,
  and that capturing changes nothing a caller sees. Run with `--trace=messages`, its records
  are what the report is checked against by hand.

## Limitations

- **A prefix, not the message.** Large payloads are cut.
- **Flows wander.** A long-lived task started while handling a marked call carries the mark
  into everything it does afterwards (see [what else takes a flow](trace.md#flows)).
- **Unflushed records are lost**: a subject that crashes, and service threads that block
  outside an executor, which flush only when their buffers fill.
- **Hand-written protocols** over channels that do not use the RPC library's framing are not
  seen.

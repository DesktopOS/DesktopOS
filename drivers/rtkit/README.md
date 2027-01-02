# Apple's coprocessors

Several devices of an Apple processor are behind a small processor of their own, which runs Apple's
RTKit and is spoken to through a mailbox: messages of 64 bits, each to or from an *endpoint* of the
coprocessor. A driver of such a device shares what is here.

| File | What it is |
|---|---|
| [protocol.cpp](protocol.cpp) | What every coprocessor says and is answered, without the mailbox. `protocol_test.cpp` checks it on the build machine |
| [coprocessor.cpp](coprocessor.cpp) | The mailbox and its interrupt, and starting, stopping and talking to a coprocessor |
| [rings.cpp](rings.cpp) | What an endpoint passes that a message does not hold ([Rings](#rings)) |

[AppleNvme](../README.md#an-apple-processors-ssd), [AppleSmc](../README.md#a-macs-smc),
[AppleDcp](../README.md#a-macs-built-in-display), [AppleGpu](../applegpu/README.md) and
[AppleAop](../audio.md#a-macs-microphones) are behind one. The register and message layouts agree
with OpenBSD's and Linux's drivers.

## Starting and stopping

`start` wakes a coprocessor that its driver has just set running, or that the boot loader left
running. The two agree on a version of the protocol, the coprocessor lists its endpoints, and those
every coprocessor has are started: a crash report, a system log, two more kinds of log and a
debugger's. It asks for memory for each log, and once it has that it is awake. The driver then opens
the endpoints that are the coprocessor's own work, numbered from 32.

`stop` puts it to sleep, after which it writes to no memory. A coprocessor has to be asleep before it
is stopped or reset: one that was not does not come back until the machine restarts.

Each step is given a second.

## Memory

The driver gives a coprocessor the memory it asks for (`Host::allocate`), since only the driver knows
what it may reach. One that has memory of its own names an address there instead, and is given none.

## Rings

An endpoint with services passes more than a message holds through two rings in memory its driver gives
it, one for each side to write. An entry has a channel and a kind, and a message says that there is one.
What an entry holds is the services' own: [the HDMI port's](../appledcp/services.h) and [the always-on
processor's](../appleaop/endpoint.h) differ. An entry that does not fit before its ring's end is at the
start, and the writer never fills a ring so far that it would look empty.

## When it fails

A coprocessor that crashes writes a report and says so. What the report says in words is logged, the
driver's `onFailure` is called, and nothing more is expected of the coprocessor. Nothing brings one
back.

Its system log goes to the log at `debug`.

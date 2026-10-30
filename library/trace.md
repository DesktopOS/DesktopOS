# Tracing

Tracing records user-space operations, scheduler switches, page faults and I/O.
Records travel through the debug port into `run.log`; the host tool produces text
reports and Chrome trace JSON.

```sh
tools/run.py test aarch64 --headless --trace=loader,rpc
tools/trace-report.py out/aarch64/test/run.log
tools/trace-report.py out/aarch64/test/run.log --tree startFromNamespace
tools/trace-report.py out/aarch64/test/run.log --mode compare --against /tmp/baseline.log
```

The runner writes `trace.json` beside `run.log`. It can be opened in Perfetto.
Use `--trace` without a value for all categories. To set an install's default,
use the Meson `trace_categories` option, which sets the default of
`system.boot.traceCategories`.

| Category | Records |
|---|---|
| `app` | Application-defined work |
| `loader` | Process launch and dynamic linking |
| `rpc` | Client round trips |
| `sched` | Thread switches |
| `pager` | Page faults, requests and supplies |
| `compress` | Memory compression, decompression and store counters |
| `block` | Block-device transfers |
| `fs` | Filesystem operations and page fills |
| `ui` | A [window host's](ui/README.md#window-host) rebuilds, layout, painting and commits |
| `power` | Package and core power from the processor's [energy counters](../kernel/energy.md#tracing) |

The [boot command line](commandline.md) overrides configuration, including an empty
`trace=` to disable it. The Loader sets its own mask, calls `traceControl` for the
kernel and passes `DESKTOP_TRACE` to children. Unknown category names are ignored.

## Interpreting results

Durations include waiting. A long `DeviceRegistry.watch` is normally a pending
membership watch, not expensive computation. Scheduler records help distinguish
running time from time spent waiting.

Tracing also adds work. User-space timestamps require `clockGet`, and flushing
records through an emulated debug device can be expensive. Flushes are recorded
as child spans but remain part of the enclosing duration. Enable only the categories
needed for a measurement.

Compare runs with the same architecture, acceleration settings, workload and disk
state. QEMU timings include emulation or virtualization overhead and do not predict
bare-metal performance. Persistent data images and retained snapshots can change
filesystem costs between runs.

Unflushed records at shutdown are absent. Full buffers can drop records, and the
report identifies drops and unmatched spans. A process that exits between kernel
flushes may appear only by numeric identity.

## Record and buffer design

[trace_record.h](../common-include/desktop/trace_record.h) defines the record layout;
[trace-report.py](../tools/trace-report.py) mirrors it. Records carry monotonic
microsecond timestamps, full-width thread identities and inline names. Begin/end
pairs expose incomplete spans and allow mismatches to be detected.

User-space buffers are allocated per thread on first use. Each thread writes and
flushes its own buffer without a shared writer lock. `traceFlush` flushes only the
calling thread. Records attempted during a flush are counted as dropped to avoid
modifying the buffer being emitted.

Kernel buffers are per processor. Trace paths never flush them: doing so could hold
scheduler or memory locks while writing to the debug device. `traceFlushKernel`
drains them explicitly and reports overflow. Process names are collected at flush
time, outside scheduler context.

RPC spans are asynchronous and matched by identity because concurrent calls can
overlap without nesting. Generated requests supply names such as `Directory.open`;
manual callers can use the default `rpc call`. The report associates a call with
the span active when it started. There is no cross-process flow identifier in the
RPC wire header.

Transport lines contain base64 record fragments, process/thread identities and
sequence information. Each line is emitted in one `debugWrite` call and contains
whole records, so a lost line does not prevent decoding later lines.

## Launch benchmark

The headless test suite reports repeated launches of a trivial program, including
waiting for each child to exit. It discards the first launch to exclude cold file
and library faults. The result is both a log line and a trace counter, so it remains
visible with tracing disabled and can be included in comparison reports.

The suite also reports an RPC round trip to the test service, with the system calls
each side makes; see [RPC cost](executor.md#rpc-cost).

There is no sampling profiler or shared user-space clock page. Use spans to narrow
a problem, then inspect the relevant code; tracing every small operation can distort
the workload substantially.

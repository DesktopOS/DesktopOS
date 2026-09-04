Preserve Serial Executors and Add Opt-In Parallel Work

## Summary

- The current contract is explicitly single-threaded in [executor.h](/Users/andrew/Developer/DesktopOS/user-include/base/executor.h:73). This is also the synchronization model for RPC and service state.
- This is not automatically a system-wide bottleneck: separate service processes can run concurrently across the four CPUs, while coroutines already overlap asynchronous I/O within each service.
- It becomes a bottleneck when one service spends substantial time in CPU-bound code without suspending. The clearest current candidate is synchronous framebuffer composition in [compositor.cpp](/Users/andrew/Developer/DesktopOS/services/compositor/compositor.cpp:565).
- Do not make every executor multithreaded. Preserve serial execution by default and introduce opt-in parallelism for measured CPU-heavy operations.

## Execution Model

- Keep `Executor::ready`, `spawn`, and `run` owner-thread-only. Existing code retains deterministic ordering and requires no new locking.
- Add a thread-safe `post` operation that queues work onto the serial executor and wakes a blocked `portWait`. It must never resume work inline on the posting thread.
- Add a bounded `WorkerPool` awaitable for CPU work. A job receives isolated or immutable data, runs on a worker, then resumes its coroutine on the originating serial executor.
- Do not introduce a shared multithreaded RPC executor initially. If later required, make it a separate type with explicit serial “strands”; never silently change `Executor` semantics.
- Keep RPC wire formats and generated service interfaces unchanged.

## Selection and Pain Points

| Area | Direction |
|---|---|
| Compositor | First candidate: snapshot scene inputs, partition disjoint rectangles/scanlines, composite on workers, then perform commit accounting and display flushes on the serial executor. |
| Loader | Consider offloading pure validation/relocation work only if launch profiling shows saturation; shared catalog/session mutation remains serial. |
| Filesystems and block drivers | Keep each volume/device serialized. If scaling is needed, use separate serial executors per independent volume/device before adding locks within one. |
| VFS, volumes, device manager, console, logger, input and bus drivers | Remain serial; work is mostly short, I/O-bound, ordered, or heavily stateful. |

A general multithreaded executor would require:

- An MPMC ready queue, cross-thread wakeups, synchronized stop/shutdown, and race-free `Operation` cancellation/lifetime.
- Synchronizing RPC client transaction state, pending-call ownership, server lifetimes, `Async`, and custom awaiters.
- Auditing every service collection, device ring, buffer pool, and state flag for simultaneous access.
- Defining ordering and coroutine-affinity guarantees and preventing locks from being held across `co_await`.
- Accepting additional contention, cache-line traffic, nondeterministic failures, and the current 2 MiB default stack reservation per worker.
- Explicitly splitting long CPU operations: multiple executor threads alone cannot parallelize one long-running coroutine.

## Validation Plan

- First measure executor busy/wait time, maximum uninterrupted continuation time, queue depth, and end-to-end latency under full-screen damage, concurrent filesystem traffic, and launch bursts.
- Stress `post` with multiple producer threads, queue saturation, blocked-executor wakeups, cancellation, and shutdown; verify every continuation runs exactly once and only on the serial executor.
- For the compositor pilot, compare framebuffer output byte-for-byte with serial composition and test overlapping damage, scaling, window removal, failed flushes, and commits arriving during presentation.
- Compare throughput and tail latency against the serial baseline; retain parallelization only where it produces a meaningful improvement.
- Validate each phase with both `tools/run.py test x86_64 --headless` and `tools/run.py test aarch64 --headless`, committing measurement, execution primitives, and each service pilot separately.

## Assumptions

- Deterministic state ownership and correctness are preferred over speculative throughput.
- Parallelism is applied to selected operations, not enabled service-wide by default.
- No evidence currently establishes the executor as a meaningful general bottleneck; measurement precedes implementation. There is now something to measure with: `library/trace.md`, whose `rpc` category is the one that would answer this.

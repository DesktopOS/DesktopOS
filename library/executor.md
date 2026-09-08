# Coroutine execution

[Executor](../user-include/base/executor.h) runs on one thread. Its ready queue,
operation lifetimes and RPC state are not synchronized for concurrent use.
`ready`, `spawn`, `run` and `stop` must be used on the owning thread. Separate
executors in separate threads or processes can run concurrently.

The executor drains ready continuations before waiting on its port. Queue overflow
resumes a continuation inline, so callers must allow reentrancy. `stop()` changes
the loop flag; it does not wake a thread blocked in `portWait`.

Coroutines overlap asynchronous I/O but do not parallelize CPU work. A long
continuation delays other work on that executor.

## Possible parallel execution

This is a proposal, not an implemented API. Preserve serial executors unless
measurements show that a service needs parallel CPU work. The compositor's pixel
composition is one candidate; [tracing](trace.md) can help identify others.

A possible extension is a thread-safe `post` that queues work and wakes the owning
executor, plus a bounded worker pool for isolated or immutable jobs. Completion
would resume on the originating executor. Shared service state and RPC clients
would remain on that executor.

Before adding this, measure uninterrupted continuation time and request latency.
Tests would need to cover concurrent posting, wakeups, queue saturation,
cancellation, shutdown and coroutine lifetime. A compositor implementation should
also compare its pixels against serial composition under resize and window removal.

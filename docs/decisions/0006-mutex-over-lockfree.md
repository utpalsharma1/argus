# ADR-0006: Mutex-based queues, not lock-free

**Status:** accepted
**Date:** 2026-07-25

## Context

`BoundedQueue` is the central data structure — it carries frames from ingest to
analysis, and alerts from analysis to delivery. The reflex in a "high
performance C++" project is to reach for a lock-free queue.

## Decision

Use `std::mutex` + `std::condition_variable` + `std::deque`.

## Reasoning

**Measure first.** The frame queue sees roughly one push per frame per stream:

```
8 streams × 12 fps = ~96 pushes/second
```

An uncontended mutex lock/unlock is on the order of 20 nanoseconds. At 96
operations per second that is about 2 microseconds of lock overhead **per
second** — around 0.0002% of one core. The profile is dominated by inference
(~30 ms) and decode, both five to six orders of magnitude larger.

Optimising the queue would be optimising the wrong thing by a factor of a
million.

**Lock-free is genuinely hard.** Correct multi-producer multi-consumer lock-free
queues need careful memory ordering, and they need a solution to the ABA problem
and to safe memory reclamation. Bugs manifest as rare corruption under load,
which is the worst possible failure mode: not reproducible, not debuggable, and
invisible in testing.

**Blocking is a feature here, not a bug.** The `InferencePool` uses the queue's
blocking pop *as* its concurrency control — a thread that wants an engine waits
until one is free. That is exactly the backpressure we want. A lock-free queue
would need a separate semaphore to reproduce it.

**Condition variables sleep properly.** A blocked consumer costs zero CPU. A
lock-free queue typically spins, burning a core to save microseconds — actively
harmful on a 4-core machine where every core is needed for decode.

## When this would change

If a profile showed measurable contention on the queue mutex. That would mean
either the frame rate rose by orders of magnitude, or something upstream became
far cheaper. Either way, re-measure before rewriting.

## Consequences

- A few nanoseconds per operation that a lock-free queue would save
- Code that is obvious, debuggable, and correct by inspection
- Blocking semantics that the inference pool depends on
- **The interview answer is stronger:** "I measured, and at 100 ops/sec a mutex
  is free" beats "I used a lock-free queue because it's faster"

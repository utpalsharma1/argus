# ADR-0001: C++ rather than Python

**Status:** accepted
**Date:** 2026-07-25

## Context

Essentially every open-source project in this space is Python. The obvious
approach is a loop that reads frames and calls a model:

```python
while True:
    frame = cap.read()
    dets  = model(frame)
    if looks_bad(dets): alert()
```

## Decision

Write the system in C++20. Use Python exactly once, offline, to export the
neural networks to ONNX.

## Reasoning

**Concurrency.** Python's global interpreter lock means threads cannot execute
Python bytecode in parallel. Multi-camera therefore means multi-process, with no
shared compute budget and no way to bound total inference concurrency. In C++, N
cameras run in one process against a shared inference pool that is limited by
design rather than by luck.

**The work is C++ anyway.** PyTorch, ONNX Runtime, OpenCV and FFmpeg are all
C++ and CUDA underneath. A Python implementation is a thin veneer over a C++
system — writing the least interesting layer. Calling ONNX Runtime from C++
removes a layer rather than adding one.

**Latency control.** Explicit per-stage timing, an enforced budget, and a chosen
drop policy under overload. In Python, latency is whatever it happens to be.

**Deployment.** One binary on a small box next to the cameras. No interpreter, no
virtualenv, no dependency resolution on the target.

**Memory control.** The pre-roll buffer holds compressed packets in a fixed-size
ring — bounded, predictable, ~1 MB per camera. Doing the same in Python is
possible but fights the language the whole way.

## Alternatives rejected

**Python + multiprocessing.** Works, but each process duplicates the model in
memory, inter-process frame transfer costs a serialisation round-trip, and
nothing bounds total CPU use across cameras.

**Rust.** Genuinely a good fit. Rejected because the FFmpeg and ONNX Runtime
bindings are less mature, and because C++ is where my existing fluency is —
which matters more than language aesthetics for a project that has to actually
get finished.

## Consequences

**Accepted costs:**
- No training story in-process. Models are exported offline. This is the
  standard industry split, not a workaround.
- Build systems are real work. CMake, linking, and platform differences cost
  days that `pip install` would not have.
- Fewer copy-paste answers. More of the code has to be understood rather than
  found.

**Gained:**
- Multi-stream on one process, with a bounded compute budget
- Measurable, enforceable latency
- 500x smaller pre-roll buffers, which is what makes multi-camera fit in RAM
- A deployable artifact

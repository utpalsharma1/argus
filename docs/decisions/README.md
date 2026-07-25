# Architecture decision records

One file per decision that was not obvious. Each states what was chosen, what
was rejected, and *why* — including the cost being accepted.

The point of keeping these is not process for its own sake. Six months from now,
in an interview or a code review, the difference between *"I think it was around
200 ms?"* and a precise answer with the reasoning attached is entirely whether
this folder exists.

Every ADR here is also an interview question with the answer already written.

| # | Decision | One-line reason |
|---|---|---|
| [0001](0001-cpp-over-python.md) | C++ rather than Python | Multi-stream concurrency, latency control, deployability |
| [0002](0002-cpu-only-inference.md) | CPU-only inference | Integrated AMD GPU has no usable acceleration path |
| [0003](0003-libav-over-videocapture.md) | FFmpeg/libav rather than `cv::VideoCapture` | Audio, reconnection control, and compressed packets for pre-roll |
| [0004](0004-dependency-budget.md) | Write the logger, FFT and test framework | Each dependency is a machine that fails to build |
| [0005](0005-pinned-dependencies.md) | Pin ONNX Runtime to an exact version | A silent engine upgrade invalidates every benchmark |
| [0006](0006-mutex-over-lockfree.md) | Mutex queues, not lock-free | Measured: uncontended at our rates; lock-free is undebuggable |
| [0007](0007-warning-policy.md) | No `-Wconversion` / `-Wold-style-cast` | Three C APIs would bury our own warnings |
| [0008](0008-rules-over-learned-model.md) | Interpretable rules for threat logic | Explainable, tunable, transferable, testable |
| [0009](0009-ground-plane-metres.md) | Ground-plane homography, thresholds in SI units | Thresholds transfer between cameras unchanged |
| [0010](0010-hysteresis-and-backpressure.md) | Two-threshold hysteresis; drop-oldest queues | A chattering or lagging alarm gets switched off |

## Template

```markdown
# ADR-NNNN: <title>

**Status:** accepted | superseded by ADR-NNNN
**Date:** YYYY-MM-DD

## Context
What situation forced a decision.

## Decision
What was chosen.

## Alternatives rejected
What else was considered, and why not.

## Consequences
What this costs. Every decision costs something; write it down.
```

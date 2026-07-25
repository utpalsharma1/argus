# ADR-0004: A dependency budget

**Status:** accepted
**Date:** 2026-07-25

## Context

Every third-party library is a thing that can fail to build on a fresh machine,
pull in a transitive conflict, or need a version pin. For a C++ project without
a universal package manager, that cost is real and paid repeatedly.

## Decision

Spend the dependency budget only where the alternative is genuinely infeasible.
Write the small things.

**Dependencies kept** — each irreplaceable:

| Library | Why not write it |
|---|---|
| ONNX Runtime | A production inference engine is years of work |
| FFmpeg / libav | Codecs and RTSP are decades of accumulated correctness |
| OpenCV | Image ops and `findHomography`; the SIMD paths matter |
| libcurl | HTTPS with correct certificate handling is security-critical |
| nlohmann/json | Header-only, in apt, and JSON parsing is a solved bore |

**Written instead:**

| Component | Size | Why |
|---|---|---|
| Logger | ~130 lines | spdlog is a build dependency for something trivial |
| FFT | ~90 lines | Radix-2 Cooley-Tukey is exact and well understood; FFTW wins only at large N |
| Test framework | ~90 lines | We use maybe 5% of Catch2 |
| Hungarian solver | ~110 lines | No suitable header-only option; it is a classical algorithm |
| Kalman filter | ~120 lines | `cv::KalmanFilter` exists but hides the model; the Joseph-form update matters |
| Metrics/histograms | ~180 lines | Prometheus client libraries are heavy for a text endpoint |
| NMS | ~80 lines | Trivial, and the per-class variant needed customising anyway |

## Reasoning

The written components share three properties: **small**, **well-specified**, and
**central to the project's story**. The FFT and the Hungarian solver are not
incidental plumbing — they are the parts worth being able to explain in detail.

The counter-argument — "don't reinvent the wheel" — is correct for anything
where the wheel is hard. It is not correct for a 90-line wheel with a known
closed-form answer and a unit test that proves it.

## Where the line was drawn

We did **not** write: an inference engine, a video decoder, an HTTP client, a
JPEG encoder, or a homography solver. Those are all "hard wheel" territory.

## Consequences

- More of the codebase must be understood rather than trusted — which is the
  point, for a portfolio project
- More surface area for our own bugs; mitigated by unit tests on every written
  component, with known-answer tests where possible (a pure sine must land in
  exactly one FFT bin)
- A fresh Ubuntu machine builds after one `apt` command plus one download

# ADR-0003: FFmpeg/libav directly, not `cv::VideoCapture`

**Status:** accepted
**Date:** 2026-07-25

## Context

OpenCV offers a one-line way to read a video stream:

```cpp
cv::VideoCapture cap("rtsp://camera/stream");
cap.read(frame);
```

Argus instead uses the FFmpeg C API directly — several hundred lines instead of
one.

## Decision

Use `libavformat` / `libavcodec` / `libswscale` / `libswresample` directly.

## Reasoning

**1. No audio, at all.** `VideoCapture` gives video only. A camera's microphone
rides in the same RTSP stream, and sound travels around corners where light does
not. Half the system's senses, gone.

**2. It discards the compressed data — and that is the expensive mistake.**

The pre-roll buffer needs *compressed* packets:

```
10 s of decoded 720p @ 25 fps = 250 × 2.7 MB ≈ 675 MB per camera
10 s of the same, compressed  ≈ 1.3 MB per camera
```

A factor of ~500. Buffering decoded frames for 8 cameras needs more RAM than the
machine has; buffering compressed packets costs about 10 MB total. `VideoCapture`
decodes and throws the compressed bytes away, so the cheap option is gone before
you can reach for it.

**3. No control over failure.** An RTSP camera on a flaky link disconnects
several times a day. `VideoCapture` returns `false` and leaves recovery to you,
blind. Direct libav gives:

- **Transport choice** — TCP rather than UDP, because UDP packet loss corrupts
  the compressed stream into green smears that the detector then confidently
  analyses.
- **Interrupt callbacks** — without one, a camera that stops responding mid-read
  leaves the thread blocked in `recv()` forever. The process looks alive, the
  stream is dead, and nothing ever reconnects. This is the single most common
  failure mode of naive RTSP clients, and it is invisible in testing because it
  needs a real flaky network to reproduce.
- **Buffering policy** — `fflags nobuffer`, `flags low_delay`. A media player
  buffers for smoothness; we want the freshest possible frame and would rather
  see a stutter than analyse the past.

**4. Throttle placement.** We decode every frame (mandatory — inter-frame
prediction means skipping a decode corrupts everything after it) but only
colour-convert and rescale at the analysis rate. That saves a large share of the
per-frame cost. `VideoCapture` gives no seam to put that in.

## Alternatives rejected

**GStreamer.** More capable pipeline model, heavier dependency, steeper learning
curve, and its C API is not obviously nicer than libav's for this.

**`cv::VideoCapture` plus a separate FFmpeg process for audio.** Two processes,
two clocks, and synchronising them is harder than doing it once properly.

## Consequences

- ~600 lines instead of ~5, and manual resource management around a C API
- Version differences must be handled (`AVChannelLayout` changed in FFmpeg 5.1);
  handled with three `#ifdef`s so it builds on Ubuntu 22.04 and 24.04 alike
- **In exchange:** audio, working reconnection, and a pre-roll buffer that fits
  in memory

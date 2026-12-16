# Argus — Real-Time Video Analytics

**CPU-first, on-device multi-camera event detection in C++20.**

Argus is an MIT-licensed video analytics engine for developers and researchers building resource-efficient edge computer vision systems. It processes RTSP streams and local video, combines motion filtering, object detection, tracking, ground-plane geometry and audio evidence, and produces interpretable alerts with pre-event video clips.

The goal is to make real-time video analytics practical on ordinary CPU hardware without requiring a dedicated GPU or cloud inference service.

## Performance at a glance

Recorded July 25, 2026 on an AMD Ryzen 5 7520U (4 physical cores), using ONNX Runtime on CPU under WSL2:

| Measurement | Recorded result |
|---|---:|
| Motion gate at 640×360 | 0.44 ms median |
| Detector at 416 px | 55.4 ms median |
| Low-motion synthetic input, frames rejected by gate | ~95.5% |
| Four low-motion streams | 11.9 fps/stream, 0% dropped |
| Four low-motion streams, end-to-end p99 | 200 ms |
| Two continuous-motion streams | 11.8 fps/stream, 0% dropped |

These are throughput measurements from synthetic inputs, not evidence of detection accuracy or real-world deployment capacity. See [benchmark methodology and limitations](docs/BENCHMARKS.md), [raw idle results](bench_idle.json) and [raw busy results](bench_busy.json).

**Start here:** [Quick start](#quick-start) · [Architecture](#architecture) · [Benchmarks](docs/BENCHMARKS.md) · [Contributing](CONTRIBUTING.md) · [Roadmap](docs/ROADMAP.md)

## The problem

Most CCTV is a dumb recorder. It captures everything and nobody watches. A guard
staring at sixteen screens loses effective attention in about twenty minutes —
a well-documented human limit. So footage is almost always reviewed *after*
something happened. It is evidence, not protection.

## What Argus does

It watches the cameras permanently, understands what people are doing over
time, and raises an alert the moment something looks wrong — with a video clip
that starts *before* the trigger, so whoever responds already knows what they
are walking into.

The hard part is not spotting a person. It is measuring what people are doing in
real-world metres, combining several weak clues into one confident decision,
and — hardest of all — knowing when to stay quiet.

---

## What makes it different

**It thinks in metres, not pixels.** A camera looks at the floor at an angle, so
someone far away moves 5 pixels while someone close moves 50 — for the same real
motion. Argus computes the camera's view of the floor (a homography) and works
in real-world coordinates. A threshold such as *"running is above
3 m/s"* can therefore be expressed in physical units across calibrated cameras, subject to calibration quality and floor-plane assumptions. Point it at a new camera, click four points on the
floor, done.

**It reasons about time.** A fall is not a pose, it is a sudden drop followed by
stillness. A fight is not a frame, it is two people closing fast and then
thrashing. Argus gives every person a persistent identity and measures what they
do over the following seconds.

**It knows when not to fire.** Two students running at each other and colliding
in a hug looks alarming frame by frame. Argus stays quiet, because it is 6 PM,
there are eleven other people present, it is a main walkway, and nobody goes to
the ground. Evidence is combined, context is applied, and hysteresis stops the
alert flickering. A system that cries wolf gets switched off within a week —
after which it protects nobody at all.

**It runs on cheap hardware.** A cascade — nearly-free motion check, then
detection, then pose — means the expensive stages almost never run, because CCTV
footage is boring over 90% of the time. Multiple cameras fit on a low-power
laptop CPU with no GPU.

**Local processing by default.** No cloud inference or per-camera subscription is required. Local analysis can continue without internet access; optional Telegram and webhook alerts may transmit event data to external services. For a hostel, a hospital or a school,
that is not a feature — it is the precondition for saying yes.

---

## Architecture

```
 ┌───────────────────────────────────────────────────────────────────────┐
 │  per camera: 1 ingest thread + 1 analysis thread                      │
 └───────────────────────────────────────────────────────────────────────┘

  RTSP / file
      │
      ▼
 ┌──────────────┐   compressed packets    ┌───────────────────────────┐
 │  MediaSource │ ──────────────────────► │  PreRollBuffer (10 s ring)│
 │  FFmpeg/libav│                         │  ~1 MB, not ~675 MB       │
 └──────┬───────┘                         └───────────────────────────┘
        │ decoded frames, throttled to target_fps
        ▼
 ┌──────────────────────────────────────────────────────┐
 │  BoundedQueue (depth 4, DROP-OLDEST)                 │  ← backpressure
 └──────┬───────────────────────────────────────────────┘
        ▼
 ┌─────────────┐  ~90% stop here
 │ MotionGate  │ ─────────────────────────────────► skip
 │  ~0.2 ms    │
 └──────┬──────┘
        ▼
 ┌─────────────┐         ┌──────────────────────────────┐
 │  Detector   │ ◄─────► │  InferencePool (N engines,   │
 │  YOLOv8n    │         │  shared by every camera)     │
 └──────┬──────┘         └──────────────────────────────┘
        ▼
 ┌─────────────┐   Hungarian assignment + Kalman filters
 │  Tracker    │   persistent identity through occlusion
 └──────┬──────┘
        ▼
 ┌─────────────┐   homography: feet-point → metres
 │ GroundPlane │
 └──────┬──────┘
        ▼
 ┌─────────────┐   running · rapid approach · fall · loitering
 │ RuleEngine  │   crowding · erratic motion · zone · tailgating
 └──────┬──────┘
        │                    ┌──────────────┐
        │   ◄────────────────│ AudioAnalyzer│  FFT → mel → scream / glass / impact
        ▼                    └──────────────┘
 ┌─────────────┐   noisy-OR + decay + context multipliers + HYSTERESIS
 │FusionEngine │
 └──────┬──────┘
        ▼
 ┌─────────────┐   async queue → console · Telegram · webhook
 │  AlertBus   │   clip remuxed from the pre-roll, no re-encode
 └─────────────┘
```

Full detail in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md); the *why* behind
each choice is in [docs/decisions/](docs/decisions/).

---

## Quick start

Linux, or Windows via WSL2.

```bash
# 1. Toolchain and libraries (one-time)
./scripts/setup_ubuntu.sh

# 2. Neural network models (one-time; uses Python once, to export ONNX)
./scripts/fetch_models.sh

# 3. Build
./scripts/build.sh

# 4. Configure
cp config/argus.example.json config/argus.json
#    edit the "streams" section — point it at a video file to start

# 5. Run
./build/bin/argus -c config/argus.json --viewer
```

### Verify it works

```bash
./build/bin/argus_tests            # unit tests
./build/bin/argus --validate       # configuration check
./build/bin/argus_bench --micro    # per-stage timings on YOUR machine
```

### No camera yet?

Install any IP-camera app on your phone and use the RTSP URL it prints. That is
a real network camera over a real transport, which is a more honest test than a
USB webcam — and it is exactly the interface a CCTV installation uses.

---

## Calibration

The step that turns pixels into metres. Takes about two minutes per camera.

```bash
./build/bin/argus_calibrate rtsp://your-camera/stream
```

Click four points on the floor forming a rectangle, type its real width and
depth, and paste the JSON it prints into that camera's config block. It draws a
one-metre grid so you can check the result by eye, and reports the reprojection
error so you know whether to trust it.

Argus works without calibration — it falls back to estimating scale from how
tall people appear — but every distance and speed becomes an approximation.

---

## Measuring it

Performance claims are worthless unless they can be reproduced. Everything Argus
says about itself comes out of one binary:

```bash
./build/bin/argus_bench --micro                  # each stage in isolation
./build/bin/argus_bench --e2e   data/sample.mp4  # full pipeline, one stream
./build/bin/argus_bench --scale data/sample.mp4  # 1, 2, 4, 8 cameras
```

`--scale` answers the question that decides whether this is a demo or a
product: *how many cameras does this machine actually support?* Watch
`fps/stream` — while it holds steady there is headroom; when it falls, the
machine is saturated.

> Record your own numbers in `docs/BENCHMARKS.md`. Numbers you measured are
> worth more than numbers you were told.

---

## Configuration

Everything lives in one JSON file; every field is optional and falls back to a
documented default. See [config/argus.example.json](config/argus.example.json),
which is annotated throughout.

The most important invariant: `fusion.clear_threshold` must be strictly below
`fusion.raise_threshold`. That gap is the deadband that stops alerts flickering.
Argus refuses to start if it is violated.

**Tuning, in order:**

| Symptom | First thing to change |
|---|---|
| Too many alerts | raise `fusion.raise_threshold` |
| Missing real events | lower `fusion.raise_threshold` |
| CPU pegged | lower `target_fps`, then `detector.input_size` |
| Detector runs constantly | raise `motion.min_area_fraction` |
| Alerts flicker | widen the gap between raise and clear |
| Speeds look wrong | run `argus_calibrate` |

---

## Alerts

Console is always on. Telegram needs no server, domain or app store — create a
bot, and alerts land on a phone:

```bash
export ARGUS_TELEGRAM_TOKEN="123456:ABC-your-token"
export ARGUS_TELEGRAM_CHAT_ID="987654321"
./build/bin/argus -c config/argus.json
```

Every alert carries the measurements that produced it:

```
  HIGH ALERT   camera 0   score 0.84
  rapid_approach (closing at 3.2 m/s, gap now 1.1 m), with
  audio_scream (sustained 0.6 s, 71% energy in 1-4 kHz)   [2 people, night]
```

Not `violence: 0.84`. The difference is the whole design philosophy: a security
system must be able to explain itself, or nobody can act on it, audit it, or fix
it.

---

## Project layout

```
include/argus/          public headers, one directory per layer
  core/                 types, config, logging, metrics, queues, ring buffers
  ingest/               FFmpeg RTSP + file demux and decode
  vision/               motion gate, ONNX detector, pose, NMS
  track/                Hungarian assignment, Kalman filter, tracker
  geometry/             ground-plane homography
  temporal/             kinematics and the interpretable rule engine
  audio/                FFT, mel filterbank, event classifier
  fusion/               evidence combination and hysteresis
  alert/                async delivery, pre-roll clip export
  pipeline/             threading and orchestration
src/                    implementations, mirroring include/
apps/                   argus, argus_bench, argus_calibrate
tests/                  unit and behavioural tests
docs/decisions/         one file per architectural decision, with the reasoning
scripts/                setup, model export, build
```

---

## Requirements

- Linux (or WSL2), C++20 compiler — GCC 11+ or Clang 14+
- CMake 3.20+, FFmpeg 4.4+, OpenCV 4.x, libcurl, nlohmann/json
- ONNX Runtime 1.20 (fetched automatically)
- Python 3 — **once**, only to export the models to ONNX

No GPU required. Argus is designed for CPU-only edge hardware, because that is
what the deployment target actually is.

---

## Limitations and responsible use

Argus is an experimental event-detection system, not a certified safety or emergency-response product. Alerts are signals for human review, not proof of wrongdoing. Detection accuracy has not yet been established on labelled real-world footage. Use only authorized camera streams, minimize retention, and review external alert destinations before enabling them.

## Licence

[MIT](LICENSE) for the project code. Third-party models and dependencies retain their own licensing terms.

# Argus — System Flow & Architecture

A visual reference. The companion to `STUDY_GUIDE.md`: that one explains *why*,
this one shows *how it fits together*.

---

# 1. The technology stack

What each piece is, and why it's there. Nothing here was chosen by default.

```
 ┌───────────────────────────────────────────────────────────────────┐
 │  YOUR CODE                                       ~11,800 lines    │
 │                                                                   │
 │   pipeline   threading, resource budgets, orchestration           │
 │   fusion     evidence combination, hysteresis, alert state        │
 │   temporal   kinematics + the interpretable rule engine           │
 │   track      Hungarian assignment, Kalman filters, identity       │
 │   geometry   homography, pixels -> metres                         │
 │   vision     motion gate, detector wrapper, pose, NMS             │
 │   audio      FFT, mel filterbank, event classifier                │
 │   alert      async delivery, pre-roll ring buffer, clip remux     │
 │   ingest     RTSP/file demux and decode                           │
 │   core       types, config, logging, metrics, queues, buffers     │
 └───────────────────────────────────────────────────────────────────┘
                                  │
 ┌────────────────────────────────┴──────────────────────────────────┐
 │  LIBRARIES — only where writing it myself was infeasible           │
 │                                                                   │
 │   ONNX Runtime 1.20   runs the neural networks (CPU)              │
 │   FFmpeg / libav      RTSP, decoding, muxing clips                │
 │   OpenCV 4            image ops, homography solving               │
 │   libcurl             HTTPS for Telegram and webhooks             │
 │   nlohmann/json       config parsing                              │
 └───────────────────────────────────────────────────────────────────┘
                                  │
 ┌────────────────────────────────┴──────────────────────────────────┐
 │  PLATFORM                                                          │
 │   C++20  ·  CMake + Ninja  ·  Ubuntu 24.04 (WSL2)  ·  GCC 13      │
 └───────────────────────────────────────────────────────────────────┘
```

## Written rather than imported — and why

| Component | Lines | Why not a library |
|---|---|---|
| Logger | ~130 | spdlog is a build dependency for something trivial |
| FFT | ~90 | Radix-2 is exact and well understood; FFTW only wins on huge transforms |
| Hungarian solver | ~110 | No good header-only option; it's a classical algorithm |
| Kalman filter | ~120 | OpenCV's hides the motion model, and the Joseph-form update matters |
| Metrics/histograms | ~180 | Prometheus clients are heavy for a text endpoint |
| Test framework | ~90 | We use maybe 5% of Catch2 |
| NMS | ~80 | Trivial, and the per-class variant needed customising |
| Markdown → HTML | ~200 | Alternative was a LaTeX install to regenerate one document |

**The rule:** write it if it's small, well-specified, and central to the story.
Import it if getting it right is genuinely hard — inference engines, codecs,
TLS.

## Models

| Model | Size | Purpose |
|---|---|---|
| YOLOv8n | 12.7 MB | person detection @ 416px |
| YOLOv8n-pose | 13.3 MB | 17 body landmarks @ 256px |

Both pretrained, exported once to ONNX. **Python is used exactly once, offline,
to do that export.** It is not present at runtime.

---

# 2. The journey of a single frame

The core flow. Everything else is support.

```
   IP camera / video file
            │
            │  compressed H.264 over RTSP
            ▼
  ┌─────────────────────┐
  │   MediaSource       │   INGEST THREAD (one per camera)
  │   FFmpeg / libav    │
  └─────────┬───────────┘
            │
            ├──────────────► compressed packet ──► PreRollBuffer
            │                (every packet)        rolling ring, ~1 MB
            │                                      never stops recording
            ▼
      decode to picture
            │
            ▼
      fps throttle          decode ALL frames (required — each depends on
            │               the one before) but only CONVERT at 12 fps
            ▼
      colour convert + downscale to 640x360
            │
            ▼
  ┌─────────────────────────────────────────┐
  │  BoundedQueue, depth 4, DROP-OLDEST      │  ← backpressure lives here
  └─────────┬───────────────────────────────┘
            │
 ═══════════╪══════════════ THREAD BOUNDARY ══════════════════════════
            │
            ▼
  ┌─────────────────────┐   ANALYSIS THREAD (one per camera)
  │  1. MOTION GATE     │   0.4 ms   "did anything change?"
  └─────────┬───────────┘
            │
       ~95% ├────────────────────────────────► skip, done
       stop │
            ▼
  ┌─────────────────────┐   borrows a slot from the shared pool
  │  2. DETECTOR        │   55 ms    "is that a person, and where?"
  └─────────┬───────────┘
            │
            ▼
  ┌─────────────────────┐   runs EVERY frame, even when detection skipped
  │  3. TRACKER         │   0.1 ms   "who is who?"
  │  Hungarian + Kalman │
  └─────────┬───────────┘
            │
            ▼
  ┌─────────────────────┐   only if the scene warrants it (<1%)
  │  4. POSE            │   20 ms    "what are their bodies doing?"
  └─────────┬───────────┘
            │
            ▼
  ┌─────────────────────┐
  │  5. GROUND PLANE    │   feet point ──► metres
  └─────────┬───────────┘
            │
            ▼
  ┌─────────────────────┐   running · approach · fall · loitering
  │  6. RULE ENGINE     │   convergence · struggling · zone · tailgating
  └─────────┬───────────┘
            │  Signals, each carrying its own measurement
            │
            │        ┌──────────────────┐
            ├────────┤  AUDIO ANALYSER  │  runs continuously, 0.3% of a core
            │        │  FFT → mel → cls │  scream / glass / impact
            │        └──────────────────┘
            ▼
  ┌─────────────────────┐   weights · decay · context · HYSTERESIS
  │  7. FUSION ENGINE   │
  └─────────┬───────────┘
            │
            ▼
      score ≥ raise, held ≥ sustain?
            │
            ▼  yes
  ┌─────────────────────┐
  │  8. ALERT           │
  └─────────────────────┘
```

---

# 3. Threading model

```
  PER CAMERA                          SHARED
  ──────────                          ──────

  ┌──────────────┐                    ┌────────────────────────┐
  │ ingest       │                    │  InferencePool          │
  │ blocking I/O │                    │                         │
  │ + decode     │                    │   engine 0   engine 1   │
  └──────┬───────┘                    │   ┌─────┐   ┌─────┐     │
         │                            │   │YOLO │   │YOLO │     │
     [ queue ]                        │   │pose │   │pose │     │
         │                            │   └─────┘   └─────┘     │
         ▼                            │                         │
  ┌──────────────┐   borrow / return  │  available: [queue]     │
  │ analysis     │◄──────────────────►│  blocking pop IS the    │
  │ the cascade  │                    │  concurrency limit      │
  └──────┬───────┘                    └────────────────────────┘
         │
         │ publish (non-blocking)     ┌────────────────────────┐
         └───────────────────────────►│  AlertBus thread        │
                                      │  all network I/O        │
                                      │  3-6 s per upload       │
                                      └────────────────────────┘
                                      ┌────────────────────────┐
                                      │  Stats thread           │
                                      └────────────────────────┘
```

## Why each choice

| Decision | Reason |
|---|---|
| One ingest thread per camera | Network reads block. One thread serving several cameras would stall them all whenever any went quiet. |
| Analysis separate from ingest | So a slow frame never stops the decoder draining the socket. If it stops, the camera's buffer overflows and the stream corrupts. |
| Inference pool is **shared and bounded** | 8 cameras each inferring freely on 4 cores would all get slower together and total throughput would *fall*. N slots means concurrency is bounded by design. |
| Alerts on their own thread | Uploads take 3–6 seconds, measured. On the video path that's 6 seconds of blindness during an incident. |
| Audio inline on the ingest thread | ~0.3 ms per 32 ms of sound. A dedicated thread would cost more in context switches than it saves. |

---

# 4. What flows between stages

```
   Frame                    Detection              Track
   ─────                    ─────────              ─────
   stream_id                box (pixels)           id
   seq                      score                  class
   captured_at  ──────────► class        ────────► state
   pts_us                                          Kalman filter
   cv::Mat bgr                                     history[]
                                                     ├ time
                                                     ├ box
                                                     ├ feet point
                                                     ├ ground (metres)
                                                     ├ speed (m/s)
                                                     └ pose (17 points)
                                    │
                                    ▼
   Signal                                    Alert
   ──────                                    ─────
   type      (running, fall, ...)            stream_id
   strength  (0..1)                          severity
   subject   (track id)          ──────────► score
   object    (the other party)               evidence[]  ← the Signals
   detail    ("closing at 3.2 m/s")          summary
                                             snapshot
                                             clip_path
                                             kind (Initial | ClipFollowup)
```

**The key property:** every `Signal` carries the measurement that produced it.
That's what makes an alert say *"closing at 3.2 m/s, gap now 1.1 m"* instead of
*"threat: 0.84"*.

---

# 5. The two-stage alert

Solving a real conflict: the clip must contain what happened *after* the
trigger, but waiting for that footage would delay the notification.

```
   t = 0s     score crosses threshold
              │
              ├──► NOTIFY IMMEDIATELY
              │      • annotated snapshot
              │      • the evidence list with measurements
              │      • no clip yet — that footage hasn't happened
              │
              │    ┌─────────────────────────────────────────┐
              │    │  PreRollBuffer keeps recording          │
              │    │  it never stopped                       │
              │    └─────────────────────────────────────────┘
              │
   t = +5s    ├──► post-roll elapsed
              │      • snapshot the ring buffer
              │        (now spans BEFORE and AFTER the trigger)
              │      • rewind to the EARLIEST keyframe
              │      • remux to .mp4 — no re-encoding
              │
              └──► SEND CLIP as a follow-up
```

## Why the buffer holds compressed data

```
   10 seconds of 720p, decoded    ≈ 675 MB per camera
   10 seconds of 720p, compressed ≈ 1.3 MB per camera
                                    ─────────────────
                                    500x smaller
```

This is the reason `cv::VideoCapture` was unusable: it decodes and discards the
compressed bytes, so the cheap option is gone before you can reach for it.

---

# 6. The cascade, in numbers

```
   1000 frames arrive
        │
        ▼
   ┌──────────────────┐
   │  MOTION GATE     │  1000 x 0.4 ms  =    400 ms
   └────────┬─────────┘
            │
      950 ──┴── skip                         (95% stop here)
            │
        50  ▼
   ┌──────────────────┐
   │  DETECTOR        │    50 x 55 ms   =  2,750 ms
   └────────┬─────────┘
            │
       42 ──┴── no interaction
            │
         8  ▼
   ┌──────────────────┐
   │  POSE            │     8 x 20 ms   =    160 ms
   └──────────────────┘
                            TOTAL        =  3,310 ms

   Without the cascade:
   1000 x (55 + 20) ms                   = 75,000 ms

                            ──────────────────────────
                            22x less work
```

That ratio is why four cameras fit on a laptop instead of one.

---

# 7. Development workflow

```
   EDIT                    BUILD                  VERIFY
   ────                    ─────                  ──────

   VS Code                 ./scripts/build.sh     ./build/bin/argus_tests
   (WSL remote)                   │                       70 tests
        │                         ▼                          │
        │               CMake + Ninja                        ▼
        │               ~40s incremental              argus_bench --micro
        │                         │                   argus_bench --scale
        ▼                         ▼                          │
   ~/argus                  build/bin/                       ▼
   (git repo)                argus                    docs/BENCHMARKS.md
                             argus_bench                (measured, not
                             argus_calibrate             estimated)
                             argus_tests
```

## One-time setup

```
   scripts/setup_ubuntu.sh       toolchain, FFmpeg, OpenCV, curl
   scripts/fetch_onnxruntime.sh  pinned ONNX Runtime 1.20.1
   scripts/fetch_models.sh       YOLO weights -> ONNX  (only Python use)
```

## The tools

| Script | Purpose |
|---|---|
| `build.sh` | release / debug / sanitizer builds |
| `make_test_videos.sh` | synthetic benchmark clips |
| `probe_footage.sh` | checks test videos and flags problems |
| `sweep_threads.sh` | finds the best inference thread allocation |
| `check_clips.sh` | verifies exported clip durations |
| `test_telegram.sh` | validates alert credentials before you need them |
| `live_camera.ps1` | bridges the Windows webcam in as a network camera |
| `make_pdf.sh` | any Markdown doc -> PDF |

---

# 8. Running it

```
   ┌────────────────────────────────────────────────────────────┐
   │  INPUT — anything FFmpeg can open                          │
   │                                                            │
   │   rtsp://camera/substream    real IP camera                │
   │   udp://0.0.0.0:5000         laptop webcam bridge          │
   │   data/clip.mp4              recorded file                 │
   └───────────────────────┬────────────────────────────────────┘
                           ▼
   ┌────────────────────────────────────────────────────────────┐
   │  CONFIG — one JSON file, every field optional              │
   │                                                            │
   │   config/argus.json        default                         │
   │   config/live.json         webcam demo                     │
   │   config/footage.json      the three test videos           │
   │   config/demo_alert.json   Telegram enabled                │
   │                                                            │
   │   Secrets NEVER in the file — from the environment only    │
   └───────────────────────┬────────────────────────────────────┘
                           ▼
   ┌────────────────────────────────────────────────────────────┐
   │  OUTPUT                                                     │
   │                                                            │
   │   console      full alert with the evidence list            │
   │   viewer       live annotated video                         │
   │   Telegram     notification + snapshot, then the clip       │
   │   webhook      JSON POST to anything                        │
   │   clips/       .mp4 with pre-roll and post-roll             │
   │   metrics      per-stage latency, drop counts, gate rate    │
   └────────────────────────────────────────────────────────────┘
```

## Startup sequence

```
   1. load and VALIDATE config     refuses to start on a bad one,
                                   e.g. inverted hysteresis thresholds
   2. build the inference pool     loads the models once
   3. verify alert credentials     fails now, not during an incident
   4. start the alert thread
   5. start each camera            ingest thread + analysis thread
   6. start the stats thread
```

## Shutdown sequence

Order matters — stop producers before consumers, so nothing blocks waiting for
input that will never arrive.

```
   1. stop cameras          ingest, then analysis
   2. shut down the pool
   3. stop stats
   4. DRAIN the alert bus   an alert raised in the last second
                            is exactly the one worth delivering
   5. print final metrics
```

---

# 9. Failure behaviour

Everything degrades rather than stopping.

| Failure | What happens |
|---|---|
| Camera disconnects | reconnect loop with backoff; all learned state reset |
| Camera hangs mid-read | interrupt callback fires on a deadline — without it the thread blocks forever and nothing ever reconnects |
| Can't keep up | oldest frames dropped, count exported as a metric |
| Pose model missing | logged; falls and struggle detection degrade, everything else continues |
| Camera not calibrated | falls back to a pinhole estimate from person height |
| No keyframe in buffer | clip skipped with an explanation; the alert still goes out |
| Telegram credentials wrong | detected at startup |
| A sink throws | caught and counted; other sinks still get the alert |
| One frame throws | logged and counted; the camera continues |
| Disk filling | oldest clips pruned on every write |

---

# 10. Deliberately not built

Naming these matters as much as the features.

| Not built | Why |
|---|---|
| Face recognition | A privacy boundary. It tracks anonymous shapes and forgets them. |
| Cross-camera identity | Needs face recognition. Same reason. |
| Cloud anything | On-premise is the point. |
| A database | Alerts go out; there's no query layer. Scope control. |
| Learned threat classifier | See ADR-0008. It's the natural next step, and it should have to beat the rule baseline. |
| GPU inference | See ADR-0002. The hardware has no usable acceleration path; the interface exists for when it does. |

---

# 11. Where the code lives

```
   include/argus/          headers, one folder per layer
     core/                 types, config, logging, metrics, queues
     ingest/               FFmpeg RTSP + file
     vision/               motion gate, detector, pose, NMS
     track/                assignment, Kalman, tracker
     geometry/             ground plane
     temporal/             kinematics, rule engine
     audio/                FFT, mel, classifier
     fusion/               evidence combination, hysteresis
     alert/                delivery, pre-roll, clip writer
     pipeline/             threading and orchestration

   src/                    implementations, mirroring include/
   apps/                   argus, argus_bench, argus_calibrate
   tests/                  70 tests
   docs/decisions/         10 architecture decision records
   scripts/                setup, build, benchmark, tooling
```

**Layer rule:** dependencies point downward only. Nothing in `core` knows about
`vision`; nothing in `vision` knows about `fusion`. The single exception is
`track` depending on `geometry`, because a track's history stores ground
positions — recorded once, consistently, rather than recomputed by every
consumer.

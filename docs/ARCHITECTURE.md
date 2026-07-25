# Architecture

How Argus is put together, and why each piece is where it is.

Read [docs/decisions/](decisions/) alongside this — this file describes *what*,
those describe *why*.

---

## 1. The governing idea

Everything follows from one observation:

> **CCTV footage is boring over 90% of the time, and the interesting parts are
> defined by what happens across seconds, not within a single frame.**

The first half dictates the compute strategy: spend nothing on the boring parts,
so the expensive machinery is available when it matters. The second half
dictates the reasoning strategy: identity must persist across frames, and every
decision is made over a window of time rather than an instant.

---

## 2. Layers

Strictly downward dependencies. Nothing in `core` knows about `vision`; nothing
in `vision` knows about `fusion`.

```
  pipeline/     threading, orchestration, resource budgets
      │
      ├── alert/       async delivery, clip export
      ├── fusion/      evidence combination, hysteresis
      ├── temporal/    kinematics, rule engine
      ├── audio/       FFT, mel, event classification
      ├── track/       assignment, Kalman, identity
      ├── geometry/    homography, pixels → metres
      ├── vision/      motion gate, detector, pose, NMS
      ├── ingest/      FFmpeg demux + decode
      │
      └── core/        types, config, logging, metrics, queues, ring buffers
```

`track/` depends on `geometry/` because a track's history stores ground
positions; that is the only cross-link between sibling layers, and it exists so
history is recorded once, consistently, rather than recomputed by every consumer.

---

## 3. Threading model

```
  per camera                          shared
  ──────────                          ──────
  1 × ingest thread                   N × inference slots
      blocking network + decode           bounded concurrency
  1 × analysis thread                 1 × alert delivery thread
      cascade → rules → fusion            all network I/O
                                      1 × stats thread
```

**Why ingest is one thread per camera.** Reading a socket blocks. One thread
serving several cameras would stall all of them whenever any one went quiet.

**Why analysis is separate from ingest.** So a slow frame never applies
backpressure to the network reader. The decoder must keep draining the socket —
if it stops, the camera's send buffer overflows and the compressed stream
corrupts — while the analyser is free to drop frames it cannot keep up with.

**Why inference is a shared, bounded pool.** This is the key resource decision.
Eight cameras each running inference freely on four cores would spawn far more
concurrent work than there are cores; they would all get slower together and
total throughput would *fall*. Instead there are N slots, and a camera that wants
one waits.

The pool is a queue of available engines. Taking a slot is a pop; releasing it
is a push. The queue's own blocking behaviour is the concurrency control — no
separate semaphore, and no way to leak a slot except by forgetting to push back
(which is why the return happens even on the exception path).

**Why audio is inline on the ingest thread.** It costs about 0.3 ms per 32 ms of
sound — roughly 1% of one core. A dedicated thread would spend more in context
switches than it saved.

---

## 4. Data flow, one frame at a time

```
 MediaSource (ingest thread)
   │
   ├──► compressed packet ──► PreRollBuffer        [every packet, full rate]
   │
   └──► decode ──► fps throttle ──► colour convert + rescale
                        │
                        └──► BoundedQueue(4, DropOldest)
                                    │
 ═══════════════════════════════════╪══════════ thread boundary ═══════
                                    ▼
 StreamWorker::process (analysis thread)
   │
   ├─ 1. MotionGate.check()          ~0.2 ms   ~90% stop here
   ├─ 2. InferencePool.detect()      ~30 ms    if motion
   ├─ 3. Tracker.update()            ~0.1 ms   EVERY frame, always
   ├─ 4. InferencePool.estimate_pose() ~25 ms  if the scene warrants it
   ├─ 5. RuleEngine.evaluate()       ~0.05 ms
   ├─ 6. merge audio signals
   ├─ 7. FusionEngine.update()       ~0.01 ms
   └─ 8. if alert → snapshot, clip, publish (non-blocking)
```

Two details that are easy to get wrong:

**Tracking runs on every frame, even when detection was skipped.** The Kalman
filters still need to advance, or a track's position estimate goes stale during
a gate skip and the next match fails.

**The pre-roll buffer is fed before the throttle.** The exported clip must be
complete video, including frames that were never analysed.

---

## 5. The cascade

The mechanism that makes multi-camera viable on a 15 W CPU.

| Rung | Cost | Runs on | Question it answers |
|---|---|---|---|
| Motion gate | ~0.2 ms | every frame | did anything change? |
| Detector | ~30 ms | ~10–25% | is that a person, and where? |
| Pose | ~25 ms | <1% | what are their bodies doing? |
| Audio | ~0.3 ms | continuous | what can I hear? |

**Two safety valves in the motion gate**, because "no motion" is not the same as
"nothing there":

- **The forced interval.** Even with zero motion, run the detector every couple
  of seconds. A person standing perfectly still generates no motion at all.
- **A slow background learning rate.** Fast adaptation copes with changing light
  but absorbs a stationary person into the background, making them invisible.
  We bias slow and rely on the forced interval.

**Audio inverts the cascade.** A scream on a camera raises that camera's visual
attention. Sound is cheap and travels around corners; it is the one sensor that
can tell the expensive one where to look.

---

## 6. From pixels to metres

The layer that makes thresholds portable.

```
  detection box ──► feet point (bottom-centre) ──► homography ──► metres
```

Three reasons the **feet point** rather than the box centre: the centre sits at
torso height and floats above the floor plane; a homography is only exact for
points *on* the plane; and feet are the only part of a standing person whose
ground position a single camera can know.

The homography is a 3×3 matrix from four floor correspondences. Applying it means
appending a 1, multiplying, and dividing through by the third component — and it
is that division that encodes perspective.

**Where it refuses to answer.** As the homogeneous divisor approaches zero, the
point is mapping toward infinity — the horizon. One pixel of detector jitter
there maps to tens of metres. `to_ground()` returns `nullopt` rather than a
confident wrong number, and everything downstream is written to handle absence.

**Speed conversion is local, not global.** `pixel_speed_to_mps()` maps the point
and its immediate neighbours to measure how much ground one pixel spans *at that
location*. A single global scale factor would defeat the purpose, because the
scale genuinely differs across the image.

---

## 7. Tracking

Standard SORT structure, with the optimal assignment step.

```
  predict  →  match  →  update  →  birth  →  death
```

**Matching** builds a cost matrix of `1 - IoU` over (existing track × new
detection), with pairs below the IoU threshold marked forbidden — a large finite
value, never infinity, because infinities propagate through the dual potentials
and poison the whole solution.

**Why optimal and not greedy.** Two people crossing paths is the case that
matters, and it is exactly where greedy fails: it takes the globally cheapest
pair first, which can force a terrible second pairing and swap two identities
mid-crossing. Everything computed from their histories afterwards is then wrong.
`tests/test_algorithms.cpp` has the specific 2×2 matrix where greedy scores 1.20
and the optimum is 0.67.

**Birth and death** are the noise guards in both directions. A new track stays
tentative until `min_hits` consecutive matches, so single-frame detector noise
never becomes a person. A confirmed track survives `max_age_frames` unmatched —
about 2.5 seconds at 12 fps — which is what lets someone walk behind a pillar and
come out the other side with the same identity.

**Class agreement is enforced** during matching. A person track must never be
handed a car detection just because the boxes overlap.

---

## 8. The decision layer

Two stages, deliberately separated.

**RuleEngine → signals.** Each rule measures a physical quantity and emits a
named `Signal` carrying its strength *and the measurement that produced it*.
Rules use a smooth ramp rather than a hard threshold, so 3.1 m/s and 7 m/s do
not contribute identically. Each has a refractory period, so a person running for
ten seconds emits a handful of signals rather than a hundred and twenty.

**FusionEngine → decision.** Combines signals with a **noisy-OR**:

```
score = 1 - Π (1 - weight_i × strength_i × decay_i)
```

One minus the probability that every clue is independently a false alarm. Three
weak clues at 0.3 combine to 0.66 — meaningfully more than any one, but not the
0.9 naive addition would give. And the result is bounded above by 1 no matter how
many signals arrive, which is what stops a busy scene saturating the score purely
by volume.

Evidence decays exponentially with a configurable half-life, so the system's
memory fades rather than accumulating forever.

**Context multipliers** then apply: night raises the score, isolation raises it,
a crowd damps it, a restricted zone amplifies it.

**The state machine** is where usability lives:

```
   Idle ──(score ≥ raise)──► Rising ──(held ≥ sustain)──► Active
     ▲                          │                            │
     │                     (score < raise)            (score < CLEAR)
     │                          ▼                            ▼
     └────────────(cooldown elapsed)──────────────────── Cooldown
```

Note `Active → Cooldown` compares against **clear**, which is strictly lower than
**raise**. That deadband is what prevents chattering. Escalation to a higher
severity bypasses the cooldown, because a situation getting materially worse is
worth a second notification.

---

## 9. Alerting and clips

**Everything network-facing is off the video path.** The pipeline drops an alert
into a queue — a few microseconds — and a dedicated thread does the uploading. A
clip upload takes one to five seconds; doing that inline would blind every camera
at exactly the wrong moment. The failure is invisible in testing, because on a
developer's fast connection the upload takes 200 ms.

**The alert queue blocks rather than drops** — the opposite of the frame queue,
for the opposite reason. Frames are replaceable; alarms are not.

**Clip export is a remux, not a re-encode.** Compressed packets are copied
straight into an MP4. No decode, no encode, no quality loss, milliseconds rather
than seconds.

Three details that break naive implementations:

1. **Start at a keyframe.** Most frames only describe the difference from the one
   before. Start anywhere else and the player shows grey mush — with no error.
2. **Copy the codec extradata.** For H.264 this holds the SPS/PPS headers that
   tell a decoder how to interpret everything after them. Omit it and the file is
   unplayable, again silently.
3. **Rebase and monotonise timestamps.** Clips must start at zero, and muxers
   reject non-monotonic decode timestamps outright.

---

## 10. Observability

Every stage feeds a latency histogram. Percentiles are reported rather than
averages, because an average hides the failures: ninety-nine frames at 10 ms and
one at 2 seconds averages to a comfortable 30 ms while somebody actually waited
two seconds.

The numbers worth watching:

| Metric | What a bad value means |
|---|---|
| `pipeline.end_to_end` p99 | how stale the freshest decision can be |
| `pipeline.frames_dropped` | rising → the machine is undersized |
| `vision.motion_gate.passed` ÷ checked | the cascade's actual saving |
| `fusion.score` | live threat level per camera |
| queue `peak_depth` | never approaching capacity → over-buffering |

Exposed as a text table, Prometheus format, and JSON for the benchmark harness.

---

## 11. Failure behaviour

Designed so that every component degrades rather than stops:

| Failure | Behaviour |
|---|---|
| Camera disconnects | reconnect loop with backoff; all learned state reset on reconnect |
| Camera hangs mid-read | interrupt callback fires on a deadline; without it the thread blocks forever |
| Pose model missing | logged; falls and struggle detection degrade, everything else continues |
| Not calibrated | falls back to height-based scale; less accurate, not broken |
| No keyframe in pre-roll | clip skipped with an explanation, alert still delivered |
| Telegram credentials wrong | detected at startup, not during the first incident |
| A sink throws | caught and counted; other sinks still receive the alert |
| One frame throws | logged and counted; the camera continues |
| Disk filling | oldest clips pruned on every write |

---

## 12. What is deliberately absent

Naming these matters as much as the features — an interviewer will ask, and
"I decided not to" is a much better answer than "I didn't think of it".

- **Face recognition / re-identification.** A deliberate privacy boundary. Argus
  tracks anonymous shapes within one camera and forgets them when they leave.
- **Cross-camera handoff.** Needs re-identification. Excluded for the same reason.
- **Cloud anything.** The on-premise property is the point.
- **A database.** Alerts go out; there is no query layer. Scope control.
- **A learned temporal classifier.** See ADR-0008. It is the natural Phase 2 and
  should have to beat this baseline.
- **GPU inference.** See ADR-0002. The interface is there when the hardware is.

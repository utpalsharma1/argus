# Benchmarks

> **Fill this in with numbers you measured yourself.** It is currently a
> template. Numbers you ran beat numbers you were told, and an interviewer can
> tell the difference in one follow-up question.

---

## How to produce these

```bash
./scripts/build.sh release clean        # always benchmark an optimised build

./build/bin/argus_bench --micro
./build/bin/argus_bench --e2e   data/sample.mp4 --seconds 30
./build/bin/argus_bench --scale data/sample.mp4 --max 8 --seconds 30 \
                        --json bench/scale.json
```

**Before you trust a run:**

- Plug the laptop in. On battery, the CPU is thermally and power limited and
  results are 30–50% lower and inconsistent.
- Close everything else, especially browsers.
- Run each configuration twice and keep the second — the first pays for page
  faults and file-cache misses.
- Use the same input video every time. This is why real-time file playback is
  disabled in the benchmark: a fixed input makes runs comparable.

---

## Test machine

Fill in from `lscpu` and `free -h`:

| | |
|---|---|
| CPU | AMD Ryzen 5 7520U (4 cores / 8 threads, Zen 2, 15 W) |
| RAM | 15.3 GB |
| OS | Ubuntu 24.04 under WSL2 on Windows 11 |
| Compiler | *(g++ --version)* |
| ONNX Runtime | 1.20.1, CPU execution provider |
| Build | Release, `-O3 -march=native` |
| Power | *(mains / battery — state it)* |
| Input | *(resolution, fps, duration, content)* |

---

## Per-stage timings (`--micro`)

| Stage | Median | p90 | Notes |
|---|---|---|---|
| Motion gate | | | 160×90 greyscale |
| Detector | | | YOLOv8n @ 416px |
| Pose estimator | | | YOLOv8n-pose @ 256px |
| NMS (200 boxes) | | | |
| Hungarian 10×10 | | | |
| Hungarian 40×40 | | | |
| FFT + mel | | | per 512-sample frame |

**The ratio that matters:** detector time ÷ motion-gate time. That multiple is
how much the cascade saves on an idle scene, and it is the number to quote when
explaining why multiple cameras fit on this hardware.

---

## Scaling (`--scale`)

| Streams | fps total | fps/stream | e2e p50 | e2e p90 | e2e p99 | drop % | gate % |
|---|---|---|---|---|---|---|---|
| 1 | | | | | | | |
| 2 | | | | | | | |
| 4 | | | | | | | |
| 8 | | | | | | | |

**Reading it:**

- `fps/stream` holding steady → headroom remains
- `fps/stream` falling → saturated
- `drop %` climbing → past capacity; the drop policy is protecting freshness
  exactly as designed

**Conclusion to write here:** *"This machine comfortably supports N streams at
M fps with p99 end-to-end latency under X ms."* State N honestly. A defensible
4 is worth more than an indefensible 8.

---

## Where the time goes

From the `pipeline.*` and `vision.*` histograms after an `--e2e` run:

| Stage | Share of frame budget |
|---|---|
| Decode + colour convert | |
| Motion gate | |
| Detection (amortised over the gate pass rate) | |
| Pose (amortised) | |
| Tracking | |
| Rules + fusion | |

Amortised matters: the detector may cost 30 ms, but if the gate only lets 15% of
frames through, its contribution to the average frame is 4.5 ms. That is the
cascade's whole argument, expressed as a number.

---

## Memory

| | |
|---|---|
| RSS, 1 stream | |
| RSS, 8 streams | |
| Pre-roll buffer per stream | *(the `roll KB` column in the status table)* |

The pre-roll figure is worth stating explicitly, because it is the payoff of
buffering compressed packets rather than decoded frames — roughly 1 MB per
camera instead of roughly 675 MB.

---

## Optional experiments worth running

Each of these turns an assumption into a measurement, which is the difference
between an opinion and an engineering result.

**INT8 quantization.** `./scripts/fetch_models.sh --quantize`, point the config
at the `-int8` model, re-run `--micro`. Zen 2 has AVX2 but no VNNI, so expect
modest gains. Report whatever you actually get, including "no improvement" —
that is a legitimate and interesting finding.

| Model | Median | Speedup |
|---|---|---|
| yolov8n.onnx (FP32) | | 1.00x |
| yolov8n-int8.onnx | | |

**Input resolution.** 320 / 416 / 512 / 640. Plot latency against size.

**Thread allocation.** `inference_workers` × `inference_threads`, on 4 cores:
1×4, 2×2, 4×1. There is a real optimum and it is usually not the obvious one,
because decode threads are competing for the same cores.

| workers × threads | fps total | e2e p99 |
|---|---|---|
| 1 × 4 | | |
| 2 × 2 | | |
| 4 × 1 | | |

**Cascade off.** Set `motion.enabled: false` and re-run `--scale`. This directly
measures what the cascade buys, and it is the most persuasive single number in
the project.

| | Max streams | fps/stream at max |
|---|---|---|
| Cascade on | | |
| Cascade off | | |

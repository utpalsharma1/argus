# ADR-0002: CPU-only inference

**Status:** accepted
**Date:** 2026-07-25

## Context

Development hardware is an AMD Ryzen 5 7520U — 4 cores, 8 threads, Zen 2, 15 W —
with integrated Radeon graphics. The obvious instinct is to use the GPU.

## Decision

Target CPU inference only, via ONNX Runtime's CPU execution provider. Keep the
inference backend behind an interface so a GPU path can be added later without
touching anything else.

## Reasoning

**There is no usable acceleration path on this hardware.**

- ROCm does not meaningfully support integrated APUs.
- DirectML is Windows-only, and development happens in WSL2.
- Vulkan compute backends for ONNX exist but are immature.

Chasing it would cost weeks and produce a fragile build.

**More importantly, the constraint is on-message.** Nobody puts a data-centre GPU
in a school's security closet. If Argus needed one, the honest answer to *"why
not just use a cloud vision API?"* would be *"no reason"* — and the project's
entire premise collapses. Running well on constrained hardware **is** the
edge-AI value proposition.

**Zen 2 lacks AVX-512/VNNI**, so INT8 quantization buys roughly 2–3x rather than
the 4x a newer chip would see. Worth measuring, not worth assuming.

## The design this forces

CPU-only makes the cascade mandatory rather than optional, which is a better
system:

```
motion gate    ~0.2 ms   every frame
detector      ~30 ms     ~10-25% of frames
pose          ~25 ms     <1% of frames
audio          ~0.3 ms   continuous, ~1% of one core
```

Because CCTV footage is boring over 90% of the time, the expensive stages almost
never run. A GPU would have removed the pressure to build this, and the result
would have been a worse system that only ran on expensive hardware.

## Alternatives rejected

**Buy a Jetson / discrete GPU.** Would work, and would undermine the pitch. Also
means the benchmark numbers no longer describe hardware anyone would deploy.

**OpenVINO.** Excellent on Intel, irrelevant on AMD.

## Consequences

- Per-inference latency is tens of milliseconds, not single digits
- Frame rates are analysis-appropriate (10–12 fps), not video-appropriate (30)
- Model choice is constrained to the nano tier
- **In exchange:** it runs on hardware a real site would actually buy, and the
  numbers describe a deployable configuration
- A GPU execution provider is a contained change if the target hardware changes

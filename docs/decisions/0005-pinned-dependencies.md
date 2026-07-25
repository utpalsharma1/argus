# ADR-0005: Pin ONNX Runtime to an exact version

**Status:** accepted
**Date:** 2026-07-25

## Context

`scripts/fetch_onnxruntime.sh` downloads a specific release rather than "the
latest".

## Decision

Pin `ORT_VERSION=1.20.1`. Upgrades are deliberate, and re-benchmarked.

## Reasoning

**Benchmarks are the product here.** Every performance claim Argus makes comes
out of `argus_bench`. If the inference engine silently changes version between
two runs, the numbers are no longer comparable and nobody notices — the
benchmark still prints a plausible table.

An engine upgrade can change performance in either direction: new kernels,
different threading defaults, changed operator fusion. Any of those invalidate a
prior measurement while producing no error.

**Reproducibility across machines.** "It's 30 ms on mine and 45 ms on yours"
should be a hardware difference, not a version difference.

**Model compatibility.** ONNX opset support varies by runtime version. A pinned
runtime plus a pinned export opset (12) means the model that worked yesterday
works today.

## How to upgrade properly

```bash
./build/bin/argus_bench --micro --json bench/before.json
ORT_VERSION=1.21.0 ./scripts/fetch_onnxruntime.sh
./scripts/build.sh release clean
./build/bin/argus_tests
./build/bin/argus_bench --micro --json bench/after.json
diff bench/before.json bench/after.json
```

Then record the result in `docs/BENCHMARKS.md`, whichever way it went. A
regression you documented is more useful than an improvement you assumed.

## Consequences

- Security fixes require a deliberate upgrade rather than arriving free
- Reproducible numbers, and upgrades that come with evidence
- Same reasoning applies to the ONNX export opset, also pinned

# Contributing to Argus

Contributions that improve reproducibility, correctness, portability and documentation are welcome.

## Development setup

Use Linux or WSL2. Follow the [README quick start](README.md#quick-start) to install dependencies and fetch models.

```bash
./scripts/build.sh
./build/bin/argus_tests
./build/bin/argus_bench --micro
```

For memory and undefined-behavior debugging, use `./scripts/build.sh asan` and run the tests from `build-asan/bin/`.

## Reporting issues

Include the operating system, compiler, CPU, relevant dependency versions, reproduction steps, expected and observed behavior, and sanitized logs. For performance reports, include the configuration, workload, stream count, frame rate, latency percentiles and drop rate. Do not upload private footage, RTSP credentials or alert tokens.

## Pull requests

Fork the repository and create a focused branch. Follow the existing C++20 style, add tests for behavior changes, and update relevant documentation. Explain the motivation and list the checks you ran. For performance changes, include before/after measurements under comparable conditions.

See [architecture](docs/ARCHITECTURE.md), [benchmarks](docs/BENCHMARKS.md) and [roadmap](docs/ROADMAP.md) for context. Project code is licensed under [MIT](LICENSE); ensure you have the right to contribute your changes and identify third-party licensing requirements.

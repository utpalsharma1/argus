# Development roadmap

This is a proposed roadmap, not a release commitment or a claim that the work is complete.

## Reproducibility and correctness

- [ ] Validate a clean Linux build and document dependency versions.
- [ ] Add automated build and unit-test checks.
- [ ] Record benchmark commands, configuration and raw results for each run.
- [ ] Measure memory usage at different stream counts.

## Evaluation

- [ ] Build a labelled evaluation harness for event detection.
- [ ] Report precision, recall, false alerts and missed events by event type.
- [ ] Evaluate authorized real-world footage across camera angles and lighting.
- [ ] Compare cascade-enabled and cascade-disabled workloads.
- [ ] Evaluate input resolution and INT8 quantization trade-offs.

## Deployment and community

- [ ] Document secure configuration and external alert data handling.
- [ ] Improve calibration diagnostics and troubleshooting.
- [ ] Provide a reproducible demo using synthetic or appropriately licensed media.
- [ ] Prepare a tagged release after build and test validation.

See [existing benchmark results](BENCHMARKS.md) for the current evidence and known gaps. Contributions and feedback are welcome through GitHub issues and pull requests.

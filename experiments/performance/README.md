# Performance Benchmarks Experiment

- **Question:** What are the measured baselines for the B2, B4, and B5 benchmarks defined in `docs/QCORE_PERFORMANCE_BENCHMARK_PLAN.md`?
- **Date:** 2026-12-08
- **Commit:** `54f45ec`

## Scope

- **B2, B4, and B5** from `docs/QCORE_PERFORMANCE_BENCHMARK_PLAN.md` will be built here as standalone opt-in harnesses (outside all CI and gated `ctest` presets).
- **B1, B3, and B6** stay unbuilt because they wait on an instrumentation layer that is still a proposal.
- Measured numbers will be recorded in `docs/QCORE_PERFORMANCE_BASELINE.md` once they exist.

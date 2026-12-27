# 02.4.01 — Micro-benchmark target

**Story:** [/docs/roadmap/0002-histogram-streaming-api/02.4-micro-benchmark-target/README.md](/docs/roadmap/0002-histogram-streaming-api/02.4-micro-benchmark-target/README.md)

## Goal

As a maintainer I want a repeatable throughput measurement so
performance regressions are caught.

## Work

- `bench/` directory, built behind `option(ENTROPY_BUILD_BENCH OFF)`.
- Measures `ByteHistogram::update` on 256 MiB of pseudo-random data and the
  full file-scan path on a temporary file; prints MiB/s.
- Not run in CI by default; a documented manual step.

## Success criteria

- Benchmark runs and prints two throughput numbers.
- README documents how to run it and the reference numbers for one machine.

## Required tests

Not run in CI by default. Build-level checks are ctest/CMake configure-and-build
checks; the measurements are manual.

- `bench_not_built_by_default` — configure with defaults: no bench target is
  defined; `ENTROPY_BUILD_BENCH` defaults to OFF.
- `bench_builds_with_option_on` — configure with `-DENTROPY_BUILD_BENCH=ON` and
  build the bench target successfully (CI-optional build check).
- `bench_prints_two_throughput_numbers` — run the bench executable; its output
  contains exactly two MiB/s figures, one for `ByteHistogram::update` (256 MiB
  pseudo-random) and one for the file-scan path (temporary file). Asserts
  count and format only, never a threshold.
- `bench_removes_temporary_file` — the temporary file is deleted after the run.
- `bench_uses_fixed_seed_for_data` — the pseudo-random data uses a fixed seed
  printed in the output so runs are repeatable.
- `readme_documents_bench` — README mentions `ENTROPY_BUILD_BENCH`, the run
  command, and a reference-numbers line for one named machine (checked by a
  doc grep or by manual review).
- `manual_bench_reference_numbers` — **manual.** Procedure: Release build with
  `-DENTROPY_BUILD_BENCH=ON`, run on an idle machine, record the two numbers
  with CPU/OS in README; used to judge the 02.1 (1 GiB/s) and 02.2 (1 GiB
  in < 2 s) criteria.

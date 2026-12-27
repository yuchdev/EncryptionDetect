# 05.3.01 — Parallel scanning

**Story:** [/docs/roadmap/0005-batch-scanning-and-output/05.3-parallel-scanning/README.md](/docs/roadmap/0005-batch-scanning-and-output/05.3-parallel-scanning/README.md)

## Goal

As a user with many files I want the scan to use all cores.

## Work

- `--jobs N` (default: hardware concurrency). A fixed-size thread pool pulls
  paths from a queue; results are collected in input order for `json`/`csv`
  and emitted as ready for `jsonl` with a `"seq"` field.
- Parallelism is per file; a single file is never split, so serial
  correlation (04.2) remains valid.
- Cancellation flag (02.2) is shared across the pool; Ctrl+C stops all
  workers and flushes what is complete.

## Success criteria

- 1,000 small fixture files scan at least 3× faster with `--jobs 4` than
  `--jobs 1` on a 4-core machine (benchmark, not a CI assertion).
- Output is byte-identical between `--jobs 1` and `--jobs 8` for `json` and
  `csv` formats.

## Required tests

Boost.Test + ctest. **TSan:** all tests labelled `tsan` below are the batch
suite and must pass under ThreadSanitizer. Plan: CMake option
`ENTROPY_SANITIZE=thread|address,undefined` (mutually exclusive, configure
error if both), build dir `build/m5tsan`, `-fsanitize=thread -O1 -g
-fno-omit-frame-pointer`, `-Werror` kept, `TSAN_OPTIONS=halt_on_error=1
second_deadlock_stack=1`, suppression file only with a written justification
(none expected). `ctest -L tsan` runs the labelled set; the ASan+UBSan run
covers the whole suite as before. Tests that spawn the CLI under TSan need the
CLI built with the same flags (single build tree). Thread-count-sensitive
tests use fixed seeds and never rely on sleeps for correctness (latches and a
blocking test seam instead). "Ambiguity N" = the 0005 handoff list.

Ordering and determinism:

- `jobs_output_identical_jobs1_vs_jobs8_json` (tsan) — 200 seeded fixture files, `--format json`: stdout byte-identical.
- `jobs_output_identical_jobs1_vs_jobs8_csv` (tsan) — same for csv, incl. error and skipped rows.
- `jobs_output_identical_for_blocks_mode` (tsan) — `--blocks` with json is identical for jobs 1 and 8.
- `jobs_output_in_sorted_path_order_not_completion_order` (tsan) — a test seam delays early files; rows still in the ruled order (A9).
- `jobs_jsonl_seq_field_is_input_index` (tsan) — every line has `seq`; the set is exactly `0..N-1` with no gaps or duplicates.
- `jobs_jsonl_seq_sorted_after_stable_sort_equals_jobs1` (tsan) — sorting jsonl output by `seq` gives the jobs-1 output byte-for-byte (A9).
- `jobs_jsonl_emits_as_ready` (tsan) — when file 0 is blocked by the seam, later completed lines appear first (pending A9; if the ruling is in-order jsonl, asserts in-order and that `seq` is still present).
- `jobs_seq_field_absent_or_stable_in_json_csv` — `seq` presence in json/csv follows the schema doc (A2/A12).
- `jobs_same_run_repeated_20_times_is_identical` (tsan) — no flakiness from scheduling.

Option handling:

- `jobs_default_is_hardware_concurrency` — unset `--jobs` equals `std::thread::hardware_concurrency()`, and 1 if that returns 0.
- `jobs_zero_means_default` — `--jobs 0` accepted and treated as auto (pending A11: or usage error).
- `jobs_one_runs_serial_on_calling_path` — jobs 1 spawns no worker threads (seam counts thread creations) and output equals the serial 05.1 result.
- `jobs_n_larger_than_files_spawns_at_most_file_count` (tsan) — `--jobs 64` with 3 files uses ≤ 3 workers.
- `jobs_huge_value_is_clamped` — `--jobs 1000000` and `--jobs 18446744073709551615` neither crash nor try to spawn that many threads (clamp documented; A11); `--jobs 99999999999999999999999` is a usage error.
- `jobs_negative_or_non_numeric_is_usage_error` — `-1`, `abc`, empty: exit 1.
- `jobs_with_single_file_is_accepted` — no error; one file is never split (`analyze_file` call count 1, offsets in one pass).
- `jobs_thread_creation_failure_degrades_gracefully` — seam throws `std::system_error` on the Nth spawn: run continues with fewer workers (or exits 2 per ruling), no deadlock, no leak.

Pool and correctness under concurrency:

- `pool_every_path_processed_exactly_once` (tsan) — 1,000 trivial tasks with a seeded atomic counter per index: each exactly 1.
- `pool_empty_input_returns_immediately` (tsan) — no deadlock, no threads left.
- `pool_exception_in_one_task_becomes_error_row` (tsan) — scanner seam throws `std::runtime_error` / `std::bad_alloc`: that row is `error`, other rows fine, pool joins, exit 2.
- `pool_destructor_joins_workers_without_deadlock` (tsan) — pool destroyed with queued work (early-exit path) completes within a timeout.
- `pool_no_data_race_on_shared_result_slots` (tsan) — result vector written per index by workers, read by the writer; explicit stress with 16 workers and 10,000 tiny files.
- `pool_per_file_state_is_not_shared` (tsan) — two files scanned concurrently each get their own `StatisticsAccumulator`; results equal single-threaded results (serial correlation stays valid, 04.2).
- `pool_cancel_handler_flag_is_atomic` (tsan) — setting the cancel atomic from another thread while workers read it: no race report.
- `pool_peak_threads_never_exceed_jobs` (tsan) — seam tracks concurrent in-flight tasks ≤ jobs.
- `pool_memory_per_worker_bounded` — allocation counter (`alloc_counter`, 04.2) shows peak extra heap ≤ jobs × (chunk + fixed accumulator size) on a 64 MiB file set (pending A11).
- `pool_large_file_not_split` — a file bigger than the chunk size is read by exactly one worker, in one sequential pass (offset sequence monotonic).

Cancellation (see also 05.1 exit tests):

- `cancel_before_start_runs_nothing` (tsan) — cancel set before the pool starts: no rows (or only a valid empty array), exit 130.
- `cancel_mid_pool_flushes_completed_results` (tsan) — seam cancels after K files complete: output contains the completed, contiguous-by-order rows (A11), is valid JSON/CSV, exit 130.
- `cancel_mid_pool_never_prints_partial_row` (tsan) — a file interrupted mid-read yields no row at all (not an error row; `ScanStatus::Cancelled` ≠ `IoError`).
- `cancel_mid_pool_completed_rows_after_gap_policy` (tsan) — completed rows that follow an unfinished earlier index are emitted or dropped per ruling (A9/A11), and the policy is documented.
- `cancel_jsonl_lines_already_flushed_remain_valid` (tsan) — every emitted line parses.
- `cancel_all_workers_stop_within_bound` (tsan) — after cancel, all workers join within 200 ms of the seam's chunk time (reuses the 02.2 criterion).
- `cancel_sigint_posix_exit_130_with_pool` — real SIGINT to the CLI with `--jobs 4` on a tree of large sparse files: exit 130, `cancelled` on stderr, stdout valid (POSIX only).
- `cancel_exit_code_130_precedence_over_2` — failed rows plus cancel give 130.
- `cancel_second_sigint_does_not_deadlock` — repeated signals are harmless.
- `cancel_flag_shared_not_reset_between_files` — one flag instance for the whole run (no per-file copy).

Resilience:

- `unreadable_file_in_pool_does_not_stop_others` (tsan) — 1 of 50 unreadable, jobs 8: 50 rows, exit 2.
- `jobs_with_stdin_files_from_stream` (tsan) — the path list from stdin feeds the pool incrementally; output still matches jobs 1.
- `jobs_progress_output_on_stderr_not_interleaved_with_stdout` (tsan) — progress from workers is serialised, never corrupts stdout rows.
- `jobs_stderr_diagnostics_are_whole_lines` (tsan) — concurrent warnings never interleave within a line.

Manual (not CI, documented in `docs/dev/batch_manual_runs.md` like the 04.1 runs):

- `manual_parallel_speedup_1000_files` — generate 1,000 small files (seeded), run `--jobs 1` and `--jobs 4` on a 4-core machine, warm cache, best of 3, record the ratio and machine in `status.md`; pass if ≥ 3×. Also record `--jobs 8` and the ratio on cold cache for information. Never a CI assertion (success criterion).
- `manual_tsan_full_batch_run` — run the TSan build over a 10,000-file tree with `--jobs 16`; no reports.

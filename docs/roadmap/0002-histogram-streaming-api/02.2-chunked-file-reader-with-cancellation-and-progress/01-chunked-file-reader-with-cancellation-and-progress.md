# 02.2.01 — Chunked file reader with cancellation and progress

**Story:** [/docs/roadmap/0002-histogram-streaming-api/02.2-chunked-file-reader-with-cancellation-and-progress/README.md](/docs/roadmap/0002-histogram-streaming-api/02.2-chunked-file-reader-with-cancellation-and-progress/README.md)

## Goal

As a CLI user I want large files analysed at disk speed with a
responsive progress bar and the ability to cancel with Ctrl+C on every
platform.

## Work

- Replace per-byte `file.read` with `std::ifstream` opened in binary mode
  reading into a 1 MiB heap buffer (`std::vector<uint8_t>`), feeding
  `ByteHistogram::update(ptr, n)`. This removes the dependency on the
  `uint8_t` codecvt for the main path; keep `uint8_codecvt.h` only if any
  other code still needs `basic_ifstream<uint8_t>`.
- Define a per-call context instead of static state:
  ```cpp
  struct ScanOptions {
      std::function<void(uint64_t bytes_done, uint64_t bytes_total)> progress;
      std::shared_ptr<std::atomic<bool>> cancel;   // optional
      size_t chunk_size = 1 << 20;
  };
  ```
- Progress callback fires once per chunk, not per byte.
- Install a SIGINT handler on POSIX (`sigaction`) and keep the existing
  `SetConsoleCtrlHandler` on Windows; both set the shared atomic flag.
- Deprecate `ShannonEncryptionChecker::interrupt()` and the function-pointer
  `set_callback`; keep them as thin forwards for one release, then remove.
- A cancelled scan returns a distinct result (`std::optional` empty or a
  `ScanStatus::Cancelled` enum), not an empty vector.

## Success criteria

- A 1 GiB file is scanned in under 2 s from page cache (Release build).
- Ctrl+C during a scan exits within 200 ms with exit code 130 (POSIX) and
  a "cancelled" message, no partial result printed.
- Progress callback invoked at most `ceil(size / chunk_size)` + 1 times.

## Required tests

Boost.Test. Randomised tests use a fixed seed printed on failure. File
fixtures are temporary files created by the test.

- `header_scan_options_compiles_standalone` — the header declaring
  `ScanOptions` builds standalone with `-Wall -Wextra -Werror` (`/W4 /WX` on MSVC).
- `scan_options_defaults` — a default `ScanOptions` has empty `progress`,
  null `cancel` and `chunk_size == 1 << 20`.
- `scan_file_chunk_boundary_sizes_match_buffer` — files of sizes 0, 1,
  `chunk-1`, `chunk`, `chunk+1` (small `chunk_size` set via `ScanOptions`)
  produce histograms identical to `ByteHistogram::update` on the same bytes.
- `scan_file_multi_chunk_random_matches_buffer` — a fixed-seed random file
  spanning several chunks matches the buffer histogram on every count.
- `scan_file_empty_file_status_ok_and_total_zero` — a zero-length file scans
  without error and reports `total() == 0`.
- `scan_file_missing_file_reports_error` — a nonexistent path is reported as
  an error rather than a cancelled or empty-success result (exact mechanism per
  the `status.md` note on the result type).
- `scan_file_without_uint8_codecvt` — the main scan path reads via binary
  `std::ifstream` into a `std::vector<uint8_t>` and works without the
  `uint8_codecvt` facet imbued.
- `progress_called_at_most_ceil_size_over_chunk_plus_one` — for sizes 0, 1,
  `chunk-1`, `chunk`, `chunk+1` and a multi-chunk file, the number of progress
  calls is <= `ceil(size / chunk_size) + 1`.
- `progress_not_called_per_byte` — for a file much larger than `chunk_size`,
  progress call count stays well below the byte count (guards against the old
  per-byte behaviour).
- `progress_reports_monotonic_bytes_done_and_total` — `bytes_done` never
  decreases, never exceeds `bytes_total`, and `bytes_total` equals the file size.
- `scan_without_progress_or_cancel_works` — null/empty `progress` and `cancel`
  are accepted.
- `cancel_preset_returns_cancelled_status` — with the flag already true, the
  scan returns the distinct cancelled status and carries no histogram/result.
- `cancel_during_scan_returns_cancelled_no_partial_result` — the progress
  callback sets the flag mid-scan; the scan stops, returns the cancelled
  status, and exposes no partial histogram or entropy.
- `cancelled_status_distinct_from_empty_input` — cancelled scan is
  distinguishable from a legitimately empty (0-byte) file result.
- `cancel_flag_not_shared_between_scans` — two scans with separate
  `ScanOptions` do not affect each other (no static state).
- `deprecated_interrupt_still_cancels_scan` — `ShannonEncryptionChecker::interrupt()`
  still stops a scan via the forward to the shared flag (deprecation warning
  suppressed locally in the test).
- `deprecated_set_callback_still_receives_progress` — a function-pointer
  callback installed via `set_callback` is still invoked, per chunk.
- `deprecated_api_marked_deprecated` — compile-fail/`WILL_FAIL` check (build
  with `-Werror=deprecated-declarations`, `/we4996` on MSVC) that `interrupt()`
  and `set_callback` carry `[[deprecated]]`.
- `sigint_handler_sets_shared_flag_posix` — POSIX only: raising SIGINT in a
  test process with the handler installed sets the shared atomic flag (pending
  the `status.md` note on how the handler is installed/scoped).
- `bench_scan_1gib_under_2s` — **manual, not a CI assertion.** Procedure: Release
  build, generate a 1 GiB file, read it once to warm the page cache, run the
  CLI/benchmark (02.4 file-scan path) and time it; pass if < 2 s. Record
  machine and result in `status.md`.
- `manual_ctrl_c_exits_130_within_200ms` — **manual, POSIX.** Procedure: Release
  build, start the CLI on a large file (e.g. 1 GiB or more), send SIGINT (Ctrl+C
  or `kill -INT`), measure time to exit with `time`/`date +%s%N`; pass if the exit
  code is 130 within 200 ms, stderr/stdout shows a "cancelled" message and no
  entropy result is printed. Record in `status.md`.

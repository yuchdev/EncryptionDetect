# 01.4.01 — Replace deprecated `boost::progress_display`

**Story:** [/docs/roadmap/0001-stabilise/01.4-replace-deprecated-progress-display/README.md](/docs/roadmap/0001-stabilise/01.4-replace-deprecated-progress-display/README.md)

## Goal

As a maintainer I want the CLI to build against current Boost
(1.72+ removed `boost/progress.hpp`).

## Work

- Implement a small `ConsoleProgress` class in the CLI (`progress.h`) that
  prints a percentage or bar to `stderr` at most every 100 ms.
- Progress goes to `stderr` so `stdout` stays clean for machine output (0005).

## Success criteria

- Builds against Boost 1.61 and the latest Boost release.
- Progress output is absent when `stdout` is not a TTY or `--quiet` is set.

## Required tests

Time-dependent tests use an injectable/fake clock or generous tolerances, not
wall-clock sleeps. Any randomness uses a fixed seed printed on failure.

- `progress_header_has_no_boost_progress_include` — the CLI sources contain no
  `boost/progress.hpp` / `progress_display` reference (build-time grep check).
- `console_progress_writes_to_stderr_only` — driving `ConsoleProgress` on a TTY-
  simulated run writes nothing to `stdout`.
- `console_progress_throttles_to_100ms` — many rapid updates within 100 ms
  produce at most one emission.
- `console_progress_reports_percentage` — updates from 0 to total produce output
  that ends at 100%.
- `progress_suppressed_when_stdout_not_tty` — with `stdout` redirected to a
  file/pipe, no progress is emitted.
- `progress_suppressed_with_quiet_flag` — `--quiet` produces no progress output
  even on a TTY.
- `cli_builds_with_boost_1_61_and_latest` — verified by the 01.5 CI matrix
  (oldest and latest Boost entries), not a separate unit test.

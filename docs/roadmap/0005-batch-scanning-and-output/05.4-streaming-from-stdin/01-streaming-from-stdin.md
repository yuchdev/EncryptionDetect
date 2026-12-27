# 05.4.01 — Streaming from stdin

**Story:** [/docs/roadmap/0005-batch-scanning-and-output/05.4-streaming-from-stdin/README.md](/docs/roadmap/0005-batch-scanning-and-output/05.4-streaming-from-stdin/README.md)

## Goal

As a pipeline author I want `cat dump | entropy_calculator -`
to analyse stdin without a temporary file.

## Work

- `-` as the path reads stdin in binary mode (set `O_BINARY` on Windows).
- Block mode works on stdin; total size is unknown so progress is shown as
  bytes processed rather than a percentage.

## Success criteria

- `head -c 1048576 /dev/urandom | entropy_calculator - --format json` prints
  a verdict of `Encrypted`/`Random`.

## Required tests

Boost.Test + ctest. Process-level tests spawn the built CLI with a pipe or a
redirected file as stdin; in-process tests use the reader seam over
`std::istream`/fd. Seeded data (seed printed on failure). "Ambiguity N" = the
0005 handoff list in `status.md`.

- `stdin_dash_reads_binary_unchanged` — 256 KiB containing every byte value incl. 0x00, 0x0A, 0x0D, 0x1A: histogram equals that of the same bytes read as a file (no newline translation, no early stop at 0x1A/NUL).
- `stdin_dash_matches_file_scan_result` — same bytes via `-` and `-f`: identical entropy, chi-square, verdict, serial correlation (JSON equal except `path`).
- `stdin_crlf_bytes_not_translated` — a stream of `\r\n` pairs keeps its length (Windows `O_BINARY` path; on POSIX asserts no-op).
- `stdin_windows_sets_binary_mode_documented` — Windows-only: `_setmode(_fileno(stdin), _O_BINARY)` is called before the first read (seam records the call); skipped elsewhere.
- `stdin_random_1mib_pipe_reports_encrypted_class` — success criterion: seeded 1 MiB `mt19937` through a pipe, `--format json`, verdict `Encrypted`/`Random` per the 0004 naming, `SourceHint::File`.
- `stdin_small_reads_from_pipe_are_accumulated` — writer emits 1-byte and 7-byte writes with delays; result equals one-shot (short reads must not end the stream).
- `stdin_eintr_and_partial_read_retried` — read seam returns `EINTR` then short counts: no data loss, no false EOF (POSIX).
- `stdin_empty_input_gives_empty_stream_result` — 0 bytes: size 0, entropy 0, 0004 empty-stream verdict, exit 0, valid JSON (pending A12: empty vs error).
- `stdin_closed_fd_reports_io_error` — stdin closed (`<&-`): exit 2 or 1 per ruling (A2), message on stderr, no crash.
- `stdin_is_a_directory_reports_error` — `< dir` (POSIX): read error → error exit, not a hang.
- `stdin_read_error_mid_stream_is_error_not_partial_result` — seam fails after K bytes: error, no verdict printed from partial data.
- `stdin_tty_is_not_special_cased` — documented only: no hang detection; with a pty the tool waits (manual).
- `stdin_of_large_stream_uses_bounded_memory` — 256 MiB streamed through the process; peak RSS / allocation counter bounded by chunk size, not data size (never buffers the whole input).
- `stdin_name_in_output_is_dash_or_stdin_label` — `path` field value for stdin is the ruled label (pending A12); stable across formats; not confused with a file literally named `-` (use `./-`).
- `stdin_literal_file_named_dash_via_dot_slash` — `./-` scans the file.
- `stdin_with_blocks_produces_regions` — `--blocks` on stdin: region table equals the same bytes scanned as a file for several block sizes.
- `stdin_with_blocks_total_size_unknown_last_partial_block` — size not multiple of block size: final partial region flagged `partial` as in 0003.
- `stdin_with_blocks_empty_input` — `(no data)` as with an empty file (0003 ruling).
- `stdin_blocks_json_regions_nested` — `--blocks` + json/jsonl on stdin nests `regions` (A5).
- `stdin_progress_reports_bytes_processed_not_percent` — progress callback gets `total = 0`/unknown; stderr shows bytes (e.g. `1,048,576 bytes`) never `%`.
- `stdin_progress_is_monotonic_and_ends_at_total_bytes` — last value equals bytes read; at most `ceil(n/chunk)` calls.
- `stdin_progress_not_written_to_stdout` — stdout pure data (cf. 05.2).
- `stdin_cancel_sigint_exits_130` — SIGINT during a slow pipe: exit 130, `cancelled` on stderr, no result (POSIX); blocked `read` is interrupted (handler installed without `SA_RESTART`, as in 02.2).
- `stdin_cancel_closes_cleanly_while_writer_blocked` — writer keeps writing; CLI exits 130 promptly and the writer sees `EPIPE`/SIGPIPE only.
- `stdin_with_f_is_usage_error` — `- -f file` exit 1 (A10).
- `stdin_with_files_from_dash_is_usage_error` — `- --files-from -` exit 1, message names both stdin consumers (A10).
- `stdin_with_files_from_file_is_allowed_or_error` — `- --files-from list.txt` per ruling (A10): rows for the listed files plus the stdin row, or exit 1.
- `stdin_with_r_random_distribution_is_usage_error` — mutually exclusive with `-r` (0001 rule).
- `stdin_dash_twice_is_usage_error` — `- -` exit 1 (both read stdin).
- `stdin_with_recursive_or_include_flags_is_usage_error` — `-R`, `--include`, `--exclude` with only `-` rejected (pending A6).
- `stdin_with_max_size_applies_or_ignored` — `--max-size` on stdin follows the ruling (pending A7): either stops with a `skipped` row after N+1 bytes or is ignored with a stderr note; never reads unbounded silently.
- `stdin_with_jobs_has_no_effect` — `--jobs 8 -` works, one stream, no extra threads.
- `stdin_with_format_csv_and_jsonl` — one row, `path` label as ruled, schema fields complete.
- `stdin_fifo_and_special_input_as_file_arg_documented` — `scan_file` on a FIFO/`/dev/stdin` path: handling per ruling (A8); `-f /dev/stdin` either works through the same reader or errors, never hangs on a regular scan of a blocking FIFO without cancel support. (Closes the 0002 "stdin `scan_file` robustness" note.)
- `stdin_exit_codes_0_and_2_and_130` — success 0, read error 2 (pending A2), cancel 130; usage 1.
- `stdin_help_documents_dash` — `--help` shows `-` and the blocks/progress behaviour.
- `manual_stdin_throughput_1gib` — manual: `head -c 1G /dev/urandom | entropy_calculator - -q` compared with the 02.4 file-scan MiB/s; record both in `status.md`; no CI assertion.

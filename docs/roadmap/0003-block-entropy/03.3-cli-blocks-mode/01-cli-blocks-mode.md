# 03.3.01 — CLI: `--blocks` mode

**Story:** [/docs/roadmap/0003-block-entropy/03.3-cli-blocks-mode/README.md](/docs/roadmap/0003-block-entropy/03.3-cli-blocks-mode/README.md)

## Goal

As a CLI user I want `entropy_calculator -f file --blocks 4096`
to print a table of regions, and `--blocks 4096 --raw` to print every block.

## Work

- New options: `--blocks <size>`, `--stride <size>`, `--raw`,
  `--tolerance <bits>`.
- Human output: aligned table with offset (hex and decimal), length, entropy,
  and a 20-character bar made of block characters so plateaus are visible in
  a terminal.
- Accepts size suffixes `k`, `m` (`--blocks 64k`).

## Success criteria

- Running on the three-plateau fixture prints three region rows.
- `--blocks` without `-f` is rejected with a clear message.

## Required tests

Boost.Test. Parser tests call `CommandLineParams` directly; output tests run
the `entropy_calculator` binary (or the formatting functions) on temporary
files and capture `stdout`/`stderr`/exit code. Randomised tests use a fixed
seed printed on failure. Exact table layout and message wording are pending
the rulings in `status.md`; tests assert the listed content, not whitespace.

Parsing and sizes:

- `parse_size_plain_decimal` — `4096` parses to 4096.
- `parse_size_suffix_k_and_m` — `64k` is 65536 and `1m` is 1048576.
- `parse_size_suffix_uppercase_accepted_per_ruling` — `64K`/`1M` behave as
  ruled (accepted, or rejected with a clear message).
- `parse_size_overflow_rejected` — a value that overflows `size_t`/`uint64_t`
  (`99999999999999999999`, `18446744073709551615k`, a `m` multiply overflow) is
  rejected with a clear message and non-zero exit, not wrapped.
- `parse_size_zero_rejected` — `--blocks 0` and `--stride 0` are rejected.
- `parse_size_malformed_rejected` — empty string, `k`, `-5`, `+5`, `1.5k`, `12x`,
  `0x10`, `4 k` and trailing garbage are rejected.
- `parse_size_unknown_suffix_rejected` — `g`/`t` are rejected (only `k`, `m`
  specified), unless the ruling extends the set.
- `parse_tolerance_valid_values` — `0.25`, `0` and `1` parse as doubles.
- `parse_tolerance_invalid_rejected` — negative, NaN, inf and non-numeric
  values are rejected.
- `blocks_option_defaults` — without `--stride`, the stride equals the
  `--blocks` value; the default tolerance is 0.25; `--raw` defaults to false.
- `blocks_explicit_stride_used` — `--blocks 4096 --stride 1k` passes
  `{4096, 1024}` to the library.

Option validation:

- `blocks_without_file_rejected` — `--blocks 4096` alone, and with `-r`/`-s`,
  is rejected with a message that names `--blocks` and `-f`; nothing is scanned.
- `blocks_with_random_distribution_rejected` — `--blocks` combined with `-r`
  is rejected (it needs `-f`).
- `stride_without_blocks_rejected` — `--stride 4096 -f x` is rejected, naming
  `--blocks`.
- `raw_without_blocks_rejected` — `--raw -f x` is rejected.
- `tolerance_without_blocks_rejected` — `--tolerance 0.5 -f x` is rejected.
- `tolerance_with_raw_rejected_or_ignored_per_ruling` — `--blocks N --raw
  --tolerance T` behaves as ruled and the test pins it.
- `blocks_errors_use_logic_error_and_exit_1` — validation failures throw
  `std::logic_error` through the existing path and the CLI exits 1 with the
  message on `stderr`.
- `existing_modes_unchanged_without_blocks` — `-f file`, `-r uniform -s N`,
  `-h` and `-v` give the same output as before this task.
- `blocks_help_lists_new_options` — `-h` output lists `--blocks`, `--stride`,
  `--raw` and `--tolerance`.

Output:

- `blocks_three_plateau_prints_three_region_rows` — on the fixture,
  `-f fixture --blocks 4096` prints exactly 3 data rows.
- `blocks_region_row_has_hex_and_decimal_offset` — each row contains the offset
  in hex and decimal (e.g. `0x10000` and `65536`), the length and the entropy.
- `blocks_region_rows_in_ascending_offset_order` — rows are sorted by offset
  and the first row's offset is 0.
- `blocks_table_columns_aligned` — every data row has the same column start
  positions as the header (computed with offsets of differing digit counts).
- `blocks_raw_prints_one_row_per_block` — the fixture with `--raw` prints 48
  rows (196608/4096).
- `blocks_raw_partial_final_block_marked` — with a size that leaves a tail the
  last raw row is visibly marked partial and shows its true length.
- `blocks_tolerance_changes_region_count` — a very large tolerance prints one
  row; tolerance 0 prints at least as many rows as the default.
- `blocks_stride_smaller_than_block_prints_rows` — `--stride` below `--blocks`
  runs and prints rows consistent with the library result.
- `blocks_output_matches_library_result` — the numbers printed (entropy to the
  printed precision, offsets, lengths) equal a direct `block_entropy_file` +
  `summarise` call on the same file.
- `blocks_size_below_block_size_prints_single_row` — a file smaller than
  `--blocks` prints one row with its true length.
- `blocks_empty_file_prints_no_rows_exit_0` — a zero-length file prints the
  header (or a "no data" line) and exits 0.
- `blocks_no_partial_result_on_error` — on an I/O error nothing but the error
  message appears on `stdout` as results.
- `blocks_output_has_no_file_content` — the output contains only offsets,
  lengths, entropy and bars, never raw bytes of the file.

Bar rendering (pure function tests):

- `bar_width_is_always_20_characters` — for entropies 0, 0.1, 4.5, 7.99 and 8 the
  bar is 20 display columns wide (counted in code points, not bytes).
- `bar_zero_entropy_is_empty_bar` — entropy 0 shows no filled cells.
- `bar_max_entropy_is_full_bar` — entropy 8 shows 20 filled cells.
- `bar_monotonic_in_entropy` — filled length never decreases as entropy grows
  across a sweep of 0..8 in 0.01 steps.
- `bar_clamps_out_of_range_values` — negative, -1.0, NaN and values above 8 do
  not overflow the width or crash.
- `bar_uses_block_characters_utf8` — filled cells are from the block-element
  range U+2580–U+259F and encoded as valid UTF-8.
- `bar_fractional_cell_uses_partial_block` — a value that falls mid-cell uses a
  partial block (if the ruling allows eighth-blocks), otherwise rounds
  consistently (round-half pinned).
- `bar_plateaus_distinguishable` — the bars for entropy ≈0, ≈4.5 and ≈8 are
  pairwise different.
- `bar_ascii_fallback_per_ruling` — when output is not a UTF-8 terminal or is
  piped, behaviour matches the ruling (UTF-8 always, or an ASCII fallback).

File errors and cancellation:

- `blocks_unreadable_file_exits_1` — a missing file and (POSIX non-root) a mode
  000 file exit 1, print a message on `stderr` and print no table.
- `blocks_cancel_exits_130_no_result` — SIGINT during a `--blocks` scan of a
  large file (POSIX, reusing the existing handler test pattern) exits 130,
  prints `cancelled` on `stderr` and no table.
- `blocks_progress_does_not_pollute_stdout` — progress rendering (if enabled)
  goes to `stderr` or is off with `-q`, so `stdout` holds only the table.
- `blocks_quiet_flag_respected` — `-q` with `--blocks` suppresses the banner as
  in the other modes, leaving only table output.

Manual (not CI): `--blocks 4096` on a 1 GiB file prints a handful of region
lines and finishes in the same time order as `scan_file` (record in
`status.md`).

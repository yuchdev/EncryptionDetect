# 04.6.01 — CLI: full report

**Story:** [/docs/roadmap/0004-trustworthy-classification/04.6-cli-full-report/README.md](/docs/roadmap/0004-trustworthy-classification/04.6-cli-full-report/README.md)

## Goal

As a CLI user I want the default single-file output to show the
verdict, confidence, detected format and the statistical table.

## Work

- Default output becomes:
  ```
  File:        sample.bin
  Size:        1,048,576 bytes
  Entropy:     7.999812 bits/byte
  Chi-square:  248.3 (p = 0.61)
  Mean:        127.49
  Serial corr: 0.0004
  Format:      none detected
  Verdict:     Encrypted (confidence 0.97)
  Evidence:    entropy within 4σ of 8.0 for N=1 MiB; chi-square consistent
               with uniform; no compression signature
  Min compressed size: 1,048,551 bytes
  ```
- **Superseded (status.md, ruling 11):** there is no `--legacy` mode. The old
  three-line (really six-line) output is dropped; scripts must use `--format json`.
- A format-agnostic report model (`entropy_calculator/report.h`, a struct that carries every
  field: source kind and name, size, entropy, chi-square and p, mean, serial correlation,
  optional Monte Carlo pi, format, verdict, confidence, evidence, min compressed size).
  Renderers are separate headers behind one small interface; 05.2 adds `jsonl`/`csv` on the
  same model.
- Text renderer (`report_text.h`): the layout above; `Source:` replaces `File:` for `-r`;
  thousands separators by a hand-rolled `,` formatter (no `std::locale` imbue); the banner
  goes to stderr and `-q`/progress behave as in 0001/0003.
- JSON renderer (`report_json.h`): minimal and hand-written (no JSON library); strings escaped
  per RFC 8259 including control characters, invalid UTF-8 replaced by U+FFFD and flagged;
  numbers with round-trip precision; NaN/inf never emitted (`null`).
- `--format text|json` (default `text`); any other value is an error on stderr, exit 1.
  Not combinable with `--blocks`.
- Classification: one streaming pass (`StatisticsAccumulator` plus `detect()` on the first
  64 bytes), then `classify()` with `SourceHint::File` (`-f`) or `SourceHint::Generator` (`-r`).

## Success criteria

- Golden-output test passes for three fixtures (random, gzip, text); the fixtures are
  committed files (`tests/corpus/encrypted/enc_random_64k.bin`, `compressed/c_words_gzip.gz`,
  `tests/fixtures/plain_text.txt`) and the goldens live in `tests/golden/`.
- `--format json` output is valid JSON for every verdict, including empty files and awkward
  file names; `--format` with any other value exits 1.
- No `--legacy` option exists.

## Required tests

Boost.Test, `tests/src/test_report_cli.cpp`; process-level tests run the built binary with stdout and stderr captured separately (as `test_blocks_cli.cpp` does, POSIX only); fixed seed 20261125 printed on failure. Golden files live in `tests/golden/`. Depends on 04.4. The renderer is a header-only, Boost-free `report.h` in `entropy_calculator/` so most tests are in-process string comparisons.

Golden output (criterion):
- `report_golden_random_fixture` — committed seeded random file `tests/corpus/encrypted/enc_random_64k.bin` (a 1 MiB blob is not committed) → stdout equals `tests/golden/random.txt` byte for byte (File path is the argument as given; the test runs with the `tests/` directory as working directory and a fixed relative name).
- `report_golden_gzip_fixture` — committed gzip fixture (`compressed/c_words_gzip.gz`) → stdout equals `tests/golden/gzip.txt`, and `Format: gzip (Compressed)`, `Verdict: Compressed`.
- `report_golden_text_fixture` — `fixtures/plain_text.txt` → stdout equals `tests/golden/text.txt`, `Verdict: Text` (the original "serial correlation > 0.1" claim does not hold for this 138-byte fixture, measured -0.0271, and is dropped).
- `report_golden_empty_file` — 0-byte file → `Verdict: Empty`, size `0 bytes`, no NaN text anywhere, exit 0.
- `report_golden_time_line_not_in_golden` — wall-time is not part of the default report (or is on stderr), so goldens are deterministic (ruling: spec sample has no Time line).

Layout and format:
- `report_field_order_and_labels` — labels and order exactly: File, Size, Entropy, Chi-square, Mean, Serial corr, Format, Verdict, Evidence, Min compressed size; label column aligned at width 13.
- `report_size_has_thousands_separators` — 1048576 → `1,048,576 bytes`; 0, 999, 1000, 1,000,000,000,000 handled; locale-independent (test runs with `LC_ALL=de_DE.UTF-8` if present and with `C`; output is the same, no `std::locale` dependence — the library installs a global codecvt locale, so the renderer must not use stream imbue).
- `report_entropy_six_decimals` — `7.999812`; 8.0 → `8.000000`; never scientific notation.
- `report_chi_square_format` — `248.3 (p = 0.61)`: 1 decimal chi-square, 2 decimals p; p < 0.005 prints `p < 0.01` (or the ruled form), no `p = 0.00`.
- `report_mean_two_decimals_serial_four_decimals` — `127.49`, `0.0004`, `-0.0004` and `-0.0000` never printed (negative-zero normalised).
- `report_format_none_detected_line` — no magic → `none detected`; magic → `gzip (Compressed)` form per ruling.
- `report_verdict_line_includes_confidence_two_decimals` — `Encrypted (confidence 0.97)`; 1.0 → `1.00`, 0 → `0.00`.
- `report_evidence_wraps_with_continuation_indent` — multi-item evidence wraps at 80 columns, continuation lines indented to the value column, joined with `; `.
- `report_min_compressed_size_with_separators` — uses `ShannonEncryptionChecker::min_compressed_size`, thousands separators; equals `1,048,551` for the spec example (entropy 7.999812, N = 1 MiB; integer truncation as today).
- `report_long_file_name_not_truncated_or_padded` — a 300-character path prints in full; embedded spaces and non-ASCII bytes pass through unmodified; control characters in the file name are escaped (terminal-injection guard).
- `report_no_trailing_whitespace` — no line ends with a space.
- `report_stdout_only_banner_to_stderr` — the "Please patience…" banner goes to stderr in report mode (as in `--blocks`), stdout contains only the report; `-q` suppresses it.

Report model, JSON and `--format` (replaces the superseded `--legacy` tests; ruling 11):
- `report_legacy_flag_is_rejected` — `--legacy` is an unknown option (`Program option error`), no report is printed.
- `report_model_from_verdict_carries_every_field` — `make_report()` copies every `Verdict`/`Statistics` field and computes the min compressed size.
- `report_format_default_is_text`, `report_format_text_selected_explicitly`, `report_format_json_selected` — `--format` parsing in `CommandLineParams` and in the CLI process.
- `report_format_invalid_value_exit_1` — `--format xml` (and an empty value, and `JSON`) → `Error: …` naming the value and the accepted ones on stderr, exit 1, empty stdout.
- `report_format_with_blocks_is_error` — `--format json --blocks 4096 -f x` → error, exit 1.
- `report_renderer_interface_is_extensible` — a test-local renderer subclass renders the same model through the `ReportRenderer` interface.
- `json_golden_fixed_model` — a hand-built model renders to a literal expected string (stable across platforms).
- `json_output_is_well_formed` — a small test-local JSON validator accepts the output for every verdict class and for the CLI process output.
- `json_escapes_quotes_backslash_and_control_chars` — `"` `\` and every byte < 0x20 (and 0x7F) escaped; output is pure printable ASCII outside valid UTF-8 sequences.
- `json_valid_utf8_passes_through` / `json_invalid_utf8_replaced_and_flagged` — invalid, truncated, overlong, surrogate and > U+10FFFF sequences become U+FFFD and `name_valid_utf8` is `false`.
- `json_numbers_round_trip` — `strtod` of every emitted number equals the model value bit for bit.
- `json_non_finite_numbers_are_null` and `json_negative_zero_normalised` — NaN/±inf → `null`, `-0.0` → `0`.
- `json_optional_fields_null_or_present` — pi and format are `null` when absent, objects/numbers when present.
- `json_generator_source_kind` — `-r` reports `"kind": "generator"`.
- `report_text_non_finite_prints_na` — non-finite model values print `n/a`, never `nan`/`inf`.
- `report_text_locale_independent` — numbers use `.` and `,` under `de_DE.UTF-8` when it exists.
- `report_control_chars_in_file_name_escaped` — ESC and C1 controls in the file name are escaped in text output.
- `analyze_file_*` — the CLI-side single-pass reader: matches an accumulator over the whole buffer for any chunk size, finds a magic whose head spans chunk boundaries, reports `IoError` for missing/directory and `Cancelled` for a pre-set flag.

Modes and integration:
- `report_applies_to_file_mode_default` — plain `-f path` prints the new report; `-v` still prints the version only.
- `report_applies_to_random_distribution_mode` — `-r uniform -s 4096` prints the report with `File:` replaced by a documented `Source:`/`Sequence:` line (ruling); the Random-vs-Encrypted hint is `Generator` here, so the verdict is `Random` for uniform (ties into 04.4's hint).
- `report_normal_distribution_mode_not_encrypted` — a `-m/-d` normal sequence reports `Structured` or `Unknown`, not `Encrypted`.
- `report_cancelled_scan_exit_130_no_report` — SIGINT during a 4 GiB sparse file: exit 130, `cancelled` on stderr, empty stdout (as `--blocks`).
- `report_unreadable_file_exit_1` — missing file: `Error: cannot read file` on stderr, exit 1, nothing on stdout.
- `report_directory_argument_is_error` — `-f /tmp` → error, exit 1, no crash.
- `report_exit_code_zero_on_success` — all goldens exit 0 regardless of verdict (verdict is not an exit status unless a ruling adds one).
- `report_single_pass_over_file` — a file is scanned once: the reader invokes the progress callback with strictly increasing byte counts that end at the file size and the bytes handed to the accumulator sum to the file size (structural check instead of the wall-time ratio, which is flaky); the plain-scan comparison stays in `manual_report_1gib`.
- `report_default_never_prints_file_content` — stdout of a file containing the text "SECRET-TOKEN-123" does not contain that string (nothing but numbers and labels derived from content; path is the only user-supplied text).
- `report_cli_help_documents_format` — `-h` lists `--format` with `text|json` and does not list `--legacy`.

Manual: `manual_report_1gib` — 1 GiB random, zeros and text files; record wall time vs. the 0003 `--blocks` run (0.78 s plain scan baseline) and eyeball the report. Not in ctest.

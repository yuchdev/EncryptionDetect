# 05.2.01 — JSON and CSV output

**Story:** [/docs/roadmap/0005-batch-scanning-and-output/05.2-json-and-csv-output/README.md](/docs/roadmap/0005-batch-scanning-and-output/05.2-json-and-csv-output/README.md)

## Goal

As an integrator I want `--format json|jsonl|csv|text` with a
stable, documented schema.

## Work

- `jsonl`: one JSON object per line per file (streams well, survives a crash
  midway). `json`: an array, emitted at the end. `csv`: header row plus one
  row per file, RFC 4180 quoting.
- Schema version field (`"schema": 1`) in every object; documented in
  `docs/output_schema.md` with an example.
- Block mode (0003) nests `regions` as an array inside the file object.
- Write a minimal JSON emitter (strings, numbers, bools, null, arrays,
  objects) in the CLI; no JSON library dependency. Numbers printed with
  `%.17g` so they round-trip.
- Progress and diagnostics go to `stderr` only, so `stdout` is pure data.

## Success criteria

- Output of every format parses with a standard parser (`python3 -c
  "import json,sys; ..."` and the `csv` module) in CI.
- A file name containing quotes, commas, newlines and non-ASCII bytes
  round-trips through each format.

## Required tests

Boost.Test + ctest. Round-trip tests that need an external parser (`python3`
`json` / `csv` modules) are separate ctest entries labelled `python` and skip
(logged) when `python3` is absent; CI must have it. Randomised names use a
fixed seed printed on failure. "Ambiguity N" = the 0005 handoff list in
`status.md`.

JSON emitter (unit, no I/O):

- `json_emit_primitives` — null, true, false, integers (incl. `INT64_MIN`, `UINT64_MAX`), strings.
- `json_emit_double_round_trips` — 10,000 seeded doubles parse back bit-identical (A2: `%.17g` vs the 04.6 shortest form; the test checks the ruled form).
- `json_emit_double_non_finite_is_null` — NaN/±inf never produce invalid JSON; -0.0 never printed.
- `json_emit_string_escapes_required_chars` — `"` `\` and control chars 0x00–0x1F as `\u00XX` or short escapes; 0x7F handled; `/` not escaped.
- `json_emit_invalid_utf8_name_is_valid_json` — lone continuation byte, truncated sequence, overlong, surrogate encoding, 0xFF: output is always valid UTF-8 JSON, using the ruled strategy (A2: U+FFFD replace vs `path_b64` side field); the original bytes remain recoverable if the ruling says so.
- `json_emit_valid_utf8_non_ascii_passes_through` — CJK/emoji/combining marks unescaped (or `\u`-escaped incl. surrogate pairs, per ruling), still round-trips.
- `json_emit_nested_arrays_and_objects_balanced` — depth 5, empty array/object, key order is declaration order (stable).
- `json_emit_no_trailing_commas_with_empty_evidence_and_regions` — `[]` forms valid.
- `json_emitter_is_locale_independent` — set `LC_NUMERIC=de_DE` (if installed) or inject a facet: decimal point stays `.`.

Schema and model mapping:

- `schema_field_present_in_every_object` — `"schema":1` in every jsonl line, every json array element, and as a csv column.
- `schema_field_names_match_documented_list` — field set of a success row, error row and skipped row equals the list parsed from `docs/output_schema.md` (A12); fails when code and doc drift.
- `schema_success_row_has_all_report_fields` — every `Report` member of 04.6 is present (path, size, entropy, chi-square, p-value, mean, serial correlation, verdict, confidence, evidence, magic, min compressed size).
- `schema_error_row_shape` — error row: `status:"error"`, non-empty `error` message, numeric fields `null`, never absent or 0 (A2).
- `schema_skipped_row_shape` — `--max-size` skip: `status:"skipped"` plus `reason` (pending A7).
- `schema_verdict_strings_stable` — every `DataClass` maps to a fixed lowercase/camel string as documented; unknown enum value is a test failure.
- `schema_doc_example_is_valid_and_current` — the example in `docs/output_schema.md` parses and its keys equal the emitter's output for the same fixture.
- `schema_version_bump_rule_documented` — doc states additive fields keep `1`; rename/removal bumps (doc-grep test).

Formats:

- `format_jsonl_one_object_per_line` — N files give N lines, each parses alone, no blank lines, `\n` terminated, final newline present.
- `format_jsonl_survives_truncation` — the stream cut at an arbitrary byte (seeded) parses up to the last full line.
- `format_jsonl_flushes_each_line` — with a pipe reader, line 1 is readable before scan of file 2 finishes (test seam with a blocking second file).
- `format_json_is_single_array` — one top-level array, parses; empty run gives `[]`, valid.
- `format_json_array_contains_error_rows` — mix of ok/error/skipped rows is one valid array with exit 2 (pending A3).
- `format_json_array_closed_on_cancel` — cancel mid-run still emits valid `]` with completed rows (A3/A11).
- `format_json_single_file_is_array_of_one` — a lone `-f file --format json` shape (pending A1/A3: object vs array; also resolves 04.6's JSON-object output).
- `format_csv_header_and_one_row_per_file` — header equals the documented column list; row count = files.
- `format_csv_rfc4180_quotes_comma_quote_newline` — fields with `,` `"` CR LF CRLF are quoted, `"` doubled, records end in CRLF (or LF per ruling, A4).
- `format_csv_no_quoting_when_not_needed` — plain fields unquoted; leading/trailing spaces quoted.
- `format_csv_evidence_list_encoding` — evidence joined and quoted as ruled (A4); an item containing the separator survives.
- `format_csv_error_and_skipped_rows` — numeric columns empty (not 0), `status`/`error` populated, column count constant.
- `format_csv_every_row_has_header_column_count` — random names/messages, parsed by an RFC 4180 reader in the test, 1,000 seeded rows.
- `format_csv_invalid_utf8_name_policy` — bytes handled as ruled (A2/A4), file still parseable.
- `format_csv_numbers_use_dot_and_no_thousands_separator` — never `1,234`.
- `format_csv_formula_injection_documented` — leading `=`,`+`,`-`,`@` fields: behaviour per ruling (documented, no silent mangling) (pending A4).
- `format_text_batch_reuses_04_6_report_per_file` — multi-file text is the 04.6 report per file with the ruled separator; single-file text equals the 04.6 goldens byte-for-byte (A1).
- `format_text_error_row_rendering` — failed file in text mode: message and where it goes (pending A1).
- `format_unknown_value_is_usage_error` — `--format xml` exit 1, stderr lists valid values (`text|json|jsonl|csv`).
- `format_factory_returns_all_four_renderers` — `make_report_renderer` covers `Jsonl`, `Csv`; existing `Text`/`Json` output unchanged (0004 goldens still pass).
- `format_help_documents_all_formats` — `--help` mentions the four values.

Blocks (0003) combination:

- `blocks_json_nests_regions_array` — `--blocks` + file object contains `regions` array; each region has offset, length, entropy, class (0004 `Region::data_class`).
- `blocks_regions_cover_file_without_gaps_in_json` — offsets contiguous, last end = size; regions nest only inside their file object, never top level.
- `blocks_empty_file_regions_empty_array` — `"regions":[]` valid.
- `blocks_jsonl_regions_inside_line` — a multi-region file stays on one physical line.
- `blocks_csv_policy` — csv + `--blocks` follows the ruling (long format / regions column / usage error) (pending A5); the test asserts the ruled behaviour and that exit code and parseability hold.
- `blocks_text_unchanged` — the 0003 bar table output is unchanged; the 04.6 rule "`--format` with `--blocks` is an error" is replaced per ruling (A5), with a regression test for the new rule.
- `blocks_without_flag_has_no_regions_key` — absent, not empty, when `--blocks` is not given.

stdout purity:

- `stdout_is_pure_data_with_progress_enabled` — run with progress on, capture streams: stdout parses as the format; progress, banner, warnings only on stderr (all four formats).
- `stdout_pure_when_file_errors_occur` — error text appears in rows only (or stderr), never as stray lines.
- `stdout_pure_for_generator_mode` — `-r` + `--format jsonl|csv` still pure (the generator "Random device provided entropy" line is on stderr per 04.6).
- `stdout_has_no_banner_for_machine_formats` — banner on stderr only, `-q` silences it.
- `no_secret_content_in_output` — rows contain metadata only; a file containing a marker string never leaks the marker (evidence/magic fields included).

Round-trip with external parsers (label `python`):

- `python_json_parses_all_formats` — `json.loads` per line (jsonl) and whole (json) for fixtures incl. nasty names.
- `python_csv_module_round_trips_names` — names with quotes, commas, `\n`, `\r\n`, emoji, 0xFF bytes (per policy): `csv.reader` rows equal expected; column count constant.
- `python_json_name_round_trip_valid_utf8` — name recovered exactly for valid UTF-8; for invalid per ruling.
- `python_numbers_round_trip_exact` — entropy parsed by Python equals the C++ double bit-for-bit.

# 05.1.01 — Directory recursion and file lists

**Story:** [/docs/roadmap/0005-batch-scanning-and-output/05.1-directory-recursion-and-file-lists/README.md](/docs/roadmap/0005-batch-scanning-and-output/05.1-directory-recursion-and-file-lists/README.md)

## Goal

As a user I want to point the tool at a directory, a glob, or a
list of paths on stdin and get one result per file.

## Work

- `-f` accepts a directory; add `--recursive/-R`, `--include <glob>`,
  `--exclude <glob>`, `--max-size <bytes>`, `--follow-symlinks`.
- `--files-from -` reads newline-separated paths from stdin (works with
  `find ... | entropy_calculator --files-from -`).
- Unreadable files are reported as a row with an error field, not a crash;
  exit code is 0 if all succeeded, 2 if any file failed, 1 for usage errors.
- Use Boost.Filesystem already linked; `std::filesystem` becomes the target
  once the minimum compiler baseline allows (see 06.3).

## Success criteria

- Scanning a fixture tree of 50 files with one unreadable file yields 50 rows,
  one with an error, exit code 2.
- Symlink loops do not hang when `--follow-symlinks` is set (visited-inode
  set).

## Required tests

Boost.Test, ctest, fixture trees built at run time in a unique temp dir
(RAII-removed; never committed), fixed seed printed on failure. "Ambiguity N"
refers to the 12-item ruling list delivered with the 0005 handoff (see
`status.md`); tests marked (pending A#) are written type-agnostically until
the ruling. POSIX-only tests (permissions, symlinks, FIFO) are guarded and
skip on Windows with a logged reason; a root user skips permission tests.

Walker (pure function over a directory, no scanning):

- `walk_empty_directory_yields_no_rows` — empty dir with `-R` and without: no rows, exit 0, stdout has no data rows.
- `walk_directory_without_recursive_scans_top_level_only` — `-f dir` without `-R` lists only direct files (pending A6 for whether it errors instead).
- `walk_recursive_finds_nested_files` — 3-level tree: all regular files found exactly once.
- `walk_order_is_sorted_not_discovery_order` — tree created in reverse/random (seeded) order; output equals byte-wise sorted relative paths (A9).
- `walk_order_independent_of_directory_iteration_order` — walker fed a shuffled directory-entry source (test seam) gives identical output for 20 seeded shuffles (nondeterministic OS order).
- `walk_fifty_files_one_unreadable_gives_fifty_rows` — success criterion: 50 rows, exactly one with an error, exit 2.
- `walk_zero_byte_files_are_rows_not_skipped` — empty files appear as rows (size 0, entropy 0, empty-stream verdict per 0004), exit 0.
- `walk_unreadable_file_reports_error_row_and_continues` — `chmod 000` file: row with error, other files still scanned (POSIX, non-root).
- `walk_unreadable_directory_reports_error_row_and_continues` — `chmod 000` subdir: one error row naming the directory, siblings scanned, exit 2.
- `walk_permission_error_message_has_no_file_content` — error text contains the path and the OS message only; never bytes of file content (no secret/PII leakage).
- `walk_file_vanishes_between_listing_and_open` — file removed after listing (test seam): error row, no crash, exit 2.
- `walk_dangling_symlink_is_error_row_with_follow` — `--follow-symlinks`: dangling link yields an error row; no abort.
- `walk_dangling_symlink_skipped_without_follow` — default: symlinks are not followed and not scanned (pending A8: skipped row vs silent).
- `walk_symlink_to_file_not_followed_by_default` — link to a file is not scanned twice (target counted once).
- `walk_symlink_to_file_followed_with_flag` — with flag, the link target is scanned under the link's path.
- `walk_symlink_loop_terminates_with_follow` — `a/b -> ..` loop: completes within a 10 s timeout (visited set), each real file reported once.
- `walk_symlink_loop_reports_loop_once` — the loop edge yields one diagnostic on stderr, not on stdout.
- `walk_two_links_to_same_dir_scanned_once` — diamond: the visited set de-duplicates by (device, inode); target files appear once (pending A8: which path is kept).
- `walk_visited_set_windows_fallback_uses_canonical_path` — where inode is unavailable, loop detection falls back to canonical path (runs only on Windows; elsewhere exercised via the injectable identity function).
- `walk_special_files_fifo_not_opened` — FIFO in the tree is not opened (would block); skipped with diagnostic, scan finishes within timeout (pending A8).
- `walk_special_files_devices_and_proc_skipped` — `/dev/null` symlink target and a `/proc` file are not scanned as regular files (POSIX, pending A8).
- `walk_include_matches_basename` — `--include '*.bin'` selects `a/x.bin` and `x.bin` (pending A6).
- `walk_include_star_does_not_cross_slash_when_path_matching` — `*` stops at `/`, `**` crosses (pending A6).
- `walk_exclude_wins_over_include` — a file matching both is excluded.
- `walk_exclude_prunes_directory` — `--exclude 'node_modules'` does not descend (verified by an unreadable dir inside it producing no error row).
- `walk_multiple_include_exclude_flags_accumulate` — repeated flags are OR-ed within the kind.
- `walk_glob_character_classes_and_question_mark` — `?`, `[a-c]`, `[!a]` semantics; escaped `\*` literal.
- `walk_glob_case_sensitivity_documented` — case-sensitive on POSIX, same rule asserted on every platform (A6).
- `walk_glob_invalid_pattern_is_usage_error` — unterminated `[` gives exit 1, message on stderr, no scan.
- `walk_dotfiles_matched_by_star` — hidden files are not special-cased (documented).
- `walk_max_size_boundary_equal_is_scanned` — file of exactly N bytes with `--max-size N` is scanned.
- `walk_max_size_boundary_one_over_is_skipped` — N+1 bytes is skipped (A7).
- `walk_max_size_skipped_row_reports_status_and_size` — skipped file produces a row with status `skipped`, reason, real size; exit 0 (pending A7).
- `walk_max_size_zero_means_only_empty_files` — `--max-size 0`; and an invalid value (`-1`, `abc`, overflow > 2^64) is a usage error, exit 1.
- `walk_max_size_accepts_k_m_g_suffix_like_blocks` — suffixes follow the 0003 rulings (powers of 1024).
- `walk_max_size_applies_to_explicit_file_args` — explicit `-f big.bin` over the limit is also skipped (pending A7).
- `files_from_reads_newline_separated_paths` — 3 paths on stdin give 3 rows in input order (A9).
- `files_from_accepts_crlf_line_endings` — trailing `\r` stripped; paths never contain `\r`.
- `files_from_ignores_empty_and_whitespace_only_lines` — blank lines skipped; leading/trailing spaces inside a path are preserved (documented).
- `files_from_missing_final_newline` — last line without `\n` still read.
- `files_from_empty_input_yields_no_rows_exit_0` — empty stdin: no rows, exit 0, one stderr note.
- `files_from_rejects_embedded_nul_as_usage_error` — NUL in the stream: exit 1 (`-z` NUL mode is out of scope; documented).
- `files_from_names_with_newlines_unsupported_documented` — a path split across lines becomes two error rows; behaviour documented in `--help`, not a crash.
- `files_from_non_utf8_bytes_passed_through_to_open` — raw bytes in a name are opened byte-exact on POSIX.
- `files_from_relative_paths_resolve_against_cwd` — and are reported as given.
- `files_from_duplicate_paths_scanned_twice_in_order` — no silent de-duplication (pending A9).
- `files_from_directory_entry_is_error_row_or_expanded` — a directory line gets the same treatment as `-f dir` (pending A6).
- `files_from_file_path_variant` — `--files-from list.txt` reads from a file; missing list file is exit 1.
- `files_from_combined_with_f_is_usage_error` — `-f x --files-from -` exit 1 (A10; the four source options are mutually exclusive with 0001 rules).
- `files_from_stdin_with_dash_path_is_usage_error` — `entropy_calculator - --files-from -`: exit 1, message names both stdin consumers (A10).
- `exit_code_0_when_all_files_succeed` — success.
- `exit_code_2_when_any_file_fails` — one failure among many.
- `exit_code_2_when_all_files_fail` — still 2, not 1.
- `exit_code_1_on_usage_error` — unknown flag, `-R` without a directory, `--include` without `-R`/directory (pending A6), bad `--max-size`.
- `exit_code_1_single_missing_file_contract` — `-f missing.bin` keeps or changes the 0002 exit 1 (pending A2; tests the ruling).
- `exit_code_130_on_cancel_beats_2` — cancel during a walk with an earlier failed row: 130 (A2/A11).
- `diagnostics_go_to_stderr_stdout_has_only_rows` — every warning (loop, skipped special file, unreadable) is on stderr; stdout parses as the chosen format.
- `existing_single_file_and_blocks_modes_unchanged` — `-f file`, `--blocks`, `-r` outputs identical to 0004 goldens (regression).

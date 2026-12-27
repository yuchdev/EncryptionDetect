# 01.2.01 — Fix known CLI defects

**Story:** [/docs/roadmap/0001-stabilise/01.2-fix-known-cli-defects/README.md](/docs/roadmap/0001-stabilise/01.2-fix-known-cli-defects/README.md)

## Goal

As a user I want the `normal` and `linear` options to generate the
distribution their names promise, so that generated datasets are correct.

## Work

- In `main.cpp`, swap the branches so `normal` calls
  `generate_normal_distribution` and `linear` calls
  `generate_uniform_distribution`. Rename `linear` to `uniform` in help text
  and accept `linear` as a deprecated alias for one release.
- Chain the branches with `else if` so `normal` no longer falls into
  `usage_exit()`.
- `CommandLineParams::mean()` returns `_mean`, not `_help`.
- Remove the dead `argc == 2` fallback at the end of `main`, or make it the
  documented "bare filename" shortcut and test it.

## Success criteria

- `-r normal -s 1000000 -m 128 -d 20` produces entropy in the range expected
  for that distribution (roughly 5.9–6.1 bits).
- `-r uniform -s 1000000` produces entropy above 7.99.
- `-r normal` without `-s` reports the "sequence size required" error.

## Required tests

As-built: commit `bc1c222` already swapped the dispatch and added the `else if`
chain; these tests lock that in. Tests using randomness pass a fixed seed and
print it on failure. Tests run the CLI binary (or the parser/dispatch units) via
Boost.Test and `ctest`.

- `normal_distribution_entropy_in_range` — `-r normal -s 1000000 -m 128 -d 20`
  reports entropy within 5.9–6.1 bits (fixed seed).
- `uniform_distribution_entropy_above_threshold` — `-r uniform -s 1000000`
  reports entropy above 7.99 (fixed seed).
- `normal_branch_does_not_fall_into_usage` — `-r normal` with valid args exits 0
  and does not print usage.
- `linear_alias_matches_uniform` — `-r linear` is accepted as a deprecated alias
  and yields uniform-class entropy (> 7.99, fixed seed).
- `help_text_names_uniform` — help output mentions `uniform` rather than
  `linear` as the primary name.
- `normal_without_size_reports_error` — `-r normal` without `-s` fails with the
  "sequence size required" message and non-zero exit.
- `mean_accessor_returns_mean` — `CommandLineParams::mean()` returns the value
  given by `-m`, with `-h` both set and unset (distinguishes it from `_help`).
- `bare_filename_shortcut_behaviour` — single positional argument behaves as
  documented (or, if the fallback was removed, is rejected like any unknown
  usage); the test matches whichever the implementation chose.

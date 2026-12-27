# 06.4.01 — Documentation

**Story:** [/docs/roadmap/0006-packaging-and-release/06.4-documentation/README.md](/docs/roadmap/0006-packaging-and-release/06.4-documentation/README.md)

## Goal

As a new user I want to understand what the numbers mean and how
to use the tool in the common security scenarios.

## Work

- Rewrite README: install, three usage recipes (single file report, locate
  encrypted region, batch scan to JSON), interpretation guide for each
  statistic, limitations (cannot distinguish strong encryption from true
  randomness; compressed-then-encrypted looks encrypted; small samples are
  unreliable).
- `docs/output_schema.md` (from 05.2), `docs/statistics.md` with formulas
  and references (Shannon 1948; Miller 1955; Knuth TAOCP vol. 2 for the
  chi-square and serial tests; `ent` by John Walker).
- Doxygen comments on all public headers; optional `docs` target.

## Success criteria

- A reader can reproduce every README example on the committed fixtures.
- Each public symbol has a doc comment (checked by Doxygen warnings-as-errors
  in CI when the `docs` target is enabled).

## Required tests

Doc tests are ctest entries (CMake/script based, `python3` optional where noted and skipped with a log line
when absent, required in CI). Examples run only against committed fixtures (`tests/corpus/`, `tests/golden/`),
never `-r` (random) or the host. "A#" = ambiguity in `../status.md`.

Examples reproduce:

- `readme_recipe_single_file_report` — the README block for the single-file report (command + expected output,
  marked `<!-- example:single-file-report -->`) is executed with the built CLI on its corpus file; stdout equals the
  documented text (volatile fields excluded by the marker rules).
- `readme_recipe_locate_encrypted_region` — same for the `--blocks` recipe on a mixed fixture.
- `readme_recipe_batch_scan_json` — same for `-R ... --format json`; output also parses (`python` label).
- `readme_examples_all_marked_and_covered` — every fenced command block in README that starts with
  `entropy_calculator` has an example marker and a test; a new unmarked block fails.
- `readme_documents_every_cli_option` — each long option in `entropy_calculator -h` appears in the README.
- `readme_install_section_matches_consumer_example` — the `find_package`/`target_link_libraries` lines, the
  `add_subdirectory` and `FetchContent` snippets in the README equal the ones in `examples/consumer/` (A12);
  shared with 06.1.

Content:

- `readme_interprets_each_statistic` — README or `docs/statistics.md` has an interpretation entry for entropy,
  chi-square, p-value, mean, serial correlation, Monte-Carlo pi and for every `DataClass` verdict string.
- `readme_limitations_section_states_required_caveats` — the three caveats (strong encryption vs true randomness;
  compressed-then-encrypted; small samples) each appear under a Limitations heading.
- `statistics_doc_cites_references` — Shannon 1948, Miller 1955, Knuth TAOCP vol. 2, John Walker's `ent`.
- `statistics_doc_covers_every_schema_statistic` — each statistic key in the `docs/output_schema.md` key table has
  a formula/definition section in `docs/statistics.md`.
- `statistics_doc_thresholds_match_code` — numbers quoted for df (255), p-value cut-offs and classifier
  thresholds equal the constants exposed by `classifier.h`/`statistics.h` (test compiles a TU printing them and
  compares to the doc's values).
- `output_schema_doc_still_checked` — existing `schema_field_names_match_documented_list` and
  `schema_version_bump_rule_documented` stay green (no schema change in 0006).
- `doc_links_resolve` — every relative or `/docs/...`-rooted Markdown link in `README.md` and `docs/**/*.md` points
  to an existing file/anchor-less path (catches `docs/README.md` links to missing `m5_packaging_release.md`, A14).
- `changelog_has_line_per_0006_story` — CHANGELOG mentions 06.1, 06.2, 06.3 and 06.4.
- `claude_md_not_stale` — `CLAUDE.md` no longer says the version lives in a `VERSION` constant in `main.cpp`,
  and its Boost line matches the post-06.3 dependency set.

Doxygen (A12):

- `public_headers_documented_doxygen_clean` — Doxygen over `entropy/include/entropy/` with
  `WARN_IF_UNDOCUMENTED=YES WARN_AS_ERROR=YES` produces zero warnings; skipped (exit 77, `SKIP_RETURN_CODE`)
  when `doxygen` is not installed; CI installs it and runs it.
- `docs_target_is_optional` — with `ENTROPY_BUILD_DOCS=OFF` (default) no `docs` target exists and `all` is
  unchanged; with ON and Doxygen present `cmake --build --target docs` succeeds.
- `docs_target_not_installed_by_default` — install tree has no HTML output unless asked.

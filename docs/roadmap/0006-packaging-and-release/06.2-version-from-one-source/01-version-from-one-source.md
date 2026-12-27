# 06.2.01 — Version from one source

**Story:** [/docs/roadmap/0006-packaging-and-release/06.2-version-from-one-source/README.md](/docs/roadmap/0006-packaging-and-release/06.2-version-from-one-source/README.md)

## Goal

As a maintainer I want the version defined once.

## Work

- `project(entropy_calculator VERSION x.y.z)` in the top-level CMake file;
  `configure_file` generates `version.h` with the string and components.
- `--version` prints the version, build type, compiler and Boost version.
- Git tag on each release; CI builds release artifacts for the three
  platforms on tag push.

## Success criteria

- `--version` output equals the tag that produced the binary.

## Required tests

Boost.Test + ctest and CMake-script tests. The current expectations `out == "0.0.3\n"` in
`tests/src/test_report_cli.cpp:979` and `tests/src/test_blocks_cli.cpp:454` are changed deliberately: they
read the expected version from a compile definition (`ENTROPY_TEST_EXPECTED_VERSION`) fed from the CMake
project version, never from a literal. List them in `status.md` as deliberately changed. "A#" = ambiguity in
`../status.md`.

Single source:

- `version_header_components_compose_to_string` — generated header: MAJOR.MINOR.PATCH (+ optional pre-release
  suffix) rebuilds `ENTROPY_VERSION_STRING`; components are integers (A3).
- `version_header_equals_project_version` — header values equal `CMAKE_PROJECT_VERSION` of the build
  (compile definition from the same CMake variable).
- `version_header_standalone_compiles` — header-only TU, `-Wall -Wextra -Werror`, no other include needed.
- `no_hardcoded_version_literal_in_sources` — script scans `entropy/`, `entropy_calculator/`, `tests/src/`,
  `README.md`, `scripts/` for the old `0.0.3` and for a `VERSION = "` style constant; only the top-level
  `CMakeLists.txt` may carry a version literal.
- `generated_version_header_not_committed` — `git ls-files` has no generated `version.h` (skipped outside git).
- `package_version_matches_project_version` — installed `entropyConfigVersion.cmake` `PACKAGE_VERSION` equals it
  (shared with 06.1).
- `consumer_sees_library_version` — the 06.1 consumer prints `ENTROPY_VERSION_STRING` and it equals the
  `find_package` version (A3: header lives in the library).

CLI:

- `cli_version_first_line_equals_project_version` — `-v`/`--version`: exit 0, first stdout line is the bare version
  (A5), stderr empty.
- `cli_version_is_stable_for_scripts` — output has no banner, no ANSI, no progress; same with `--quiet` and when
  stdout is a pipe.
- `cli_build_info_reports_build_type_compiler_boost` — the build-info lines (A5) contain the CMake build type, the
  compiler id + version string of the build, and the Boost version string derived from `BOOST_VERSION`
  (`1.83.0` form); the Boost version is compared with the value CMake found.
- `cli_version_wins_over_other_options` — `-v` with `-f` / `--blocks` / `-r` keeps the 03 precedence (help/version
  win) and still exits 0.
- `cli_help_documents_version_flag` — `-h` lists the flag and its build-info companion.

Release process (script tests with injected arguments, runnable locally):

- `release_tag_check_accepts_matching_tag` — `-DTAG=v<version>` passes.
- `release_tag_check_rejects_mismatch_and_non_semver` — `v9.9.9`, `1.2` and an empty tag fail with a message
  naming both values.
- `release_changelog_heading_present` — with `-DENTROPY_RELEASE_CHECK=ON`, `CHANGELOG.md` has a
  `## <version>` heading and no `## Unreleased` entries; with it OFF the test is skipped (the default dev state).
- `release_workflow_triggers_on_version_tags` — doc-grep on `.github/workflows/release.yml`: trigger is
  `push: tags: ['v*']`, matrix has ubuntu, macos and windows, it runs the tag check and builds from the tag
  (A11).
- `release_binary_reports_tag_version` — CI-only (macOS/MSVC cannot be run locally): the release job runs the
  built `entropy_calculator -v` and compares the first line to the tag minus `v`; locally the same script runs
  against the Linux build.

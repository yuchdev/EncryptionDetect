# 01.5.01 — Continuous integration

**Story:** [/docs/roadmap/0001-stabilise/01.5-continuous-integration/README.md](/docs/roadmap/0001-stabilise/01.5-continuous-integration/README.md)

## Goal

As a maintainer I want every push built and tested on all three
platforms.

## Work

- Extend the existing pipeline (see commit `0ec911b Pipeline`) or add a
  GitHub Actions matrix: ubuntu-latest (GCC, Clang), macos-latest (Clang),
  windows-latest (MSVC).
- Run `ctest` in each job. Cache Boost.

## Success criteria

- Badge in README reflects the build state of `master`.
- A PR cannot merge with a red build.

## Required tests

For this task the required test is the CI matrix itself plus a README check.

- `ci_matrix_job_green_on_all_platforms` — the workflow runs build + `ctest
  --output-on-failure` on ubuntu-latest (GCC, Clang), macos-latest (Clang),
  windows-latest (MSVC) and every job passes on `master`; Boost is cached.
- `ci_job_fails_on_failing_test` — a throwaway branch/PR with a failing test
  turns the job red (one-off verification, recorded in the PR).
- `readme_badge_present_and_targets_master` — README contains a workflow status
  badge whose URL references this repository and `branch=master`; the badge
  renders "passing" after the green run.
- `branch_protection_requires_ci` — repository settings require the matrix jobs
  as status checks before merge (manual check, recorded in status.md).

# 0001 — Stabilise — Status

## Current status

| Story | Title | Status |
|-------|-------|--------|
| 01.1 | Add a test target | Done |
| 01.2 | Fix known CLI defects | Done |
| 01.3 | Fix library defects and header hygiene | Done |
| 01.4 | Replace deprecated `boost::progress_display` | Done |
| 01.5 | Continuous integration | Done (CI run pending first push) |

## Notes & decisions

- Gap (01.1–01.5): every task spec had an empty `## Required tests`; named Boost.Test tests (and CI checks for 01.5) are now listed, derived only from Work and Success criteria.
- As-built: commit `bc1c222` landed the dispatch swap, `else if` chain and `<cassert>` in `shannon_entropy.h`; still open are `std::locale::global` in the checker ctor, the `eof()`-before-`read()` loop, `std::move` on returned locals, callback overload deletion, `progress.h` `ConsoleProgress`, `tests/` dir and CI.
- Decision: Boost.Test is the framework (01.1); randomised tests use a fixed seed printed on failure.
- 01.1 proves failure detection via a `WILL_FAIL` sentinel test plus a documented manual check.
- 01.5's required test is the CI matrix job plus the README badge check.
- Ratified 2026-11-10: 01.2 normal-distribution test asserts the measured/theoretical entropy after confirming generator semantics (the 5.9–6.1 range in the spec is not authoritative).
- Ratified 2026-11-10: 01.4 suppresses progress when `stderr` is not a TTY (or `--quiet`), not when `stdout` is not.
- Ratified 2026-11-10: 01.5 targets `master` for CI trigger and badge.
- 01.1 delivered with header-only Boost.Test (`boost/test/included`), since no `unit_test_framework` library ships in the local Boost installs. Full-tree `cmake --build` is red until 01.2/01.4: GCC 11 redeclaration error at `random_distributions.cpp:24`, and no `boost/progress.hpp` on Boost ≥ 1.72.
- 01.2 as-built: `generate_normal_distribution` was wrong versus its byte-unit meaning (`-m`/`-d` in bytes): it scaled samples by `* 255`, overflowing `uint8_t` (UB). Fixed to round and clamp to 0..255; `-m 128 -d 20` now yields ~6.37 bits (theory 6.3715), asserted against the theoretical discretised-normal entropy. The normal generator uses a default-seeded engine (deterministic), so no seed parameter was added; `uniform` uses `std::random_device` but is ~7.9998 bits at 1e6 samples, so the > 7.99 threshold is not flaky.
- 01.2 as-built: no bare-filename shortcut; the dead `argc == 2` fallback was removed and stray positional arguments are now rejected explicitly (they were silently ignored). `-r normal` without `-s` now exits non-zero with "Sequence size required"; general exceptions exit `EXIT_FAILURE`. `linear` is a deprecated alias of `uniform` (warns on stderr). Also fixed to unblock the build: missing `<cstddef>` in `random_distributions.h` (the GCC 11 error at line 24) and `uint8_codecvt.h` was never included (link error), now included in `shannon_entropy.cpp`. Full tree builds on Boost 1.71; `progress.hpp` removal remains 01.4.
- 01.5 as-built: `.github/workflows/ci.yml` (push/PR on `master`) runs ubuntu GCC, ubuntu Clang (libc++), macOS Clang and Windows MSVC jobs plus a Linux ASan+UBSan job (milestone gate). Boost 1.83.0 is built from the checksum-verified source archive (`.github/scripts/build_boost.sh`, static, program_options/filesystem/system) and cached with `actions/cache`; building it ourselves is needed because Clang+libc++ cannot reuse libstdc++-built Boost libraries. Warnings-as-errors flags go into `CMAKE_CXX_FLAGS_RELEASE`/`_DEBUG` because `CMakeLists.txt` overwrites `CMAKE_CXX_FLAGS` on Clang/MSVC. Enabling `-Werror` exposed `-Wpessimizing-move` in `random_distributions.cpp` (fixed). Locally verified on GCC only (Boost 1.71 and 1.83, ASan+UBSan); Clang/libc++, macOS and MSVC are verified only by the first CI run.
- Manual step (maintainer): branch protection requiring the CI checks (`build (ubuntu-gcc)`, `build (ubuntu-clang)`, `build (macos-clang)`, `build (windows-msvc)`, `sanitizers (ubuntu-gcc, ASan+UBSan)`) before merge is a repository setting, not configured by code; record the result here (`branch_protection_requires_ci`). The `ci_job_fails_on_failing_test` check and the badge rendering "passing" are also pending the first push.

Back to: [/docs/roadmap/0001-stabilise/plan.md](/docs/roadmap/0001-stabilise/plan.md)

# 0006 — Packaging and release — Status

## Current status

| Story | Title | Status |
|-------|-------|--------|
| 06.1 | Installable CMake package | Not started |
| 06.2 | Version from one source | Not started |
| 06.3 | Compiler baseline and modern standard library | Not started |
| 06.4 | Documentation | Not started |

## Phase R audit (HEAD 9e02008) — handoff

As-built: no `install()`/export/config files, no `examples/`, no generated version header, no explicit C++
standard on `entropy`/`entropy_calculator` (compiler default; only tests/bench set 17), version is
`constexpr VERSION = "0.0.3"` in `main.cpp:44` and the literal `"0.0.3\n"` is asserted in
`test_report_cli.cpp:979` and `test_blocks_cli.cpp:454`. Already done: library is Boost-free (02.2), header
no-Boost test exists, `FileSystem` seam in `batch_fs.h` isolates Boost.Filesystem (single use: `batch_fs.cpp`),
`docs/output_schema.md` exists. Missing: `docs/statistics.md`, Doxyfile, README install section, `release.yml`,
`install_and_consume` CI job. The flat roadmap files named in the brief (`dev_roadmap.md`, `m5_*.md`) are not in
the repository although `docs/README.md` links `m5_packaging_release.md`.

Ambiguities (recommended default in bold):

- A1 Export names: **package `entropy`, target `entropy::entropy`, file set `entropyTargets.cmake`, dest
  `lib/cmake/entropy` via GNUInstallDirs; build-tree alias `entropy::entropy`; CLI installed to `bin/`, not exported.**
- A2 Static vs shared: **static only, no SOVERSION, no export macros; `BUILD_SHARED_LIBS` unsupported (documented).**
  Note libc++/libstdc++ mismatch between producer and consumer is documented, not detected.
- A3 Version source: **`project(entropy_calculator VERSION x.y.z)` -> generated `entropy/version.h` in the library
  (installed; `ENTROPY_VERSION_{MAJOR,MINOR,PATCH,STRING}`), CLI includes it; `SameMajorVersion` compat
  (0.x: `SameMinorVersion`).**
- A4 Release number: **0.1.0** (first packaged release; 1.0 only after a consumer exists and deprecated
  `interrupt()`/`set_callback` are decided). User ruling needed.
- A5 `-v` output: spec wants build type/compiler/Boost in `--version`, but tests and scripts expect the bare version.
  **Keep line 1 = bare version; add the extra lines under a new `--build-info` flag (or after line 1 only when
  stdout is a TTY not recommended).** Ruling needed.
- A6 Baseline: **C++17 via `target_compile_features(entropy PUBLIC cxx_std_17)`, extensions off, no global
  standard; not 20.** Minimums: GCC 9, Clang 9 (libc++ 9), AppleClang with deployment target 10.15, MSVC 2019.
  CMake minimum stays 3.12.
- A7 Modern stdlib scope: **only `boost::filesystem` -> `std::filesystem` (swap `make_boost_file_system`, rename)
  and delete `uint8_codecvt.h`; no other modernisation, no `std::span`/C++20, no churn in tests.**
- A8 Boost: **drop Filesystem and System entirely; keep Program_options in the CLI; move `find_package(Boost)`
  and `BOOST_ROOT` handling out of the top level into CLI/tests; add `ENTROPY_BUILD_CLI` (default ON).** Replacing
  Program_options is out of scope. Also stop the top level clobbering `CMAKE_CXX_FLAGS` (breaks `add_subdirectory`).
- A9 Threads: spec says "std library and Threads", but the library uses no threads. **Library links nothing;
  Threads stays CLI-only.**
- A10 Installed headers: **all of `entropy/include/entropy/` except `uint8_codecvt.h` (ODR hazard, unused, deleted
  in 06.3); an explicit exclusion list is enforced by a test.**
- A11 Release automation: **in scope as `.github/workflows/release.yml` (tag `v*`, three platforms, tag/version
  check, tar.gz/zip artifacts attached as a draft; no signing, no package-manager publishing).** Not verifiable locally.
- A12 Docs scope: **README rewrite, new `docs/statistics.md`, Doxygen `ENTROPY_BUILD_DOCS` option (OFF) over library
  headers only, warnings-as-errors in one Linux CI job; no hosted site.** README examples checked via marked blocks.
- A13 Platforms: Windows/macOS cannot be verified locally. **Accept: Linux/GCC (+Clang if present) locally, the
  rest by first CI run, recorded as "CI-verified only" like 01.5.**
- A14 Housekeeping: **create a stub or fix the `docs/README.md` links to the missing flat-roadmap files; decide
  deprecated-forward removal separately.** Ruling needed on whether flat roadmap docs should be restored.

Required tests were filled in all four task specs on this audit.

Back to: [/docs/roadmap/0006-packaging-and-release/plan.md](/docs/roadmap/0006-packaging-and-release/plan.md)

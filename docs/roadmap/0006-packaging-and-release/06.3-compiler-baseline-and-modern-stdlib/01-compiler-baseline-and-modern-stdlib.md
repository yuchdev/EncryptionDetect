# 06.3.01 — Compiler baseline and modern standard library

**Story:** [/docs/roadmap/0006-packaging-and-release/06.3-compiler-baseline-and-modern-stdlib/README.md](/docs/roadmap/0006-packaging-and-release/06.3-compiler-baseline-and-modern-stdlib/README.md)

## Goal

As a maintainer I want to drop Boost from the library entirely.

## Work

- Raise minimum to C++17; replace `boost::filesystem` with
  `std::filesystem` in the library and CLI.
- Keep Boost.ProgramOptions in the CLI (it earns its keep) or replace with a
  small vendored parser; decide based on the Windows static-link experience
  gathered in 0001.
- Remove `uint8_codecvt.h` once no code path reads `basic_ifstream<uint8_t>`.

## Success criteria

- Library target has zero link dependencies beyond the standard library and
  Threads.
- All tests pass on the three platforms.

## Required tests

Boost.Test + ctest and CMake-script tests. "A#" = ambiguity in `../status.md`. Tests that today assume
`make_boost_file_system()` or `uint8_codecvt.h` change deliberately (listed in `status.md`); all other tests
and every golden stay byte-identical (the 05.1 batch/walker suite is the behaviour oracle for the filesystem swap).

Standard baseline (A6):

- `library_target_requires_cxx17` — exported/build `entropy` target has `cxx_std_17` in
  `INTERFACE_COMPILE_FEATURES`; no global `CMAKE_CXX_STANDARD` is set by the project.
- `cxx_extensions_off_for_project_targets` — `CXX_EXTENSIONS` is OFF on library and CLI (portable `-std=c++17`).
- `public_headers_compile_as_pedantic_cxx17` — every public header, alone, `-std=c++17 -pedantic-errors`
  (GCC/Clang); the strict header objects set `CXX_STANDARD 17` explicitly instead of the compiler default.
- `no_cxx20_in_public_headers` — the same headers fail nothing under `-std=c++17` and a grep finds no
  `<concepts>`, `<span>`, `<bit>`, `std::format`, `<ranges>`, `consteval`.
- `compiler_baseline_documented` — README names minimum GCC/Clang/MSVC versions and CMake version
  (the "CMake 3.0+" text is stale); the numbers equal those in the CMake configure-time guard.
- `cmake_minimum_documented_matches_cmakelists` — README minimum equals `cmake_minimum_required`.

Boost removal from the library (A8, A9):

- `library_target_has_no_link_dependencies` — `LINK_LIBRARIES`/`INTERFACE_LINK_LIBRARIES` of `entropy` empty
  (A9: no `Threads` either unless a ruling adds it), no Boost include directories.
- `library_configures_and_builds_without_boost` — configure with `ENTROPY_BUILD_CLI=OFF ENTROPY_BUILD_TESTS=OFF`
  and Boost discovery disabled; `cmake --build --target entropy` succeeds (top-level `find_package(Boost)` must
  not run unconditionally).
- `public_headers_have_no_boost_include` — existing `checker_public_header_has_no_boost_include` is kept and
  extended to all installed headers.
- `library_sources_have_no_boost_or_locale_global` — no `boost`, `std::locale::global`, `basic_ifstream<` in
  `entropy/`.

Filesystem swap in the CLI (A7):

- `cli_has_no_boost_filesystem_reference` — no `boost/filesystem`, `boost::filesystem`, `boost::system` in
  `entropy_calculator/` or `tests/`; no `filesystem`/`system` component in any `find_package(Boost ...)`; the
  CLI link line (`link.txt`/`--verbose`) names no `boost_filesystem` or `boost_system`.
- `ci_boost_build_drops_filesystem_component` — `.github/scripts/build_boost.sh` builds only the components still
  needed (`program_options`) and `ci.yml` cache key text changed (doc-grep).
- `std_fs_regular_file_size_and_kind` — `FileSystem` seam on the std implementation: regular file, empty file,
  directory, missing path report as before.
- `std_fs_symlink_not_followed_by_default` — symlink to file/dir is reported as a symlink, not resolved (POSIX).
- `std_fs_dangling_symlink_reports_error_text` — error out-param non-empty, empty on success.
- `std_fs_directory_listing_is_bytewise_sorted_input_independent` — walker order equals the 05.1 order regardless
  of `directory_iterator` order (shuffle through the injected seam).
- `std_fs_loop_detection_uses_same_key_as_before` — symlink loop and duplicate-hardlink cases equal the 05.1
  expected rows.
- `std_fs_non_utf8_name_round_trips` — POSIX only: a name with bytes 0xFF/0xC0 is listed, scanned and emitted with
  the same `path_b64` as the 05.2 golden.
- `std_fs_unicode_and_long_path_windows` — Windows only (CI): non-ASCII name and a >260-char path; skipped
  elsewhere, logged.
- `batch_suite_unchanged_after_fs_swap` — the 05.1/05.2/05.3/05.4 CLI tests all pass with no edits to goldens
  (meta: `git diff --stat tests/golden` empty for the story commit; checked by the verifier, not by ctest).

Dead-code removal:

- `uint8_codecvt_header_removed` — `entropy/include/entropy/uint8_codecvt.h` and its `header_uint8_codecvt_standalone`
  test are gone, not listed in any CMake file or install list; the 01.x ODR-hazard note in `CLAUDE.md` is removed.
- `no_basic_ifstream_uint8` — grep for `basic_ifstream<uint8_t>` / `char_traits<uint8_t>` over `entropy*/` and
  `tests/` is empty.
- `deprecated_api_marked_deprecated` — existing test kept (A14: whether `interrupt()`/`set_callback` forwards
  go before 1.0 is a ruling, not decided here).

Platforms: Linux GCC verified locally; Clang/libc++ (needs libc++ with `<filesystem>`), macOS (deployment target
>= 10.15 for `std::filesystem`) and MSVC by CI only (A13).

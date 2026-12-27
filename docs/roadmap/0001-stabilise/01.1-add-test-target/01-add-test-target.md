# 01.1.01 — Add a test target

**Story:** [/docs/roadmap/0001-stabilise/01.1-add-test-target/README.md](/docs/roadmap/0001-stabilise/01.1-add-test-target/README.md)

## Goal

As a developer I want a `ctest`-driven unit-test target so that
every later change can be verified automatically.

## Work

- Add `tests/` directory with its own `CMakeLists.txt`, wired from the
  top-level file behind `option(ENTROPY_BUILD_TESTS "Build tests" ON)`.
- Use Boost.Test (already mentioned in README) or a header-only framework
  vendored into `tests/third_party/`. Decision: prefer Boost.Test since Boost is
  already required; fall back to a vendored header-only framework only if
  static Boost.Test linking proves fragile on Windows.
- Register tests with `add_test` so `ctest` runs them.
- Add a `tests/fixtures/` directory for small deterministic binary inputs
  generated at configure time or committed as files under 64 KiB.

## Success criteria

- `cmake --build . && ctest --output-on-failure` passes on macOS, Linux, Windows.
- A deliberately failing assertion makes `ctest` return non-zero.

## Required tests

Framework: Boost.Test (decided above), registered through `add_test`.
Any test using randomness takes a fixed seed and prints it on failure.

- `ctest_discovers_registered_tests` — after a build with
  `ENTROPY_BUILD_TESTS=ON`, `ctest -N` lists at least one test.
- `tests_not_built_when_option_off` — configuring with
  `-DENTROPY_BUILD_TESTS=OFF` produces no test targets and `ctest -N` lists none.
- `fixtures_present_and_small` — every file under `tests/fixtures/` exists and is
  under 64 KiB (or is generated at configure time and exists after configure).
- `fixtures_are_deterministic` — two reads of each fixture (or two configure
  runs for generated ones) yield identical bytes; any seed used is fixed and
  printed on failure.
- `ctest_fails_on_failing_assertion` — a deliberately failing
  `BOOST_CHECK` test (`deliberate_failure_sentinel`), registered with
  `WILL_FAIL TRUE` and excluded from the default green set only through that
  property, so `ctest` stays green while proving a failed assertion is
  detected. Check procedure (manual, run once and on framework changes): remove
  `WILL_FAIL`, run `ctest --output-on-failure`, confirm non-zero exit code and
  the assertion message, then restore `WILL_FAIL`.
- Cross-platform pass of `cmake --build . && ctest --output-on-failure` on
  Linux, macOS, Windows is verified by the 01.5 CI matrix, not duplicated here.

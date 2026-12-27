// Story 01.4: ConsoleProgress tests.
//
// Type: unit (fake clock / stream / TTY predicate, no sleeps, no randomness)
// plus one process-level check and a build-time source grep (cmake script).
// On failure first check: entropy_calculator/include/entropy_calculator/progress.h,
// then the wiring in main.cpp.
//
// Note on test names: the spec's `progress_suppressed_when_stdout_not_tty` is
// implemented against *stderr* per the ratified decision in status.md
// (progress is suppressed when stderr is not a TTY).

#include <boost/test/unit_test.hpp>

#include <entropy_calculator/command_line_parser.h>
#include <entropy_calculator/progress.h>

#include <chrono>
#include <cstdio>
#include <sstream>
#include <string>
#include <vector>

#if defined(_WIN32)
#define ENTROPY_POPEN2 _popen
#define ENTROPY_PCLOSE2 _pclose
#define ENTROPY_NULL_DEV "NUL"
#else
#define ENTROPY_POPEN2 popen
#define ENTROPY_PCLOSE2 pclose
#define ENTROPY_NULL_DEV "/dev/null"
#endif

namespace {

using entropy::ConsoleProgress;

/// Manually advanced clock.
struct FakeClock {
    ConsoleProgress::time_point t{};
    void advance(std::chrono::milliseconds d) { t += d; }
};

ConsoleProgress::Options make_options(FakeClock& clock, bool tty, bool quiet = false)
{
    ConsoleProgress::Options o;
    o.quiet = quiet;
    o.is_tty = [tty] { return tty; };
    o.now = [&clock] { return clock.t; };
    return o;
}

std::size_t count_of(const std::string& s, const std::string& needle)
{
    std::size_t n = 0;
    for (auto p = s.find(needle); p != std::string::npos; p = s.find(needle, p + 1)) ++n;
    return n;
}

} // namespace

BOOST_AUTO_TEST_CASE(console_progress_writes_to_stderr_only)
{
    // The class writes only to the stream it is given; with a TTY-simulated run
    // and the "stderr" stream a stringstream, a separate "stdout" stream stays empty.
    std::ostringstream fake_stdout, fake_stderr;
    FakeClock clock;
    ConsoleProgress p(1000, fake_stderr, make_options(clock, true));
    for (std::uintmax_t i = 0; i <= 1000; ++i) {
        clock.advance(std::chrono::milliseconds(100));
        p.update(i);
    }
    p.finish();
    BOOST_CHECK(fake_stdout.str().empty());
    BOOST_CHECK(!fake_stderr.str().empty());

    // Real process: stdout of an actual run must not contain progress text,
    // whatever stderr is (here discarded).
    const std::string exe = ENTROPY_CALCULATOR_EXE;
    const std::string cmd = "\"" + exe + "\" -f \"" + ENTROPY_FIXTURES_DIR "/plain_text.txt\" 2>" ENTROPY_NULL_DEV;
    FILE* pipe = ENTROPY_POPEN2(cmd.c_str(), "r");
    BOOST_REQUIRE(pipe != nullptr);
    std::string out;
    char buf[256];
    while (std::fgets(buf, sizeof buf, pipe)) out += buf;
    ENTROPY_PCLOSE2(pipe);
    BOOST_CHECK_MESSAGE(out.find("Progress:") == std::string::npos, out);
    BOOST_CHECK_MESSAGE(out.find('\r') == std::string::npos, out);
    BOOST_CHECK_MESSAGE(out.find("Entropy:") != std::string::npos, out);
}

BOOST_AUTO_TEST_CASE(console_progress_throttles_to_100ms)
{
    std::ostringstream err;
    FakeClock clock;
    ConsoleProgress p(1000000, err, make_options(clock, true));
    // 10000 rapid updates, clock advances 0.005 ms-equivalents: never reaches 100 ms.
    for (std::uintmax_t i = 1; i <= 10000; ++i) {
        p.update(i * 50);          // up to 50% so no forced 100% emission
    }
    BOOST_CHECK_EQUAL(count_of(err.str(), "Progress:"), 1u);

    // Boundary: just under the interval -> still suppressed; at interval -> emits.
    clock.advance(std::chrono::milliseconds(99));
    p.update(600000);
    BOOST_CHECK_EQUAL(count_of(err.str(), "Progress:"), 1u);
    clock.advance(std::chrono::milliseconds(1));
    p.update(600000);
    BOOST_CHECK_EQUAL(count_of(err.str(), "Progress:"), 2u);
}

BOOST_AUTO_TEST_CASE(console_progress_reports_percentage)
{
    std::ostringstream err;
    FakeClock clock;
    ConsoleProgress p(200, err, make_options(clock, true));
    for (std::uintmax_t i = 0; i <= 200; ++i) {
        clock.advance(std::chrono::milliseconds(100));
        p.update(i);
    }
    p.finish();
    p.finish(); // idempotent
    const std::string s = err.str();
    BOOST_CHECK_MESSAGE(s.find("Progress: 50%") != std::string::npos, s);
    const std::string tail = "Progress: 100%\n";
    BOOST_REQUIRE(s.size() >= tail.size());
    BOOST_CHECK_MESSAGE(s.compare(s.size() - tail.size(), tail.size(), tail) == 0, s);
    BOOST_CHECK_EQUAL(count_of(s, "100%"), 1u);

    // Edge: total of zero is disabled (no divide by zero).
    std::ostringstream err0;
    ConsoleProgress p0(0, err0, make_options(clock, true));
    p0.update(0);
    p0.finish();
    BOOST_CHECK(err0.str().empty());
}

BOOST_AUTO_TEST_CASE(progress_suppressed_when_stdout_not_tty)
{
    // Per the ratified decision the predicate is for stderr (the progress stream).
    std::ostringstream err;
    FakeClock clock;
    ConsoleProgress p(100, err, make_options(clock, /*tty=*/false));
    BOOST_CHECK(!p.enabled());
    for (std::uintmax_t i = 0; i <= 100; ++i) {
        clock.advance(std::chrono::milliseconds(100));
        p.update(i);
    }
    p.finish();
    BOOST_CHECK(err.str().empty());

    // Real process: stderr redirected to a pipe (not a TTY) -> no progress.
    const std::string cmd = std::string("\"") + ENTROPY_CALCULATOR_EXE + "\" -f \"" +
        ENTROPY_FIXTURES_DIR "/plain_text.txt\" 2>&1";
    FILE* pipe = ENTROPY_POPEN2(cmd.c_str(), "r");
    BOOST_REQUIRE(pipe != nullptr);
    std::string out;
    char buf[256];
    while (std::fgets(buf, sizeof buf, pipe)) out += buf;
    ENTROPY_PCLOSE2(pipe);
    BOOST_CHECK_MESSAGE(out.find("Progress:") == std::string::npos, out);
}

BOOST_AUTO_TEST_CASE(progress_suppressed_with_quiet_flag)
{
    std::ostringstream err;
    FakeClock clock;
    ConsoleProgress p(100, err, make_options(clock, /*tty=*/true, /*quiet=*/true));
    BOOST_CHECK(!p.enabled());
    for (std::uintmax_t i = 0; i <= 100; ++i) {
        clock.advance(std::chrono::milliseconds(100));
        p.update(i);
    }
    p.finish();
    BOOST_CHECK(err.str().empty());

    // Control: same run without quiet emits.
    std::ostringstream err2;
    ConsoleProgress p2(100, err2, make_options(clock, true, false));
    p2.update(100);
    BOOST_CHECK(!err2.str().empty());

    // Parser: -q / --quiet set the flag and combine with every mode.
    auto parse = [](std::vector<std::string> args) {
        args.insert(args.begin(), "prog");
        std::vector<char*> argv;
        for (auto& a : args) argv.push_back(&a[0]);
        entropy::CommandLineParams cp;
        cp.read_params(static_cast<int>(argv.size()), argv.data());
        return cp;
    };
    BOOST_CHECK(!parse({"-f", "x"}).is_quiet());
    BOOST_CHECK(parse({"-q", "-f", "x"}).is_quiet());
    BOOST_CHECK(parse({"--quiet", "-f", "x"}).is_quiet());
    BOOST_CHECK(parse({"-q", "-r", "normal", "-s", "10"}).is_quiet());
    BOOST_CHECK(parse({"-q", "-h"}).is_quiet());
    BOOST_CHECK_NO_THROW(parse({"-q", "-v"}));
}

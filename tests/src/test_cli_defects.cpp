// Story 01.2: CLI defect tests. Run the built entropy_calculator binary
// (path injected as ENTROPY_CALCULATOR_EXE) and the command-line parser.
//
// Type: integration (process) + unit (parser).
// Randomness: `normal` uses a default-seeded (deterministic) engine; `uniform`
// uses std::random_device, but with 1e6 samples the entropy is ~7.9998, so the
// > 7.99 threshold is not flaky. Full CLI output is printed on failure.
// On failure first check: the CLI output printed in the message, then main.cpp
// dispatch / command_line_parser.cpp.

#include <boost/test/unit_test.hpp>

#include <entropy_calculator/command_line_parser.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <io.h>
#define ENTROPY_POPEN _popen
#define ENTROPY_PCLOSE _pclose
#else
#include <sys/wait.h>
#define ENTROPY_POPEN popen
#define ENTROPY_PCLOSE pclose
#endif

namespace {

struct CliResult {
    int exit_code = -1;
    std::string output; ///< stdout and stderr combined
};

/// Run the CLI with the given (already shell-safe) arguments.
CliResult run_cli(const std::string& args)
{
    CliResult r;
    const std::string cmd = std::string("\"") + ENTROPY_CALCULATOR_EXE + "\" " + args + " 2>&1";
    FILE* pipe = ENTROPY_POPEN(cmd.c_str(), "r");
    BOOST_REQUIRE_MESSAGE(pipe != nullptr, "cannot start: " << cmd);
    char buf[512];
    while (std::fgets(buf, sizeof buf, pipe)) r.output += buf;
    const int status = ENTROPY_PCLOSE(pipe);
#if defined(_WIN32)
    r.exit_code = status;
#else
    r.exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
    return r;
}

/// Extract the value printed on the "Entropy:" line of the report; -1 if absent.
double parse_entropy(const std::string& out)
{
    const std::string key = "Entropy:";
    const auto pos = out.find(key);
    if (pos == std::string::npos) return -1.0;
    return std::strtod(out.c_str() + pos + key.size(), nullptr);
}

/// Theoretical entropy (bits) of N(mean, sd) rounded and clamped to 0..255.
double theoretical_normal_entropy(double mean, double sd)
{
    auto cdf = [&](double x) { return 0.5 * std::erfc(-(x - mean) / (sd * std::sqrt(2.0))); };
    double h = 0.0;
    for (int k = 0; k < 256; ++k) {
        const double lo = (k == 0) ? -INFINITY : k - 0.5;
        const double hi = (k == 255) ? INFINITY : k + 0.5;
        const double p = cdf(hi) - cdf(lo);
        if (p > 0.0) h -= p * std::log2(p);
    }
    return h;
}

/// Parse with a fresh parser from an argument list.
entropy::CommandLineParams parse(std::vector<std::string> args)
{
    args.insert(args.begin(), "prog");
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(&a[0]);
    entropy::CommandLineParams p;
    p.read_params(static_cast<int>(argv.size()), argv.data());
    return p;
}

} // namespace

BOOST_AUTO_TEST_CASE(normal_distribution_entropy_in_range)
{
    // Generator semantics: -m/-d are in byte units (samples rounded, clamped
    // to 0..255). For N(128, 20) the theoretical entropy is ~6.37 bits, so the
    // spec's rough 5.9-6.1 range is not authoritative; assert against theory.
    const auto r = run_cli("-r normal -s 1000000 -m 128 -d 20");
    const double expected = theoretical_normal_entropy(128.0, 20.0);
    const double got = parse_entropy(r.output);
    BOOST_CHECK_MESSAGE(r.exit_code == 0, "exit=" << r.exit_code << "\n" << r.output);
    BOOST_CHECK_MESSAGE(std::fabs(got - expected) < 0.01,
        "measured=" << got << " theoretical=" << expected << " (deterministic default seed)\n" << r.output);
    BOOST_CHECK_MESSAGE(expected > 6.3 && expected < 6.4, "theoretical=" << expected);
}

BOOST_AUTO_TEST_CASE(uniform_distribution_entropy_above_threshold)
{
    const auto r = run_cli("-r uniform -s 1000000");
    BOOST_CHECK_MESSAGE(r.exit_code == 0, "exit=" << r.exit_code << "\n" << r.output);
    BOOST_CHECK_MESSAGE(parse_entropy(r.output) > 7.99, "output:\n" << r.output);
}

BOOST_AUTO_TEST_CASE(normal_branch_does_not_fall_into_usage)
{
    const auto r = run_cli("-r normal -s 1000 -m 128 -d 20");
    BOOST_CHECK_MESSAGE(r.exit_code == 0, "exit=" << r.exit_code << "\n" << r.output);
    BOOST_CHECK_MESSAGE(r.output.find("Shannon-entropy utility console") == std::string::npos,
        "usage printed:\n" << r.output);
    BOOST_CHECK_MESSAGE(r.output.find("Entropy:") != std::string::npos, r.output);
}

BOOST_AUTO_TEST_CASE(linear_alias_matches_uniform)
{
    const auto r = run_cli("-r linear -s 1000000");
    BOOST_CHECK_MESSAGE(r.exit_code == 0, "exit=" << r.exit_code << "\n" << r.output);
    BOOST_CHECK_MESSAGE(parse_entropy(r.output) > 7.99, "output:\n" << r.output);
    BOOST_CHECK_MESSAGE(r.output.find("deprecated") != std::string::npos, r.output);
}

BOOST_AUTO_TEST_CASE(help_text_names_uniform)
{
    const auto r = run_cli("-h");
    BOOST_CHECK_MESSAGE(r.exit_code == 0, r.output);
    BOOST_CHECK_MESSAGE(r.output.find("[uniform|normal]") != std::string::npos, r.output);
    BOOST_CHECK_MESSAGE(r.output.find("[linear|normal]") == std::string::npos, r.output);
}

BOOST_AUTO_TEST_CASE(normal_without_size_reports_error)
{
    const auto r = run_cli("-r normal");
    BOOST_CHECK_MESSAGE(r.exit_code != 0, "exit=" << r.exit_code << "\n" << r.output);
    BOOST_CHECK_MESSAGE(r.output.find("equence size required") != std::string::npos, r.output);
}

BOOST_AUTO_TEST_CASE(normal_invalid_std_dev_reports_error)
{
    // Invalid input: std-dev must be > 0 (and mean finite); clear error, non-zero exit, no entropy line.
    for (const char* args : {"-r normal -s 1000 -m 128 -d 0", "-r normal -s 1000 -m nan -d 5",
                             "-r normal -s 1000 -m 128 -d inf"}) {
        const auto r = run_cli(args);
        BOOST_CHECK_MESSAGE(r.exit_code != 0, args << " exit=" << r.exit_code << "\n" << r.output);
        BOOST_CHECK_MESSAGE(r.output.find("std-dev") != std::string::npos, r.output);
        BOOST_CHECK_MESSAGE(r.output.find("Entropy:") == std::string::npos, r.output);
    }
}

BOOST_AUTO_TEST_CASE(cli_never_prints_negative_zero_for_constant_and_empty_file)
{
    // Edge: zero-entropy inputs must print "Entropy:     0.000000", never "-0" (04.6: report layout).
    const auto dir = std::filesystem::temp_directory_path();
    for (const std::size_t n : {std::size_t{0}, std::size_t{3000}}) {
        const auto path = dir / ("entropy_cli_zero_" + std::to_string(n) + ".bin");
        {
            std::ofstream out(path, std::ios::binary | std::ios::trunc);
            const std::string data(n, 'A');
            out.write(data.data(), static_cast<std::streamsize>(data.size()));
        }
        const auto r = run_cli("-q -f \"" + path.string() + "\"");
        std::error_code ec;
        std::filesystem::remove(path, ec);
        BOOST_CHECK_MESSAGE(r.exit_code == 0, "exit=" << r.exit_code << "\n" << r.output);
        BOOST_CHECK_MESSAGE(r.output.find("Entropy:     0.000000 bits/byte\n") != std::string::npos, r.output);
        BOOST_CHECK_MESSAGE(r.output.find("-0") == std::string::npos, r.output);
    }
}

BOOST_AUTO_TEST_CASE(mean_accessor_returns_mean)
{
    BOOST_CHECK_EQUAL(parse({"-r", "normal", "-s", "10", "-m", "42.5"}).mean(), 42.5);
    // Distinguishes mean() from _help: -h set, mean must still be the -m value.
    const auto with_help = parse({"-h", "-m", "7"});
    BOOST_CHECK(with_help.is_help());
    BOOST_CHECK_EQUAL(with_help.mean(), 7.0);
    const auto without_help = parse({"-m", "7"});
    BOOST_CHECK(!without_help.is_help());
    BOOST_CHECK_EQUAL(without_help.mean(), 7.0);
    BOOST_CHECK_EQUAL(parse({"-h"}).mean(), 0.0); // default
}

BOOST_AUTO_TEST_CASE(bare_filename_shortcut_behaviour)
{
    // Decision: the dead `argc == 2` fallback was removed; there is no
    // bare-filename shortcut. A lone positional argument is rejected by the
    // option parser (usage is printed), exactly like other unknown usage.
    const auto r = run_cli("some_file.bin");
    BOOST_CHECK_MESSAGE(r.output.find("Program option error") != std::string::npos, r.output);
    BOOST_CHECK_MESSAGE(r.output.find("File:") == std::string::npos, r.output);
    BOOST_CHECK_THROW(parse({"some_file.bin"}), boost::program_options::error);
}

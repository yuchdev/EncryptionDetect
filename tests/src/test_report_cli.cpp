// Story 04.6: CLI full report (format-agnostic model, text and JSON renderers, --format).
//
// Test classification:
//  - report_model_* / report_text_* / report_field_* / report_*_format / report_evidence_*: unit tests of the
//    in-process model (report.h) and the text renderer (report_text.h); string comparisons, no process.
//    On failure first check TextReportRenderer::render() and report_detail::format_fixed().
//  - json_*: unit tests of JsonReportRenderer with a test-local JSON validator (no JSON library in the
//    project). On failure first check JsonReportRenderer::quote()/number().
//  - analyze_* / report_single_pass_*: unit tests of the CLI-side single-pass reader (report_scan.h) against
//    StatisticsAccumulator over the whole buffer. On failure first check analyze_file().
//  - report_golden_*: process-level golden tests of the built entropy_calculator (ENTROPY_CALCULATOR_EXE) on
//    committed fixtures, working directory = tests/ so the printed path is stable. To regenerate after a
//    deliberate change, rerun the binary with -q and review the diff by hand (never blindly).
//  - report_format_* / report_applies_* / report_*_exit_*: process-level CLI tests; stdout and stderr captured
//    apart (POSIX only). On failure first check main.cpp calculate_*_entropy() and CommandLineParams.
//  - report_cancelled_scan_exit_130_no_report: POSIX signal boundary, 4 GiB sparse file, SIGINT after 500 ms.
//  - Randomised data uses the fixed seed kSeed (printed in failure messages); the -r generator itself is not
//    seedable, so process-level -r tests assert only seed-independent properties.

#include <boost/test/unit_test.hpp>

#include <entropy/classifier.h>
#include <entropy/magic.h>
#include <entropy/statistics.h>
#include <entropy_calculator/command_line_parser.h>
#include <entropy_calculator/report.h>
#include <entropy_calculator/report_json.h>
#include <entropy_calculator/report_renderer.h>
#include <entropy_calculator/report_scan.h>
#include <entropy_calculator/report_text.h>

#include <cctype>
#include <clocale>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <atomic>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using namespace entropy;

namespace {

constexpr std::uint32_t kSeed = 20261125u;
using Bytes = std::vector<std::uint8_t>;

Bytes random_bytes(std::size_t n, std::uint32_t seed = kSeed)
{
    std::mt19937 gen(seed);
    Bytes v(n);
    for (auto& b : v) b = static_cast<std::uint8_t>(gen() & 0xFFu);
    return v;
}

std::string slurp(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

std::string golden(const char* name) { return slurp(fs::path(ENTROPY_TEST_SOURCE_DIR) / "golden" / name); }

/// File with arbitrary bytes at an arbitrary name inside a private temp directory; removed on destruction.
class TempFile {
public:
    explicit TempFile(const Bytes& data, const std::string& name = "report.bin")
    {
        static int counter = 0;
        dir_ = fs::temp_directory_path() / ("entropy_report_" + std::to_string(++counter) + "_" +
                                            std::to_string(static_cast<long>(::getpid())));
        fs::create_directories(dir_);
        path_ = dir_ / name;
        std::ofstream out(path_, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    }
    ~TempFile()
    {
        std::error_code ec;
        fs::remove_all(dir_, ec);
    }
    TempFile(const TempFile&) = delete;
    TempFile& operator=(const TempFile&) = delete;
    const fs::path& path() const { return path_; }
    /// Single-quoted for sh (the name must not contain a single quote).
    std::string quoted() const { return "'" + path_.string() + "'"; }

private:
    fs::path dir_, path_;
};

struct CliResult {
    int exit_code = -1;
    std::string out, err;
    std::string all() const { return "stdout:\n" + out + "stderr:\n" + err; }
};

/// Run the CLI (optionally from `cwd`), capturing stdout and stderr separately.
CliResult run_cli(const std::string& args, const std::string& cwd = std::string())
{
    static int counter = 0;
    const fs::path err_path = fs::temp_directory_path() / ("entropy_report_stderr_" + std::to_string(++counter) +
                                                           "_" + std::to_string(static_cast<long>(::getpid())) + ".txt");
    CliResult r;
    std::string cmd;
    if (!cwd.empty()) cmd += "cd \"" + cwd + "\" && ";
    cmd += std::string("\"") + ENTROPY_CALCULATOR_EXE + "\" " + args + " 2>\"" + err_path.string() + "\"";
    FILE* pipe = popen(cmd.c_str(), "r");
    BOOST_REQUIRE_MESSAGE(pipe != nullptr, "cannot start: " << cmd);
    char buf[4096];
    std::size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, pipe)) > 0) r.out.append(buf, n);
    const int status = pclose(pipe);
    r.exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    r.err = slurp(err_path);
    std::error_code ec;
    fs::remove(err_path, ec);
    return r;
}

CliResult run_in_tests_dir(const std::string& args) { return run_cli(args, ENTROPY_TEST_SOURCE_DIR); }

CommandLineParams parse(std::vector<std::string> args)
{
    args.insert(args.begin(), "prog");
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(&a[0]);
    CommandLineParams p;
    p.read_params(static_cast<int>(argv.size()), argv.data());
    return p;
}

std::vector<std::string> split_lines(const std::string& s)
{
    std::vector<std::string> lines;
    std::istringstream in(s);
    std::string l;
    while (std::getline(in, l)) lines.push_back(l);
    return lines;
}

bool contains(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }

/// The spec's sample report (1 MiB of random data), hand built.
Report sample_report()
{
    Report r;
    r.source = "sample.bin";
    r.size_bytes = 1048576;
    r.entropy = 7.999812;
    r.chi_square = 248.3;
    r.chi_square_p_value = 0.61;
    r.mean = 127.49;
    r.serial_correlation = 0.0004;
    r.data_class = DataClass::Encrypted;
    r.confidence = 0.97;
    r.evidence = {"entropy within 4 sigma of 8.0 for N=1 MiB", "chi-square consistent with uniform",
                  "no compression signature"};
    r.min_compressed_size = 1048551;
    return r;
}

std::string text_of(const Report& r) { return TextReportRenderer().render(r); }
std::string json_of(const Report& r) { return JsonReportRenderer().render(r); }

/// Value after `"key": ` up to the next comma/newline (numbers and literals only).
std::string json_value(const std::string& json, const std::string& key)
{
    const std::string k = "\"" + key + "\": ";
    const auto pos = json.find(k);
    if (pos == std::string::npos) return "<missing>";
    const auto start = pos + k.size();
    const auto end = json.find_first_of(",\n", start);
    return json.substr(start, end - start);
}

/// Strict recursive-descent JSON validator (RFC 8259 grammar; raw control characters in strings rejected).
class JsonCheck {
public:
    explicit JsonCheck(const std::string& s) : s_(s) {}
    bool document()
    {
        ws();
        if (!value()) return false;
        ws();
        return i_ == s_.size();
    }

private:
    const std::string& s_;
    std::size_t i_ = 0;
    void ws()
    {
        while (i_ < s_.size() && (s_[i_] == ' ' || s_[i_] == '\n' || s_[i_] == '\t' || s_[i_] == '\r')) ++i_;
    }
    bool lit(const char* w)
    {
        const std::string t = w;
        if (s_.compare(i_, t.size(), t) != 0) return false;
        i_ += t.size();
        return true;
    }
    bool value()
    {
        if (i_ >= s_.size()) return false;
        const char c = s_[i_];
        if (c == '{') return object();
        if (c == '[') return array();
        if (c == '"') return string();
        if (c == 't') return lit("true");
        if (c == 'f') return lit("false");
        if (c == 'n') return lit("null");
        return number();
    }
    bool digits()
    {
        const auto start = i_;
        while (i_ < s_.size() && s_[i_] >= '0' && s_[i_] <= '9') ++i_;
        return i_ > start;
    }
    bool number()
    {
        if (i_ < s_.size() && s_[i_] == '-') ++i_;
        if (i_ < s_.size() && s_[i_] == '0') {
            ++i_;
        } else if (!digits()) {
            return false;
        }
        if (i_ < s_.size() && s_[i_] == '.') {
            ++i_;
            if (!digits()) return false;
        }
        if (i_ < s_.size() && (s_[i_] == 'e' || s_[i_] == 'E')) {
            ++i_;
            if (i_ < s_.size() && (s_[i_] == '+' || s_[i_] == '-')) ++i_;
            if (!digits()) return false;
        }
        return true;
    }
    bool string()
    {
        ++i_; // opening quote
        while (i_ < s_.size()) {
            const auto c = static_cast<unsigned char>(s_[i_]);
            if (c == '"') {
                ++i_;
                return true;
            }
            if (c < 0x20) return false;
            if (c == '\\') {
                ++i_;
                if (i_ >= s_.size()) return false;
                const char e = s_[i_];
                if (e == 'u') {
                    for (int k = 1; k <= 4; ++k) {
                        if (i_ + k >= s_.size() || !std::isxdigit(static_cast<unsigned char>(s_[i_ + k]))) return false;
                    }
                    i_ += 4;
                } else if (std::string("\"\\/bfnrt").find(e) == std::string::npos) {
                    return false;
                }
            }
            ++i_;
        }
        return false;
    }
    bool array()
    {
        ++i_;
        ws();
        if (i_ < s_.size() && s_[i_] == ']') return ++i_, true;
        while (true) {
            ws();
            if (!value()) return false;
            ws();
            if (i_ < s_.size() && s_[i_] == ',') {
                ++i_;
                continue;
            }
            if (i_ < s_.size() && s_[i_] == ']') return ++i_, true;
            return false;
        }
    }
    bool object()
    {
        ++i_;
        ws();
        if (i_ < s_.size() && s_[i_] == '}') return ++i_, true;
        while (true) {
            ws();
            if (i_ >= s_.size() || s_[i_] != '"' || !string()) return false;
            ws();
            if (i_ >= s_.size() || s_[i_] != ':') return false;
            ++i_;
            ws();
            if (!value()) return false;
            ws();
            if (i_ < s_.size() && s_[i_] == ',') {
                ++i_;
                continue;
            }
            if (i_ < s_.size() && s_[i_] == '}') return ++i_, true;
            return false;
        }
    }
};

bool valid_json(const std::string& s) { return JsonCheck(s).document(); }

/// Renders every class and a few awkward shapes; used by the well-formedness tests.
std::vector<Report> varied_reports()
{
    std::vector<Report> v;
    for (DataClass c : {DataClass::Empty, DataClass::Text, DataClass::Structured, DataClass::Compressed,
                        DataClass::Encrypted, DataClass::Random, DataClass::Unknown}) {
        Report r = sample_report();
        r.data_class = c;
        v.push_back(r);
    }
    Report f = sample_report();
    f.format = ReportFormatInfo{"gzip", "compressed"};
    f.monte_carlo_pi = 3.14159;
    f.evidence.clear();
    v.push_back(f);
    return v;
}

} // namespace

// ---- model -----------------------------------------------------------------------------------------------

BOOST_AUTO_TEST_CASE(report_model_from_verdict_carries_every_field)
{
    Bytes data = random_bytes(65536);
    data[0] = 0x1F; data[1] = 0x8B; data[2] = 0x08; data[3] = 0x00; // gzip magic
    StatisticsOptions so;
    so.monte_carlo_pi = true;
    StatisticsAccumulator acc(so);
    acc.update(data.data(), data.size());
    const Statistics st = acc.finish();
    const Verdict v = classify(st, detect(data.data(), data.size()));
    const Report r = make_report(ReportSourceKind::File, "x.gz", v);
    BOOST_CHECK_EQUAL(r.source, "x.gz");
    BOOST_CHECK(r.source_kind == ReportSourceKind::File);
    BOOST_CHECK_EQUAL(r.size_bytes, 65536u);
    BOOST_CHECK_EQUAL(r.entropy, st.entropy);
    BOOST_CHECK_EQUAL(r.chi_square, st.chi_square);
    BOOST_CHECK_EQUAL(r.chi_square_p_value, st.chi_square_p_value);
    BOOST_CHECK_EQUAL(r.mean, st.arithmetic_mean);
    BOOST_CHECK_EQUAL(r.serial_correlation, st.serial_correlation);
    BOOST_REQUIRE(r.monte_carlo_pi.has_value());
    BOOST_CHECK_EQUAL(*r.monte_carlo_pi, *st.monte_carlo_pi);
    BOOST_REQUIRE(r.format.has_value());
    BOOST_CHECK_EQUAL(r.format->name, "gzip");
    BOOST_CHECK_EQUAL(r.format->category, "compressed");
    BOOST_CHECK(r.data_class == DataClass::Compressed);
    BOOST_CHECK_EQUAL(r.confidence, v.confidence);
    BOOST_CHECK(r.evidence == v.evidence);
    BOOST_CHECK_EQUAL(r.min_compressed_size,
                      ShannonEncryptionChecker().min_compressed_size(st.entropy, 65536));
}

BOOST_AUTO_TEST_CASE(report_generator_hint_gives_random_verdict)
{
    const Bytes data = random_bytes(1 << 20);
    StatisticsAccumulator acc;
    acc.update(data.data(), data.size());
    ClassifierOptions o;
    o.source = SourceHint::Generator;
    const Report r = make_report(ReportSourceKind::Generator, "uniform random generator",
                                 classify(acc.finish(), std::nullopt, o));
    BOOST_CHECK_MESSAGE(r.data_class == DataClass::Random, "seed " << kSeed << "\n" << text_of(r));
    BOOST_CHECK(contains(text_of(r), "Source:      uniform random generator\n"));
    BOOST_CHECK(!contains(text_of(r), "File:"));
}

// ---- text renderer ---------------------------------------------------------------------------------------

BOOST_AUTO_TEST_CASE(report_field_order_and_labels)
{
    const auto lines = split_lines(text_of(sample_report()));
    const std::vector<std::string> labels = {"File:",       "Size:",   "Entropy:", "Chi-square:", "Mean:",
                                             "Serial corr:", "Format:", "Verdict:", "Evidence:"};
    BOOST_REQUIRE_GE(lines.size(), labels.size() + 1);
    for (std::size_t i = 0; i < labels.size(); ++i) {
        BOOST_CHECK_MESSAGE(lines[i].compare(0, labels[i].size(), labels[i]) == 0, lines[i]);
        BOOST_CHECK_MESSAGE(lines[i].size() > 13 && lines[i][13] != ' ' && lines[i].compare(labels[i].size(), 13 - labels[i].size(), std::string(13 - labels[i].size(), ' ')) == 0,
                            "value column 13: '" << lines[i] << "'");
    }
    BOOST_CHECK(lines.back().compare(0, 21, "Min compressed size: ") == 0);
}

BOOST_AUTO_TEST_CASE(report_matches_spec_sample_layout)
{
    const std::string expected =
        "File:        sample.bin\n"
        "Size:        1,048,576 bytes\n"
        "Entropy:     7.999812 bits/byte\n"
        "Chi-square:  248.3 (p = 0.61)\n"
        "Mean:        127.49\n"
        "Serial corr: 0.0004\n"
        "Format:      none detected\n"
        "Verdict:     Encrypted (confidence 0.97)\n"
        "Evidence:    entropy within 4 sigma of 8.0 for N=1 MiB; chi-square consistent\n"
        "             with uniform; no compression signature\n"
        "Min compressed size: 1,048,551 bytes\n";
    BOOST_CHECK_EQUAL(text_of(sample_report()), expected);
}

BOOST_AUTO_TEST_CASE(report_size_has_thousands_separators)
{
    using report_detail::format_thousands;
    BOOST_CHECK_EQUAL(format_thousands(0), "0");
    BOOST_CHECK_EQUAL(format_thousands(999), "999");
    BOOST_CHECK_EQUAL(format_thousands(1000), "1,000");
    BOOST_CHECK_EQUAL(format_thousands(1048576), "1,048,576");
    BOOST_CHECK_EQUAL(format_thousands(1000000000000ull), "1,000,000,000,000");
    BOOST_CHECK_EQUAL(format_thousands(18446744073709551615ull), "18,446,744,073,709,551,615");

    const std::string in_c = text_of(sample_report());
    const std::string old_locale = std::setlocale(LC_ALL, nullptr);
    if (std::setlocale(LC_ALL, "de_DE.UTF-8") == nullptr) {
        BOOST_TEST_MESSAGE("de_DE.UTF-8 not installed: only the C locale was exercised");
    }
    const std::string in_de = text_of(sample_report());
    std::setlocale(LC_ALL, old_locale.c_str());
    BOOST_CHECK_EQUAL(in_c, in_de);
}

BOOST_AUTO_TEST_CASE(report_text_locale_independent)
{
    Report r = sample_report();
    r.entropy = 7.5;
    const std::string old_locale = std::setlocale(LC_ALL, nullptr);
    for (const char* loc : {"de_DE.UTF-8", "fr_FR.UTF-8"}) {
        if (std::setlocale(LC_ALL, loc) == nullptr) continue;
        const std::string t = text_of(r), j = json_of(r);
        BOOST_CHECK_MESSAGE(contains(t, "Entropy:     7.500000 bits/byte"), loc << "\n" << t);
        BOOST_CHECK_MESSAGE(contains(j, "\"entropy_bits_per_byte\": 7.5,"), loc << "\n" << j);
    }
    std::setlocale(LC_ALL, old_locale.c_str());
}

BOOST_AUTO_TEST_CASE(report_entropy_six_decimals)
{
    Report r = sample_report();
    BOOST_CHECK(contains(text_of(r), "Entropy:     7.999812 bits/byte\n"));
    r.entropy = 8.0;
    BOOST_CHECK(contains(text_of(r), "Entropy:     8.000000 bits/byte\n"));
    r.entropy = 1e-9;
    BOOST_CHECK(contains(text_of(r), "Entropy:     0.000000 bits/byte\n"));
    r.entropy = 0.0;
    BOOST_CHECK(!contains(text_of(r), "e-"));
}

BOOST_AUTO_TEST_CASE(report_chi_square_format)
{
    Report r = sample_report();
    BOOST_CHECK(contains(text_of(r), "Chi-square:  248.3 (p = 0.61)\n"));
    r.chi_square_p_value = 0.004;
    BOOST_CHECK(contains(text_of(r), "(p < 0.01)\n"));
    r.chi_square_p_value = 0.0;
    BOOST_CHECK(contains(text_of(r), "(p < 0.01)\n"));
    BOOST_CHECK(!contains(text_of(r), "p = 0.00"));
    r.chi_square_p_value = 0.01;
    BOOST_CHECK(contains(text_of(r), "(p = 0.01)\n"));
    r.chi_square_p_value = 1.0;
    BOOST_CHECK(contains(text_of(r), "(p = 1.00)\n"));
}

BOOST_AUTO_TEST_CASE(report_mean_two_decimals_serial_four_decimals)
{
    Report r = sample_report();
    BOOST_CHECK(contains(text_of(r), "Mean:        127.49\n"));
    BOOST_CHECK(contains(text_of(r), "Serial corr: 0.0004\n"));
    r.serial_correlation = -0.0004;
    BOOST_CHECK(contains(text_of(r), "Serial corr: -0.0004\n"));
    for (double z : {-0.0, -0.00001, 0.0}) {
        r.serial_correlation = z;
        r.mean = z;
        const std::string t = text_of(r);
        BOOST_CHECK_MESSAGE(contains(t, "Serial corr: 0.0000\n") && contains(t, "Mean:        0.00\n"), t);
        BOOST_CHECK(!contains(t, "-0.00"));
    }
}

BOOST_AUTO_TEST_CASE(report_format_none_detected_line)
{
    Report r = sample_report();
    BOOST_CHECK(contains(text_of(r), "Format:      none detected\n"));
    r.format = ReportFormatInfo{"gzip", "compressed"};
    BOOST_CHECK(contains(text_of(r), "Format:      gzip (Compressed)\n"));
}

BOOST_AUTO_TEST_CASE(report_verdict_line_includes_confidence_two_decimals)
{
    Report r = sample_report();
    BOOST_CHECK(contains(text_of(r), "Verdict:     Encrypted (confidence 0.97)\n"));
    r.confidence = 1.0;
    BOOST_CHECK(contains(text_of(r), "(confidence 1.00)\n"));
    r.confidence = 0.0;
    r.data_class = DataClass::Unknown;
    BOOST_CHECK(contains(text_of(r), "Verdict:     Unknown (confidence 0.00)\n"));
}

BOOST_AUTO_TEST_CASE(report_evidence_wraps_with_continuation_indent)
{
    Report r = sample_report();
    r.evidence.clear();
    for (int i = 0; i < 6; ++i) r.evidence.push_back("reason number " + std::to_string(i) + " has several words in it");
    const auto lines = split_lines(text_of(r));
    std::string joined;
    int n_evidence_lines = 0;
    bool in_evidence = false;
    for (const auto& l : lines) {
        if (l.compare(0, 9, "Evidence:") == 0) in_evidence = true;
        else if (in_evidence && l.compare(0, 13, std::string(13, ' ')) != 0) in_evidence = false;
        if (!in_evidence) continue;
        ++n_evidence_lines;
        BOOST_CHECK_MESSAGE(l.size() <= 80, "line too long: " << l);
        joined += (joined.empty() ? "" : " ") + l.substr(13);
    }
    BOOST_CHECK_GE(n_evidence_lines, 3);
    std::string expected;
    for (std::size_t i = 0; i < r.evidence.size(); ++i) expected += (i ? "; " : "") + r.evidence[i];
    BOOST_CHECK_EQUAL(joined, expected);

    // A single word longer than the line is kept whole, still without trailing whitespace.
    r.evidence = {std::string(120, 'x')};
    BOOST_CHECK(contains(text_of(r), "Evidence:    " + std::string(120, 'x') + "\n"));
    r.evidence.clear();
    BOOST_CHECK(contains(text_of(r), "Evidence:    none\n"));
}

BOOST_AUTO_TEST_CASE(report_min_compressed_size_with_separators)
{
    Statistics st;
    st.sample_size = 1048576;
    st.entropy = 7.999812;
    st.chi_square_p_value = 0.61;
    st.arithmetic_mean = 127.49;
    Verdict v;
    v.stats = st;
    v.evidence = {"x"};
    const Report r = make_report(ReportSourceKind::File, "f", v);
    BOOST_CHECK_EQUAL(r.min_compressed_size, 1048551u);
    BOOST_CHECK(contains(text_of(r), "Min compressed size: 1,048,551 bytes\n"));
}

BOOST_AUTO_TEST_CASE(report_long_file_name_not_truncated_or_padded)
{
    Report r = sample_report();
    std::string name;
    while (name.size() < 300) name += "dir with spaces/caf\xC3\xA9 ";
    name += ".bin";
    r.source = name;
    BOOST_CHECK(contains(text_of(r), "File:        " + name + "\n"));
}

BOOST_AUTO_TEST_CASE(report_control_chars_in_file_name_escaped)
{
    Report r = sample_report();
    r.source = std::string("a\x1b[31mred\nb\x7f") + "c\xC2\x9b" + "d\\e";
    const std::string t = text_of(r);
    BOOST_CHECK(contains(t, "File:        a\\x1b[31mred\\x0ab\\x7fc\\u009bd\\e\n"));
    BOOST_CHECK(t.find('\x1b') == std::string::npos && t.find('\x7f') == std::string::npos);
    BOOST_CHECK_EQUAL(split_lines(t).size(), 11u);
}

BOOST_AUTO_TEST_CASE(report_no_trailing_whitespace)
{
    Report e = sample_report();
    e.evidence.clear();
    Report empty_item = sample_report();
    empty_item.evidence = {""};
    std::vector<Report> all = varied_reports();
    all.push_back(e);
    all.push_back(empty_item);
    for (const Report& r : all) {
        for (const auto& l : split_lines(text_of(r))) {
            BOOST_CHECK_MESSAGE(l.empty() || l.back() != ' ', "trailing space: '" << l << "'");
        }
    }
}

BOOST_AUTO_TEST_CASE(report_text_non_finite_prints_na)
{
    Report r = sample_report();
    const double nan = std::numeric_limits<double>::quiet_NaN();
    r.entropy = nan;
    r.chi_square = std::numeric_limits<double>::infinity();
    r.chi_square_p_value = nan;
    r.mean = -std::numeric_limits<double>::infinity();
    r.serial_correlation = nan;
    r.confidence = nan;
    const std::string t = text_of(r);
    BOOST_CHECK(contains(t, "Entropy:     n/a bits/byte\n"));
    BOOST_CHECK(contains(t, "Chi-square:  n/a (p = n/a)\n"));
    BOOST_CHECK(contains(t, "Mean:        n/a\n"));
    for (const char* bad : {"nan", "inf", "NaN"}) BOOST_CHECK_MESSAGE(!contains(t, bad), t);
}

BOOST_AUTO_TEST_CASE(report_pi_line_only_when_present)
{
    Report r = sample_report();
    BOOST_CHECK(!contains(text_of(r), "Pi estimate"));
    r.monte_carlo_pi = 3.141593;
    BOOST_CHECK(contains(text_of(r), "Pi estimate: 3.141593\n"));
}

// ---- renderer interface ----------------------------------------------------------------------------------

BOOST_AUTO_TEST_CASE(report_renderer_interface_is_extensible)
{
    class CountingRenderer final : public ReportRenderer {
    public:
        std::string render(const Report& r) const override { return "size=" + std::to_string(r.size_bytes) + "\n"; }
        const char* name() const noexcept override { return "counting"; }
    };
    const CountingRenderer custom;
    const ReportRenderer& base = custom;
    BOOST_CHECK_EQUAL(base.render(sample_report()), "size=1048576\n");
    BOOST_CHECK_EQUAL(std::string(make_report_renderer(ReportFormat::Text)->name()), "text");
    BOOST_CHECK_EQUAL(std::string(make_report_renderer(ReportFormat::Json)->name()), "json");
    BOOST_CHECK_EQUAL(make_report_renderer(ReportFormat::Text)->render(sample_report()), text_of(sample_report()));
    BOOST_CHECK_EQUAL(make_report_renderer(ReportFormat::Json)->render(sample_report()), json_of(sample_report()));
}

// ---- JSON renderer ---------------------------------------------------------------------------------------

BOOST_AUTO_TEST_CASE(json_golden_fixed_model)
{
    const std::string expected =
        "{\n"
        "  \"schema_version\": 1,\n"
        "  \"source\": {\n"
        "    \"kind\": \"file\",\n"
        "    \"name\": \"sample.bin\",\n"
        "    \"name_valid_utf8\": true\n"
        "  },\n"
        "  \"size_bytes\": 1048576,\n"
        "  \"entropy_bits_per_byte\": 7.999812,\n"
        "  \"chi_square\": 248.3,\n"
        "  \"chi_square_p_value\": 0.61,\n"
        "  \"mean\": 127.49,\n"
        "  \"serial_correlation\": 0.0004,\n"
        "  \"monte_carlo_pi\": null,\n"
        "  \"format\": null,\n"
        "  \"verdict\": \"encrypted\",\n"
        "  \"confidence\": 0.97,\n"
        "  \"evidence\": [\n"
        "    \"entropy within 4 sigma of 8.0 for N=1 MiB\",\n"
        "    \"chi-square consistent with uniform\",\n"
        "    \"no compression signature\"\n"
        "  ],\n"
        "  \"min_compressed_size_bytes\": 1048551\n"
        "}\n";
    BOOST_CHECK_EQUAL(json_of(sample_report()), expected);
}

BOOST_AUTO_TEST_CASE(json_output_is_well_formed)
{
    for (const Report& r : varied_reports()) {
        const std::string j = json_of(r);
        BOOST_CHECK_MESSAGE(valid_json(j), j);
    }
    BOOST_CHECK(!valid_json("{\"a\": 1,}"));          // the validator itself rejects bad JSON
    BOOST_CHECK(!valid_json("{\"a\": \"x\ny\"}"));
    BOOST_CHECK(!valid_json("{\"a\": nan}"));
}

BOOST_AUTO_TEST_CASE(json_escapes_quotes_backslash_and_control_chars)
{
    std::string name = "q\"b\\s/";
    for (int c = 1; c < 0x20; ++c) name.push_back(static_cast<char>(c));
    name += "\x7f";
    Report r = sample_report();
    r.source = name;
    r.evidence = {"tab\there \"quoted\""};
    const std::string j = json_of(r);
    BOOST_CHECK_MESSAGE(valid_json(j), j);
    BOOST_CHECK(contains(j, "q\\\"b\\\\s/\\u0001\\u0002"));
    BOOST_CHECK(contains(j, "\\b\\t\\n\\u000b\\f\\r\\u000e"));
    BOOST_CHECK(contains(j, "\\u001f\\u007f\""));
    BOOST_CHECK(contains(j, "\"tab\\there \\\"quoted\\\"\""));
    for (const char c : j) BOOST_CHECK(c == '\n' || static_cast<unsigned char>(c) >= 0x20);
    BOOST_CHECK(contains(j, "\"name_valid_utf8\": true"));
}

BOOST_AUTO_TEST_CASE(json_valid_utf8_passes_through)
{
    Report r = sample_report();
    r.source = "caf\xC3\xA9 \xE2\x82\xAC \xF0\x9F\x98\x80";
    const std::string j = json_of(r);
    BOOST_CHECK(contains(j, "\"name\": \"caf\xC3\xA9 \xE2\x82\xAC \xF0\x9F\x98\x80\""));
    BOOST_CHECK(contains(j, "\"name_valid_utf8\": true"));
    BOOST_CHECK(valid_json(j));
}

BOOST_AUTO_TEST_CASE(json_invalid_utf8_replaced_and_flagged)
{
    const std::vector<std::string> bad = {
        "a\xFF" "b",             // never valid
        "a\x80" "b",             // stray continuation
        "a\xC3",                 // truncated
        "a\xC0\xAF" "b",         // overlong
        "a\xE0\x80\x80" "b",     // overlong 3-byte
        "a\xED\xA0\x80" "b",     // surrogate
        "a\xF4\x90\x80\x80" "b", // above U+10FFFF
        "a\xF8\x88\x80\x80\x80", // 5-byte form
    };
    for (const auto& name : bad) {
        Report r = sample_report();
        r.source = name;
        const std::string j = json_of(r);
        BOOST_CHECK_MESSAGE(valid_json(j), j);
        BOOST_CHECK_MESSAGE(contains(j, "\\ufffd") && contains(j, "\"name_valid_utf8\": false"), j);
        for (const char c : j) BOOST_CHECK(c == '\n' || (static_cast<unsigned char>(c) >= 0x20 && static_cast<unsigned char>(c) < 0x80));
    }
}

BOOST_AUTO_TEST_CASE(json_numbers_round_trip)
{
    Report r = sample_report();
    r.entropy = 1.0 / 3.0;
    r.chi_square = 1e-300;
    r.chi_square_p_value = 5e-324;
    r.mean = 123456789.123456789;
    r.serial_correlation = -0.1;
    r.confidence = 0.1 + 0.2;
    r.monte_carlo_pi = 3.141592653589793;
    const std::string j = json_of(r);
    BOOST_CHECK_MESSAGE(valid_json(j), j);
    const auto same = [&](const char* key, double v) {
        const std::string text = json_value(j, key);
        BOOST_CHECK_MESSAGE(std::strtod(text.c_str(), nullptr) == v, key << " = " << text);
    };
    same("entropy_bits_per_byte", r.entropy);
    same("chi_square", r.chi_square);
    same("chi_square_p_value", r.chi_square_p_value);
    same("mean", r.mean);
    same("serial_correlation", r.serial_correlation);
    same("confidence", r.confidence);
    same("monte_carlo_pi", *r.monte_carlo_pi);
}

BOOST_AUTO_TEST_CASE(json_non_finite_numbers_are_null)
{
    Report r = sample_report();
    r.entropy = std::numeric_limits<double>::quiet_NaN();
    r.chi_square = std::numeric_limits<double>::infinity();
    r.chi_square_p_value = -std::numeric_limits<double>::infinity();
    r.monte_carlo_pi = std::numeric_limits<double>::quiet_NaN();
    const std::string j = json_of(r);
    BOOST_CHECK_MESSAGE(valid_json(j), j);
    for (const char* key : {"entropy_bits_per_byte", "chi_square", "chi_square_p_value", "monte_carlo_pi"}) {
        BOOST_CHECK_EQUAL(json_value(j, key), "null");
    }
    for (const char* bad : {"nan", "inf", "NaN", "Infinity"}) BOOST_CHECK_MESSAGE(!contains(j, bad), j);
}

BOOST_AUTO_TEST_CASE(json_negative_zero_normalised)
{
    Report r = sample_report();
    r.mean = -0.0;
    r.serial_correlation = -0.0;
    const std::string j = json_of(r);
    BOOST_CHECK_EQUAL(json_value(j, "mean"), "0");
    BOOST_CHECK_EQUAL(json_value(j, "serial_correlation"), "0");
    BOOST_CHECK(!contains(j, "-0"));
}

BOOST_AUTO_TEST_CASE(json_optional_fields_null_or_present)
{
    Report r = sample_report();
    BOOST_CHECK_EQUAL(json_value(json_of(r), "monte_carlo_pi"), "null");
    BOOST_CHECK(contains(json_of(r), "\"format\": null"));
    r.monte_carlo_pi = 3.5;
    r.format = ReportFormatInfo{"gzip", "compressed"};
    const std::string j = json_of(r);
    BOOST_CHECK_EQUAL(json_value(j, "monte_carlo_pi"), "3.5");
    BOOST_CHECK(contains(j, "\"format\": {\"name\": \"gzip\", \"category\": \"compressed\"}"));
    BOOST_CHECK(valid_json(j));
    r.evidence.clear();
    BOOST_CHECK(contains(json_of(r), "\"evidence\": [],"));
    BOOST_CHECK(valid_json(json_of(r)));
}

BOOST_AUTO_TEST_CASE(json_generator_source_kind)
{
    Report r = sample_report();
    r.source_kind = ReportSourceKind::Generator;
    r.source = "uniform random generator";
    BOOST_CHECK(contains(json_of(r), "\"kind\": \"generator\""));
}

// ---- single-pass reader ----------------------------------------------------------------------------------

BOOST_AUTO_TEST_CASE(analyze_matches_accumulator_for_any_chunk_size)
{
    Bytes data = random_bytes(3000);
    data[0] = 0x1F; data[1] = 0x8B; data[2] = 0x08; data[3] = 0x00;
    const TempFile f(data);
    StatisticsAccumulator acc;
    acc.update(data.data(), data.size());
    const Statistics want = acc.finish();
    for (const std::size_t chunk : {std::size_t{1}, std::size_t{7}, std::size_t{64}, std::size_t{1000}, std::size_t{0}}) {
        ScanOptions o;
        o.chunk_size = chunk;
        const FileAnalysis a = analyze_file(f.path().string(), o);
        BOOST_REQUIRE_MESSAGE(a.status == ScanStatus::Ok, "chunk " << chunk << " seed " << kSeed);
        BOOST_CHECK_EQUAL(a.stats.sample_size, want.sample_size);
        BOOST_CHECK_EQUAL(a.stats.entropy, want.entropy);
        BOOST_CHECK_EQUAL(a.stats.chi_square, want.chi_square);
        BOOST_CHECK_EQUAL(a.stats.chi_square_p_value, want.chi_square_p_value);
        BOOST_CHECK_EQUAL(a.stats.arithmetic_mean, want.arithmetic_mean);
        BOOST_CHECK_EQUAL(a.stats.serial_correlation, want.serial_correlation);
        BOOST_CHECK_EQUAL(a.stats.printable_fraction, want.printable_fraction);
        BOOST_REQUIRE_MESSAGE(a.format.has_value(), "head spans chunks of " << chunk << " bytes");
        BOOST_CHECK_EQUAL(std::string(a.format->name), "gzip");
    }
}

BOOST_AUTO_TEST_CASE(analyze_empty_missing_directory_and_cancelled)
{
    const TempFile empty(Bytes{});
    const FileAnalysis e = analyze_file(empty.path().string());
    BOOST_CHECK(e.status == ScanStatus::Ok);
    BOOST_CHECK_EQUAL(e.stats.sample_size, 0u);
    BOOST_CHECK(!e.format.has_value());

    BOOST_CHECK(analyze_file((empty.path().parent_path() / "does_not_exist").string()).status == ScanStatus::IoError);
    BOOST_CHECK(analyze_file(empty.path().parent_path().string()).status == ScanStatus::IoError);

    ScanOptions o;
    o.cancel = std::make_shared<std::atomic<bool>>(true);
    BOOST_CHECK(analyze_file(empty.path().string(), o).status == ScanStatus::Cancelled);
}

BOOST_AUTO_TEST_CASE(report_single_pass_over_file)
{
    const TempFile f(random_bytes(10000));
    std::vector<std::uint64_t> seen;
    ScanOptions o;
    o.chunk_size = 4096;
    o.progress = [&](std::uint64_t done, std::uint64_t total) {
        BOOST_CHECK_EQUAL(total, 10000u);
        seen.push_back(done);
    };
    const FileAnalysis a = analyze_file(f.path().string(), o);
    BOOST_REQUIRE(a.status == ScanStatus::Ok);
    // Each byte is read once: three chunks (4096 + 4096 + 1808), strictly increasing, ending at the size.
    BOOST_REQUIRE_EQUAL(seen.size(), 3u);
    BOOST_CHECK_EQUAL(seen[0], 4096u);
    BOOST_CHECK_EQUAL(seen[1], 8192u);
    BOOST_CHECK_EQUAL(seen[2], 10000u);
    BOOST_CHECK_EQUAL(a.stats.sample_size, 10000u);
}

// ---- parser ----------------------------------------------------------------------------------------------

BOOST_AUTO_TEST_CASE(report_format_default_is_text)
{
    BOOST_CHECK(parse({"-f", "x"}).report_format() == ReportFormat::Text);
    BOOST_CHECK(parse({"-f", "x", "--format", "text"}).report_format() == ReportFormat::Text);
}

BOOST_AUTO_TEST_CASE(report_format_json_selected)
{
    BOOST_CHECK(parse({"-f", "x", "--format", "json"}).report_format() == ReportFormat::Json);
    BOOST_CHECK(parse({"--format", "json", "-r", "uniform", "-s", "10"}).report_format() == ReportFormat::Json);
}

BOOST_AUTO_TEST_CASE(report_format_invalid_value_rejected_by_parser)
{
    // 05.2: jsonl and csv became valid values (were rejected in 04.6).
    for (const char* bad : {"xml", "JSON", "", "JSONL", "Csv", "text "}) {
        BOOST_CHECK_THROW(parse({"-f", "x", "--format", bad}), ReportFormatError);
    }
    // 05.2: --format with --blocks is allowed for text/json/jsonl; only csv is a usage error.
    BOOST_CHECK_NO_THROW(parse({"-f", "x", "--format", "json", "--blocks", "4096"}));
    BOOST_CHECK_NO_THROW(parse({"-f", "x", "--format", "text", "--blocks", "4096"}));
    BOOST_CHECK_THROW(parse({"-f", "x", "--format", "csv", "--blocks", "4096"}), ReportFormatError);
    BOOST_CHECK_NO_THROW(parse({"-f", "x", "--blocks", "4096"}));
}

// ---- process-level ---------------------------------------------------------------------------------------

BOOST_AUTO_TEST_CASE(report_golden_random_fixture)
{
    const auto r = run_in_tests_dir("-q -f corpus/encrypted/enc_random_64k.bin");
    BOOST_CHECK_MESSAGE(r.exit_code == 0 && r.err.empty(), r.all());
    BOOST_CHECK_EQUAL(r.out, golden("random.txt"));
    BOOST_CHECK(contains(r.out, "Verdict:     Encrypted"));
}

BOOST_AUTO_TEST_CASE(report_golden_gzip_fixture)
{
    const auto r = run_in_tests_dir("-q -f corpus/compressed/c_words_gzip.gz");
    BOOST_CHECK_MESSAGE(r.exit_code == 0 && r.err.empty(), r.all());
    BOOST_CHECK_EQUAL(r.out, golden("gzip.txt"));
    BOOST_CHECK(contains(r.out, "Format:      gzip (Compressed)\n"));
    BOOST_CHECK(contains(r.out, "Verdict:     Compressed"));
}

BOOST_AUTO_TEST_CASE(report_golden_text_fixture)
{
    const auto r = run_in_tests_dir("-q -f fixtures/plain_text.txt");
    BOOST_CHECK_MESSAGE(r.exit_code == 0 && r.err.empty(), r.all());
    BOOST_CHECK_EQUAL(r.out, golden("text.txt"));
    BOOST_CHECK(contains(r.out, "Verdict:     Text"));
}

BOOST_AUTO_TEST_CASE(report_golden_empty_file)
{
    const auto r = run_in_tests_dir("-q -f corpus/empty/empty.bin");
    BOOST_CHECK_MESSAGE(r.exit_code == 0 && r.err.empty(), r.all());
    BOOST_CHECK_EQUAL(r.out, golden("empty.txt"));
    BOOST_CHECK(contains(r.out, "Verdict:     Empty"));
    BOOST_CHECK(contains(r.out, "Size:        0 bytes\n"));
    for (const char* bad : {"nan", "NaN", "inf", "-0"}) BOOST_CHECK_MESSAGE(!contains(r.out, bad), r.out);
    const auto j = run_in_tests_dir("-q --format json -f corpus/empty/empty.bin");
    BOOST_CHECK_MESSAGE(j.exit_code == 0 && valid_json(j.out) && contains(j.out, "\"verdict\":\"empty\""), j.all()); // 05.2: array of compact row objects
}

BOOST_AUTO_TEST_CASE(report_golden_time_line_not_in_golden)
{
    for (const char* g : {"random.txt", "gzip.txt", "text.txt", "empty.txt"}) {
        const std::string s = golden(g);
        BOOST_CHECK_MESSAGE(!s.empty() && !contains(s, "Time") && !contains(s, " ms"), g);
    }
}

BOOST_AUTO_TEST_CASE(report_exit_code_zero_on_success)
{
    for (const char* args : {"-q -f corpus/encrypted/enc_random_64k.bin", "-q -f corpus/compressed/c_words_gzip.gz",
                             "-q -f fixtures/plain_text.txt", "-q -f corpus/empty/empty.bin",
                             "-q --format json -f fixtures/plain_text.txt"}) {
        BOOST_CHECK_MESSAGE(run_in_tests_dir(args).exit_code == 0, args);
    }
}

BOOST_AUTO_TEST_CASE(report_stdout_only_banner_to_stderr)
{
    const auto r = run_in_tests_dir("-f fixtures/plain_text.txt");
    BOOST_REQUIRE_MESSAGE(r.exit_code == 0, r.all());
    BOOST_CHECK_MESSAGE(contains(r.err, "Please patience") && !contains(r.out, "Please patience"), r.all());
    BOOST_CHECK_EQUAL(r.out, golden("text.txt"));
    const auto q = run_in_tests_dir("-q -f fixtures/plain_text.txt");
    BOOST_CHECK_MESSAGE(q.err.empty(), q.all());
    const auto seq = run_in_tests_dir("-r uniform -s 1000");
    BOOST_CHECK_MESSAGE(contains(seq.err, "Please patience") && !contains(seq.out, "Please patience") &&
                            !contains(seq.out, "Random device"), seq.all());
}

BOOST_AUTO_TEST_CASE(report_applies_to_file_mode_default)
{
    const auto r = run_in_tests_dir("-q -f fixtures/plain_text.txt");
    BOOST_CHECK_MESSAGE(r.out.compare(0, 6, "File: ") == 0, r.all());
    const auto v = run_cli("-v");
    BOOST_CHECK_MESSAGE(v.exit_code == 0 && v.out == "0.0.3\n", v.all());
}

BOOST_AUTO_TEST_CASE(report_applies_to_random_distribution_mode)
{
    const auto r = run_cli("-q -r uniform -s 65536");
    BOOST_REQUIRE_MESSAGE(r.exit_code == 0, r.all());
    BOOST_CHECK_MESSAGE(contains(r.out, "Source:      uniform random generator\n") && !contains(r.out, "File:"), r.all());
    BOOST_CHECK_MESSAGE(contains(r.out, "Size:        65,536 bytes\n"), r.all());
    // The generator is not seedable: assert only that the Generator hint was applied (never Encrypted);
    // the deterministic Random verdict is covered by report_generator_hint_gives_random_verdict.
    BOOST_CHECK_MESSAGE(!contains(r.out, "Verdict:     Encrypted"), r.all());
    const auto linear = run_cli("-q -r linear -s 1000");
    BOOST_CHECK_MESSAGE(linear.exit_code == 0 && contains(linear.err, "deprecated") && contains(linear.out, "Source:"),
                        linear.all());
}

BOOST_AUTO_TEST_CASE(report_normal_distribution_mode_not_encrypted)
{
    const auto r = run_cli("-q -r normal -s 100000 -m 128 -d 20");
    BOOST_REQUIRE_MESSAGE(r.exit_code == 0, r.all());
    BOOST_CHECK_MESSAGE(contains(r.out, "Verdict:     Structured") || contains(r.out, "Verdict:     Unknown"), r.all());
    BOOST_CHECK_MESSAGE(contains(r.out, "normal random generator (mean 128, std-dev 20)"), r.all());
}

BOOST_AUTO_TEST_CASE(report_unreadable_file_exit_1)
{
    // 05.1 (ruling A2): a failed input item exits 2 now (1 is for usage errors). Name kept for 04.6 traceability.
    const auto r = run_cli("-q -f \"" + (fs::temp_directory_path() / "entropy_report_missing.bin").string() + "\"");
    BOOST_CHECK_MESSAGE(r.exit_code == 2 && r.out.empty() && contains(r.err, "Error: cannot read file"), r.all());
}

BOOST_AUTO_TEST_CASE(report_directory_argument_is_error)
{
    // 05.1: `-f <directory>` is a valid source now (walked, see test_batch_cli.cpp). What stays an error is a
    // directory named where a single file is required: a --files-from line (error row, exit 2, no crash).
    const std::string list = (fs::temp_directory_path() / "entropy_report_dirlist.txt").string();
    {
        std::ofstream out(list);
        out << fs::temp_directory_path().string() << "\n";
    }
    const auto r = run_cli("-q --files-from \"" + list + "\"");
    BOOST_CHECK_MESSAGE(r.exit_code == 2 && r.out.empty() && contains(r.err, "Error: cannot read file"), r.all());
    std::error_code ec;
    fs::remove(list, ec);
}

BOOST_AUTO_TEST_CASE(report_default_never_prints_file_content)
{
    Bytes data;
    const std::string secret = "SECRET-TOKEN-123 SECRET-TOKEN-123";
    data.assign(secret.begin(), secret.end());
    const TempFile f(data);
    for (const char* fmt : {"text", "json"}) {
        const auto r = run_cli(std::string("-q --format ") + fmt + " -f " + f.quoted());
        BOOST_CHECK_MESSAGE(r.exit_code == 0 && !contains(r.out, "SECRET-TOKEN") && !contains(r.err, "SECRET-TOKEN"), r.all());
    }
}

BOOST_AUTO_TEST_CASE(report_format_json_via_cli)
{
    const auto r = run_in_tests_dir("-q --format json -f corpus/compressed/c_words_gzip.gz");
    BOOST_REQUIRE_MESSAGE(r.exit_code == 0 && r.err.empty(), r.all());
    BOOST_CHECK_MESSAGE(valid_json(r.out), r.all());
    // 05.2: `--format json` is always one array of compact schema-1 row objects (was one 04.6 object).
    BOOST_CHECK_EQUAL(r.out.compare(0, 2, "[\n"), 0);
    BOOST_CHECK(contains(r.out, "\"path\":\"corpus/compressed/c_words_gzip.gz\""));
    BOOST_CHECK(contains(r.out, "\"magic\":\"gzip\""));
    BOOST_CHECK(contains(r.out, "\"verdict\":\"compressed\""));
    BOOST_CHECK(contains(r.out, "\"size\":99872,"));
    const auto g = run_cli("-q --format json -r uniform -s 4096");
    BOOST_CHECK_MESSAGE(g.exit_code == 0 && valid_json(g.out) && contains(g.out, "\"path\":\"uniform random generator\""),
                        g.all());
    const auto t = run_in_tests_dir("-q --format text -f fixtures/plain_text.txt");
    BOOST_CHECK_EQUAL(t.out, golden("text.txt"));
}

BOOST_AUTO_TEST_CASE(report_format_invalid_value_exit_1)
{
    for (const char* args : {"--format xml -f x", "--format JSON -f x", "--format '' -f x", "--format xml -r uniform -s 10"}) {
        const auto r = run_cli(args);
        BOOST_CHECK_MESSAGE(r.exit_code == 1 && r.out.empty() && contains(r.err, "Error: invalid --format value") &&
                                contains(r.err, "text|json|jsonl|csv"), args << "\n" << r.all());
    }
}

BOOST_AUTO_TEST_CASE(report_format_with_blocks_is_error)
{
    // 05.2 (ruling A5): only csv + --blocks is an error now; json/jsonl nest regions (see test_output_formats.cpp).
    const auto r = run_in_tests_dir("--format csv --blocks 4096 -f fixtures/plain_text.txt");
    BOOST_CHECK_MESSAGE(r.exit_code == 1 && r.out.empty() && contains(r.err, "--format") && contains(r.err, "--blocks"),
                        r.all());
    const auto j = run_in_tests_dir("-q --format json --blocks 4096 -f fixtures/plain_text.txt");
    BOOST_CHECK_MESSAGE(j.exit_code == 0 && contains(j.out, "\"regions\":["), j.all());
    const auto ok = run_in_tests_dir("-q --blocks 64 -f fixtures/plain_text.txt");
    BOOST_CHECK_MESSAGE(ok.exit_code == 0 && contains(ok.out, "Offset(hex)"), ok.all());
}

BOOST_AUTO_TEST_CASE(report_legacy_flag_is_rejected)
{
    const auto r = run_in_tests_dir("--legacy -f fixtures/plain_text.txt");
    BOOST_CHECK_MESSAGE(contains(r.out, "Program option error") && !contains(r.out, "Verdict:"), r.all());
    const auto help = run_cli("-h");
    BOOST_CHECK_MESSAGE(!contains(help.out, "legacy"), help.out);
}

BOOST_AUTO_TEST_CASE(report_cli_help_documents_format)
{
    const auto r = run_cli("-h");
    BOOST_CHECK_MESSAGE(r.exit_code == 0 && contains(r.out, "--format") && contains(r.out, "text, json") && contains(r.out, "jsonl") && contains(r.out, "csv") &&
                            contains(r.out, "[uniform|normal]"), r.out);
}

BOOST_AUTO_TEST_CASE(report_awkward_file_name_text_and_json)
{
    // Quote, backslash, newline, ESC and an invalid UTF-8 byte in the file name.
    const TempFile f(random_bytes(2048), "q\"b\\s\nesc\x1b" "x\xFF.bin");
    const auto t = run_cli("-q -f " + f.quoted());
    BOOST_REQUIRE_MESSAGE(t.exit_code == 0, t.all());
    BOOST_CHECK(t.out.find('\x1b') == std::string::npos);
    BOOST_CHECK_MESSAGE(contains(t.out, "q\"b\\s\\x0aesc\\x1bx\xFF.bin\n"), t.out);
    const auto lines = split_lines(t.out);
    BOOST_REQUIRE_GE(lines.size(), 10u);
    BOOST_CHECK_MESSAGE(lines[0].compare(0, 5, "File:") == 0 && lines[1].compare(0, 5, "Size:") == 0, t.out);
    const auto j = run_cli("-q --format json -f " + f.quoted());
    BOOST_REQUIRE_MESSAGE(j.exit_code == 0, j.all());
    BOOST_CHECK_MESSAGE(valid_json(j.out), j.out);
    BOOST_CHECK(contains(j.out, "q\\\"b\\\\s\\nesc\\u001bx\\ufffd.bin"));
    // 05.2: the invalid byte is recoverable from path_b64 (was `name_valid_utf8: false`).
    BOOST_CHECK(contains(j.out, "\"path_b64\":\""));
}

#if !defined(_WIN32)
BOOST_AUTO_TEST_CASE(report_cancelled_scan_exit_130_no_report)
{
    // A 4 GiB sparse file keeps the child busy for seconds; SIGINT arrives after 500 ms.
    const TempFile f(Bytes{}, "big");
    std::error_code ec;
    fs::resize_file(f.path(), std::uintmax_t{4} << 30, ec);
    if (ec) {
        BOOST_TEST_MESSAGE("cannot create sparse file (" << ec.message() << "): cancel test skipped");
        return;
    }
    const fs::path out_path = f.path().string() + ".out", err_path = f.path().string() + ".err";
    const pid_t pid = ::fork();
    BOOST_REQUIRE(pid >= 0);
    if (pid == 0) {
        const int o = ::open(out_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        const int e = ::open(err_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        ::dup2(o, 1);
        ::dup2(e, 2);
        const std::string file = f.path().string();
        ::execl(ENTROPY_CALCULATOR_EXE, ENTROPY_CALCULATOR_EXE, "-q", "-f", file.c_str(), static_cast<char*>(nullptr));
        ::_exit(127);
    }
    ::usleep(500 * 1000);
    ::kill(pid, SIGINT);
    int status = 0;
    BOOST_REQUIRE_EQUAL(::waitpid(pid, &status, 0), pid);
    const std::string out = slurp(out_path), err = slurp(err_path);
    BOOST_CHECK_MESSAGE(WIFEXITED(status) && WEXITSTATUS(status) == 130,
                        "status=" << status << "\nstdout:\n" << out << "stderr:\n" << err);
    BOOST_CHECK_MESSAGE(contains(err, "cancelled"), err);
    BOOST_CHECK_MESSAGE(out.empty(), "no report on cancel:\n" << out);
}
#endif

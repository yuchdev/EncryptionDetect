// Story 03.3: CLI `--blocks` mode.
//
// Test classification:
//  - parse_size_* / parse_tolerance_*: unit tests of entropy_calculator/size_parser.h (normal, edge,
//    invalid, overflow). On failure first check parse_size() digit/suffix loop and its overflow guards.
//  - blocks_option_defaults / blocks_explicit_stride_used / *_rejected / tolerance_with_raw_*:
//    unit tests of CommandLineParams (parser called directly). On failure first check
//    CommandLineParams::read_blocks_params() and the order of checks in read_params().
//  - blocks_errors_use_logic_error_and_exit_1, existing_modes_unchanged_*, blocks_help_*: process-level
//    tests of the built entropy_calculator (ENTROPY_CALCULATOR_EXE); stdout and stderr captured apart.
//  - bar_*: unit tests of render_bar() (block_table.h). On failure first check the eighths rounding.
//  - blocks_* output tests: integration (process + temp files, compared with a direct
//    block_entropy_file + summarise call). Boundary: stdout table format. On failure first check
//    render_table() and calculate_blocks_entropy() in main.cpp; the failure message prints stdout/stderr.
//  - blocks_unreadable_file_exits_1 / blocks_cancel_exits_130_no_result: file-system and POSIX signal
//    boundary (the cancel test sends SIGINT to a child scanning a 4 GiB sparse file).
//  - All randomised data uses a fixed seed (kSeed), printed in failure messages.

#include <boost/test/unit_test.hpp>

#include <entropy/block_entropy.h>
#include <entropy/region_summary.h>
#include <entropy_calculator/block_table.h>
#include <entropy_calculator/command_line_parser.h>
#include <entropy_calculator/size_parser.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace {

constexpr std::uint32_t kSeed = 20261114u;
using Bytes = std::vector<std::uint8_t>;

Bytes random_bytes(std::size_t n)
{
    std::mt19937 gen(kSeed);
    Bytes v(n);
    for (auto& b : v) b = static_cast<std::uint8_t>(gen() & 0xFFu);
    return v;
}

Bytes text_bytes(std::size_t n)
{
    static const char alphabet[] = "etaoinshrdlucmfwypvbgkq"; // 23 symbols, about 4.52 bits
    std::mt19937 gen(kSeed + 1);
    Bytes v(n);
    for (auto& b : v) b = static_cast<std::uint8_t>(alphabet[gen() % 23]);
    return v;
}

/// 64 KiB zeros, 64 KiB random, 64 KiB text (196608 bytes = 48 blocks of 4096).
Bytes three_plateau()
{
    Bytes v(65536, 0);
    const Bytes r = random_bytes(65536);
    const Bytes t = text_bytes(65536);
    v.insert(v.end(), r.begin(), r.end());
    v.insert(v.end(), t.begin(), t.end());
    return v;
}

/// Temporary file removed on destruction.
class TempFile {
public:
    explicit TempFile(const Bytes& data, const char* tag = "blk")
    {
        static int counter = 0;
        path_ = fs::temp_directory_path() /
                (std::string("entropy_blocks_") + tag + "_" + std::to_string(++counter) + "_" +
                 std::to_string(
#if defined(_WIN32)
                     0
#else
                     static_cast<long>(::getpid())
#endif
                         ) + ".bin");
        std::ofstream out(path_, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    }
    ~TempFile()
    {
        std::error_code ec;
        fs::permissions(path_, fs::perms::owner_read | fs::perms::owner_write, ec);
        fs::remove(path_, ec);
    }
    TempFile(const TempFile&) = delete;
    TempFile& operator=(const TempFile&) = delete;
    const fs::path& path() const { return path_; }
    std::string quoted() const { return "\"" + path_.string() + "\""; }

private:
    fs::path path_;
};

struct CliResult {
    int exit_code = -1;
    std::string out; ///< stdout only
    std::string err; ///< stderr only
    std::string all() const { return "stdout:\n" + out + "stderr:\n" + err; }
};

std::string slurp(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

/// Run the CLI with already shell-safe arguments, capturing stdout and stderr separately.
CliResult run_cli(const std::string& args)
{
    static int counter = 0;
    const fs::path err_path =
        fs::temp_directory_path() / ("entropy_blocks_stderr_" + std::to_string(++counter) + "_" +
                                     std::to_string(static_cast<long>(::getpid())) + ".txt");
    CliResult r;
    const std::string cmd = std::string("\"") + ENTROPY_CALCULATOR_EXE + "\" " + args + " 2>\"" + err_path.string() + "\"";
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

entropy::CommandLineParams parse(std::vector<std::string> args)
{
    args.insert(args.begin(), "prog");
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(&a[0]);
    entropy::CommandLineParams p;
    p.read_params(static_cast<int>(argv.size()), argv.data());
    return p;
}

/// Predicate for BOOST_CHECK_EXCEPTION: std::logic_error whose message contains every needle.
struct MessageHas {
    explicit MessageHas(std::vector<std::string> n) : needles(std::move(n)) {}
    std::vector<std::string> needles;
    bool operator()(const std::logic_error& e) const
    {
        const std::string w = e.what();
        for (const auto& n : needles) {
            if (w.find(n) == std::string::npos) return false;
        }
        return true;
    }
};

void check_rejected(const std::vector<std::string>& args, std::vector<std::string> needles)
{
    BOOST_CHECK_EXCEPTION(parse(args), std::logic_error, MessageHas{std::move(needles)});
}

// ---- table parsing -------------------------------------------------------------------------

struct Row {
    std::string hex;
    std::uint64_t offset = 0, length = 0;
    double entropy = 0.0;
    bool partial = false;
};

std::vector<std::string> split_lines(const std::string& s)
{
    std::vector<std::string> lines;
    std::istringstream in(s);
    std::string l;
    while (std::getline(in, l)) lines.push_back(l);
    return lines;
}

std::string ltrim(const std::string& s)
{
    const auto p = s.find_first_not_of(' ');
    return p == std::string::npos ? std::string() : s.substr(p);
}

bool is_data_line(const std::string& l) { return ltrim(l).rfind("0x", 0) == 0; }

std::vector<Row> parse_rows(const std::string& out)
{
    std::vector<Row> rows;
    for (const auto& l : split_lines(out)) {
        if (!is_data_line(l)) continue;
        std::istringstream in(l);
        Row r;
        in >> r.hex >> r.offset >> r.length >> r.entropy;
        r.partial = l.find("partial") != std::string::npos;
        rows.push_back(r);
    }
    return rows;
}

/// Decode UTF-8 to code points; clears `ok` on malformed input.
std::vector<std::uint32_t> decode_utf8(const std::string& s, bool& ok)
{
    std::vector<std::uint32_t> cps;
    ok = true;
    for (std::size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        std::size_t len = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 0;
        if (len == 0 || i + len > s.size()) { ok = false; return cps; }
        std::uint32_t cp = len == 1 ? c : (c & (0xFFu >> (len + 1)));
        for (std::size_t k = 1; k < len; ++k) {
            const unsigned char cc = static_cast<unsigned char>(s[i + k]);
            if ((cc & 0xC0) != 0x80) { ok = false; return cps; }
            cp = (cp << 6) | (cc & 0x3Fu);
        }
        cps.push_back(cp);
        i += len;
    }
    return cps;
}

std::size_t filled_cells(const std::string& bar)
{
    bool ok = true;
    const auto cps = decode_utf8(bar, ok);
    return static_cast<std::size_t>(std::count_if(cps.begin(), cps.end(), [](std::uint32_t c) { return c != ' '; }));
}

std::size_t display_width(const std::string& s)
{
    bool ok = true;
    return decode_utf8(s, ok).size();
}

std::vector<entropy::BlockResult> library_blocks(const fs::path& p, std::size_t block, std::size_t stride)
{
    entropy::BlockOptions o;
    o.block_size = block;
    o.stride = stride;
    const auto r = entropy::block_entropy_file(p.string(), o);
    BOOST_REQUIRE(r.status == entropy::ScanStatus::Ok);
    return r.blocks;
}

} // namespace

// ============================================================================================
// Parsing and sizes
// ============================================================================================

BOOST_AUTO_TEST_CASE(parse_size_plain_decimal)
{
    BOOST_CHECK_EQUAL(entropy::parse_size("4096"), 4096u);
    BOOST_CHECK_EQUAL(entropy::parse_size("1"), 1u);
    BOOST_CHECK_EQUAL(entropy::parse_size("0004096"), 4096u);
}

BOOST_AUTO_TEST_CASE(parse_size_suffix_k_and_m)
{
    BOOST_CHECK_EQUAL(entropy::parse_size("64k"), 65536u);
    BOOST_CHECK_EQUAL(entropy::parse_size("1m"), 1048576u);
    BOOST_CHECK_EQUAL(entropy::parse_size("1k"), 1024u);
}

BOOST_AUTO_TEST_CASE(parse_size_suffix_uppercase_accepted_per_ruling)
{
    // Ruling: k/m in either case are accepted (powers of 1024).
    BOOST_CHECK_EQUAL(entropy::parse_size("64K"), 65536u);
    BOOST_CHECK_EQUAL(entropy::parse_size("1M"), 1048576u);
}

BOOST_AUTO_TEST_CASE(parse_size_overflow_rejected)
{
    for (const char* text : {"99999999999999999999", "18446744073709551616", "18446744073709551615k",
                             "17592186044416m", "18014398509481984k"}) {
        BOOST_CHECK_EXCEPTION(entropy::parse_size(text, "--blocks"), entropy::BlocksOptionError,
                              MessageHas({"too large", "--blocks"}));
    }
    if (sizeof(std::size_t) == 8) {
        BOOST_CHECK_EQUAL(entropy::parse_size("18446744073709551615"), std::numeric_limits<std::size_t>::max());
        BOOST_CHECK_EQUAL(entropy::parse_size("17592186044415m"), std::size_t{17592186044415ull} * 1048576u);
    }
    // Nothing wraps at the CLI either: exit 1 with a clear message on stderr.
    const auto r = run_cli("--blocks 18446744073709551615k -f x");
    BOOST_CHECK_MESSAGE(r.exit_code == 1 && r.err.find("too large") != std::string::npos, r.all());
}

BOOST_AUTO_TEST_CASE(parse_size_zero_rejected)
{
    for (const char* text : {"0", "0k", "0m", "000"}) {
        BOOST_CHECK_EXCEPTION(entropy::parse_size(text), entropy::BlocksOptionError, MessageHas({"greater than zero"}));
    }
    check_rejected({"--blocks", "0", "-f", "x"}, {"--blocks", "zero"});
    check_rejected({"--blocks", "4k", "--stride", "0", "-f", "x"}, {"--stride", "zero"});
}

BOOST_AUTO_TEST_CASE(parse_size_malformed_rejected)
{
    for (const char* text : {"", "k", "m", "-5", "+5", "1.5k", "12x", "0x10", "4 k", " 4", "4 ", "4kk", "4kb", "k4",
                             "1e3", "1,000"}) {
        BOOST_CHECK_MESSAGE(
            [&] { try { entropy::parse_size(text); } catch (const entropy::BlocksOptionError&) { return true; } return false; }(),
            "accepted malformed size '" << text << "'");
    }
}

BOOST_AUTO_TEST_CASE(parse_size_unknown_suffix_rejected)
{
    // Ruling: only k and m.
    for (const char* text : {"1g", "1G", "1t", "1T", "1b"}) {
        BOOST_CHECK_EXCEPTION(entropy::parse_size(text), entropy::BlocksOptionError, MessageHas({"invalid"}));
    }
}

BOOST_AUTO_TEST_CASE(parse_tolerance_valid_values)
{
    BOOST_CHECK_EQUAL(entropy::parse_tolerance("0.25"), 0.25);
    BOOST_CHECK_EQUAL(entropy::parse_tolerance("0"), 0.0);
    BOOST_CHECK_EQUAL(entropy::parse_tolerance("1"), 1.0);
    BOOST_CHECK_EQUAL(entropy::parse_tolerance("1e-1"), 0.1);
    BOOST_CHECK(!std::signbit(entropy::parse_tolerance("-0")));
}

BOOST_AUTO_TEST_CASE(parse_tolerance_invalid_rejected)
{
    for (const char* text : {"-0.1", "-1", "nan", "NaN", "inf", "-inf", "Infinity", "abc", "", "0.5x", " 0.5", "0x1p3",
                             "1e999", ".", "--1"}) {
        BOOST_CHECK_MESSAGE(
            [&] { try { entropy::parse_tolerance(text); } catch (const entropy::BlocksOptionError&) { return true; } return false; }(),
            "accepted invalid tolerance '" << text << "'");
    }
}

BOOST_AUTO_TEST_CASE(blocks_option_defaults)
{
    const auto p = parse({"--blocks", "4096", "-f", "x"});
    BOOST_CHECK(p.is_blocks());
    BOOST_CHECK_EQUAL(p.block_options().block_size, 4096u);
    BOOST_CHECK_EQUAL(p.block_options().stride, 4096u); // default stride = block size
    BOOST_CHECK_EQUAL(p.tolerance(), 0.25);
    BOOST_CHECK(!p.is_raw());
    BOOST_CHECK(!parse({"-f", "x"}).is_blocks());
}

BOOST_AUTO_TEST_CASE(blocks_explicit_stride_used)
{
    const auto p = parse({"--blocks", "4096", "--stride", "1k", "-f", "x"});
    BOOST_CHECK_EQUAL(p.block_options().block_size, 4096u);
    BOOST_CHECK_EQUAL(p.block_options().stride, 1024u);
    const auto q = parse({"--blocks", "64K", "--tolerance", "0.5", "-f", "x"});
    BOOST_CHECK_EQUAL(q.block_options().block_size, 65536u);
    BOOST_CHECK_EQUAL(q.tolerance(), 0.5);
    BOOST_CHECK(parse({"--blocks", "1m", "--raw", "-f", "x"}).is_raw());
}

// ============================================================================================
// Option validation
// ============================================================================================

BOOST_AUTO_TEST_CASE(blocks_without_file_rejected)
{
    check_rejected({"--blocks", "4096"}, {"--blocks", "-f"});
    check_rejected({"--blocks", "4096", "-r", "uniform", "-s", "100"}, {"--blocks", "-f"});
    check_rejected({"--blocks", "4096", "-s", "100"}, {"--blocks", "-f"});
    // Nothing is scanned: the CLI prints no table.
    const auto r = run_cli("--blocks 4096");
    BOOST_CHECK_MESSAGE(r.exit_code == 1 && r.out.empty() && r.err.find("--blocks") != std::string::npos &&
                            r.err.find("-f") != std::string::npos, r.all());
}

BOOST_AUTO_TEST_CASE(blocks_with_random_distribution_rejected)
{
    check_rejected({"--blocks", "4096", "-r", "uniform", "-s", "100"}, {"--blocks", "-r"});
    check_rejected({"--blocks", "4096", "-r", "uniform", "-s", "100", "-f", "x"}, {});
}

BOOST_AUTO_TEST_CASE(stride_without_blocks_rejected)
{
    check_rejected({"--stride", "4096", "-f", "x"}, {"--blocks"});
}

BOOST_AUTO_TEST_CASE(raw_without_blocks_rejected)
{
    check_rejected({"--raw", "-f", "x"}, {"--blocks"});
}

BOOST_AUTO_TEST_CASE(tolerance_without_blocks_rejected)
{
    check_rejected({"--tolerance", "0.5", "-f", "x"}, {"--blocks"});
}

BOOST_AUTO_TEST_CASE(tolerance_with_raw_rejected_or_ignored_per_ruling)
{
    // Ruling: --raw with --tolerance is an error (the tolerance would be silently meaningless).
    check_rejected({"--blocks", "4096", "--raw", "--tolerance", "0.5", "-f", "x"}, {"--raw", "--tolerance"});
}

BOOST_AUTO_TEST_CASE(blocks_errors_use_logic_error_and_exit_1)
{
    BOOST_CHECK_THROW(parse({"--blocks", "4096"}), std::logic_error);
    BOOST_CHECK_THROW(parse({"--blocks", "12x", "-f", "x"}), std::logic_error);
    for (const char* args : {"--blocks 4096", "--stride 8 -f x", "--raw -f x", "--tolerance 1 -f x", "--blocks 0 -f x",
                             "--blocks 4k --raw --tolerance 1 -f x", "--blocks 4k --tolerance nan -f x"}) {
        const auto r = run_cli(args);
        BOOST_CHECK_MESSAGE(r.exit_code == 1, args << "\n" << r.all());
        BOOST_CHECK_MESSAGE(r.out.empty() && !r.err.empty(), args << "\n" << r.all());
    }
}

BOOST_AUTO_TEST_CASE(existing_modes_unchanged_without_blocks)
{
    const TempFile f(random_bytes(5000), "exist");
    const auto file = run_cli("-f " + f.quoted());
    BOOST_CHECK_MESSAGE(file.exit_code == 0, file.all());
    // 04.6: the report replaced the old line-oriented output; the banner moved to stderr.
    BOOST_CHECK_MESSAGE(file.err.find("Please patience") != std::string::npos, file.all());
    for (const char* key : {"File:        ", "Size:        5,000 bytes", "Entropy:     ", "Chi-square:  ", "Verdict:     ",
                            "Min compressed size: "}) {
        BOOST_CHECK_MESSAGE(file.out.find(key) != std::string::npos, "missing '" << key << "'\n" << file.all());
    }
    BOOST_CHECK_MESSAGE(file.out.find("Offset(hex)") == std::string::npos, file.all());

    const auto uni = run_cli("-r uniform -s 2000");
    BOOST_CHECK_MESSAGE(uni.exit_code == 0 && uni.out.find("Size:        2,000 bytes") != std::string::npos &&
                            uni.out.find("Source:      uniform random generator") != std::string::npos, uni.all());

    const auto help = run_cli("-h");
    BOOST_CHECK_MESSAGE(help.exit_code == 0 && help.out.find("--random-distribution") != std::string::npos &&
                            help.out.find("[uniform|normal]") != std::string::npos, help.all());

    const auto ver = run_cli("-v");
    BOOST_CHECK_MESSAGE(ver.exit_code == 0 && ver.out == "0.0.3\n", ver.all());
}

BOOST_AUTO_TEST_CASE(blocks_help_lists_new_options)
{
    const auto r = run_cli("-h");
    BOOST_CHECK_MESSAGE(r.exit_code == 0, r.all());
    for (const char* opt : {"--blocks", "--stride", "--raw", "--tolerance"}) {
        BOOST_CHECK_MESSAGE(r.out.find(opt) != std::string::npos, "help lacks " << opt << "\n" << r.out);
    }
}

// ============================================================================================
// Output
// ============================================================================================

BOOST_AUTO_TEST_CASE(blocks_three_plateau_prints_three_region_rows)
{
    const TempFile f(three_plateau(), "plat");
    const auto r = run_cli("-q -f " + f.quoted() + " --blocks 4096");
    BOOST_REQUIRE_MESSAGE(r.exit_code == 0, r.all());
    BOOST_CHECK_MESSAGE(parse_rows(r.out).size() == 3, "seed=" << kSeed << "\n" << r.all());
}

BOOST_AUTO_TEST_CASE(blocks_region_row_has_hex_and_decimal_offset)
{
    const TempFile f(three_plateau(), "hex");
    const auto r = run_cli("-q -f " + f.quoted() + " --blocks 4096");
    const auto rows = parse_rows(r.out);
    BOOST_REQUIRE_MESSAGE(rows.size() == 3, r.all());
    BOOST_CHECK_EQUAL(rows[1].hex, "0x10000");
    BOOST_CHECK_EQUAL(rows[1].offset, 65536u);
    BOOST_CHECK_EQUAL(rows[1].length, 65536u);
    BOOST_CHECK_MESSAGE(rows[1].entropy > 7.9, "entropy " << rows[1].entropy);
    BOOST_CHECK_EQUAL(rows[2].hex, "0x20000");
    BOOST_CHECK_EQUAL(rows[2].offset, 131072u);
    BOOST_CHECK_MESSAGE(std::fabs(rows[2].entropy - 4.5) < 0.5, "entropy " << rows[2].entropy);
    BOOST_CHECK_MESSAGE(r.out.find("0x10000") != std::string::npos && r.out.find("65536") != std::string::npos, r.out);
}

BOOST_AUTO_TEST_CASE(blocks_region_rows_in_ascending_offset_order)
{
    const TempFile f(three_plateau(), "asc");
    const auto rows = parse_rows(run_cli("-q -f " + f.quoted() + " --blocks 4096 --raw").out);
    BOOST_REQUIRE(!rows.empty());
    BOOST_CHECK_EQUAL(rows.front().offset, 0u);
    for (std::size_t i = 1; i < rows.size(); ++i) BOOST_CHECK(rows[i - 1].offset < rows[i].offset);
    const auto regions = parse_rows(run_cli("-q -f " + f.quoted() + " --blocks 4096").out);
    BOOST_REQUIRE(!regions.empty());
    BOOST_CHECK_EQUAL(regions.front().offset, 0u);
}

BOOST_AUTO_TEST_CASE(blocks_table_columns_aligned)
{
    // Offsets with 1, 5 and 9 hex digits and lengths/entropies of differing widths.
    std::vector<entropy::TableRow> rows = {
        {0, 4096, 0.0, false}, {0x10000, 65536, 4.5, false}, {0x123456789ull, 123456789, 7.9999, true}};
    const std::string table = entropy::render_table(rows);
    const auto lines = split_lines(table);
    BOOST_REQUIRE_EQUAL(lines.size(), 4u);

    auto token_ends = [](const std::string& l) {
        std::vector<std::size_t> ends;
        for (std::size_t i = 0; i < l.size(); ++i) {
            if (l[i] != ' ' && (i + 1 == l.size() || l[i + 1] == ' ')) ends.push_back(i + 1);
        }
        return ends;
    };
    auto token_start = [](const std::string& l, int index) {
        int seen = -1;
        for (std::size_t i = 0; i < l.size(); ++i) {
            if (l[i] != ' ' && (i == 0 || l[i - 1] == ' ') && ++seen == index) return i;
        }
        return std::string::npos;
    };
    const auto header = token_ends(lines[0]);
    BOOST_REQUIRE(header.size() >= 5);
    for (std::size_t i = 1; i < lines.size(); ++i) {
        const auto ends = token_ends(lines[i]);
        BOOST_REQUIRE_MESSAGE(ends.size() >= 4, lines[i]);
        for (int c = 0; c < 4; ++c) {
            BOOST_CHECK_MESSAGE(ends[c] == header[c], "column " << c << " misaligned in: " << lines[i] << "\nheader: " << lines[0]);
        }
    }
    // Rows with a non-empty bar start it where the header's bar column starts.
    for (std::size_t i = 2; i < lines.size(); ++i) {
        BOOST_CHECK_EQUAL(token_start(lines[i], 4), token_start(lines[0], 4));
    }
    // The same property on real CLI output (rows of differing digit counts need a larger file).
    const TempFile f(three_plateau(), "align");
    const auto r = run_cli("-q -f " + f.quoted() + " --blocks 4096 --raw");
    const auto cli_lines = split_lines(r.out);
    BOOST_REQUIRE(cli_lines.size() > 3);
    const auto cli_header = token_ends(cli_lines[0]);
    for (std::size_t i = 1; i < cli_lines.size(); ++i) {
        const auto ends = token_ends(cli_lines[i]);
        for (int c = 0; c < 4; ++c) BOOST_CHECK_MESSAGE(ends[c] == cli_header[c], cli_lines[i]);
    }
}

BOOST_AUTO_TEST_CASE(blocks_raw_prints_one_row_per_block)
{
    const TempFile f(three_plateau(), "raw");
    const auto r = run_cli("-q -f " + f.quoted() + " --blocks 4096 --raw");
    BOOST_REQUIRE_MESSAGE(r.exit_code == 0, r.all());
    BOOST_CHECK_EQUAL(parse_rows(r.out).size(), 48u);
}

BOOST_AUTO_TEST_CASE(blocks_raw_partial_final_block_marked)
{
    const TempFile f(random_bytes(10000), "tail");
    const auto r = run_cli("-q -f " + f.quoted() + " --blocks 4096 --raw");
    const auto rows = parse_rows(r.out);
    BOOST_REQUIRE_MESSAGE(rows.size() == 3, r.all());
    BOOST_CHECK(!rows[0].partial && !rows[1].partial);
    BOOST_CHECK(rows[2].partial);
    BOOST_CHECK_EQUAL(rows[2].length, 10000u - 2 * 4096u);
    BOOST_CHECK_EQUAL(rows[2].offset, 8192u);
}

BOOST_AUTO_TEST_CASE(blocks_tolerance_changes_region_count)
{
    const TempFile f(three_plateau(), "tol");
    const std::string base = "-q -f " + f.quoted() + " --blocks 4096";
    const auto def = parse_rows(run_cli(base).out).size();
    const auto huge = parse_rows(run_cli(base + " --tolerance 100").out).size();
    const auto zero = parse_rows(run_cli(base + " --tolerance 0").out).size();
    BOOST_CHECK_EQUAL(huge, 1u);
    BOOST_CHECK_MESSAGE(zero >= def, "zero=" << zero << " default=" << def << " seed=" << kSeed);
    BOOST_CHECK_GT(zero, 3u);
}

BOOST_AUTO_TEST_CASE(blocks_stride_smaller_than_block_prints_rows)
{
    const TempFile f(three_plateau(), "stride");
    const auto r = run_cli("-q -f " + f.quoted() + " --blocks 4096 --stride 2k --raw");
    BOOST_REQUIRE_MESSAGE(r.exit_code == 0, r.all());
    const auto rows = parse_rows(r.out);
    const auto lib = library_blocks(f.path(), 4096, 2048);
    BOOST_REQUIRE_EQUAL(rows.size(), lib.size());
    for (std::size_t i = 0; i < rows.size(); ++i) {
        BOOST_CHECK_EQUAL(rows[i].offset, lib[i].offset);
        BOOST_CHECK_EQUAL(rows[i].length, lib[i].length);
        BOOST_CHECK_SMALL(rows[i].entropy - lib[i].entropy, 5.1e-5);
    }
}

BOOST_AUTO_TEST_CASE(blocks_output_matches_library_result)
{
    Bytes data = three_plateau();
    data.resize(data.size() + 1234, 0x5A); // add a partial tail
    const TempFile f(data, "lib");
    const auto blocks = library_blocks(f.path(), 4096, 4096);

    std::vector<std::pair<std::string, std::vector<entropy::TableRow>>> cases;
    {
        std::vector<entropy::TableRow> raw;
        for (const auto& b : blocks) raw.push_back({b.offset, b.length, b.entropy, b.partial});
        cases.push_back({" --raw", raw});
        std::vector<entropy::TableRow> reg;
        for (const auto& g : entropy::summarise(blocks, 0.25)) reg.push_back({g.offset, g.length, g.mean, g.partial});
        cases.push_back({"", reg});
        std::vector<entropy::TableRow> reg2;
        for (const auto& g : entropy::summarise(blocks, 0.5)) reg2.push_back({g.offset, g.length, g.mean, g.partial});
        cases.push_back({" --tolerance 0.5", reg2});
    }
    for (const auto& c : cases) {
        const auto r = run_cli("-q -f " + f.quoted() + " --blocks 4096" + c.first);
        const auto rows = parse_rows(r.out);
        BOOST_REQUIRE_MESSAGE(rows.size() == c.second.size(), c.first << "\n" << r.all());
        for (std::size_t i = 0; i < rows.size(); ++i) {
            BOOST_CHECK_EQUAL(rows[i].offset, c.second[i].offset);
            BOOST_CHECK_EQUAL(rows[i].length, c.second[i].length);
            BOOST_CHECK_SMALL(rows[i].entropy - c.second[i].entropy, 5.1e-5);
            BOOST_CHECK_EQUAL(rows[i].partial, c.second[i].partial);
        }
        // The CLI table is exactly the shared renderer applied to the library result.
        BOOST_CHECK_EQUAL(r.out, entropy::render_table(c.second));
    }
}

BOOST_AUTO_TEST_CASE(blocks_size_below_block_size_prints_single_row)
{
    const TempFile f(random_bytes(1000), "small");
    const auto r = run_cli("-q -f " + f.quoted() + " --blocks 4096");
    const auto rows = parse_rows(r.out);
    BOOST_REQUIRE_MESSAGE(rows.size() == 1, r.all());
    BOOST_CHECK_EQUAL(rows[0].offset, 0u);
    BOOST_CHECK_EQUAL(rows[0].length, 1000u);
    BOOST_CHECK(rows[0].partial);
}

BOOST_AUTO_TEST_CASE(blocks_empty_file_prints_no_rows_exit_0)
{
    const TempFile f(Bytes{}, "empty");
    for (const char* extra : {"", " --raw"}) {
        const auto r = run_cli("-q -f " + f.quoted() + " --blocks 4096" + extra);
        BOOST_CHECK_MESSAGE(r.exit_code == 0, r.all());
        BOOST_CHECK_MESSAGE(parse_rows(r.out).empty(), r.all());
        BOOST_CHECK_MESSAGE(r.out.find("Offset(hex)") != std::string::npos && r.out.find("no data") != std::string::npos, r.all());
    }
}

BOOST_AUTO_TEST_CASE(blocks_no_partial_result_on_error)
{
    const fs::path missing = fs::temp_directory_path() / "entropy_blocks_does_not_exist.bin";
    for (const char* extra : {"", " --raw"}) {
        const auto r = run_cli("-q -f \"" + missing.string() + "\" --blocks 4096" + extra);
        BOOST_CHECK_MESSAGE(r.exit_code == 2, r.all()); // 05.1: failed item = 2
        BOOST_CHECK_MESSAGE(r.out.empty(), "stdout must carry no result:\n" << r.all());
        BOOST_CHECK_MESSAGE(r.err.find("Error: cannot read file") != std::string::npos, r.all());
    }
}

BOOST_AUTO_TEST_CASE(blocks_output_has_no_file_content)
{
    // Distinctive printable payload: it must never be echoed.
    Bytes data;
    const std::string secret = "TOP-SECRET-PAYLOAD-1234567890";
    while (data.size() < 20000) data.insert(data.end(), secret.begin(), secret.end());
    const TempFile f(data, "secret");
    for (const char* extra : {"", " --raw"}) {
        const auto r = run_cli("-q -f " + f.quoted() + " --blocks 4096" + extra);
        BOOST_CHECK_MESSAGE(r.out.find("SECRET") == std::string::npos && r.err.find("SECRET") == std::string::npos, r.all());
        // Every line is the header or a data row; nothing else.
        const auto lines = split_lines(r.out);
        BOOST_CHECK(!lines.empty() && lines[0].find("Offset(hex)") != std::string::npos);
        for (std::size_t i = 1; i < lines.size(); ++i) BOOST_CHECK_MESSAGE(is_data_line(lines[i]), lines[i]);
    }
}

// ============================================================================================
// Bar rendering
// ============================================================================================

BOOST_AUTO_TEST_CASE(bar_width_is_always_20_characters)
{
    for (double e : {0.0, 0.1, 4.5, 7.99, 8.0}) {
        bool ok = false;
        const auto cps = decode_utf8(entropy::render_bar(e), ok);
        BOOST_CHECK_MESSAGE(ok, "invalid UTF-8 at " << e);
        BOOST_CHECK_MESSAGE(cps.size() == 20, "entropy " << e << " width " << cps.size());
    }
}

BOOST_AUTO_TEST_CASE(bar_zero_entropy_is_empty_bar)
{
    BOOST_CHECK_EQUAL(filled_cells(entropy::render_bar(0.0)), 0u);
    BOOST_CHECK_EQUAL(entropy::render_bar(0.0), std::string(20, ' '));
    BOOST_CHECK_EQUAL(filled_cells(entropy::render_bar(-0.0)), 0u);
}

BOOST_AUTO_TEST_CASE(bar_max_entropy_is_full_bar)
{
    BOOST_CHECK_EQUAL(filled_cells(entropy::render_bar(8.0)), 20u);
    std::string full;
    for (int i = 0; i < 20; ++i) full += "\xE2\x96\x88";
    BOOST_CHECK_EQUAL(entropy::render_bar(8.0), full);
}

BOOST_AUTO_TEST_CASE(bar_monotonic_in_entropy)
{
    std::size_t prev = 0;
    for (int i = 0; i <= 800; ++i) {
        const double e = i * 0.01;
        const std::string bar = entropy::render_bar(e);
        const std::size_t cells = filled_cells(bar);
        BOOST_CHECK_MESSAGE(cells >= prev, "filled length decreased at " << e);
        BOOST_CHECK_EQUAL(display_width(bar), 20u);
        prev = cells;
    }
    BOOST_CHECK_EQUAL(prev, 20u);
}

BOOST_AUTO_TEST_CASE(bar_clamps_out_of_range_values)
{
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    for (double e : {-0.5, -1.0, -inf, nan, 8.5, 100.0, inf, 1e300}) {
        const std::string bar = entropy::render_bar(e);
        BOOST_CHECK_MESSAGE(display_width(bar) == 20, "width for " << e);
    }
    BOOST_CHECK_EQUAL(filled_cells(entropy::render_bar(-1.0)), 0u);
    BOOST_CHECK_EQUAL(filled_cells(entropy::render_bar(nan)), 0u);
    BOOST_CHECK_EQUAL(filled_cells(entropy::render_bar(8.5)), 20u);
    BOOST_CHECK_EQUAL(entropy::render_bar(inf), entropy::render_bar(8.0));
}

BOOST_AUTO_TEST_CASE(bar_uses_block_characters_utf8)
{
    for (double e : {0.05, 0.4, 2.2, 4.5, 7.99, 8.0}) {
        bool ok = false;
        const auto cps = decode_utf8(entropy::render_bar(e), ok);
        BOOST_REQUIRE(ok);
        for (std::uint32_t cp : cps) {
            BOOST_CHECK_MESSAGE(cp == ' ' || (cp >= 0x2580 && cp <= 0x259F), "code point U+" << std::hex << cp);
        }
    }
    // Full cell is U+2588 specifically.
    bool ok = false;
    BOOST_CHECK_EQUAL(decode_utf8(entropy::render_bar(8.0), ok).front(), 0x2588u);
}

BOOST_AUTO_TEST_CASE(bar_fractional_cell_uses_partial_block)
{
    // 0.05 bits = 0.125 cells = 1/8: left one-eighth block U+258F, then padding.
    bool ok = false;
    auto cps = decode_utf8(entropy::render_bar(0.05), ok);
    BOOST_REQUIRE(ok);
    BOOST_CHECK_EQUAL(cps[0], 0x258Fu);
    BOOST_CHECK_EQUAL(cps[1], static_cast<std::uint32_t>(' '));
    // 3.9 bits = 9.75 cells: 9 full, 6/8 (U+258A), rounding to nearest eighth.
    cps = decode_utf8(entropy::render_bar(3.9), ok);
    for (int i = 0; i < 9; ++i) BOOST_CHECK_EQUAL(cps[i], 0x2588u);
    BOOST_CHECK_EQUAL(cps[9], 0x258Au);
    // Round-half pinned: half away from zero. 0.375 bits = 7.5 eighths -> 8 (a full cell); just below -> 7/8.
    cps = decode_utf8(entropy::render_bar(0.375), ok);
    BOOST_CHECK_EQUAL(cps[0], 0x2588u);
    cps = decode_utf8(entropy::render_bar(0.3749), ok);
    BOOST_CHECK_EQUAL(cps[0], 0x2589u);
}

BOOST_AUTO_TEST_CASE(bar_plateaus_distinguishable)
{
    const auto a = entropy::render_bar(0.0), b = entropy::render_bar(4.5), c = entropy::render_bar(8.0);
    BOOST_CHECK(a != b);
    BOOST_CHECK(b != c);
    BOOST_CHECK(a != c);
    BOOST_CHECK(entropy::render_bar(0.01) != entropy::render_bar(0.3)); // sanity: low values differ too
}

BOOST_AUTO_TEST_CASE(bar_ascii_fallback_per_ruling)
{
    // Ruling: UTF-8 always, no ASCII fallback, also when stdout is a pipe (popen here).
    const TempFile f(three_plateau(), "utf8");
    const auto r = run_cli("-q -f " + f.quoted() + " --blocks 4096");
    BOOST_CHECK_MESSAGE(r.out.find("\xE2\x96\x88") != std::string::npos, "no U+2588 in piped output:\n" << r.out);
    bool ok = false;
    decode_utf8(r.out, ok);
    BOOST_CHECK(ok);
}

// ============================================================================================
// File errors and cancellation
// ============================================================================================

BOOST_AUTO_TEST_CASE(blocks_unreadable_file_exits_1)
{
    // 05.1 (ruling A2): a file that cannot be read exits 2 (1 is for usage errors). Name kept for 03.3 traceability.
    const fs::path missing = fs::temp_directory_path() / "entropy_blocks_missing_file.bin";
    const auto r = run_cli("-f \"" + missing.string() + "\" --blocks 4096");
    BOOST_CHECK_MESSAGE(r.exit_code == 2 && r.out.empty() && !r.err.empty(), r.all());
    BOOST_CHECK_MESSAGE(r.out.find("Offset(hex)") == std::string::npos, "table printed:\n" << r.all());

#if !defined(_WIN32)
    if (::geteuid() != 0) {
        const TempFile f(random_bytes(5000), "mode000");
        fs::permissions(f.path(), fs::perms::none);
        const auto r2 = run_cli("-f " + f.quoted() + " --blocks 4096");
        BOOST_CHECK_MESSAGE(r2.exit_code == 2 && r2.out.empty() && !r2.err.empty(), r2.all());
    } else {
        BOOST_TEST_MESSAGE("running as root: mode 000 case skipped");
    }
#endif
}

#if !defined(_WIN32)
BOOST_AUTO_TEST_CASE(blocks_cancel_exits_130_no_result)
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
        ::execl(ENTROPY_CALCULATOR_EXE, ENTROPY_CALCULATOR_EXE, "-q", "-f", file.c_str(), "--blocks", "4096",
                static_cast<char*>(nullptr));
        ::_exit(127);
    }
    ::usleep(500 * 1000);
    ::kill(pid, SIGINT);
    int status = 0;
    BOOST_REQUIRE_EQUAL(::waitpid(pid, &status, 0), pid);
    const std::string out = slurp(out_path), err = slurp(err_path);
    fs::remove(out_path, ec);
    fs::remove(err_path, ec);

    BOOST_CHECK_MESSAGE(WIFEXITED(status) && WEXITSTATUS(status) == 130,
                        "status=" << status << " (exited=" << WIFEXITED(status) << ")\nstdout:\n" << out << "stderr:\n" << err);
    BOOST_CHECK_MESSAGE(err.find("cancelled") != std::string::npos, err);
    BOOST_CHECK_MESSAGE(out.empty(), "no table on cancel:\n" << out);
}
#endif

BOOST_AUTO_TEST_CASE(blocks_progress_does_not_pollute_stdout)
{
    // Without -q: progress (if the terminal allows it) and the banner go to stderr only.
    const TempFile f(three_plateau(), "prog");
    const auto r = run_cli("-f " + f.quoted() + " --blocks 4096");
    BOOST_REQUIRE_MESSAGE(r.exit_code == 0, r.all());
    BOOST_CHECK_MESSAGE(r.out.find('\r') == std::string::npos && r.out.find("%") == std::string::npos &&
                            r.out.find("Please patience") == std::string::npos, r.all());
    const auto lines = split_lines(r.out);
    BOOST_REQUIRE(!lines.empty());
    BOOST_CHECK(lines[0].find("Offset(hex)") != std::string::npos);
    for (std::size_t i = 1; i < lines.size(); ++i) BOOST_CHECK_MESSAGE(is_data_line(lines[i]), lines[i]);
    BOOST_CHECK_EQUAL(lines.size() - 1, 3u);
    BOOST_CHECK_MESSAGE(r.err.find("Please patience") != std::string::npos, r.all());
}

BOOST_AUTO_TEST_CASE(blocks_quiet_flag_respected)
{
    const TempFile f(three_plateau(), "quiet");
    const auto r = run_cli("-q -f " + f.quoted() + " --blocks 4096");
    BOOST_REQUIRE_MESSAGE(r.exit_code == 0, r.all());
    BOOST_CHECK_MESSAGE(r.err.empty(), "-q must suppress the banner and progress:\n" << r.all());
    BOOST_CHECK_MESSAGE(r.out.find("Please patience") == std::string::npos, r.all());
    BOOST_CHECK_EQUAL(parse_rows(r.out).size(), 3u);
}

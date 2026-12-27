// Story 05.1: directory recursion and file lists (walker, glob matcher, --files-from, --max-size, exit codes).
//
// Test classification:
//  - glob_* / walk_glob_*: unit tests of GlobPattern/GlobSet (glob.h), pure string matching. On failure
//    first check GlobPattern::compile() tokenisation and the DP in GlobPattern::matches().
//  - walk_* (in-process): unit/integration tests of walk_directory() + run_batch() (batch_walker.h,
//    batch_scan.h) over fixture trees built at run time under ENTROPY_TEST_BINARY_DIR/batch_fixtures (RAII
//    removed, never committed). Boundary: the FileSystem seam (batch_fs.h); fakes (shuffled listing, counting,
//    canonical-path identity) replace it where the real OS order or inodes would hide the property.
//    On failure first check Walker::visit()/enter() and the failing item's reason code.
//  - files_from_* / parse_max_size_*: unit tests of read_file_list() (file_list.h) and parse_max_size()
//    plus process-level tests of the built entropy_calculator (ENTROPY_CALCULATOR_EXE) with stdin from a file.
//  - exit_code_* / diagnostics_* / existing_*: process-level tests; stdout and stderr captured apart. On failure
//    first check run_file_sources() in main.cpp and batch_exit_code().
//  - POSIX only (symlinks, FIFOs, chmod, fork/SIGINT): registered by CMake only when not WIN32; permission tests
//    skip with a logged reason when running as root; the sparse-file cancel test skips if the file cannot be made.
//  - All randomised data/orders use the fixed seed kSeed (printed in failure messages).

#include <boost/test/unit_test.hpp>

#if !defined(_WIN32)

#include <entropy_calculator/batch_fs.h>
#include <entropy_calculator/batch_options.h>
#include <entropy_calculator/batch_row.h>
#include <entropy_calculator/batch_scan.h>
#include <entropy_calculator/batch_text.h>
#include <entropy_calculator/batch_walker.h>
#include <entropy_calculator/command_line_parser.h>
#include <entropy_calculator/file_list.h>
#include <entropy_calculator/glob.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace entropy;

namespace {

constexpr std::uint32_t kSeed = 20261111u;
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

bool contains(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }

std::size_t count_of(const std::string& hay, const std::string& needle)
{
    std::size_t n = 0;
    for (std::size_t p = hay.find(needle); p != std::string::npos; p = hay.find(needle, p + needle.size())) ++n;
    return n;
}

bool running_as_root() { return ::geteuid() == 0; }

/// Single-quoted for sh (the text must not contain a single quote).
std::string q(const std::string& s) { return "'" + s + "'"; }

/// A fixture tree under the ctest build directory; removed (permissions restored first) on destruction.
class Tree {
public:
    Tree()
    {
        static int counter = 0;
        root_ = fs::path(ENTROPY_TEST_BINARY_DIR) / "batch_fixtures" /
                ("t" + std::to_string(++counter) + "_" + std::to_string(static_cast<long>(::getpid())));
        std::error_code ec;
        fs::remove_all(root_, ec);
        fs::create_directories(root_);
    }
    ~Tree()
    {
        std::error_code ec;
        for (fs::recursive_directory_iterator it(root_, fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec)) {
            if (it->is_symlink(ec)) continue;
            fs::permissions(it->path(), fs::perms::owner_all, fs::perm_options::add, ec);
        }
        fs::permissions(root_, fs::perms::owner_all, fs::perm_options::add, ec);
        // A second pass: directories that were unreadable on the first pass are readable now.
        for (fs::recursive_directory_iterator it(root_, fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec)) {
            if (it->is_symlink(ec)) continue;
            fs::permissions(it->path(), fs::perms::owner_all, fs::perm_options::add, ec);
        }
        fs::remove_all(root_, ec);
    }
    Tree(const Tree&) = delete;
    Tree& operator=(const Tree&) = delete;

    const fs::path& root() const { return root_; }
    fs::path path(const std::string& rel) const { return root_ / rel; }
    std::string str() const { return root_.string(); }

    /// Create (parents included) a file with `data` (default: 2 KiB of seeded random bytes).
    void file(const std::string& rel, const Bytes& data = random_bytes(2048)) const
    {
        fs::create_directories(path(rel).parent_path());
        std::ofstream out(path(rel), std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    }
    void text(const std::string& rel, const std::string& s) const { file(rel, Bytes(s.begin(), s.end())); }
    void dir(const std::string& rel) const { fs::create_directories(path(rel)); }
    void link(const std::string& rel, const std::string& target) const
    {
        fs::create_directories(path(rel).parent_path());
        BOOST_REQUIRE_MESSAGE(::symlink(target.c_str(), path(rel).c_str()) == 0, "symlink " << rel);
    }
    void fifo(const std::string& rel) const
    {
        fs::create_directories(path(rel).parent_path());
        BOOST_REQUIRE_MESSAGE(::mkfifo(path(rel).c_str(), 0600) == 0, "mkfifo " << rel);
    }
    void chmod_none(const std::string& rel) const { fs::permissions(path(rel), fs::perms::none); }

private:
    fs::path root_;
};

struct CliResult {
    int exit_code = -1;
    std::string out, err;
    std::string all() const { return "stdout:\n" + out + "stderr:\n" + err; }
};

/// Run the CLI with shell-safe `args`; stdin comes from `stdin_data` (empty file when none), working
/// directory `cwd` (or the current one), stdout and stderr captured apart. `timeout 20` guards hangs
/// (exit 124).
CliResult run_cli(const std::string& args, const std::string& stdin_data = std::string(), const std::string& cwd = std::string())
{
    static int counter = 0;
    const fs::path base = fs::path(ENTROPY_TEST_BINARY_DIR) / "batch_fixtures";
    fs::create_directories(base);
    const std::string id = std::to_string(++counter) + "_" + std::to_string(static_cast<long>(::getpid()));
    const fs::path err_path = base / ("stderr_" + id + ".txt");
    const fs::path in_path = base / ("stdin_" + id + ".txt");
    {
        std::ofstream in(in_path, std::ios::binary | std::ios::trunc);
        in.write(stdin_data.data(), static_cast<std::streamsize>(stdin_data.size()));
    }
    std::string cmd;
    if (!cwd.empty()) cmd += "cd " + q(cwd) + " && ";
    cmd += "timeout 20 " + q(ENTROPY_CALCULATOR_EXE) + " " + args + " < " + q(in_path.string()) + " 2> " + q(err_path.string());
    CliResult r;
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
    fs::remove(in_path, ec);
    return r;
}

/// Values of the `File:` lines of a text report stream, in output order.
std::vector<std::string> scanned_paths(const std::string& out)
{
    std::vector<std::string> v;
    std::istringstream in(out);
    std::string line;
    const std::string key = "File:        ";
    while (std::getline(in, line)) {
        if (line.compare(0, key.size(), key) == 0) v.push_back(line.substr(key.size()));
    }
    return v;
}

const FileSystem& real_fs()
{
    static const std::unique_ptr<FileSystem> f = make_boost_file_system();
    return *f;
}

std::vector<WorkItem> walk(const fs::path& root, const WalkOptions& o = WalkOptions(), const FileSystem* f = nullptr,
                           const WalkWarning& warn = WalkWarning())
{
    return walk_directory(root.string(), o, f ? *f : real_fs(), warn);
}

std::vector<std::string> rels(const std::vector<WorkItem>& items, WorkItem::Action only = WorkItem::Action::Scan)
{
    std::vector<std::string> v;
    for (const auto& i : items) {
        if (i.action == only) v.push_back(i.relative_path);
    }
    return v;
}

WalkOptions recursive()
{
    WalkOptions o;
    o.recursive = true;
    return o;
}

BatchOutcome scan(const std::vector<WorkItem>& items, const AnalyzeFunction& fn = AnalyzeFunction())
{
    BatchScanConfig c;
    c.fs = &real_fs();
    c.analyze = fn;
    return run_batch(items, c);
}

using Strings = std::vector<std::string>;

/// Wraps the real file system, shuffling every directory listing with a seeded generator.
class ShuffledFs final : public FileSystem {
public:
    explicit ShuffledFs(std::uint32_t seed) : gen_(seed) {}
    FileKind kind(const std::string& p, bool f, std::string& e) const override { return real_fs().kind(p, f, e); }
    bool list_directory(const std::string& p, Strings& n, std::string& e) const override
    {
        const bool ok = real_fs().list_directory(p, n, e);
        std::shuffle(n.begin(), n.end(), gen_);
        return ok;
    }
    std::optional<std::uint64_t> file_size(const std::string& p, std::string& e) const override { return real_fs().file_size(p, e); }
    std::string identity(const std::string& p, std::string& e) const override { return real_fs().identity(p, e); }
    std::string open_error(const std::string& p) const override { return real_fs().open_error(p); }

private:
    mutable std::mt19937 gen_;
};

/// Records which directories were listed.
class CountingFs final : public FileSystem {
public:
    FileKind kind(const std::string& p, bool f, std::string& e) const override { return real_fs().kind(p, f, e); }
    bool list_directory(const std::string& p, Strings& n, std::string& e) const override
    {
        listed.push_back(p);
        return real_fs().list_directory(p, n, e);
    }
    std::optional<std::uint64_t> file_size(const std::string& p, std::string& e) const override { return real_fs().file_size(p, e); }
    std::string identity(const std::string& p, std::string& e) const override { return real_fs().identity(p, e); }
    std::string open_error(const std::string& p) const override { return real_fs().open_error(p); }
    mutable Strings listed;
};

/// Identity = canonical path, as on Windows where inode numbers are unavailable.
class CanonicalIdFs final : public FileSystem {
public:
    FileKind kind(const std::string& p, bool f, std::string& e) const override { return real_fs().kind(p, f, e); }
    bool list_directory(const std::string& p, Strings& n, std::string& e) const override { return real_fs().list_directory(p, n, e); }
    std::optional<std::uint64_t> file_size(const std::string& p, std::string& e) const override { return real_fs().file_size(p, e); }
    std::string identity(const std::string& p, std::string& e) const override
    {
        std::error_code ec;
        const fs::path c = fs::canonical(p, ec);
        e = ec ? ec.message() : std::string();
        return ec ? std::string() : c.string();
    }
    std::string open_error(const std::string& p) const override { return real_fs().open_error(p); }
};

} // namespace

// ============================================================================================
// Glob matcher
// ============================================================================================

BOOST_AUTO_TEST_CASE(walk_glob_character_classes_and_question_mark)
{
    const auto m = [](const char* pat, const char* text) { return GlobPattern::compile(pat).matches(text); };
    BOOST_CHECK(m("a?c", "abc"));
    BOOST_CHECK(!m("a?c", "ac"));
    BOOST_CHECK(!m("a?c", "abbc"));
    BOOST_CHECK(!m("a?c", "a/c")); // ? never matches '/'
    BOOST_CHECK(m("[a-c]x", "bx"));
    BOOST_CHECK(!m("[a-c]x", "dx"));
    BOOST_CHECK(m("[!a]x", "bx"));
    BOOST_CHECK(!m("[!a]x", "ax"));
    BOOST_CHECK(m("[^a]x", "bx"));
    BOOST_CHECK(!m("[!a]x", "/x")); // a negated class still never matches '/'
    BOOST_CHECK(m("[]a]x", "]x")); // ']' first is a literal
    BOOST_CHECK(m("[a-c0-2]", "1"));
    BOOST_CHECK(m("\\*.txt", "*.txt")); // escaped star is literal
    BOOST_CHECK(!m("\\*.txt", "a.txt"));
    BOOST_CHECK(m("a\\?", "a?"));
    BOOST_CHECK(m("[\\]]", "]"));
    BOOST_CHECK(m("*", ""));
    BOOST_CHECK(m("a*b*c", "aXXbYYc"));
    BOOST_CHECK(!m("a*b*c", "aXXbYY"));
    BOOST_CHECK(m("*.bin", "x.bin"));
    BOOST_CHECK(!m("*.bin", "x.bin.bak"));
}

BOOST_AUTO_TEST_CASE(walk_include_star_does_not_cross_slash_when_path_matching)
{
    const auto m = [](const char* pat, const char* text) { return GlobPattern::compile(pat).matches(text); };
    BOOST_CHECK(m("a/*.bin", "a/x.bin"));
    BOOST_CHECK_MESSAGE(!m("a/*.bin", "a/b/x.bin"), "* must stop at '/'");
    BOOST_CHECK(m("a/**/*.bin", "a/x.bin"));
    BOOST_CHECK(m("a/**/*.bin", "a/b/c/x.bin"));
    BOOST_CHECK(!m("a/**/*.bin", "b/x.bin"));
    BOOST_CHECK(m("**/x.bin", "x.bin"));
    BOOST_CHECK(m("**/x.bin", "p/q/x.bin"));
    BOOST_CHECK(m("a/**", "a/b/c"));
    BOOST_CHECK(m("**", "p/q/r"));
    BOOST_CHECK_MESSAGE(!m("a**b", "a/b"), "** inside a segment behaves like *");
    BOOST_CHECK(m("a**b", "aXXb"));
    BOOST_CHECK(GlobPattern::compile("a/*.bin").matches_path());
    BOOST_CHECK(!GlobPattern::compile("*.bin").matches_path());

    // In a walk: a slash pattern matches the relative path, a slash-free one the basename.
    Tree t;
    t.file("x.bin");
    t.file("a/x.bin");
    t.file("a/b/x.bin");
    WalkOptions o = recursive();
    o.include = GlobSet({"a/*.bin"});
    BOOST_CHECK_EQUAL(rels(walk(t.root(), o)).size(), 1u);
    o.include = GlobSet({"a/**/*.bin"});
    BOOST_CHECK(rels(walk(t.root(), o)) == (Strings{"a/b/x.bin", "a/x.bin"}));
}

BOOST_AUTO_TEST_CASE(walk_glob_case_sensitivity_documented)
{
    // Case-sensitive on every platform (ruling A6).
    BOOST_CHECK(!GlobPattern::compile("*.BIN").matches("x.bin"));
    BOOST_CHECK(GlobPattern::compile("*.BIN").matches("x.BIN"));
    BOOST_CHECK(!GlobPattern::compile("[A-C]x").matches("bx"));
    BOOST_CHECK(GlobPattern::compile("README").matches("README"));
    BOOST_CHECK(!GlobPattern::compile("README").matches("readme"));
}

BOOST_AUTO_TEST_CASE(walk_dotfiles_matched_by_star)
{
    BOOST_CHECK(GlobPattern::compile("*").matches(".hidden"));
    BOOST_CHECK(GlobPattern::compile("*.cfg").matches(".x.cfg"));
    Tree t;
    t.file(".hidden");
    t.file("shown");
    t.file(".d/inner");
    WalkOptions o = recursive();
    o.include = GlobSet({"*"});
    BOOST_CHECK(rels(walk(t.root(), o)) == (Strings{".d/inner", ".hidden", "shown"}));
}

BOOST_AUTO_TEST_CASE(glob_invalid_patterns_are_rejected_by_compile)
{
    for (const char* bad : {"[", "[abc", "[!", "a\\", "[z-a]", ""}) {
        BOOST_CHECK_THROW(GlobPattern::compile(bad), BatchOptionError);
    }
    BOOST_CHECK_THROW(GlobSet({"ok", "[bad"}), BatchOptionError);
}

BOOST_AUTO_TEST_CASE(glob_matching_is_not_exponential)
{
    const std::string pat = std::string(40, '*') + "b"; // would hang a naive backtracker
    BOOST_CHECK(!GlobPattern::compile(pat).matches(std::string(200, 'a')));
}

BOOST_AUTO_TEST_CASE(walk_glob_invalid_pattern_is_usage_error)
{
    Tree t;
    t.file("a.bin");
    for (const char* flag : {"--include", "--exclude"}) {
        const auto r = run_cli("-q -f " + q(t.str()) + " " + flag + " '[abc'");
        BOOST_CHECK_MESSAGE(r.exit_code == 1 && r.out.empty() && contains(r.err, "invalid glob pattern") &&
                                !contains(r.out, "File:"),
                            flag << "\n" << r.all());
    }
}

// ============================================================================================
// Walker
// ============================================================================================

BOOST_AUTO_TEST_CASE(walk_empty_directory_yields_no_rows)
{
    Tree t;
    t.dir("empty");
    for (bool rec : {false, true}) {
        WalkOptions o;
        o.recursive = rec;
        BOOST_CHECK(walk(t.path("empty"), o).empty());
        const auto r = run_cli(std::string("-q -f ") + q(t.path("empty").string()) + (rec ? " -R" : ""));
        BOOST_CHECK_MESSAGE(r.exit_code == 0 && r.out.empty(), r.all());
    }
}

BOOST_AUTO_TEST_CASE(walk_directory_without_recursive_scans_top_level_only)
{
    Tree t;
    t.file("a.bin");
    t.file("b.bin");
    t.file("sub/c.bin");
    BOOST_CHECK(rels(walk(t.root())) == (Strings{"a.bin", "b.bin"}));
    const auto r = run_cli("-q -f " + q(t.str()));
    BOOST_CHECK_MESSAGE(r.exit_code == 0 && scanned_paths(r.out).size() == 2 && !contains(r.out, "c.bin"), r.all());
    BOOST_CHECK(rels(walk(t.root(), recursive())) == (Strings{"a.bin", "b.bin", "sub/c.bin"}));
}

BOOST_AUTO_TEST_CASE(walk_recursive_finds_nested_files)
{
    Tree t;
    const Strings expected = {"l1/l2/l3/deep.bin", "l1/l2/mid.bin", "l1/top.bin", "root.bin"};
    for (const auto& e : expected) t.file(e);
    const auto items = walk(t.root(), recursive());
    BOOST_CHECK(rels(items) == expected);
    const auto r = run_cli("-q -R -f " + q(t.str()));
    BOOST_CHECK_MESSAGE(r.exit_code == 0 && scanned_paths(r.out).size() == expected.size(), r.all());
    const auto printed = scanned_paths(r.out);
    std::set<std::string> unique(printed.begin(), printed.end());
    BOOST_CHECK_EQUAL(unique.size(), expected.size());
}

BOOST_AUTO_TEST_CASE(walk_order_is_sorted_not_discovery_order)
{
    Strings names = {"a.txt", "a/b", "a-b", "B", "b/c/d", "b/c.d", "z", "Z/y", "_u", "a/B/c", "a/b2"};
    std::mt19937 gen(kSeed);
    Strings creation = names;
    std::shuffle(creation.begin(), creation.end(), gen);
    Tree t;
    for (const auto& n : creation) t.file(n, random_bytes(16));
    Strings expected = names;
    std::sort(expected.begin(), expected.end()); // byte-wise on the whole relative path
    BOOST_CHECK_MESSAGE(rels(walk(t.root(), recursive())) == expected, "seed " << kSeed);
    // 'a.txt' < 'a/b' because '.' (0x2e) < '/' (0x2f): whole-path order, not directory-first order.
    BOOST_CHECK(std::find(expected.begin(), expected.end(), "a.txt") < std::find(expected.begin(), expected.end(), "a/b"));
    const auto r = run_cli("-q -R -f " + q(t.str()));
    Strings shown = scanned_paths(r.out);
    for (auto& s : shown) s = s.substr(t.str().size() + 1);
    BOOST_CHECK_MESSAGE(shown == expected, r.all());
}

BOOST_AUTO_TEST_CASE(walk_order_independent_of_directory_iteration_order)
{
    Tree t;
    for (const char* n : {"m/z.bin", "m/a.bin", "a/b/c.bin", "a/b.bin", "x", "B", "a.b", "q/r/s/t"}) t.file(n, random_bytes(16));
    const Strings baseline = rels(walk(t.root(), recursive()));
    BOOST_REQUIRE_EQUAL(baseline.size(), 8u);
    for (std::uint32_t i = 0; i < 20; ++i) {
        const ShuffledFs shuffled(kSeed + i);
        BOOST_CHECK_MESSAGE(rels(walk(t.root(), recursive(), &shuffled)) == baseline, "shuffle seed " << (kSeed + i));
    }
}

BOOST_AUTO_TEST_CASE(walk_fifty_files_one_unreadable_gives_fifty_rows)
{
    if (running_as_root()) {
        BOOST_TEST_MESSAGE("running as root: chmod 000 does not make a file unreadable; test skipped");
        return;
    }
    Tree t;
    for (int i = 0; i < 50; ++i) {
        char name[32];
        std::snprintf(name, sizeof name, "f%02d.bin", i);
        t.file(name, random_bytes(512, kSeed + static_cast<std::uint32_t>(i)));
    }
    t.chmod_none("f17.bin");
    const BatchOutcome outcome = scan(walk(t.root()));
    BOOST_CHECK_EQUAL(outcome.rows.size(), 50u);
    std::size_t errors = 0, oks = 0;
    for (const auto& r : outcome.rows) {
        errors += r.status == RowStatus::Error;
        oks += r.status == RowStatus::Ok;
    }
    BOOST_CHECK_EQUAL(errors, 1u);
    BOOST_CHECK_EQUAL(oks, 49u);
    BOOST_CHECK_EQUAL(batch_exit_code(outcome), 2);
    const auto r = run_cli("-q -f " + q(t.str()));
    BOOST_CHECK_MESSAGE(r.exit_code == 2 && scanned_paths(r.out).size() == 49 && count_of(r.err, "Error: ") == 1, r.all());
}

BOOST_AUTO_TEST_CASE(walk_zero_byte_files_are_rows_not_skipped)
{
    Tree t;
    t.file("empty.bin", Bytes{});
    t.file("other.bin");
    const BatchOutcome outcome = scan(walk(t.root()));
    BOOST_REQUIRE_EQUAL(outcome.rows.size(), 2u);
    BOOST_CHECK(outcome.rows[0].status == RowStatus::Ok);
    BOOST_CHECK_EQUAL(outcome.rows[0].report->size_bytes, 0u);
    BOOST_CHECK(outcome.rows[0].report->data_class == DataClass::Empty);
    BOOST_CHECK_EQUAL(batch_exit_code(outcome), 0);
    const auto r = run_cli("-q -f " + q(t.str()));
    BOOST_CHECK_MESSAGE(r.exit_code == 0 && contains(r.out, "Size:        0 bytes") && contains(r.out, "Verdict:     Empty"), r.all());
}

BOOST_AUTO_TEST_CASE(walk_unreadable_file_reports_error_row_and_continues)
{
    if (running_as_root()) {
        BOOST_TEST_MESSAGE("running as root: permission test skipped");
        return;
    }
    Tree t;
    t.file("a.bin");
    t.file("b.bin");
    t.file("c.bin");
    t.chmod_none("b.bin");
    const BatchOutcome outcome = scan(walk(t.root()));
    BOOST_REQUIRE_EQUAL(outcome.rows.size(), 3u);
    BOOST_CHECK(outcome.rows[0].status == RowStatus::Ok);
    BOOST_CHECK(outcome.rows[1].status == RowStatus::Error);
    BOOST_CHECK_EQUAL(outcome.rows[1].reason, row_reason::kUnreadable);
    BOOST_CHECK(!outcome.rows[1].report.has_value());
    BOOST_CHECK(outcome.rows[2].status == RowStatus::Ok);
    BOOST_CHECK_EQUAL(outcome.rows[2].seq, 2u);
    BOOST_CHECK_EQUAL(batch_exit_code(outcome), 2);
}

BOOST_AUTO_TEST_CASE(walk_unreadable_directory_reports_error_row_and_continues)
{
    if (running_as_root()) {
        BOOST_TEST_MESSAGE("running as root: permission test skipped");
        return;
    }
    Tree t;
    t.file("a.bin");
    t.file("locked/inner.bin");
    t.file("z.bin");
    t.chmod_none("locked");
    const BatchOutcome outcome = scan(walk(t.root(), recursive()));
    BOOST_REQUIRE_EQUAL(outcome.rows.size(), 3u);
    BOOST_CHECK(outcome.rows[1].status == RowStatus::Error);
    BOOST_CHECK(contains(outcome.rows[1].error, "locked"));
    BOOST_CHECK(contains(outcome.rows[1].error, "cannot read directory"));
    BOOST_CHECK(outcome.rows[0].status == RowStatus::Ok && outcome.rows[2].status == RowStatus::Ok);
    const auto r = run_cli("-q -R -f " + q(t.str()));
    BOOST_CHECK_MESSAGE(r.exit_code == 2 && scanned_paths(r.out).size() == 2 && count_of(r.err, "Error: ") == 1, r.all());
}

BOOST_AUTO_TEST_CASE(walk_permission_error_message_has_no_file_content)
{
    if (running_as_root()) {
        BOOST_TEST_MESSAGE("running as root: permission test skipped");
        return;
    }
    Tree t;
    t.text("secret.txt", "SECRET-TOKEN-4711 SECRET-TOKEN-4711");
    t.chmod_none("secret.txt");
    const BatchOutcome outcome = scan(walk(t.root()));
    BOOST_REQUIRE_EQUAL(outcome.rows.size(), 1u);
    const std::string& msg = outcome.rows[0].error;
    BOOST_CHECK(contains(msg, "secret.txt") && contains(msg, "Permission denied"));
    BOOST_CHECK(!contains(msg, "SECRET-TOKEN"));
    const auto r = run_cli("-q -f " + q(t.str()));
    BOOST_CHECK_MESSAGE(r.exit_code == 2 && !contains(r.out + r.err, "SECRET-TOKEN"), r.all());
}

BOOST_AUTO_TEST_CASE(walk_file_vanishes_between_listing_and_open)
{
    Tree t;
    t.file("a.bin");
    t.file("gone.bin");
    t.file("z.bin");
    const auto items = walk(t.root());
    fs::remove(t.path("gone.bin")); // after listing, before the scan opens it
    const BatchOutcome outcome = scan(items);
    BOOST_REQUIRE_EQUAL(outcome.rows.size(), 3u);
    BOOST_CHECK(outcome.rows[1].status == RowStatus::Error);
    BOOST_CHECK_EQUAL(outcome.rows[1].reason, row_reason::kNotFound);
    BOOST_CHECK(contains(outcome.rows[1].error, "gone.bin"));
    BOOST_CHECK(outcome.rows[0].status == RowStatus::Ok && outcome.rows[2].status == RowStatus::Ok);
    BOOST_CHECK_EQUAL(batch_exit_code(outcome), 2);
}

BOOST_AUTO_TEST_CASE(walk_dangling_symlink_is_error_row_with_follow)
{
    Tree t;
    t.file("a.bin");
    t.link("dangling", "does-not-exist");
    WalkOptions o;
    o.follow_symlinks = true;
    const BatchOutcome outcome = scan(walk(t.root(), o));
    BOOST_REQUIRE_EQUAL(outcome.rows.size(), 2u);
    BOOST_CHECK(outcome.rows[0].path == t.str() + "/a.bin" && outcome.rows[0].status == RowStatus::Ok);
    BOOST_CHECK(outcome.rows[1].status == RowStatus::Error);
    BOOST_CHECK_EQUAL(outcome.rows[1].reason, row_reason::kDanglingSymlink);
    BOOST_CHECK_EQUAL(batch_exit_code(outcome), 2);
}

BOOST_AUTO_TEST_CASE(walk_dangling_symlink_skipped_without_follow)
{
    Tree t;
    t.file("a.bin");
    t.link("dangling", "does-not-exist");
    const BatchOutcome outcome = scan(walk(t.root()));
    BOOST_REQUIRE_EQUAL(outcome.rows.size(), 2u);
    BOOST_CHECK(outcome.rows[1].status == RowStatus::Skipped);
    BOOST_CHECK_EQUAL(outcome.rows[1].reason, row_reason::kSymlinkNotFollowed);
    BOOST_CHECK_EQUAL(batch_exit_code(outcome), 0);
}

BOOST_AUTO_TEST_CASE(walk_symlink_to_file_not_followed_by_default)
{
    Tree t;
    t.file("target.bin");
    t.link("link.bin", "target.bin");
    const BatchOutcome outcome = scan(walk(t.root()));
    BOOST_REQUIRE_EQUAL(outcome.rows.size(), 2u);
    std::size_t target_scanned = 0;
    for (const auto& r : outcome.rows) {
        if (r.status == RowStatus::Ok) {
            ++target_scanned;
            BOOST_CHECK(contains(r.path, "target.bin"));
        } else {
            BOOST_CHECK(contains(r.path, "link.bin") && r.status == RowStatus::Skipped);
        }
    }
    BOOST_CHECK_EQUAL(target_scanned, 1u);
}

BOOST_AUTO_TEST_CASE(walk_symlink_to_file_followed_with_flag)
{
    Tree t;
    t.file("target.bin");
    t.link("link.bin", "target.bin");
    WalkOptions o;
    o.follow_symlinks = true;
    const BatchOutcome outcome = scan(walk(t.root(), o));
    BOOST_REQUIRE_EQUAL(outcome.rows.size(), 2u);
    BOOST_CHECK_EQUAL(outcome.rows[0].path, t.str() + "/link.bin"); // scanned under the link's path
    BOOST_CHECK(outcome.rows[0].status == RowStatus::Ok);
    BOOST_CHECK_EQUAL(outcome.rows[1].path, t.str() + "/target.bin");
    BOOST_CHECK(outcome.rows[1].status == RowStatus::Ok);
    BOOST_CHECK_EQUAL(outcome.rows[0].report->entropy, outcome.rows[1].report->entropy);
}

BOOST_AUTO_TEST_CASE(walk_symlink_loop_terminates_with_follow)
{
    Tree t;
    t.file("a/real1.bin");
    t.file("a/real2.bin");
    t.file("top.bin");
    t.link("a/b", ".."); // a/b -> the root: a loop
    const auto r = run_cli("-q -R --follow-symlinks -f " + q(t.str())); // `timeout 20` inside: a hang gives 124
    BOOST_CHECK_MESSAGE(r.exit_code == 0, r.all());
    const Strings shown = scanned_paths(r.out);
    BOOST_CHECK_MESSAGE(shown.size() == 3, r.all());
    for (const char* f : {"real1.bin", "real2.bin", "top.bin"}) {
        BOOST_CHECK_MESSAGE(count_of(r.out, std::string("/") + f + "\n") == 1, f << "\n" << r.all());
    }
}

BOOST_AUTO_TEST_CASE(walk_symlink_loop_reports_loop_once)
{
    Tree t;
    t.file("a/real.bin");
    t.link("a/b", "..");
    const auto r = run_cli("-q -R --follow-symlinks -f " + q(t.str()));
    BOOST_CHECK_MESSAGE(r.exit_code == 0, r.all());
    BOOST_CHECK_MESSAGE(count_of(r.err, "symlink loop") == 1, r.all());
    BOOST_CHECK_MESSAGE(!contains(r.out, "loop") && !contains(r.out, "Warning"), r.all());
    // And as rows: one skipped row with reason symlink-loop.
    Strings warnings;
    const auto items = walk(t.root(), [] { WalkOptions o; o.recursive = true; o.follow_symlinks = true; return o; }(), nullptr,
                            [&](const std::string& m) { warnings.push_back(m); });
    BOOST_CHECK_EQUAL(warnings.size(), 1u);
    BOOST_CHECK(rels(items, WorkItem::Action::Skip) == (Strings{"a/b"}));
    BOOST_REQUIRE_EQUAL(items.size(), 2u);
    BOOST_CHECK_EQUAL(items[0].reason, row_reason::kSymlinkLoop); // "a/b" sorts before "a/real.bin"
}

BOOST_AUTO_TEST_CASE(walk_two_links_to_same_dir_scanned_once)
{
    Tree t;
    t.file("outside/inner.bin"); // the shared target lives next to the scanned root
    t.dir("scan");
    t.link("scan/l1", "../outside");
    t.link("scan/l2", "../outside");
    WalkOptions o = recursive();
    o.follow_symlinks = true;
    const auto items = walk(t.path("scan"), o);
    // The first link in sorted order keeps the directory; the other one is an `already-visited` skip.
    BOOST_CHECK(rels(items) == (Strings{"l1/inner.bin"}));
    BOOST_REQUIRE_EQUAL(rels(items, WorkItem::Action::Skip).size(), 1u);
    BOOST_CHECK_EQUAL(rels(items, WorkItem::Action::Skip)[0], "l2");
    for (const auto& i : items) {
        if (i.action == WorkItem::Action::Skip) BOOST_CHECK_EQUAL(i.reason, row_reason::kAlreadyVisited);
    }
}

BOOST_AUTO_TEST_CASE(walk_visited_set_windows_fallback_uses_canonical_path)
{
    // Identity = canonical path (the Windows rule), injected through the seam; behaves like inode identity.
    Tree t;
    t.file("a/real.bin");
    t.file("top.bin");
    t.link("a/b", "..");
    t.link("alias", "a");
    WalkOptions o = recursive();
    o.follow_symlinks = true;
    const CanonicalIdFs canonical;
    const auto with_canonical = walk(t.root(), o, &canonical);
    const auto with_inode = walk(t.root(), o);
    BOOST_CHECK(rels(with_canonical) == rels(with_inode));
    BOOST_CHECK(rels(with_canonical) == (Strings{"a/real.bin", "top.bin"}));
    BOOST_CHECK(rels(with_canonical, WorkItem::Action::Skip) == (Strings{"a/b", "alias"}));
}

BOOST_AUTO_TEST_CASE(walk_special_files_fifo_not_opened)
{
    Tree t;
    t.file("a.bin");
    t.fifo("pipe");
    t.file("z.bin");
    const auto r = run_cli("-q -f " + q(t.str())); // opening the FIFO would block until the 20 s timeout
    BOOST_CHECK_MESSAGE(r.exit_code == 0 && scanned_paths(r.out).size() == 2, r.all());
    BOOST_CHECK_MESSAGE(contains(r.err, "pipe") && contains(r.err, row_reason::kNotRegularFile), r.all());
    const auto items = walk(t.root());
    BOOST_REQUIRE_EQUAL(items.size(), 3u);
    BOOST_CHECK(items[1].action == WorkItem::Action::Skip && items[1].reason == row_reason::kNotRegularFile);
    const auto direct = run_cli("-q -f " + q(t.path("pipe").string()));
    BOOST_CHECK_MESSAGE(direct.exit_code == 0 && direct.out.empty() && contains(direct.err, row_reason::kNotRegularFile),
                        direct.all());
}

BOOST_AUTO_TEST_CASE(walk_special_files_devices_and_proc_skipped)
{
#if defined(__linux__)
    Tree t;
    t.link("null", "/dev/null");
    WalkOptions o;
    o.follow_symlinks = true;
    const auto items = walk(t.root(), o);
    BOOST_REQUIRE_EQUAL(items.size(), 1u);
    BOOST_CHECK(items[0].action == WorkItem::Action::Skip && items[0].reason == row_reason::kNotRegularFile);
    const auto dev = run_cli("-q -f /dev/null");
    BOOST_CHECK_MESSAGE(dev.exit_code == 0 && dev.out.empty() && contains(dev.err, row_reason::kNotRegularFile), dev.all());
    if (fs::exists("/proc/self/status")) {
        const auto proc = run_cli("-q -f /proc/self/status");
        BOOST_CHECK_MESSAGE(proc.exit_code == 0 && proc.out.empty() && contains(proc.err, row_reason::kNotRegularFile),
                            proc.all());
    } else {
        BOOST_TEST_MESSAGE("/proc not mounted: procfs case skipped");
    }
#else
    BOOST_TEST_MESSAGE("not Linux: device/procfs case skipped");
#endif
}

BOOST_AUTO_TEST_CASE(walk_include_matches_basename)
{
    Tree t;
    t.file("x.bin");
    t.file("a/x.bin");
    t.file("a/y.txt");
    t.file("y.txt");
    WalkOptions o = recursive();
    o.include = GlobSet({"*.bin"});
    BOOST_CHECK(rels(walk(t.root(), o)) == (Strings{"a/x.bin", "x.bin"}));
}

BOOST_AUTO_TEST_CASE(walk_exclude_wins_over_include)
{
    Tree t;
    t.file("keep.bin");
    t.file("skip.bin");
    t.file("skip.txt");
    WalkOptions o = recursive();
    o.include = GlobSet({"*.bin"});
    o.exclude = GlobSet({"skip.*"});
    BOOST_CHECK(rels(walk(t.root(), o)) == (Strings{"keep.bin"}));
    // Excluded files do not produce skipped rows either.
    BOOST_CHECK(walk(t.root(), o).size() == 1);
}

BOOST_AUTO_TEST_CASE(walk_exclude_prunes_directory)
{
    Tree t;
    t.file("a.bin");
    t.file("node_modules/pkg/deep/x.bin");
    t.file("src/node_modules_not/y.bin");
    WalkOptions o = recursive();
    o.exclude = GlobSet({"node_modules"});
    const CountingFs counting;
    const auto items = walk(t.root(), o, &counting);
    BOOST_CHECK(rels(items) == (Strings{"a.bin", "src/node_modules_not/y.bin"}));
    for (const auto& listed : counting.listed) {
        const bool pruned = contains(listed, "node_modules/") ||
                            (listed.size() >= 12 && listed.compare(listed.size() - 12, 12, "node_modules") == 0);
        BOOST_CHECK_MESSAGE(!pruned, "pruned directory was listed: " << listed);
    }
    // Path-style exclude prunes too, and an unreadable directory inside a pruned one yields no error row.
    if (!running_as_root()) {
        t.chmod_none("node_modules/pkg");
        const auto r = run_cli("-q -R --exclude node_modules -f " + q(t.str()));
        BOOST_CHECK_MESSAGE(r.exit_code == 0 && !contains(r.err, "Error"), r.all());
    }
    o.exclude = GlobSet({"node_modules/pkg"}); // a slash pattern matches the relative path
    BOOST_CHECK(rels(walk(t.root(), o)) == (Strings{"a.bin", "src/node_modules_not/y.bin"}));
}

BOOST_AUTO_TEST_CASE(walk_multiple_include_exclude_flags_accumulate)
{
    Tree t;
    for (const char* n : {"a.bin", "b.txt", "c.log", "d.bin", "e.tmp"}) t.file(n, random_bytes(64));
    const auto r = run_cli("-q -f " + q(t.str()) + " --include '*.bin' --include '*.txt' --exclude 'd.*' --exclude '*.tmp'");
    BOOST_CHECK_MESSAGE(r.exit_code == 0, r.all());
    Strings shown = scanned_paths(r.out);
    for (auto& s : shown) s = s.substr(t.str().size() + 1);
    BOOST_CHECK_MESSAGE(shown == (Strings{"a.bin", "b.txt"}), r.all());
}

// ============================================================================================
// --max-size
// ============================================================================================

BOOST_AUTO_TEST_CASE(walk_max_size_boundary_equal_is_scanned)
{
    Tree t;
    t.file("exact.bin", random_bytes(1000));
    WalkOptions o;
    o.max_size = 1000;
    const BatchOutcome outcome = scan(walk(t.root(), o));
    BOOST_REQUIRE_EQUAL(outcome.rows.size(), 1u);
    BOOST_CHECK(outcome.rows[0].status == RowStatus::Ok);
    const auto r = run_cli("-q --max-size 1000 -f " + q(t.str()));
    BOOST_CHECK_MESSAGE(r.exit_code == 0 && scanned_paths(r.out).size() == 1, r.all());
}

BOOST_AUTO_TEST_CASE(walk_max_size_boundary_one_over_is_skipped)
{
    Tree t;
    t.file("over.bin", random_bytes(1001));
    WalkOptions o;
    o.max_size = 1000;
    const BatchOutcome outcome = scan(walk(t.root(), o));
    BOOST_REQUIRE_EQUAL(outcome.rows.size(), 1u);
    BOOST_CHECK(outcome.rows[0].status == RowStatus::Skipped);
    BOOST_CHECK_EQUAL(outcome.rows[0].reason, row_reason::kExceedsMaxSize);
}

BOOST_AUTO_TEST_CASE(walk_max_size_skipped_row_reports_status_and_size)
{
    Tree t;
    t.file("big.bin", random_bytes(5000));
    t.file("small.bin", random_bytes(10));
    WalkOptions o;
    o.max_size = 100;
    const BatchOutcome outcome = scan(walk(t.root(), o));
    BOOST_REQUIRE_EQUAL(outcome.rows.size(), 2u);
    BOOST_CHECK_EQUAL(to_string(outcome.rows[0].status), std::string("skipped"));
    BOOST_CHECK_EQUAL(outcome.rows[0].reason, std::string("exceeds-max-size"));
    BOOST_REQUIRE(outcome.rows[0].size_bytes.has_value());
    BOOST_CHECK_EQUAL(*outcome.rows[0].size_bytes, 5000u);
    BOOST_CHECK(!outcome.rows[0].report.has_value());
    BOOST_CHECK_EQUAL(batch_exit_code(outcome), 0);
    const auto r = run_cli("-q --max-size 100 -f " + q(t.str()));
    BOOST_CHECK_MESSAGE(r.exit_code == 0 && contains(r.err, "exceeds-max-size") && contains(r.err, "5000 bytes") &&
                            scanned_paths(r.out).size() == 1,
                        r.all());
}

BOOST_AUTO_TEST_CASE(walk_max_size_zero_means_only_empty_files)
{
    Tree t;
    t.file("empty.bin", Bytes{});
    t.file("one.bin", random_bytes(1));
    WalkOptions o;
    o.max_size = 0;
    const auto items = walk(t.root(), o);
    BOOST_CHECK(rels(items) == (Strings{"empty.bin"}));
    BOOST_CHECK(rels(items, WorkItem::Action::Skip) == (Strings{"one.bin"}));
    BOOST_CHECK_EQUAL(parse_max_size("0"), 0u);
    for (const char* bad : {"-1", "abc", "18446744073709551616", "", "1.5", " 1", "k", "1kk", "0x10", "+1"}) {
        BOOST_CHECK_THROW(parse_max_size(bad), BatchOptionError);
        const auto r = run_cli(std::string("-q --max-size '") + bad + "' -f " + q(t.str()));
        BOOST_CHECK_MESSAGE(r.exit_code == 1 && r.out.empty() && contains(r.err, "--max-size"), bad << "\n" << r.all());
    }
}

BOOST_AUTO_TEST_CASE(walk_max_size_accepts_k_m_g_suffix_like_blocks)
{
    BOOST_CHECK_EQUAL(parse_max_size("1k"), 1024u);
    BOOST_CHECK_EQUAL(parse_max_size("1K"), 1024u);
    BOOST_CHECK_EQUAL(parse_max_size("2m"), 2u * 1024u * 1024u);
    BOOST_CHECK_EQUAL(parse_max_size("3G"), 3ull * 1024 * 1024 * 1024);
    BOOST_CHECK_EQUAL(parse_max_size("18446744073709551615"), 18446744073709551615ull);
    BOOST_CHECK_THROW(parse_max_size("1t"), BatchOptionError);
    BOOST_CHECK_THROW(parse_max_size("17179869184g"), BatchOptionError); // 2^34 GiB = 2^64: overflow after the suffix
    Tree t;
    t.file("k.bin", random_bytes(1024));
    t.file("k1.bin", random_bytes(1025));
    const auto r = run_cli("-q --max-size 1k -f " + q(t.str()));
    BOOST_CHECK_MESSAGE(r.exit_code == 0 && scanned_paths(r.out).size() == 1 && contains(r.err, "k1.bin"), r.all());
}

BOOST_AUTO_TEST_CASE(walk_max_size_applies_to_explicit_file_args)
{
    Tree t;
    t.file("big.bin", random_bytes(4000));
    const auto r = run_cli("-q --max-size 100 -f " + q(t.path("big.bin").string()));
    BOOST_CHECK_MESSAGE(r.exit_code == 0 && r.out.empty() && contains(r.err, "exceeds-max-size"), r.all());
    const auto listed = run_cli("-q --max-size 100 --files-from -", t.path("big.bin").string() + "\n");
    BOOST_CHECK_MESSAGE(listed.exit_code == 0 && listed.out.empty() && contains(listed.err, "exceeds-max-size"), listed.all());
}

// ============================================================================================
// --files-from
// ============================================================================================

BOOST_AUTO_TEST_CASE(files_from_reads_newline_separated_paths)
{
    Tree t;
    for (const char* n : {"z.bin", "a.bin", "m.bin"}) t.file(n);
    const std::string list = t.str() + "/z.bin\n" + t.str() + "/a.bin\n" + t.str() + "/m.bin\n";
    const auto r = run_cli("-q --files-from -", list);
    BOOST_CHECK_MESSAGE(r.exit_code == 0, r.all());
    Strings shown = scanned_paths(r.out);
    BOOST_REQUIRE_EQUAL(shown.size(), 3u);
    BOOST_CHECK(shown[0] == t.str() + "/z.bin" && shown[1] == t.str() + "/a.bin" && shown[2] == t.str() + "/m.bin"); // input order
    BOOST_CHECK_EQUAL(count_of(r.out, "==> "), 3u); // separators: more than one row
}

BOOST_AUTO_TEST_CASE(files_from_accepts_crlf_line_endings)
{
    Tree t;
    t.file("a.bin");
    t.file("b.bin");
    const auto r = run_cli("-q --files-from -", t.str() + "/a.bin\r\n" + t.str() + "/b.bin\r\n");
    BOOST_CHECK_MESSAGE(r.exit_code == 0 && scanned_paths(r.out).size() == 2, r.all());
    for (const auto& p : scanned_paths(r.out)) BOOST_CHECK(p.find('\r') == std::string::npos);
    std::istringstream crlf("a\r\nb\r\n");
    BOOST_CHECK((read_file_list(crlf) == Strings{"a", "b"}));
}

BOOST_AUTO_TEST_CASE(files_from_ignores_empty_and_whitespace_only_lines)
{
    Tree t;
    t.file("a.bin");
    t.file(" lead.bin"); // a name with a leading space: preserved, not trimmed
    std::istringstream in("\n   \n\t\na\n  \n b \n\n");
    BOOST_CHECK((read_file_list(in) == Strings{"a", " b "}));
    const auto r = run_cli("-q --files-from -", "\n  \n" + t.str() + "/a.bin\n\t\n" + t.str() + "/ lead.bin\n\n");
    BOOST_CHECK_MESSAGE(r.exit_code == 0 && scanned_paths(r.out).size() == 2, r.all());
}

BOOST_AUTO_TEST_CASE(files_from_missing_final_newline)
{
    Tree t;
    t.file("a.bin");
    t.file("b.bin");
    const auto r = run_cli("-q --files-from -", t.str() + "/a.bin\n" + t.str() + "/b.bin");
    BOOST_CHECK_MESSAGE(r.exit_code == 0 && scanned_paths(r.out).size() == 2, r.all());
}

BOOST_AUTO_TEST_CASE(files_from_empty_input_yields_no_rows_exit_0)
{
    const auto r = run_cli("-q --files-from -", "");
    BOOST_CHECK_MESSAGE(r.exit_code == 0 && r.out.empty() && count_of(r.err, "note: no input paths") == 1, r.all());
    const auto blank = run_cli("-q --files-from -", "\n\n  \n");
    BOOST_CHECK_MESSAGE(blank.exit_code == 0 && blank.out.empty() && count_of(blank.err, "note: no input paths") == 1, blank.all());
}

BOOST_AUTO_TEST_CASE(files_from_rejects_embedded_nul_as_usage_error)
{
    Tree t;
    t.file("a.bin");
    const std::string list = t.str() + "/a.bin" + std::string(1, '\0') + t.str() + "/a.bin\n";
    std::istringstream in(list);
    BOOST_CHECK_THROW(read_file_list(in), BatchOptionError);
    const auto r = run_cli("-q --files-from -", list);
    BOOST_CHECK_MESSAGE(r.exit_code == 1 && r.out.empty() && contains(r.err, "NUL"), r.all());
}

BOOST_AUTO_TEST_CASE(files_from_names_with_newlines_unsupported_documented)
{
    // A path split across two lines is two (non-existent) paths: two error rows, exit 2, no crash.
    Tree t;
    t.file("a\nb.bin");
    const auto r = run_cli("-q --files-from -", t.str() + "/a\nb.bin\n");
    BOOST_CHECK_MESSAGE(r.exit_code == 2 && count_of(r.err, "Error: ") == 2, r.all());
    const auto help = run_cli("-h");
    BOOST_CHECK_MESSAGE(contains(help.out, "NUL/newline"), help.all());
}

BOOST_AUTO_TEST_CASE(files_from_non_utf8_bytes_passed_through_to_open)
{
    Tree t;
    const std::string name = std::string("raw_\xff\xfe_name.bin");
    t.file(name);
    if (!fs::exists(t.path(name))) {
        BOOST_TEST_MESSAGE("file system rejects non-UTF-8 names: test skipped");
        return;
    }
    const auto r = run_cli("-q --files-from -", t.str() + "/" + name + "\n");
    BOOST_CHECK_MESSAGE(r.exit_code == 0 && contains(r.out, "Entropy:"), r.all());
    BOOST_CHECK_MESSAGE(contains(r.out, "raw_\xff\xfe_name.bin"), "path printed byte-exact\n" << r.all());
}

BOOST_AUTO_TEST_CASE(files_from_relative_paths_resolve_against_cwd)
{
    Tree t;
    t.file("rel/a.bin");
    const auto r = run_cli("-q --files-from -", "rel/a.bin\n", t.str());
    BOOST_CHECK_MESSAGE(r.exit_code == 0 && scanned_paths(r.out) == Strings{"rel/a.bin"}, r.all()); // reported as given
}

BOOST_AUTO_TEST_CASE(files_from_duplicate_paths_scanned_twice_in_order)
{
    Tree t;
    t.file("a.bin");
    t.file("b.bin");
    const std::string a = t.str() + "/a.bin", b = t.str() + "/b.bin";
    const auto r = run_cli("-q --files-from -", a + "\n" + b + "\n" + a + "\n");
    BOOST_CHECK_MESSAGE(r.exit_code == 0 && scanned_paths(r.out) == (Strings{a, b, a}), r.all());
}

BOOST_AUTO_TEST_CASE(files_from_directory_entry_is_error_row_or_expanded)
{
    // Decision: a directory line is an error row (is-a-directory), not expanded; use -f <dir> for that.
    Tree t;
    t.file("d/x.bin");
    t.file("a.bin");
    const auto r = run_cli("-q --files-from -", t.str() + "/d\n" + t.str() + "/a.bin\n");
    BOOST_CHECK_MESSAGE(r.exit_code == 2 && scanned_paths(r.out) == Strings{t.str() + "/a.bin"} &&
                            contains(r.err, "Error: cannot read file: ") && contains(r.err, "Is a directory"),
                        r.all());
    const BatchOutcome o = scan({classify_explicit_path(t.str() + "/d", WalkOptions(), real_fs())});
    BOOST_CHECK_EQUAL(o.rows[0].reason, row_reason::kIsDirectory);
}

BOOST_AUTO_TEST_CASE(files_from_file_path_variant)
{
    Tree t;
    t.file("a.bin");
    t.text("list.txt", t.str() + "/a.bin\n");
    const auto r = run_cli("-q --files-from " + q(t.path("list.txt").string()));
    BOOST_CHECK_MESSAGE(r.exit_code == 0 && scanned_paths(r.out) == Strings{t.str() + "/a.bin"}, r.all());
    const auto missing = run_cli("-q --files-from " + q(t.path("no-list.txt").string()));
    BOOST_CHECK_MESSAGE(missing.exit_code == 1 && missing.out.empty() && contains(missing.err, "cannot open list file"),
                        missing.all());
}

BOOST_AUTO_TEST_CASE(files_from_combined_with_f_is_usage_error)
{
    Tree t;
    t.file("a.bin");
    const auto r = run_cli("-q -f " + q(t.path("a.bin").string()) + " --files-from -", t.str() + "/a.bin\n");
    BOOST_CHECK_MESSAGE(r.exit_code == 1 && !contains(r.out, "File:"), r.all()); // pre-0005 message path
    for (const char* other : {"-r uniform -s 100", "-v", "-h"}) { // one source only (0001 rule)
        const auto o = run_cli(std::string("--files-from - ") + other, "x\n");
        BOOST_CHECK_MESSAGE(o.exit_code == 1 && !contains(o.out, "File:"), other << "\n" << o.all());
    }
}

BOOST_AUTO_TEST_CASE(files_from_stdin_with_dash_path_is_usage_error)
{
    const auto r = run_cli("- --files-from -", "a\n");
    BOOST_CHECK_MESSAGE(r.exit_code == 1 && r.out.empty() && contains(r.err, "standard input") && contains(r.err, "--files-from"),
                        r.all());
}

// ============================================================================================
// Exit codes and diagnostics
// ============================================================================================

BOOST_AUTO_TEST_CASE(exit_code_0_when_all_files_succeed)
{
    Tree t;
    t.file("a.bin");
    t.file("b.bin");
    const auto r = run_cli("-q -R -f " + q(t.str()));
    BOOST_CHECK_MESSAGE(r.exit_code == 0 && r.err.empty(), r.all());
    BatchOutcome o;
    BOOST_CHECK_EQUAL(batch_exit_code(o), 0); // no rows: success
}

BOOST_AUTO_TEST_CASE(exit_code_2_when_any_file_fails)
{
    Tree t;
    t.file("a.bin");
    const auto r = run_cli("-q --files-from -", t.str() + "/a.bin\n" + t.str() + "/missing.bin\n");
    BOOST_CHECK_MESSAGE(r.exit_code == 2 && scanned_paths(r.out).size() == 1 && count_of(r.err, "Error: ") == 1, r.all());
}

BOOST_AUTO_TEST_CASE(exit_code_2_when_all_files_fail)
{
    Tree t;
    const auto r = run_cli("-q --files-from -", t.str() + "/m1.bin\n" + t.str() + "/m2.bin\n");
    BOOST_CHECK_MESSAGE(r.exit_code == 2 && r.out.empty() && count_of(r.err, "Error: ") == 2, r.all());
}

BOOST_AUTO_TEST_CASE(exit_code_1_on_usage_error)
{
    Tree t;
    t.file("a.bin");
    const std::string d = q(t.str()), f = q(t.path("a.bin").string());
    const std::vector<std::string> cases = {
        "--no-such-flag",                    // unknown flag
        "-R -f " + f,                        // -R with a file, not a directory
        "--include '*.bin' -f " + f,         // --include without a directory
        "--exclude x -f " + f,
        "-R",                                // -R without -f at all
        "--include '*.bin' --files-from -",  // glob options with a list
        "--max-size 12x -f " + d,            // bad --max-size
        "--max-size 10",                     // --max-size without a source
        "--follow-symlinks -r uniform -s 100",
        "-f " + d + " --format xml",         // unknown format (05.2: json for directories is valid now)
        "-f " + d + " --format csv --blocks 4096", // csv cannot carry regions (05.2; --blocks on a directory is valid now)
    };
    for (const auto& args : cases) {
        const auto r = run_cli("-q " + args, "x\n");
        BOOST_CHECK_MESSAGE(r.exit_code == 1, args << "\n" << r.all());
        BOOST_CHECK_MESSAGE(!contains(r.out, "File:"), args << "\n" << r.all());
    }
}

BOOST_AUTO_TEST_CASE(exit_code_1_single_missing_file_contract)
{
    // Ruling A2 (CHANGELOG): `-f missing` used to exit 1; it is a failed input item now -> 2.
    Tree t;
    const auto r = run_cli("-q -f " + q(t.path("missing.bin").string()));
    BOOST_CHECK_MESSAGE(r.exit_code == 2 && r.out.empty() && contains(r.err, "Error: cannot read file") &&
                            contains(r.err, "No such file or directory"),
                        r.all());
}

BOOST_AUTO_TEST_CASE(exit_code_130_on_cancel_beats_2)
{
    // In process: an error row first, then a cancelled scan.
    Tree t;
    t.file("b.bin");
    t.file("c.bin");
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    std::vector<WorkItem> items = {classify_explicit_path(t.str() + "/missing.bin", WalkOptions(), real_fs()),
                                   classify_explicit_path(t.str() + "/b.bin", WalkOptions(), real_fs()),
                                   classify_explicit_path(t.str() + "/c.bin", WalkOptions(), real_fs())};
    BatchScanConfig config;
    config.fs = &real_fs();
    config.scan.cancel = cancel;
    config.analyze = [&](const std::string&, const ScanOptions&) {
        cancel->store(true);
        FileAnalysis a;
        a.status = ScanStatus::Cancelled;
        return a;
    };
    const BatchOutcome outcome = run_batch(items, config);
    BOOST_CHECK(outcome.cancelled);
    BOOST_CHECK_EQUAL(outcome.rows.size(), 1u); // the completed error row is kept, the interrupted file has none
    BOOST_CHECK(outcome.any_error());
    BOOST_CHECK_EQUAL(batch_exit_code(outcome), 130);

    // Process level: dangling link (error row, sorts first) then a 4 GiB sparse file interrupted by SIGINT.
    Tree big;
    big.link("a_dangling", "nowhere");
    big.file("z_big.bin", Bytes{});
    std::error_code ec;
    fs::resize_file(big.path("z_big.bin"), std::uintmax_t{4} << 30, ec);
    if (ec) {
        BOOST_TEST_MESSAGE("cannot create sparse file (" << ec.message() << "): process-level cancel case skipped");
        return;
    }
    const Tree io; // stdout/stderr files live outside the scanned tree
    const fs::path out_path = io.path("out.txt"), err_path = io.path("err.txt");
    const std::string dir = big.str() + "/";
    const pid_t pid = ::fork();
    BOOST_REQUIRE(pid >= 0);
    if (pid == 0) {
        const int o = ::open(out_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        const int e = ::open(err_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        ::dup2(o, 1);
        ::dup2(e, 2);
        ::execl(ENTROPY_CALCULATOR_EXE, ENTROPY_CALCULATOR_EXE, "-q", "--follow-symlinks", "-f", dir.c_str(),
                static_cast<char*>(nullptr));
        ::_exit(127);
    }
    ::usleep(500 * 1000);
    ::kill(pid, SIGINT);
    int status = 0;
    BOOST_REQUIRE_EQUAL(::waitpid(pid, &status, 0), pid);
    const std::string err = slurp(err_path);
    BOOST_CHECK_MESSAGE(WIFEXITED(status) && WEXITSTATUS(status) == 130, "status " << status << "\n" << err);
    BOOST_CHECK_MESSAGE(contains(err, "Error: ") && contains(err, "cancelled"), err);
    BOOST_CHECK_MESSAGE(slurp(out_path).empty(), "no partial report expected");
}

BOOST_AUTO_TEST_CASE(diagnostics_go_to_stderr_stdout_has_only_rows)
{
    Tree t;
    t.file("a/real.bin");
    t.link("a/loop", "..");
    t.link("dangling", "nowhere");
    t.fifo("pipe");
    t.file("big.bin", random_bytes(3000));
    t.file("ok.bin");
    const auto r = run_cli("-R --follow-symlinks --max-size 2500 -f " + q(t.str()));
    BOOST_CHECK_MESSAGE(r.exit_code == 2, r.all());
    for (const char* diag : {"Warning:", "Skipped:", "Error:", "symlink-loop", "not-regular-file", "exceeds-max-size"}) {
        BOOST_CHECK_MESSAGE(!contains(r.out, diag), diag << " leaked to stdout\n" << r.all());
        BOOST_CHECK_MESSAGE(contains(r.err, diag), diag << " missing on stderr\n" << r.all());
    }
    // Every stdout line belongs to a report: a separator, a label line or a wrapped evidence line.
    std::istringstream in(r.out);
    std::string line;
    while (std::getline(in, line)) {
        const bool ok = line.empty() || line.rfind("==> ", 0) == 0 || line.rfind("File:", 0) == 0 || line[0] == ' ' ||
                        line.rfind("Size:", 0) == 0 || line.rfind("Entropy:", 0) == 0 || line.rfind("Chi-square:", 0) == 0 ||
                        line.rfind("Mean:", 0) == 0 || line.rfind("Serial corr:", 0) == 0 || line.rfind("Format:", 0) == 0 ||
                        line.rfind("Verdict:", 0) == 0 || line.rfind("Evidence:", 0) == 0 ||
                        line.rfind("Min compressed size:", 0) == 0 || line.rfind("Pi estimate:", 0) == 0;
        BOOST_CHECK_MESSAGE(ok, "unexpected stdout line: " << line);
    }
}

BOOST_AUTO_TEST_CASE(existing_single_file_and_blocks_modes_unchanged)
{
    const auto golden = [](const char* name) { return slurp(fs::path(ENTROPY_TEST_SOURCE_DIR) / "golden" / name); };
    const auto random = run_cli("-q -f corpus/encrypted/enc_random_64k.bin", "", ENTROPY_TEST_SOURCE_DIR);
    BOOST_CHECK_MESSAGE(random.exit_code == 0 && random.err.empty(), random.all());
    BOOST_CHECK_EQUAL(random.out, golden("random.txt")); // byte-identical, no "==>" separator for one row
    const auto text = run_cli("-q -f fixtures/plain_text.txt", "", ENTROPY_TEST_SOURCE_DIR);
    BOOST_CHECK_EQUAL(text.out, golden("text.txt"));
    const auto gz = run_cli("-q -f corpus/compressed/c_words_gzip.gz", "", ENTROPY_TEST_SOURCE_DIR);
    BOOST_CHECK_EQUAL(gz.out, golden("gzip.txt"));
    const auto js = run_cli("-q --format json -f corpus/compressed/c_words_gzip.gz", "", ENTROPY_TEST_SOURCE_DIR);
    BOOST_CHECK_MESSAGE(js.exit_code == 0 && js.out.rfind("[\n", 0) == 0, js.all()); // 05.2 ruling A3: always an array, even for one file
    const auto blocks = run_cli("-q -f corpus/encrypted/enc_random_64k.bin --blocks 4096", "", ENTROPY_TEST_SOURCE_DIR);
    BOOST_CHECK_MESSAGE(blocks.exit_code == 0 && contains(blocks.out, "Offset(hex)"), blocks.all());
    const auto gen = run_cli("-q -r uniform -s 4096");
    BOOST_CHECK_MESSAGE(gen.exit_code == 0 && contains(gen.out, "Source:"), gen.all());
}

// ============================================================================================
// Row model, text rendering, parser (extra coverage for 05.2-05.4 consumers)
// ============================================================================================

BOOST_AUTO_TEST_CASE(batch_row_model_carries_status_reason_seq_path_and_report)
{
    Tree t;
    t.file("a.bin", random_bytes(300));
    t.file("b.bin", random_bytes(5000));
    t.link("c.lnk", "a.bin");
    WalkOptions o;
    o.max_size = 1000;
    const BatchOutcome outcome = scan(walk(t.root(), o));
    BOOST_REQUIRE_EQUAL(outcome.rows.size(), 3u);
    for (std::size_t i = 0; i < outcome.rows.size(); ++i) BOOST_CHECK_EQUAL(outcome.rows[i].seq, i);
    BOOST_CHECK(outcome.rows[0].status == RowStatus::Ok && outcome.rows[0].reason.empty() && outcome.rows[0].report.has_value());
    BOOST_CHECK_EQUAL(outcome.rows[0].report->source, outcome.rows[0].path);
    BOOST_CHECK(outcome.rows[1].status == RowStatus::Skipped && outcome.rows[1].size_bytes == 5000u);
    BOOST_CHECK(outcome.rows[2].status == RowStatus::Skipped && outcome.rows[2].reason == "symlink-not-followed");
    BOOST_CHECK_EQUAL(std::string(to_string(RowStatus::Ok)), "ok");
    BOOST_CHECK_EQUAL(std::string(to_string(RowStatus::Error)), "error");
}

BOOST_AUTO_TEST_CASE(batch_text_separators_only_when_more_than_one_row)
{
    Tree t;
    t.file("only.bin");
    const auto one = run_cli("-q -f " + q(t.str()));
    BOOST_CHECK_MESSAGE(one.exit_code == 0 && !contains(one.out, "==>"), one.all());
    t.file("second.bin");
    const auto two = run_cli("-q -f " + q(t.str()));
    BOOST_CHECK_MESSAGE(count_of(two.out, "==> " + t.str() + "/") == 2 && contains(two.out, "\n\n==> "), two.all());
    BOOST_CHECK_MESSAGE(two.out.rfind("==> ", 0) == 0, two.all()); // starts with a header, no leading blank line
}

BOOST_AUTO_TEST_CASE(batch_parser_options_are_stored)
{
    std::vector<std::string> args = {"prog", "-f", "d", "-R", "--include", "*.a", "--include", "*.b", "--exclude", "x",
                                     "--max-size", "2k", "--follow-symlinks"};
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(&a[0]);
    CommandLineParams p;
    p.read_params(static_cast<int>(argv.size()), argv.data());
    BOOST_CHECK(p.is_recursive() && p.follow_symlinks());
    BOOST_CHECK((p.include_globs() == Strings{"*.a", "*.b"}) && (p.exclude_globs() == Strings{"x"}));
    BOOST_REQUIRE(p.max_size().has_value());
    BOOST_CHECK_EQUAL(*p.max_size(), 2048u);
    BOOST_CHECK(p.files_from().empty());
}

BOOST_AUTO_TEST_CASE(batch_help_documents_options)
{
    const auto r = run_cli("-h");
    for (const char* key : {"--files-from", "--recursive", "--include", "--exclude", "--max-size", "--follow-symlinks"}) {
        BOOST_CHECK_MESSAGE(contains(r.out, key), key << "\n" << r.out);
    }
}

// Type: process-level (POSIX). Scenario: stdout is /dev/full, every write fails with ENOSPC.
// Boundaries: all formats, single file, directory (-R) and generator; usage error stays 1.
// On failure first check: the final std::cout flush/state check in main.cpp (finish_stdout).
BOOST_AUTO_TEST_CASE(stdout_write_failure_exits_2_with_message)
{
    if (!fs::exists("/dev/full")) {
        BOOST_TEST_MESSAGE("/dev/full is absent on this system: stdout write-failure test skipped");
        return;
    }
    Tree t;
    t.file("d/a.bin");
    const std::string file = q(t.path("d/a.bin").string());
    const std::string dir = q(t.path("d").string());
    for (const char* fmt : {"text", "json", "csv", "jsonl"}) {
        const auto r = run_cli("-q -f " + file + " --format " + fmt + " > /dev/full");
        BOOST_CHECK_MESSAGE(r.exit_code == 2, fmt << "\n" << r.all());
        BOOST_CHECK_MESSAGE(contains(r.err, "Error: cannot write results"), fmt << "\n" << r.all());
    }
    {
        const auto r = run_cli("-q -R -f " + dir + " --format json > /dev/full");
        BOOST_CHECK_MESSAGE(r.exit_code == 2, r.all());
        BOOST_CHECK_MESSAGE(contains(r.err, "Error: cannot write results"), r.all());
    }
    {
        const auto r = run_cli("-q -R -f " + dir + " > /dev/full");
        BOOST_CHECK_MESSAGE(r.exit_code == 2, r.all());
    }
    {
        const auto r = run_cli("-q -f " + file + " --format nonsense > /dev/full");
        BOOST_CHECK_MESSAGE(r.exit_code == 1, r.all());
    }
    {   // control: a healthy stdout still exits 0
        const auto r = run_cli("-q -f " + file + " --format json");
        BOOST_CHECK_MESSAGE(r.exit_code == 0 && !contains(r.err, "cannot write"), r.all());
    }
}

#else // _WIN32

BOOST_AUTO_TEST_CASE(batch_cli_tests_are_posix_only)
{
    BOOST_TEST_MESSAGE("05.1 batch tests need symlinks, FIFOs, chmod and fork: skipped on Windows");
}

#endif

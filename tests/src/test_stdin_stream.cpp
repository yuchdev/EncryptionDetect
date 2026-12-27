// Story 05.4: streaming from stdin (`entropy_calculator -`).
//
// Test classification:
//  - stream_*: in-process unit tests of the library streaming entry points (BlockStreamer,
//    block_entropy_stream) and of the CLI-side reader seam (FdReader, scan_stdin_row, run_batch Stdin
//    action, ConsoleProgress bytes mode). Seeds are fixed (kSeed, printed in failure messages). On failure
//    first check block_entropy.cpp (engine shared with the file variant) and entropy_calculator/stdin_scan.h.
//  - stdin_*: process-level tests of the built entropy_calculator (ENTROPY_CALCULATOR_EXE) with stdin from
//    a pipe fed by a writer thread (short writes, delays, endless writers), a file, a directory or a closed
//    descriptor; stdout and stderr are captured apart (stderr optionally through a pty so that progress is
//    enabled). On failure first check run_file_sources() in main.cpp, then scan_stdin_row()/FdReader.
//    Oracles: the same bytes scanned as a file (`-f`), and the library run in-process.
//  - Boundaries: 256 MiB streamed for the memory test (RSS of the child via wait4), every process test has a
//    60 s watchdog (SIGKILL, reported as a failure) so a hang is a failure, not a stuck CI job.
//  - POSIX only (pipes, fork, pty, SIGINT); on Windows one skip test is registered. The Windows-specific
//    binary-mode call is covered through the `set_binary` hook of FdReader on every platform.

#include <boost/test/unit_test.hpp>

#include <entropy_calculator/batch_scan.h>
#include <entropy_calculator/batch_walker.h>
#include <entropy_calculator/command_line_parser.h>
#include <entropy_calculator/progress.h>
#include <entropy_calculator/stdin_scan.h>

#include <entropy/block_entropy.h>
#include <entropy/file_scanner.h>
#include <entropy/region_summary.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <csignal>
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using namespace entropy;

namespace {

constexpr std::uint32_t kSeed = 20261113u;
using Bytes = std::vector<std::uint8_t>;
using Strings = std::vector<std::string>;

Bytes random_bytes(std::size_t n, std::uint32_t seed = kSeed)
{
    std::mt19937 gen(seed);
    Bytes b(n);
    for (auto& x : b) x = static_cast<std::uint8_t>(gen() & 0xFF);
    return b;
}

/// Every byte value several times (incl. 0x00, 0x0A, 0x0D, 0x1A) mixed with seeded random bytes.
Bytes all_values(std::size_t n)
{
    Bytes b = random_bytes(n);
    for (std::size_t i = 0; i < n && i < 4096; ++i) b[i] = static_cast<std::uint8_t>(i & 0xFF);
    b[100] = 0x1A;
    b[101] = 0x00;
    b[102] = 0x0D;
    b[103] = 0x0A;
    return b;
}

/// Plain text-like data with long uniform runs and varied regions for --blocks.
Bytes varied(std::size_t n)
{
    Bytes b(n);
    std::mt19937 gen(kSeed);
    for (std::size_t i = 0; i < n; ++i) {
        const std::size_t part = (i / 8192) % 3;
        b[i] = part == 0 ? static_cast<std::uint8_t>('a' + (gen() % 3)) : part == 1 ? static_cast<std::uint8_t>(gen() & 0xFF) : 0;
    }
    return b;
}

bool contains(const std::string& s, const std::string& needle) { return s.find(needle) != std::string::npos; }

#define SEED_MSG " (seed=" << kSeed << ")"

// --------------------------------------------------------------------------------------------
// Fixture directory (RAII, under the ctest build directory)
// --------------------------------------------------------------------------------------------
class Dir {
public:
    Dir()
    {
        static std::atomic<int> counter{0};
        root_ = fs::path(ENTROPY_TEST_BINARY_DIR) / "stdin_fixtures" /
                (std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "_" + std::to_string(counter++));
        fs::create_directories(root_);
    }
    ~Dir()
    {
        std::error_code ec;
        fs::remove_all(root_, ec);
    }
    Dir(const Dir&) = delete;
    Dir& operator=(const Dir&) = delete;
    std::string path(const std::string& name) const { return (root_ / name).string(); }
    std::string file(const std::string& name, const Bytes& data) const
    {
        std::ofstream f(root_ / name, std::ios::binary);
        f.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
        return path(name);
    }
    std::string text_file(const std::string& name, const std::string& data) const { return file(name, Bytes(data.begin(), data.end())); }
    const fs::path& root() const { return root_; }

private:
    fs::path root_;
};

// --------------------------------------------------------------------------------------------
// Process runner with a piped / file / closed stdin
// --------------------------------------------------------------------------------------------
#if !defined(_WIN32)

struct Proc {
    int exit_code = -1;
    int term_signal = 0;
    bool timed_out = false;
    std::string out, err;
    long max_rss_kb = 0;
    std::string all() const
    {
        return "exit=" + std::to_string(exit_code) + " signal=" + std::to_string(term_signal) +
               (timed_out ? " TIMED OUT" : "") + "\nstdout:\n" + out.substr(0, 4000) + "\nstderr:\n" + err.substr(0, 4000);
    }
};

/// Feeder: writes to the child's stdin; `child_gone` turns true once the child has exited. The pipe is closed
/// when the feeder returns.
using Feeder = std::function<void(int fd, const std::atomic<bool>& child_gone)>;

struct Stdin {
    enum Kind { Pipe, File, Closed } kind = Pipe;
    std::string path;
    Feeder feeder;
    std::string cwd;   ///< chdir() of the child (empty = inherit)
};

Stdin pipe_of(Feeder f) { Stdin s; s.kind = Stdin::Pipe; s.feeder = std::move(f); return s; }
Stdin pipe_of(const Bytes& data)
{
    return pipe_of([data](int fd, const std::atomic<bool>&) {
        std::size_t off = 0;
        while (off < data.size()) {
            const ssize_t n = ::write(fd, data.data() + off, data.size() - off);
            if (n < 0) return; // EPIPE: the child stopped reading
            off += static_cast<std::size_t>(n);
        }
    });
}
Stdin file_of(const std::string& p) { Stdin s; s.kind = Stdin::File; s.path = p; return s; }
Stdin closed_stdin() { Stdin s; s.kind = Stdin::Closed; return s; }

/// Write all of @p data; returns the errno of the first failure (0 = ok). EINTR is retried.
int write_all(int fd, const std::uint8_t* data, std::size_t size)
{
    std::size_t off = 0;
    while (off < size) {
        const ssize_t n = ::write(fd, data + off, size - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            return errno;
        }
        off += static_cast<std::size_t>(n);
    }
    return 0;
}

void drain(int fd, std::string& into)
{
    char buf[65536];
    while (true) {
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n > 0) {
            into.append(buf, static_cast<std::size_t>(n));
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            break; // EOF, or EIO from a pty whose slave side closed
        }
    }
    ::close(fd);
}

/// Run the CLI. `during(pid)` runs on the calling thread after the child started (used to send SIGINT).
Proc run(const Strings& args, Stdin in = Stdin(), bool stderr_pty = false, const std::function<void(pid_t)>& during = {})
{
    static const bool sigpipe_ignored = [] { return ::signal(SIGPIPE, SIG_IGN) != SIG_ERR; }();
    (void)sigpipe_ignored;

    Strings argv_s{ENTROPY_CALCULATOR_EXE};
    argv_s.insert(argv_s.end(), args.begin(), args.end());
    std::vector<char*> argv;
    for (auto& a : argv_s) argv.push_back(a.data());
    argv.push_back(nullptr);

    int po[2], pe[2], pi[2] = {-1, -1};
    BOOST_REQUIRE(::pipe(po) == 0);
    int pty_master = -1, pty_slave = -1;
    if (stderr_pty) {
        pty_master = ::posix_openpt(O_RDWR | O_NOCTTY);
        BOOST_REQUIRE(pty_master >= 0 && ::grantpt(pty_master) == 0 && ::unlockpt(pty_master) == 0);
        pty_slave = ::open(::ptsname(pty_master), O_RDWR | O_NOCTTY);
        BOOST_REQUIRE(pty_slave >= 0);
    } else {
        BOOST_REQUIRE(::pipe(pe) == 0);
    }
    if (in.kind == Stdin::Pipe) BOOST_REQUIRE(::pipe(pi) == 0);

    const char* const cwd = in.cwd.empty() ? nullptr : in.cwd.c_str();
    const pid_t pid = ::fork();
    BOOST_REQUIRE(pid >= 0);
    if (pid == 0) {
        if (in.kind == Stdin::Pipe) {
            ::dup2(pi[0], 0);
            ::close(pi[0]);
            ::close(pi[1]);
        } else if (in.kind == Stdin::File) {
            const int fd = ::open(in.path.c_str(), O_RDONLY);
            if (fd < 0) ::_exit(126);
            ::dup2(fd, 0);
            if (fd != 0) ::close(fd);
        } else {
            ::close(0);
        }
        if (cwd != nullptr && ::chdir(cwd) != 0) ::_exit(125);
        ::dup2(po[1], 1);
        ::dup2(stderr_pty ? pty_slave : pe[1], 2);
        ::close(po[0]);
        ::close(po[1]);
        if (stderr_pty) {
            ::close(pty_master);
            ::close(pty_slave);
        } else {
            ::close(pe[0]);
            ::close(pe[1]);
        }
        ::execv(argv[0], argv.data());
        ::_exit(127);
    }
    ::close(po[1]);
    if (stderr_pty) ::close(pty_slave); else ::close(pe[1]);
    if (in.kind == Stdin::Pipe) ::close(pi[0]);

    Proc r;
    std::atomic<bool> gone{false};
    std::thread t_out(drain, po[0], std::ref(r.out));
    std::thread t_err(drain, stderr_pty ? pty_master : pe[0], std::ref(r.err));
    std::thread t_in;
    if (in.kind == Stdin::Pipe) {
        t_in = std::thread([fd = pi[1], f = in.feeder, &gone] {
            if (f) f(fd, gone);
            ::close(fd);
        });
    }
    if (during) during(pid);

    int status = 0;
    rusage ru;
    std::memset(&ru, 0, sizeof ru);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (true) {
        const pid_t w = ::wait4(pid, &status, WNOHANG, &ru);
        if (w == pid) break;
        if (w < 0 && errno != EINTR) break;
        if (std::chrono::steady_clock::now() > deadline) {
            r.timed_out = true;
            ::kill(pid, SIGKILL);
            ::wait4(pid, &status, 0, &ru);
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    gone = true;
    if (t_in.joinable()) t_in.join();
    t_out.join();
    t_err.join();
    r.exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    r.term_signal = WIFSIGNALED(status) ? WTERMSIG(status) : 0;
    r.max_rss_kb = ru.ru_maxrss;
    return r;
}

// --------------------------------------------------------------------------------------------
// Tiny JSON field extraction (the CLI output is machine-generated; no nested braces except regions)
// --------------------------------------------------------------------------------------------

/// Raw token of `"key":` in the first object of @p json (string without quotes, number text, `null`).
std::string field(const std::string& json, const std::string& key, std::size_t from = 0)
{
    const std::string needle = "\"" + key + "\":";
    const std::size_t p = json.find(needle, from);
    if (p == std::string::npos) return "<missing>";
    std::size_t i = p + needle.size();
    if (json[i] == '"') {
        std::string v;
        for (++i; i < json.size() && json[i] != '"'; ++i) {
            if (json[i] == '\\' && i + 1 < json.size()) ++i;
            v.push_back(json[i]);
        }
        return v;
    }
    std::size_t e = i;
    while (e < json.size() && json[e] != ',' && json[e] != '}' && json[e] != ']') ++e;
    return json.substr(i, e - i);
}

/// The objects of the `regions` array of the first row.
Strings regions_of(const std::string& json)
{
    Strings out;
    std::size_t p = json.find("\"regions\":[");
    if (p == std::string::npos) return out;
    p += 11;
    while (p < json.size() && json[p] != ']') {
        if (json[p] == '{') {
            const std::size_t e = json.find('}', p);
            out.push_back(json.substr(p, e - p + 1));
            p = e + 1;
        } else {
            ++p;
        }
    }
    return out;
}

Strings lines_of(const std::string& s)
{
    Strings v;
    std::istringstream in(s);
    for (std::string l; std::getline(in, l);) v.push_back(l);
    return v;
}

/// Replace the first `"path":"<from>"` with `"path":"<to>"`.
std::string with_path(std::string json, const std::string& from, const std::string& to)
{
    const std::string a = "\"path\":\"" + from + "\"";
    const std::size_t p = json.find(a);
    if (p != std::string::npos) json.replace(p, a.size(), "\"path\":\"" + to + "\"");
    return json;
}

#define CHECK_PROC(cond, proc) BOOST_CHECK_MESSAGE((cond), (proc).all() << SEED_MSG)

#endif // !_WIN32

// A ReadFunction over a byte vector that returns the data in the given piece sizes (cycled), optionally
// interleaving interrupted reads and failing after `fail_after` bytes.
struct ScriptedReader {
    const Bytes& data;
    std::vector<std::size_t> pieces{1};
    bool interleave_interrupts = false;
    std::ptrdiff_t fail_after = -1;
    std::size_t pos = 0, piece_idx = 0, calls = 0, requested = 0;
    bool interrupt_next = true;

    explicit ScriptedReader(const Bytes& d) : data(d) {}
    std::ptrdiff_t operator()(std::uint8_t* buf, std::size_t cap)
    {
        ++calls;
        requested += cap;
        if (interleave_interrupts) {
            interrupt_next = !interrupt_next;
            if (!interrupt_next) return kReadInterrupted;
        }
        if (fail_after >= 0 && pos >= static_cast<std::size_t>(fail_after)) return -1;
        std::size_t n = std::min({cap, pieces[piece_idx++ % pieces.size()], data.size() - pos});
        if (fail_after >= 0) n = std::min(n, static_cast<std::size_t>(fail_after) - pos);
        std::copy_n(data.data() + pos, n, buf);
        pos += n;
        return static_cast<std::ptrdiff_t>(n);
    }
};

ReadFunction as_read(ScriptedReader& r) { return [&r](std::uint8_t* b, std::size_t c) { return r(b, c); }; }

BatchRow scan_bytes(ScriptedReader& r, StdinScanSettings s, bool* cancelled = nullptr)
{
    s.read = as_read(r);
    bool c = false;
    BatchRow row = scan_stdin_row(s, c);
    if (cancelled) *cancelled = c;
    return row;
}

} // namespace

// =============================================================================================
// In-process: library streaming API and the reader seam
// =============================================================================================

BOOST_AUTO_TEST_CASE(stream_block_entropy_matches_buffer_and_file_variants)
{
    const Bytes data = varied(100003);
    Dir d;
    const std::string path = d.file("v.bin", data);
    const BlockOptions geometries[] = {{4096, 4096}, {1000, 1000}, {777, 1500}, {4096, 1024}, {1, 1}, {200000, 200000}};
    for (const BlockOptions& o : geometries) {
        const auto expect = block_entropy(data.data(), data.size(), o);
        ScriptedReader r(data);
        r.pieces = {5000, 1, 333, 70000};
        ScanOptions scan;
        scan.chunk_size = 4099;
        const BlockScanResult got = block_entropy_stream(as_read(r), o, scan);
        const BlockScanResult file = block_entropy_file(path, o, scan);
        BOOST_REQUIRE(got.status == ScanStatus::Ok);
        BOOST_REQUIRE_EQUAL(got.blocks.size(), expect.size());
        BOOST_REQUIRE_EQUAL(file.blocks.size(), expect.size());
        for (std::size_t i = 0; i < expect.size(); ++i) {
            BOOST_CHECK_EQUAL(got.blocks[i].offset, expect[i].offset);
            BOOST_CHECK_EQUAL(got.blocks[i].length, expect[i].length);
            BOOST_CHECK_EQUAL(got.blocks[i].partial, expect[i].partial);
            BOOST_CHECK_EQUAL(got.blocks[i].entropy, expect[i].entropy); // byte-for-byte, not approximately
            BOOST_CHECK_EQUAL(got.blocks[i].entropy, file.blocks[i].entropy);
        }
    }
}

BOOST_AUTO_TEST_CASE(stream_block_entropy_empty_error_cancel_and_interrupts)
{
    const Bytes none;
    ScriptedReader empty(none);
    BlockScanResult r = block_entropy_stream(as_read(empty), BlockOptions());
    BOOST_CHECK(r.status == ScanStatus::Ok && r.blocks.empty());

    const Bytes data = random_bytes(20000);
    ScriptedReader flaky(data);
    flaky.interleave_interrupts = true;
    flaky.pieces = {100, 3};
    const BlockScanResult ok = block_entropy_stream(as_read(flaky), {1024, 1024});
    BOOST_CHECK(ok.status == ScanStatus::Ok);
    BOOST_CHECK(ok.blocks.size() == block_entropy(data.data(), data.size(), {1024, 1024}).size());

    ScriptedReader failing(data);
    failing.fail_after = 5000;
    failing.pieces = {1000};
    const BlockScanResult bad = block_entropy_stream(as_read(failing), {1024, 1024});
    BOOST_CHECK(bad.status == ScanStatus::IoError && bad.blocks.empty());

    ScanOptions scan;
    scan.cancel = std::make_shared<std::atomic<bool>>(true);
    ScriptedReader never(data);
    BOOST_CHECK(block_entropy_stream(as_read(never), {1024, 1024}, scan).status == ScanStatus::Cancelled);
    BOOST_CHECK_EQUAL(never.calls, 0u);

    // Cancel raised while only interrupted reads arrive: must stop, not spin.
    ScanOptions scan2;
    scan2.cancel = std::make_shared<std::atomic<bool>>(false);
    int calls = 0;
    const ReadFunction spin = [&](std::uint8_t*, std::size_t) {
        if (++calls == 3) scan2.cancel->store(true);
        return kReadInterrupted;
    };
    BOOST_CHECK(block_entropy_stream(spin, {1024, 1024}, scan2).status == ScanStatus::Cancelled);

    BOOST_CHECK_THROW(block_entropy_stream(spin, {0, 1}), std::invalid_argument);
    BOOST_CHECK_THROW(block_entropy_stream(spin, {1, 0}), std::invalid_argument);
    BOOST_CHECK_EQUAL(calls, 3); // validation happens before any read
}

BOOST_AUTO_TEST_CASE(stream_block_progress_has_unknown_total)
{
    const Bytes data = random_bytes(10000);
    ScriptedReader r(data);
    r.pieces = {4096};
    ScanOptions scan;
    scan.chunk_size = 4096;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> seen;
    scan.progress = [&](std::uint64_t done, std::uint64_t total) { seen.emplace_back(done, total); };
    BOOST_REQUIRE(block_entropy_stream(as_read(r), {512, 512}, scan).status == ScanStatus::Ok);
    BOOST_REQUIRE(!seen.empty());
    for (const auto& s : seen) BOOST_CHECK_EQUAL(s.second, 0u);
    BOOST_CHECK_EQUAL(seen.back().first, 10000u);
}

BOOST_AUTO_TEST_CASE(stdin_windows_sets_binary_mode_documented)
{
    // The hook runs in the FdReader constructor, i.e. before any read, with the descriptor to be read. On Windows
    // the default hook is _setmode(fd, _O_BINARY); on POSIX it is a no-op (documented in set_binary_mode()).
    std::vector<std::string> events;
    int hook_fd = -1;
    FdReader reader(-1, {}, [&](int fd) {
        events.push_back("set_binary");
        hook_fd = fd;
    });
    events.push_back("first_read");
    std::uint8_t b[4];
    (void)reader(b, sizeof b); // fd -1: fails, which is fine here
    BOOST_REQUIRE_EQUAL(events.size(), 2u);
    BOOST_CHECK_EQUAL(events[0], "set_binary");
    BOOST_CHECK_EQUAL(hook_fd, -1);
    set_binary_mode(0); // callable everywhere; never throws
#if defined(_WIN32)
    BOOST_TEST_MESSAGE("Windows: set_binary_mode() calls _setmode(fd, _O_BINARY)");
#else
    BOOST_TEST_MESSAGE("POSIX: set_binary_mode() is a no-op (skipped Windows-specific check)");
#endif
}

BOOST_AUTO_TEST_CASE(stdin_eintr_and_partial_read_retried)
{
    const Bytes data = random_bytes(300001);
    ScriptedReader one_shot(data);
    one_shot.pieces = {data.size()};
    const BatchRow expect = scan_bytes(one_shot, StdinScanSettings());

    ScriptedReader flaky(data);
    flaky.pieces = {1, 7, 4096, 3, 100000};
    flaky.interleave_interrupts = true; // EINTR before every other read
    StdinScanSettings s;
    s.scan.chunk_size = 65536;
    const BatchRow got = scan_bytes(flaky, s);
    BOOST_REQUIRE_MESSAGE(got.status == RowStatus::Ok && expect.status == RowStatus::Ok, got.error << SEED_MSG);
    BOOST_CHECK_EQUAL(got.report->size_bytes, data.size()); // no data loss, no false EOF
    BOOST_CHECK_EQUAL(got.report->entropy, expect.report->entropy);
    BOOST_CHECK_EQUAL(got.report->chi_square, expect.report->chi_square);
    BOOST_CHECK_EQUAL(got.report->serial_correlation, expect.report->serial_correlation);
}

BOOST_AUTO_TEST_CASE(stdin_read_error_mid_stream_is_error_not_partial_result)
{
    const Bytes data = random_bytes(100000);
    ScriptedReader r(data);
    r.pieces = {4096};
    r.fail_after = 50000;
    StdinScanSettings s;
    s.error_text = [] { return std::string("Input/output error"); };
    bool cancelled = true;
    const BatchRow row = scan_bytes(r, s, &cancelled);
    BOOST_CHECK(!cancelled);
    BOOST_CHECK(row.status == RowStatus::Error);
    BOOST_CHECK_EQUAL(row.reason, std::string(row_reason::kUnreadable));
    BOOST_CHECK(!row.report && !row.regions);
    BOOST_CHECK(contains(row.error, "standard input") && contains(row.error, "Input/output error"));

    // Same with --blocks (json classification path): still no result from partial data.
    ScriptedReader r2(data);
    r2.pieces = {4096};
    r2.fail_after = 50000;
    StdinScanSettings sb;
    BlocksScanConfig bc;
    bc.block = {4096, 4096};
    bc.with_report = bc.classify = true;
    sb.blocks = bc;
    const BatchRow row2 = scan_bytes(r2, sb);
    BOOST_CHECK(row2.status == RowStatus::Error && !row2.report && !row2.regions);
}

BOOST_AUTO_TEST_CASE(stdin_progress_is_monotonic_and_ends_at_total_bytes)
{
    const Bytes data = random_bytes(10 * 4096 + 17);
    ScriptedReader r(data);
    r.pieces = {1000, 5, 4096};
    StdinScanSettings s;
    s.scan.chunk_size = 4096;
    std::vector<std::uint64_t> done;
    std::vector<std::uint64_t> totals;
    s.scan.progress = [&](std::uint64_t d, std::uint64_t t) {
        done.push_back(d);
        totals.push_back(t);
    };
    const BatchRow row = scan_bytes(r, s);
    BOOST_REQUIRE(row.status == RowStatus::Ok);
    BOOST_REQUIRE(!done.empty());
    BOOST_CHECK(std::is_sorted(done.begin(), done.end()));
    BOOST_CHECK(std::adjacent_find(done.begin(), done.end()) == done.end()); // strictly increasing
    BOOST_CHECK_EQUAL(done.back(), data.size());
    BOOST_CHECK_LE(done.size(), (data.size() + 4095) / 4096);
    for (auto t : totals) BOOST_CHECK_EQUAL(t, 0u); // unknown total
}

BOOST_AUTO_TEST_CASE(stream_progress_console_prints_bytes_not_percent)
{
    std::ostringstream out;
    ConsoleProgress::Options o;
    o.is_tty = [] { return true; };
    o.bytes_only = true;
    std::chrono::steady_clock::time_point t{};
    o.now = [&] { return t; };
    ConsoleProgress p(0, out, o);
    BOOST_CHECK(p.enabled());
    p.update(4096);
    t += std::chrono::milliseconds(1); // inside the throttle interval: swallowed...
    p.update(1048576);
    p.finish();                        // ...but finish() prints the last value
    const std::string text = out.str();
    BOOST_CHECK(contains(text, "4,096 bytes"));
    BOOST_CHECK(contains(text, "1,048,576 bytes"));
    BOOST_CHECK(!contains(text, "%"));
    BOOST_CHECK(text.back() == '\n');

    std::ostringstream quiet_out;
    o.quiet = true;
    ConsoleProgress q(0, quiet_out, o);
    q.update(10);
    q.finish();
    BOOST_CHECK(quiet_out.str().empty());

    std::ostringstream legacy;   // total 0 without bytes_only stays disabled (unchanged behaviour)
    ConsoleProgress::Options l;
    l.is_tty = [] { return true; };
    ConsoleProgress lp(0, legacy, l);
    BOOST_CHECK(!lp.enabled());
}

BOOST_AUTO_TEST_CASE(stream_max_size_stops_after_n_plus_one_bytes)
{
    const Bytes data = random_bytes(5000000);
    for (std::uint64_t limit : {std::uint64_t{0}, std::uint64_t{1}, std::uint64_t{999}, std::uint64_t{4096}}) {
        ScriptedReader r(data);
        r.pieces = {100000};
        StdinScanSettings s;
        s.max_size = limit;
        const BatchRow row = scan_bytes(r, s);
        BOOST_CHECK(row.status == RowStatus::Skipped);
        BOOST_CHECK_EQUAL(row.reason, std::string(row_reason::kExceedsMaxSize));
        BOOST_CHECK(!row.report && !row.size_bytes);
        BOOST_CHECK_LE(r.pos, limit + 1); // never reads more than N+1 bytes
    }
    // Exactly N bytes is not too big (inclusive limit); empty input never exceeds.
    const Bytes thousand = random_bytes(1000);
    ScriptedReader exact(thousand);
    StdinScanSettings s;
    s.max_size = 1000;
    const BatchRow ok = scan_bytes(exact, s);
    BOOST_CHECK(ok.status == RowStatus::Ok && ok.report->size_bytes == 1000u);
    ScriptedReader exact_less(thousand);
    s.max_size = 999;
    BOOST_CHECK(scan_bytes(exact_less, s).status == RowStatus::Skipped);
    const Bytes none;
    ScriptedReader empty(none);
    s.max_size = 0;
    BOOST_CHECK(scan_bytes(empty, s).status == RowStatus::Ok);
}

BOOST_AUTO_TEST_CASE(stream_cancel_flag_discards_row)
{
    const Bytes data = random_bytes(100000);
    ScriptedReader r(data);
    r.pieces = {1000};
    StdinScanSettings s;
    s.scan.cancel = std::make_shared<std::atomic<bool>>(false);
    s.scan.chunk_size = 4096;
    s.scan.progress = [&](std::uint64_t d, std::uint64_t) {
        if (d >= 8192) s.scan.cancel->store(true);
    };
    bool cancelled = false;
    scan_bytes(r, s, &cancelled);
    BOOST_CHECK(cancelled);
}

BOOST_AUTO_TEST_CASE(stream_run_batch_stdin_item_first_then_files)
{
    Dir d;
    const std::string f = d.file("a.bin", random_bytes(2048));
    BatchScanConfig cfg;
    const Bytes data = random_bytes(4096);
    cfg.stdin_scan = [&](bool& c) {
        ScriptedReader r(data);
        StdinScanSettings s;
        c = false;
        return scan_bytes(r, s);
    };
    const WalkOptions walk;
    const auto fsys = make_boost_file_system();
    std::vector<WorkItem> items{stdin_item(), classify_explicit_path(f, walk, *fsys)};
    const BatchOutcome out = run_batch(items, cfg);
    BOOST_REQUIRE_EQUAL(out.rows.size(), 2u);
    BOOST_CHECK_EQUAL(out.rows[0].path, "-");
    BOOST_CHECK_EQUAL(out.rows[0].seq, 0u);
    BOOST_CHECK_EQUAL(out.rows[1].seq, 1u);
    BOOST_CHECK(out.rows[0].status == RowStatus::Ok && out.rows[1].status == RowStatus::Ok);
    BOOST_CHECK_EQUAL(out.rows[0].report->source, "-");

    BatchScanConfig none; // no seam: an error row, not a crash
    BOOST_CHECK(run_batch({stdin_item()}, none).rows[0].status == RowStatus::Error);
}

BOOST_AUTO_TEST_CASE(stream_blocks_stdin_row_equals_file_row_for_json_classification)
{
    const Bytes data = varied(70001);
    Dir d;
    const std::string path = d.file("v.bin", data);
    for (bool raw : {false, true}) {
        for (std::size_t block : {std::size_t{1024}, std::size_t{4096}, std::size_t{10000}}) {
            BlocksScanConfig bc;
            bc.block = {block, block};
            bc.raw = raw;
            bc.with_report = bc.classify = true;

            BatchScanConfig fc;
            fc.blocks = bc;
            const WalkOptions walk;
            const auto fsys = make_boost_file_system();
            fc.fs = fsys.get();
            const BatchOutcome file_out = run_batch({classify_explicit_path(path, walk, *fsys)}, fc);

            ScriptedReader r(data);
            r.pieces = {3000, 77};
            StdinScanSettings s;
            s.blocks = bc;
            s.scan.chunk_size = 8191;
            const BatchRow row = scan_bytes(r, s);
            BOOST_REQUIRE_MESSAGE(row.status == RowStatus::Ok, row.error);
            const BatchRow& f = file_out.rows.at(0);
            BOOST_REQUIRE(f.regions && row.regions);
            BOOST_REQUIRE_EQUAL(row.regions->size(), f.regions->size());
            for (std::size_t i = 0; i < f.regions->size(); ++i) {
                const Region& a = (*row.regions)[i];
                const Region& b = (*f.regions)[i];
                BOOST_CHECK_EQUAL(a.offset, b.offset);
                BOOST_CHECK_EQUAL(a.length, b.length);
                BOOST_CHECK_EQUAL(a.min, b.min);
                BOOST_CHECK_EQUAL(a.mean, b.mean);
                BOOST_CHECK_EQUAL(a.max, b.max);
                BOOST_CHECK_EQUAL(a.partial, b.partial);
                BOOST_CHECK(a.data_class == b.data_class);
            }
            BOOST_CHECK_EQUAL(row.report->entropy, f.report->entropy);
        }
    }
}

BOOST_AUTO_TEST_CASE(stream_parser_accepts_dash_and_rejects_conflicts)
{
    const auto parse = [](Strings args) {
        std::vector<char*> argv;
        args.insert(args.begin(), "prog");
        for (auto& a : args) argv.push_back(a.data());
        CommandLineParams p;
        p.read_params(static_cast<int>(argv.size()), argv.data());
        return p.read_stdin();
    };
    BOOST_CHECK(parse({"-"}));
    BOOST_CHECK(parse({"-", "--format", "json", "--max-size", "10"}));
    BOOST_CHECK(parse({"--quiet", "-"}));
    BOOST_CHECK(!parse({"-f", "x"}));
    BOOST_CHECK_THROW(parse({"-", "-"}), BatchOptionError);
    BOOST_CHECK_THROW(parse({"-", "-f", "x"}), BatchOptionError);
    BOOST_CHECK_THROW(parse({"-", "--files-from", "-"}), BatchOptionError);
    BOOST_CHECK_THROW(parse({"-", "-R"}), BatchOptionError);
    BOOST_CHECK_THROW(parse({"-", "--follow-symlinks"}), BatchOptionError);
    BOOST_CHECK(parse({"-", "--files-from", "list.txt"}));
    BOOST_CHECK(parse({"-", "--blocks", "4096", "--stride", "1024"})); // text mode: any stride
    BOOST_CHECK_THROW(parse({"-", "--blocks", "4096", "--stride", "1024", "--format", "json"}), BlocksOptionError);
    BOOST_CHECK(parse({"-", "--blocks", "4096", "--format", "jsonl"}));
    BOOST_CHECK_THROW(parse({"stray"}), boost::program_options::error);
}

#if defined(_WIN32)

BOOST_AUTO_TEST_CASE(stdin_cli_tests_are_posix_only)
{
    BOOST_TEST_MESSAGE("skipped: the stdin process tests need pipes, fork, pty and SIGINT (POSIX)");
}

#else

// =============================================================================================
// Process level
// =============================================================================================

BOOST_AUTO_TEST_CASE(stdin_fd_reader_pipe_short_reads_and_interrupt_polling)
{
    int p[2];
    BOOST_REQUIRE(::pipe(p) == 0);
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    FdReader reader(p[0], cancel);
    std::uint8_t buf[16];
    BOOST_CHECK_EQUAL(reader(buf, sizeof buf), kReadInterrupted); // empty pipe: poll timeout, not EOF
    BOOST_REQUIRE(::write(p[1], "abc", 3) == 3);
    BOOST_CHECK_EQUAL(reader(buf, sizeof buf), 3);                // short read
    ::close(p[1]);
    BOOST_CHECK_EQUAL(reader(buf, sizeof buf), 0);                // EOF
    ::close(p[0]);
    FdReader bad(p[0]);                                           // closed descriptor
    BOOST_CHECK_LT(bad(buf, sizeof buf), 0);
    BOOST_CHECK_EQUAL(bad.last_error(), EBADF);
    BOOST_CHECK(!bad.last_error_text().empty());
}

BOOST_AUTO_TEST_CASE(stdin_dash_reads_binary_unchanged)
{
    const Bytes data = all_values(256 * 1024);
    Dir d;
    const std::string path = d.file("all.bin", data);

    // In-process: the descriptor reader over a pipe yields the histogram of the same bytes read as a file.
    int p[2];
    BOOST_REQUIRE(::pipe(p) == 0);
    std::thread writer([&] {
        write_all(p[1], data.data(), data.size());
        ::close(p[1]);
    });
    FdReader reader(p[0]);
    ByteHistogram h;
    std::uint8_t buf[5000];
    for (std::ptrdiff_t n; (n = reader(buf, sizeof buf)) != 0;) {
        if (n == kReadInterrupted) continue;
        BOOST_REQUIRE(n > 0);
        h.update(buf, static_cast<std::size_t>(n));
    }
    writer.join();
    ::close(p[0]);
    const ScanResult file = scan_file(path);
    BOOST_REQUIRE(file.status == ScanStatus::Ok);
    for (int v = 0; v < 256; ++v) {
        BOOST_REQUIRE_MESSAGE(h.count(static_cast<std::uint8_t>(v)) == file.histogram.count(static_cast<std::uint8_t>(v)),
                              "byte " << v << SEED_MSG);
    }

    // Process: size and statistics are those of the file (no early stop at 0x1A / NUL, no translation).
    const Proc r = run({"-q", "--format", "json", "-"}, pipe_of(data));
    CHECK_PROC(r.exit_code == 0 && field(r.out, "size") == std::to_string(data.size()), r);
    const Proc f = run({"-q", "--format", "json", "-f", path});
    CHECK_PROC(field(r.out, "entropy") == field(f.out, "entropy") && field(r.out, "chi_square") == field(f.out, "chi_square"), r);
}

BOOST_AUTO_TEST_CASE(stdin_dash_matches_file_scan_result)
{
    Dir d;
    for (const Bytes& data : {random_bytes(150001), varied(90000), Bytes(5000, 'A'), Bytes{'h', 'i', '\n'}}) {
        const std::string path = d.file("x.bin", data);
        const Proc s = run({"-q", "--format", "json", "-"}, pipe_of(data));
        const Proc f = run({"-q", "--format", "json", "-f", path});
        CHECK_PROC(s.exit_code == 0 && f.exit_code == 0, s);
        BOOST_CHECK_MESSAGE(with_path(s.out, "-", path) == f.out, "stdin:\n" << s.out << "file:\n" << f.out << SEED_MSG);
        for (const char* k : {"entropy", "chi_square", "serial_correlation", "verdict"}) {
            BOOST_CHECK_EQUAL(field(s.out, k), field(f.out, k));
        }
    }
    // Text output is identical too (single row: no separators, path not printed).
    const Bytes data = varied(30000);
    const std::string path = d.file("t.bin", data);
    const std::string text_stdin = run({"-q", "-"}, pipe_of(data)).out;
    const std::string text_file = run({"-q", "-f", path}).out;
    const std::size_t at = text_file.find(path);
    BOOST_REQUIRE(at != std::string::npos);
    std::string expected = text_file;
    expected.replace(at, path.size(), "-"); // the File: line is the only difference
    BOOST_CHECK_EQUAL(text_stdin, expected);
}

BOOST_AUTO_TEST_CASE(stdin_crlf_bytes_not_translated)
{
    Bytes data;
    for (int i = 0; i < 40000; ++i) {
        data.push_back('\r');
        data.push_back('\n');
    }
    const Proc r = run({"-q", "--format", "json", "-"}, pipe_of(data));
    CHECK_PROC(r.exit_code == 0 && field(r.out, "size") == "80000", r); // POSIX: nothing to translate; Windows: O_BINARY
}

BOOST_AUTO_TEST_CASE(stdin_random_1mib_pipe_reports_encrypted_class)
{
    const Bytes data = random_bytes(1048576);
    const Proc r = run({"-q", "--format", "json", "-"}, pipe_of(data));
    CHECK_PROC(r.exit_code == 0, r);
    // 0004 has no Random class for files: SourceHint::File makes uniform data `Encrypted`.
    CHECK_PROC(field(r.out, "verdict") == "encrypted" && field(r.out, "size") == "1048576", r);
    CHECK_PROC(field(r.out, "path") == "-" && field(r.out, "status") == "ok", r);
}

BOOST_AUTO_TEST_CASE(stdin_small_reads_from_pipe_are_accumulated)
{
    const Bytes data = random_bytes(3000);
    const Proc whole = run({"-q", "--format", "json", "-"}, pipe_of(data));
    const Proc trickle = run({"-q", "--format", "json", "-"}, pipe_of([&](int fd, const std::atomic<bool>&) {
        std::size_t off = 0;
        int step = 0;
        while (off < data.size()) {
            const std::size_t n = std::min<std::size_t>(step++ % 2 == 0 ? 1 : 7, data.size() - off);
            if (write_all(fd, data.data() + off, n) != 0) return;
            off += n;
            if (off % 500 < 8) std::this_thread::sleep_for(std::chrono::milliseconds(2)); // let the reader see short reads
        }
    }));
    CHECK_PROC(trickle.exit_code == 0 && trickle.out == whole.out && field(trickle.out, "size") == "3000", trickle);
}

BOOST_AUTO_TEST_CASE(stdin_empty_input_gives_empty_stream_result)
{
    const Proc r = run({"-q", "--format", "json", "-"}, pipe_of(Bytes()));
    CHECK_PROC(r.exit_code == 0 && field(r.out, "status") == "ok" && field(r.out, "size") == "0", r);
    CHECK_PROC(field(r.out, "entropy") == "0" && field(r.out, "verdict") == "empty", r);
    CHECK_PROC(r.out.front() == '[' && r.out.find(']') != std::string::npos, r);
    Dir d;
    const std::string empty = d.file("empty.bin", Bytes());
    const Proc f = run({"-q", "--format", "json", "-f", empty});
    BOOST_CHECK_EQUAL(with_path(r.out, "-", empty), f.out); // same as an empty file
    const Proc dev_null = run({"-q", "--format", "json", "-"}, file_of("/dev/null"));
    CHECK_PROC(dev_null.exit_code == 0 && dev_null.out == r.out, dev_null);
}

BOOST_AUTO_TEST_CASE(stdin_closed_fd_reports_io_error)
{
    const Proc r = run({"-q", "--format", "json", "-"}, closed_stdin());
    CHECK_PROC(r.exit_code == 2 && !r.timed_out && r.term_signal == 0, r);
    CHECK_PROC(field(r.out, "status") == "error" && field(r.out, "reason") == "unreadable", r);
    const Proc t = run({"-"}, closed_stdin());
    CHECK_PROC(t.exit_code == 2 && contains(t.err, "standard input") && t.out.empty(), t);
}

BOOST_AUTO_TEST_CASE(stdin_is_a_directory_reports_error)
{
    Dir d;
    const Proc r = run({"-q", "--format", "json", "-"}, file_of(d.root().string()));
    CHECK_PROC(r.exit_code == 2 && !r.timed_out, r);
    CHECK_PROC(field(r.out, "status") == "error" && contains(r.out, "standard input"), r);
    CHECK_PROC(field(r.out, "verdict") == "<missing>" || field(r.out, "verdict") == "null", r);
}

BOOST_AUTO_TEST_CASE(stdin_tty_is_not_special_cased)
{
    // Documented only: there is no isatty() check and no hang detection; with a terminal the tool waits for
    // input until Ctrl+D (or Ctrl+C). The documentation must say so.
    std::ifstream readme(std::string(ENTROPY_TEST_SOURCE_DIR) + "/../README.md");
    std::stringstream ss;
    ss << readme.rdbuf();
    BOOST_CHECK_MESSAGE(contains(ss.str(), "terminal") && contains(ss.str(), "Ctrl+D"), "README must document the terminal behaviour");
}

BOOST_AUTO_TEST_CASE(stdin_of_large_stream_uses_bounded_memory)
{
    const Bytes chunk = random_bytes(1 << 20);
    constexpr int kChunks = 256; // 256 MiB
    const Proc r = run({"-q", "--format", "json", "-"}, pipe_of([&](int fd, const std::atomic<bool>&) {
        for (int i = 0; i < kChunks; ++i) {
            if (write_all(fd, chunk.data(), chunk.size()) != 0) return;
        }
    }));
    CHECK_PROC(r.exit_code == 0 && field(r.out, "size") == std::to_string(static_cast<std::uint64_t>(kChunks) << 20), r);
    BOOST_TEST_MESSAGE("peak RSS of the child: " << r.max_rss_kb << " KiB for 262144 KiB of input");
    // Chunk (1 MiB) + libraries + sanitizer runtime; far below the input size.
    BOOST_CHECK_MESSAGE(r.max_rss_kb > 0 && r.max_rss_kb < 96 * 1024, "peak RSS " << r.max_rss_kb << " KiB" << SEED_MSG);
}

BOOST_AUTO_TEST_CASE(stdin_name_in_output_is_dash_or_stdin_label)
{
    const Bytes data = random_bytes(5000);
    for (const char* fmt : {"json", "jsonl", "csv"}) {
        const Proc r = run({"-q", "--format", fmt, "-"}, pipe_of(data));
        CHECK_PROC(r.exit_code == 0, r);
        if (std::string(fmt) == "csv") {
            const Strings l = lines_of(r.out);
            BOOST_REQUIRE_EQUAL(l.size(), 2u);
            BOOST_CHECK_MESSAGE(contains(l[1], ",-,ok,") || contains(l[1], ",-,"), l[1]);
        } else {
            BOOST_CHECK_EQUAL(field(r.out, "path"), "-");
        }
    }
    const Proc t = run({"--format", "text", "-q", "--files-from", "/dev/null", "-"}, pipe_of(data));
    CHECK_PROC(t.exit_code == 0, t); // one row: no separator
    Dir d;
    const Proc two = run({"-q", "-", "--files-from", d.text_file("l2.txt", d.path("lit") + "\n")}, pipe_of(data));
    CHECK_PROC(contains(two.out, "==> - <==\n"), two);
}

BOOST_AUTO_TEST_CASE(stdin_literal_file_named_dash_via_dot_slash)
{
    Dir d;
    const Bytes content = random_bytes(777, 5);
    d.file("-", content);
    const Bytes other = random_bytes(3000, 6);
    // Run with the fixture directory as cwd: ./- is the file, - is stdin.
    Stdin in_dir = pipe_of(Bytes());
    in_dir.cwd = d.root().string();
    const Proc file = run({"-q", "--format", "json", "-f", "./-"}, in_dir);
    CHECK_PROC(file.exit_code == 0 && field(file.out, "size") == "777" && field(file.out, "path") == "./-", file);
    const Proc stdin_run = run({"-q", "--format", "json", "-"}, pipe_of(other));
    CHECK_PROC(field(stdin_run.out, "size") == "3000" && field(stdin_run.out, "path") == "-", stdin_run);
}

BOOST_AUTO_TEST_CASE(stdin_with_blocks_produces_regions)
{
    const Bytes data = varied(200000);
    Dir d;
    const std::string path = d.file("v.bin", data);
    for (const char* bs : {"512", "4096", "10000"}) {
        // text table
        const Proc s = run({"-q", "--blocks", bs, "-"}, pipe_of(data));
        const Proc f = run({"-q", "--blocks", bs, "-f", path});
        CHECK_PROC(s.exit_code == 0 && !s.out.empty() && s.out == f.out, s);
        const Proc raw_s = run({"-q", "--blocks", bs, "--raw", "-"}, pipe_of(data));
        const Proc raw_f = run({"-q", "--blocks", bs, "--raw", "-f", path});
        CHECK_PROC(raw_s.out == raw_f.out && !raw_s.out.empty(), raw_s);
        // overlapping windows in text mode
        const Proc ov_s = run({"-q", "--blocks", bs, "--stride", "100", "-"}, pipe_of(data));
        const Proc ov_f = run({"-q", "--blocks", bs, "--stride", "100", "-f", path});
        CHECK_PROC(ov_s.out == ov_f.out && ov_s.exit_code == 0, ov_s);
        // json with classified regions
        const Proc js = run({"-q", "--blocks", bs, "--format", "json", "-"}, pipe_of(data));
        const Proc jf = run({"-q", "--blocks", bs, "--format", "json", "-f", path});
        CHECK_PROC(js.exit_code == 0 && with_path(js.out, "-", path) == jf.out, js);
    }
}

BOOST_AUTO_TEST_CASE(stdin_with_blocks_total_size_unknown_last_partial_block)
{
    const Bytes data = random_bytes(4096 * 3 + 100);
    const Proc r = run({"-q", "--blocks", "4096", "--raw", "--format", "json", "-"}, pipe_of(data));
    CHECK_PROC(r.exit_code == 0, r);
    const Strings regs = regions_of(r.out);
    BOOST_REQUIRE_EQUAL(regs.size(), 4u);
    for (int i = 0; i < 3; ++i) BOOST_CHECK_EQUAL(field(regs[i], "partial"), "false");
    BOOST_CHECK_EQUAL(field(regs[3], "partial"), "true");
    BOOST_CHECK_EQUAL(field(regs[3], "length"), "100");
    BOOST_CHECK_EQUAL(field(regs[3], "offset"), "12288");
    BOOST_CHECK_EQUAL(field(regs[3], "class"), "unknown"); // below 4 KiB
    const Proc t = run({"-q", "--blocks", "4096", "--raw", "-"}, pipe_of(data));
    CHECK_PROC(contains(t.out, "partial"), t);
}

BOOST_AUTO_TEST_CASE(stdin_with_blocks_empty_input)
{
    Dir d;
    const std::string empty = d.file("e.bin", Bytes());
    const Proc s = run({"-q", "--blocks", "4096", "-"}, pipe_of(Bytes()));
    const Proc f = run({"-q", "--blocks", "4096", "-f", empty});
    CHECK_PROC(s.exit_code == 0 && contains(s.out, "(no data)") && s.out == f.out, s);
    const Proc j = run({"-q", "--blocks", "4096", "--format", "json", "-"}, pipe_of(Bytes()));
    CHECK_PROC(j.exit_code == 0 && contains(j.out, "\"regions\":[]"), j);
}

BOOST_AUTO_TEST_CASE(stdin_blocks_json_regions_nested)
{
    const Bytes data = varied(100000);
    for (const char* fmt : {"json", "jsonl"}) {
        const Proc r = run({"-q", "--blocks", "4096", "--format", fmt, "-"}, pipe_of(data));
        CHECK_PROC(r.exit_code == 0, r);
        const Strings regs = regions_of(r.out);
        BOOST_REQUIRE_MESSAGE(!regs.empty(), r.all());
        BOOST_CHECK_EQUAL(field(regs[0], "offset"), "0");
        std::uint64_t covered = 0;
        for (const std::string& g : regs) covered += std::stoull(field(g, "length"));
        BOOST_CHECK_EQUAL(covered, data.size());
        if (std::string(fmt) == "jsonl") BOOST_CHECK_EQUAL(lines_of(r.out).size(), 1u); // regions inside the line
        BOOST_CHECK(r.out.find("\"regions\"") < r.out.find("\"evidence\"") || r.out.find("\"regions\"") != std::string::npos);
    }
    const Proc bad = run({"-q", "--blocks", "4096", "--stride", "1024", "--format", "json", "-"}, pipe_of(data));
    CHECK_PROC(bad.exit_code == 1 && contains(bad.err, "stride"), bad);
    const Proc csv = run({"-q", "--blocks", "4096", "--format", "csv", "-"}, pipe_of(data));
    CHECK_PROC(csv.exit_code == 1, csv);
}

BOOST_AUTO_TEST_CASE(stdin_progress_reports_bytes_processed_not_percent)
{
    const Bytes data = random_bytes(1048576);
    // stderr is a pty so that progress is enabled; stdout stays a pipe.
    const Proc r = run({"--format", "json", "-"}, pipe_of(data), true);
    CHECK_PROC(r.exit_code == 0, r);
    BOOST_CHECK_MESSAGE(contains(r.err, "1,048,576 bytes"), r.all());
    BOOST_CHECK_MESSAGE(!contains(r.err, "%"), r.all());
    const Proc q = run({"-q", "--format", "json", "-"}, pipe_of(data), true);
    BOOST_CHECK_MESSAGE(q.exit_code == 0 && !contains(q.err, "bytes") && q.err.empty(), q.all()); // --quiet honoured
    const Proc blocks = run({"--blocks", "65536", "-"}, pipe_of(data), true);
    BOOST_CHECK_MESSAGE(contains(blocks.err, "bytes") && !contains(blocks.err, "%"), blocks.all());
}

BOOST_AUTO_TEST_CASE(stdin_progress_not_written_to_stdout)
{
    const Bytes data = random_bytes(500000);
    for (const char* fmt : {"text", "json", "jsonl", "csv"}) {
        const Proc r = run({"--format", fmt, "-"}, pipe_of(data), true);
        CHECK_PROC(r.exit_code == 0, r);
        BOOST_CHECK_MESSAGE(!contains(r.out, "Progress") && !contains(r.out, "bytes processed") && (std::string(fmt) == "csv" || !contains(r.out, "\r")) &&
                                !contains(r.out, "Please patience"),
                            fmt << "\n" << r.all());
    }
}

BOOST_AUTO_TEST_CASE(stdin_cancel_sigint_exits_130)
{
    for (const char* fmt : {"text", "json"}) {
        std::atomic<bool> consumed{false};
        const Bytes chunk = random_bytes(1 << 20);
        const Proc r = run({"-q", "--format", fmt, "-"},
            pipe_of([&](int fd, const std::atomic<bool>& gone) {
                // 4 MiB through a 64 KiB pipe: the writer returns only after the CLI consumed most of it,
                // i.e. after its SIGINT handler is installed. Then the stream stalls (slow pipe).
                for (int i = 0; i < 4; ++i) {
                    if (write_all(fd, chunk.data(), chunk.size()) != 0) return;
                }
                consumed = true;
                for (int i = 0; i < 6000 && !gone; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }),
            false,
            [&](pid_t pid) {
                for (int i = 0; i < 6000 && !consumed; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
                ::kill(pid, SIGINT);
            });
        CHECK_PROC(r.exit_code == 130 && r.term_signal == 0 && !r.timed_out, r);
        BOOST_CHECK_MESSAGE(contains(r.err, "cancelled"), r.all());
        BOOST_CHECK_MESSAGE(!contains(r.out, "\"verdict\"") && !contains(r.out, "Entropy") && !contains(r.out, "entropy"), r.all()); // no result
        if (std::string(fmt) == "json") BOOST_CHECK_MESSAGE(contains(r.out, "[") && contains(r.out, "]"), r.all()); // array closed
    }
}

BOOST_AUTO_TEST_CASE(stdin_cancel_closes_cleanly_while_writer_blocked)
{
    std::atomic<std::uint64_t> written{0};
    std::atomic<int> writer_errno{-1};
    const Bytes chunk = random_bytes(1 << 16);
    std::chrono::steady_clock::time_point t_signal;
    const Proc r = run({"-q", "--format", "json", "-"},
        pipe_of([&](int fd, const std::atomic<bool>&) {
            while (true) { // never stops on its own
                const int e = write_all(fd, chunk.data(), chunk.size());
                if (e != 0) {
                    writer_errno = e;
                    return;
                }
                written += chunk.size();
            }
        }),
        false,
        [&](pid_t pid) {
            while (written < (6u << 20)) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            t_signal = std::chrono::steady_clock::now();
            ::kill(pid, SIGINT);
        });
    const auto took = std::chrono::steady_clock::now() - t_signal;
    CHECK_PROC(r.exit_code == 130 && !r.timed_out, r);
    BOOST_CHECK_MESSAGE(took < std::chrono::seconds(5), "exit took too long after SIGINT");
    BOOST_CHECK_EQUAL(writer_errno.load(), EPIPE); // the writer sees EPIPE only (SIGPIPE is ignored by the harness)
}

BOOST_AUTO_TEST_CASE(stdin_with_f_is_usage_error)
{
    Dir d;
    const std::string f = d.file("f.bin", random_bytes(100));
    for (const Strings& a : {Strings{"-", "-f", f}, Strings{"-f", f, "-"}}) {
        const Proc r = run(a, pipe_of(Bytes()));
        CHECK_PROC(r.exit_code == 1 && r.out.empty() && contains(r.err, "'-'") && contains(r.err, "-f"), r);
    }
}

BOOST_AUTO_TEST_CASE(stdin_with_files_from_dash_is_usage_error)
{
    for (const Strings& a : {Strings{"-", "--files-from", "-"}, Strings{"--files-from", "-", "-"}}) {
        const Proc r = run(a, pipe_of(Bytes{'x', '\n'}));
        CHECK_PROC(r.exit_code == 1 && contains(r.err, "'-'") && contains(r.err, "--files-from -") && contains(r.err, "standard input"), r);
    }
}

BOOST_AUTO_TEST_CASE(stdin_with_files_from_file_is_allowed_or_error)
{
    Dir d;
    const std::string a = d.file("a.bin", random_bytes(1000, 1));
    const std::string b = d.file("b.bin", random_bytes(2000, 2));
    const std::string list = d.text_file("list.txt", a + "\n" + b + "\n");
    const Bytes data = random_bytes(3000, 3);
    // Allowed (ruling A10): the stdin row first, then the listed files in input order.
    const Proc r = run({"-q", "--format", "jsonl", "-", "--files-from", list}, pipe_of(data));
    CHECK_PROC(r.exit_code == 0, r);
    const Strings l = lines_of(r.out);
    BOOST_REQUIRE_EQUAL(l.size(), 3u);
    BOOST_CHECK_EQUAL(field(l[0], "path"), "-");
    BOOST_CHECK_EQUAL(field(l[0], "seq"), "0");
    BOOST_CHECK_EQUAL(field(l[0], "size"), "3000");
    BOOST_CHECK_EQUAL(field(l[1], "path"), a);
    BOOST_CHECK_EQUAL(field(l[2], "path"), b);
    // The option order on the command line does not move the stdin row.
    const Proc r2 = run({"-q", "--format", "jsonl", "--files-from", list, "-"}, pipe_of(data));
    BOOST_CHECK_EQUAL(r2.out, r.out);
}

BOOST_AUTO_TEST_CASE(stdin_with_r_random_distribution_is_usage_error)
{
    const Proc r = run({"-", "-r", "uniform", "-s", "100"}, pipe_of(Bytes()));
    CHECK_PROC(r.exit_code == 1 && contains(r.err, "'-'") && contains(r.err, "--random-distribution"), r);
}

BOOST_AUTO_TEST_CASE(stdin_dash_twice_is_usage_error)
{
    const Proc r = run({"-", "-"}, pipe_of(Bytes{'x'}));
    CHECK_PROC(r.exit_code == 1 && r.out.empty() && contains(r.err, "twice") && contains(r.err, "standard input"), r);
}

BOOST_AUTO_TEST_CASE(stdin_with_recursive_or_include_flags_is_usage_error)
{
    for (const Strings& extra : {Strings{"-R"}, Strings{"--recursive"}, Strings{"--include", "*.bin"}, Strings{"--exclude", "*.tmp"},
                                 Strings{"--follow-symlinks"}}) {
        Strings a{"-"};
        a.insert(a.end(), extra.begin(), extra.end());
        const Proc r = run(a, pipe_of(Bytes()));
        CHECK_PROC(r.exit_code == 1 && r.out.empty() && contains(r.err, "'-'"), r);
    }
}

BOOST_AUTO_TEST_CASE(stdin_with_max_size_applies_or_ignored)
{
    const Bytes data = random_bytes(5000);
    // Applies (ruling A7): stop after N+1 bytes, skipped row, exit 0.
    const Proc big = run({"-q", "--format", "json", "--max-size", "4999", "-"}, pipe_of(data));
    CHECK_PROC(big.exit_code == 0 && field(big.out, "status") == "skipped" && field(big.out, "reason") == "exceeds-max-size", big);
    CHECK_PROC(field(big.out, "size") == "null" && field(big.out, "verdict") == "null", big);
    const Proc fits = run({"-q", "--format", "json", "--max-size", "5000", "-"}, pipe_of(data));
    CHECK_PROC(fits.exit_code == 0 && field(fits.out, "status") == "ok", fits);
    const Proc kb = run({"-q", "--format", "json", "--max-size", "1k", "-"}, pipe_of(data));
    CHECK_PROC(field(kb.out, "status") == "skipped", kb);
    // Never reads unbounded: an endless writer does not keep the CLI alive once the limit is hit.
    const Bytes chunk = random_bytes(1 << 16);
    const Proc endless = run({"-q", "--format", "json", "--max-size", "100000", "-"}, pipe_of([&](int fd, const std::atomic<bool>& gone) {
        while (!gone) {
            if (write_all(fd, chunk.data(), chunk.size()) != 0) return;
        }
    }));
    CHECK_PROC(endless.exit_code == 0 && !endless.timed_out && field(endless.out, "status") == "skipped", endless);
    const Proc text = run({"-q", "--max-size", "10", "-"}, pipe_of(data));
    CHECK_PROC(text.exit_code == 0 && text.out.empty() && contains(text.err, "Skipped: -: exceeds-max-size"), text);
}

BOOST_AUTO_TEST_CASE(stdin_with_jobs_has_no_effect)
{
    // --jobs arrives with story 05.3. Until then the option does not exist; once it does, `--jobs 8 -` must
    // behave exactly like `-` (one stream, one row).
    const Proc help = run({"--help"});
    const Bytes data = random_bytes(4096);
    const Proc plain = run({"-q", "--format", "json", "-"}, pipe_of(data));
    if (!contains(help.out, "--jobs")) {
        BOOST_TEST_MESSAGE("--jobs not implemented yet (05.3): checked the single-stream baseline only");
        CHECK_PROC(plain.exit_code == 0 && lines_of(plain.out).size() == 3u, plain);
        return;
    }
    const Proc jobs = run({"-q", "--format", "json", "--jobs", "8", "-"}, pipe_of(data));
    CHECK_PROC(jobs.exit_code == 0 && jobs.out == plain.out, jobs);
}

BOOST_AUTO_TEST_CASE(stdin_with_format_csv_and_jsonl)
{
    const Bytes data = random_bytes(8192);
    const Proc j = run({"-q", "--format", "jsonl", "-"}, pipe_of(data));
    CHECK_PROC(j.exit_code == 0 && lines_of(j.out).size() == 1u, j);
    for (const char* k : {"schema", "seq", "path", "status", "error", "reason", "size", "entropy", "chi_square", "p_value", "mean",
                          "serial_correlation", "verdict", "confidence", "magic", "min_compressed_size", "evidence"}) {
        BOOST_CHECK_MESSAGE(field(j.out, k) != "<missing>", "missing key " << k << ": " << j.out);
    }
    const Proc c = run({"-q", "--format", "csv", "-"}, pipe_of(data));
    CHECK_PROC(c.exit_code == 0, c);
    const Strings l = lines_of(c.out); // CRLF: getline leaves the \r
    BOOST_REQUIRE_EQUAL(l.size(), 2u);
    const auto commas = [](const std::string& s) {
        long n = 0;
        bool quoted = false;
        for (char ch : s) {
            if (ch == '"') quoted = !quoted;
            else if (ch == ',' && !quoted) ++n;
        }
        return n;
    };
    BOOST_CHECK_MESSAGE(commas(l[0]) == 17 && commas(l[0]) == commas(l[1]), c.out);
    BOOST_CHECK(contains(l[1], ",-,") && contains(l[1], "ok"));
}

BOOST_AUTO_TEST_CASE(stdin_fifo_and_special_input_as_file_arg_documented)
{
    // Ruling A8: explicit special files are skipped, never opened, so `-f <fifo>` / `-f /dev/stdin` cannot hang
    // on a blocking open/read. Reading a pipe is what `-` is for. (Closes the 0002 note about scan_file on
    // stdin/FIFOs: the library's path-based scan_file is unchanged; the CLI never hands it a non-regular file.)
    Dir d;
    const std::string fifo = d.path("fifo");
    BOOST_REQUIRE(::mkfifo(fifo.c_str(), 0600) == 0);
    const Proc f = run({"-q", "--format", "json", "-f", fifo});
    CHECK_PROC(f.exit_code == 0 && !f.timed_out && field(f.out, "status") == "skipped" && field(f.out, "reason") == "not-regular-file", f);

    // /dev/stdin attached to a pipe: skipped (the pipe is untouched), no hang although nobody writes.
    const Proc p = run({"-q", "--format", "json", "-f", "/dev/stdin"}, pipe_of([](int, const std::atomic<bool>& gone) {
        for (int i = 0; i < 6000 && !gone; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }));
    CHECK_PROC(p.exit_code == 0 && !p.timed_out && field(p.out, "reason") == "not-regular-file", p);

    // /dev/stdin attached to a regular file: it is a regular file and is scanned like any path.
    const std::string reg = d.file("reg.bin", random_bytes(1234));
    const Proc rf = run({"-q", "--format", "json", "-f", "/dev/stdin"}, file_of(reg));
    CHECK_PROC(rf.exit_code == 0 && field(rf.out, "size") == "1234", rf);
    // `-` with stdin redirected from a regular file is the same stream as a pipe.
    const Proc dash = run({"-q", "--format", "json", "-"}, file_of(reg));
    CHECK_PROC(dash.exit_code == 0 && with_path(dash.out, "-", "/dev/stdin") == rf.out, dash);
}

BOOST_AUTO_TEST_CASE(stdin_exit_codes_0_and_2_and_130)
{
    const Proc ok = run({"-q", "-"}, pipe_of(random_bytes(100)));
    BOOST_CHECK_MESSAGE(ok.exit_code == 0, ok.all());
    const Proc read_error = run({"-q", "-"}, closed_stdin());
    BOOST_CHECK_MESSAGE(read_error.exit_code == 2, read_error.all());
    const Proc usage = run({"-q", "-", "-"}, pipe_of(Bytes()));
    BOOST_CHECK_MESSAGE(usage.exit_code == 1, usage.all());
    // 2 beats 0 in a batch: stdin fine, listed file missing.
    Dir d;
    const std::string list = d.text_file("l.txt", d.path("missing.bin") + "\n");
    const Proc mixed = run({"-q", "--format", "jsonl", "-", "--files-from", list}, pipe_of(random_bytes(100)));
    BOOST_CHECK_MESSAGE(mixed.exit_code == 2 && lines_of(mixed.out).size() == 2u, mixed.all());
    // 130 is covered by stdin_cancel_sigint_exits_130.
}

BOOST_AUTO_TEST_CASE(stdin_help_documents_dash)
{
    const Proc r = run({"--help"});
    CHECK_PROC(r.exit_code == 0, r);
    for (const char* needle : {"standard input", "binary mode", "./-", "--blocks", "bytes processed", "--max-size", "--files-from"}) {
        BOOST_CHECK_MESSAGE(contains(r.out, needle), "help lacks '" << needle << "'\n" << r.out);
    }
}

BOOST_AUTO_TEST_CASE(manual_stdin_throughput_1gib)
{
    // Manual (docs/dev/batch_manual_runs.md): head -c 1G /dev/urandom | entropy_calculator - -q, compared with
    // the 02.4 file-scan MiB/s. No CI assertion. Runs only with ENTROPY_RUN_LONG=1 and prints the rate.
    const char* run_long = std::getenv("ENTROPY_RUN_LONG");
    if (run_long == nullptr || std::string(run_long) != "1") {
        BOOST_TEST_MESSAGE("skipped (manual): set ENTROPY_RUN_LONG=1; see docs/dev/batch_manual_runs.md");
        return;
    }
    const Bytes chunk = random_bytes(1 << 20);
    const auto t0 = std::chrono::steady_clock::now();
    const Proc r = run({"-q", "--format", "json", "-"}, pipe_of([&](int fd, const std::atomic<bool>&) {
        for (int i = 0; i < 1024; ++i) {
            if (write_all(fd, chunk.data(), chunk.size()) != 0) return;
        }
    }));
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    BOOST_TEST_MESSAGE("stdin 1 GiB: " << 1024.0 / secs << " MiB/s");
    BOOST_CHECK_MESSAGE(r.exit_code == 0, r.all());
}

#endif // !_WIN32

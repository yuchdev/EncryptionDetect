// Story 05.3: parallel scanning (`--jobs N`).
//
// Test classification:
//  - jobs_* / pool_* / cancel_* (in-process): unit and integration tests of `run_batch` with a worker pool
//    (batch_scan.h), driven through the injectable `AnalyzeFunction` (fake files, blocking latches instead of
//    sleeps) or through real files in a fixture directory, and rendered through the real `BatchRenderer`s.
//    Seeds are fixed (kSeed, printed in failure messages). On failure first check
//    entropy_calculator/include/entropy_calculator/batch_scan.h (`detail::run_pool`: claim window, reorder
//    buffer, cancel handling), then the renderer.
//  - jobs_* / cancel_sigint_* / pool_memory_* (process level, POSIX): the built entropy_calculator
//    (ENTROPY_CALCULATOR_EXE) with every case under a 60 s watchdog. On failure first check run_file_sources()
//    in main.cpp and CommandLineParams (`--jobs`).
//  - Tests marked "(tsan)" in the spec carry the ctest label `tsan` (tests/CMakeLists.txt); the whole batch
//    suite must pass under ThreadSanitizer (build/m5tsan, ENTROPY_SANITIZE=thread).
//  - Boundaries: up to 10,000 tiny fake items, 16 workers; 128 MiB of sparse files for the memory test; the
//    seams never use sleeps for correctness (waits are bounded by a 15 s timeout so a bug is a failure, not a
//    hang). Ruling A9: rows are delivered in item order for every format and `--jobs`; the cancel policy is "contiguous completed
//    prefix" (A11): rows completed after an unfinished earlier item are dropped.
//  - Manual cases (manual_parallel_speedup_1000_files, manual_tsan_full_batch_run) run only with
//    ENTROPY_RUN_LONG=1 (docs/dev/batch_manual_runs.md) and never assert a threshold.

#include <boost/test/unit_test.hpp>

#include <entropy_calculator/batch_options.h>
#include <entropy_calculator/batch_render.h>
#include <entropy_calculator/batch_scan.h>
#include <entropy_calculator/batch_walker.h>
#include <entropy_calculator/cancel_handler.h>
#include <entropy_calculator/command_line_parser.h>

#include <entropy/file_scanner.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <sstream>
#include <streambuf>
#include <string>
#include <system_error>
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

constexpr std::uint32_t kSeed = 20261114u;
using Bytes = std::vector<std::uint8_t>;
using Strings = std::vector<std::string>;
using Clock = std::chrono::steady_clock;

#define SEED_MSG " (seed=" << kSeed << ")"

#if defined(__SANITIZE_THREAD__)
constexpr bool kUnderTsan = true;
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
constexpr bool kUnderTsan = true;
#else
constexpr bool kUnderTsan = false;
#endif
#else
constexpr bool kUnderTsan = false;
#endif

Bytes random_bytes(std::size_t n, std::uint32_t seed)
{
    std::mt19937 gen(seed);
    Bytes b(n);
    for (auto& x : b) x = static_cast<std::uint8_t>(gen() & 0xFF);
    return b;
}

bool contains(const std::string& s, const std::string& needle) { return s.find(needle) != std::string::npos; }

Strings lines_of(const std::string& s)
{
    Strings out;
    std::istringstream in(s);
    for (std::string l; std::getline(in, l);) out.push_back(l);
    return out;
}

/// Value of the integer `"seq":` field of one jsonl/json row line (-1 when absent).
long seq_of(const std::string& line)
{
    const std::size_t p = line.find("\"seq\":");
    if (p == std::string::npos) return -1;
    return std::strtol(line.c_str() + p + 6, nullptr, 10);
}

// --------------------------------------------------------------------------------------------
// Fixture directory (RAII, under the ctest build directory)
// --------------------------------------------------------------------------------------------
class Dir {
public:
    Dir()
    {
        static std::atomic<int> counter{0};
        root_ = fs::path(ENTROPY_TEST_BINARY_DIR) / "parallel_fixtures" /
                (std::to_string(Clock::now().time_since_epoch().count()) + "_" + std::to_string(counter++));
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
    const fs::path& root() const { return root_; }

private:
    fs::path root_;
};

/// `n` seeded files of mixed size and content (random, constant, text-like, empty) in @p d, named so that the
/// byte-wise sorted walk order is the creation order.
void make_files(const Dir& d, std::size_t n, std::uint32_t seed = kSeed, std::size_t max_size = 20000)
{
    std::mt19937 gen(seed);
    for (std::size_t i = 0; i < n; ++i) {
        char name[32];
        std::snprintf(name, sizeof name, "f%05zu.bin", i);
        const std::size_t size = (i % 17 == 0) ? 0 : gen() % max_size + 1;
        Bytes data(size);
        switch (i % 3) {
        case 0: data = random_bytes(size, seed + static_cast<std::uint32_t>(i)); break;
        case 1: std::fill(data.begin(), data.end(), static_cast<std::uint8_t>(i)); break;
        default:
            for (auto& x : data) x = static_cast<std::uint8_t>('a' + gen() % 20);
            break;
        }
        d.file(name, data);
    }
}

std::vector<WorkItem> walk(const Dir& d, const WalkOptions& options = WalkOptions())
{
    static const std::unique_ptr<FileSystem> fs_impl = make_boost_file_system();
    return walk_directory(d.root().string(), options, *fs_impl);
}

/// `n` fake `Scan` items `f00000..` (no file behind them; use together with a fake `analyze`).
std::vector<WorkItem> fake_items(std::size_t n)
{
    std::vector<WorkItem> items(n);
    for (std::size_t i = 0; i < n; ++i) {
        char name[32];
        std::snprintf(name, sizeof name, "f%05zu", i);
        items[i].path = name;
        items[i].relative_path = name;
    }
    return items;
}

std::size_t index_of(const std::string& path) { return static_cast<std::size_t>(std::stoul(path.substr(1))); }

FileAnalysis ok_analysis()
{
    FileAnalysis a;
    a.status = ScanStatus::Ok;
    return a;
}

FileAnalysis cancelled_analysis()
{
    FileAnalysis a;
    a.status = ScanStatus::Cancelled;
    return a;
}

BatchScanConfig config_with(std::uint64_t jobs, AnalyzeFunction analyze = AnalyzeFunction())
{
    BatchScanConfig c;
    c.jobs = jobs;
    c.analyze = std::move(analyze);
    c.scan.cancel = std::make_shared<std::atomic<bool>>(false);
    return c;
}

struct Rendered {
    std::string out, diag;
    BatchOutcome outcome;
};

/// Run the batch and render it like the CLI does (renderer called from the run_batch callback).
Rendered render(const std::vector<WorkItem>& items, const BatchScanConfig& config, ReportFormat format)
{
    Rendered r;
    std::ostringstream out, diag;
    const std::unique_ptr<BatchRenderer> renderer = make_batch_renderer(format, out, diag, items.size() > 1);
    renderer->begin();
    r.outcome = run_batch(items, config, [&](const BatchRow& row) { renderer->write(row); });
    renderer->end(r.outcome.cancelled);
    r.out = out.str();
    r.diag = diag.str();
    return r;
}

/// Bounded wait on a predicate (never an unbounded hang). System-clock `wait_until` on purpose: see
/// `detail::timed_wait` (ThreadSanitizer before GCC 12 does not intercept `pthread_cond_clockwait`).
template <class Pred>
bool timed_wait(std::condition_variable& cv, std::unique_lock<std::mutex>& lock, std::chrono::milliseconds limit, Pred pred)
{
    return cv.wait_until(lock, std::chrono::system_clock::now() + limit, pred);
}

template <class Pred>
bool wait_until(std::mutex& m, std::condition_variable& cv, Pred pred, std::chrono::seconds limit = std::chrono::seconds(15))
{
    std::unique_lock<std::mutex> lock(m);
    return timed_wait(cv, lock, std::chrono::duration_cast<std::chrono::milliseconds>(limit), pred);
}

std::size_t thread_count()
{
#if defined(__linux__)
    std::size_t n = 0;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator("/proc/self/task", ec)) {
        (void)e;
        ++n;
    }
    return n;
#else
    return 0;
#endif
}

/// Thread count once it has dropped to `expected` (polls up to 3 s: an exited std::async/pool thread can
/// linger in /proc briefly after join/get returns, notably under ThreadSanitizer).
std::size_t thread_count_settled(std::size_t expected)
{
    std::size_t n = thread_count();
    for (int i = 0; i < 300 && n > expected; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        n = thread_count();
    }
    return n;
}

/// Baseline thread count taken after a warm-up thread has been created and joined, so runtime-lazy helper
/// threads (ThreadSanitizer starts a background thread on first pthread_create) are already counted.
std::size_t thread_baseline()
{
    std::thread([] {}).join();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    return thread_count();
}

/// Cheap structural check of a complete `--format json` document: one array, one object per line.
bool is_json_array_of_rows(const std::string& s, std::size_t rows)
{
    if (rows == 0) return s == "[]\n";
    if (s.size() < 4 || s.compare(0, 2, "[\n") != 0 || s.compare(s.size() - 3, 3, "\n]\n") != 0) return false;
    std::size_t objects = 0;
    for (const std::string& l : lines_of(s)) {
        if (l == "[" || l == "]") continue;
        std::string t = l;
        if (!t.empty() && t.back() == ',') t.pop_back();
        if (t.size() < 2 || t.front() != '{' || t.back() != '}') return false;
        ++objects;
    }
    return objects == rows;
}

// --------------------------------------------------------------------------------------------
// Process runner (POSIX)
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
               (timed_out ? " TIMED OUT" : "") + "\nstdout:\n" + out.substr(0, 3000) + "\nstderr:\n" + err.substr(0, 3000);
    }
};

#define CHECK_PROC(cond, proc) BOOST_CHECK_MESSAGE((cond), (proc).all() << SEED_MSG)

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
            break;
        }
    }
    ::close(fd);
}

/// Run the CLI. @p stdin_data (if non-null) is written to a pipe on the child's stdin, otherwise stdin is
/// /dev/null. `during(pid)` runs on the calling thread after the child started (used to send SIGINT).
Proc run(const Strings& args, const std::string* stdin_data = nullptr, const std::function<void(pid_t)>& during = {},
         int timeout_s = 120)
{
    static const bool sigpipe_ignored = [] { return ::signal(SIGPIPE, SIG_IGN) != SIG_ERR; }();
    (void)sigpipe_ignored;
    Strings argv_s{ENTROPY_CALCULATOR_EXE};
    argv_s.insert(argv_s.end(), args.begin(), args.end());
    std::vector<char*> argv;
    for (auto& a : argv_s) argv.push_back(a.data());
    argv.push_back(nullptr);

    int po[2], pe[2], pi[2];
    BOOST_REQUIRE(::pipe(po) == 0 && ::pipe(pe) == 0 && ::pipe(pi) == 0);
    const pid_t pid = ::fork();
    BOOST_REQUIRE(pid >= 0);
    if (pid == 0) {
        if (stdin_data != nullptr) {
            ::dup2(pi[0], 0);
        } else {
            const int fd = ::open("/dev/null", O_RDONLY);
            ::dup2(fd, 0);
        }
        ::dup2(po[1], 1);
        ::dup2(pe[1], 2);
        for (int fd : {po[0], po[1], pe[0], pe[1], pi[0], pi[1]}) ::close(fd);
        ::execv(argv[0], argv.data());
        ::_exit(127);
    }
    ::close(po[1]);
    ::close(pe[1]);
    ::close(pi[0]);
    Proc r;
    std::thread t_out(drain, po[0], std::ref(r.out));
    std::thread t_err(drain, pe[0], std::ref(r.err));
    std::thread t_in([fd = pi[1], stdin_data] {
        if (stdin_data != nullptr) {
            std::size_t off = 0;
            while (off < stdin_data->size()) {
                const ssize_t n = ::write(fd, stdin_data->data() + off, stdin_data->size() - off);
                if (n < 0) break;
                off += static_cast<std::size_t>(n);
            }
        }
        ::close(fd);
    });
    if (during) during(pid);

    int status = 0;
    rusage ru;
    std::memset(&ru, 0, sizeof ru);
    const auto deadline = Clock::now() + std::chrono::seconds(timeout_s);
    while (true) {
        const pid_t w = ::wait4(pid, &status, WNOHANG, &ru);
        if (w == pid) break;
        if (w < 0 && errno != EINTR) break;
        if (Clock::now() > deadline) {
            r.timed_out = true;
            ::kill(pid, SIGKILL);
            ::wait4(pid, &status, 0, &ru);
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    t_in.join();
    t_out.join();
    t_err.join();
    r.exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    r.term_signal = WIFSIGNALED(status) ? WTERMSIG(status) : 0;
    r.max_rss_kb = ru.ru_maxrss;
    return r;
}

#endif // !_WIN32

} // namespace


// ============================================================================================
// Ordering and determinism
// ============================================================================================

BOOST_AUTO_TEST_CASE(jobs_output_identical_jobs1_vs_jobs8_json)
{
    Dir d;
    make_files(d, 200);
    std::vector<WorkItem> items = walk(d);
    BOOST_REQUIRE_EQUAL(items.size(), 200u);
    BatchScanConfig c1 = config_with(1), c8 = config_with(8);
    c1.scan.chunk_size = c8.scan.chunk_size = 4096;
    const Rendered a = render(items, c1, ReportFormat::Json);
    const Rendered b = render(items, c8, ReportFormat::Json);
    BOOST_CHECK_MESSAGE(a.out == b.out, "json output differs between --jobs 1 and 8" << SEED_MSG);
    BOOST_CHECK(is_json_array_of_rows(a.out, 200));
    BOOST_CHECK_GT(b.outcome.workers, 1u);
    BOOST_CHECK_EQUAL(a.outcome.workers, 0u);
}

BOOST_AUTO_TEST_CASE(jobs_output_identical_jobs1_vs_jobs8_csv)
{
    Dir d;
    make_files(d, 120);
    std::vector<WorkItem> items = walk(d);
    // An error row (file vanished after listing), a skipped row (--max-size) and a failed explicit path.
    fs::remove(d.root() / "f00040.bin");
    WalkOptions limited;
    limited.max_size = 5000;
    std::vector<WorkItem> with_skips = walk(d, limited);
    items.insert(items.end(), with_skips.begin(), with_skips.end());
    WorkItem missing;
    missing.path = d.path("does-not-exist");
    missing.action = WorkItem::Action::Fail;
    missing.reason = row_reason::kNotFound;
    missing.message = "cannot read file: " + missing.path + " (No such file or directory)";
    items.insert(items.begin() + 7, missing);

    const Rendered a = render(items, config_with(1), ReportFormat::Csv);
    const Rendered b = render(items, config_with(8), ReportFormat::Csv);
    BOOST_CHECK_MESSAGE(a.out == b.out, "csv output differs between --jobs 1 and 8" << SEED_MSG);
    BOOST_CHECK(contains(a.out, ",error,"));
    BOOST_CHECK(contains(a.out, ",skipped,"));
    BOOST_CHECK(contains(a.out, "not-found"));
}

BOOST_AUTO_TEST_CASE(jobs_output_identical_for_blocks_mode)
{
    Dir d;
    make_files(d, 60, kSeed, 30000);
    const std::vector<WorkItem> items = walk(d);
    BlocksScanConfig blocks;
    blocks.block.block_size = 1024;
    blocks.block.stride = 1024;
    blocks.with_report = true;
    blocks.classify = true;
    BatchScanConfig c1 = config_with(1), c8 = config_with(8);
    c1.blocks = c8.blocks = blocks;
    c1.scan.chunk_size = c8.scan.chunk_size = 2048;
    for (ReportFormat f : {ReportFormat::Json, ReportFormat::Jsonl}) {
        const Rendered a = render(items, c1, f);
        const Rendered b = render(items, c8, f);
        BOOST_CHECK_MESSAGE(a.out == b.out, "--blocks output differs between --jobs 1 and 8" << SEED_MSG);
        BOOST_CHECK(contains(a.out, "\"regions\""));
    }
    BlocksScanConfig text_blocks = blocks;
    text_blocks.with_report = false;
    text_blocks.classify = false;
    c1.blocks = c8.blocks = text_blocks;
    const Rendered ta = render(items, c1, ReportFormat::Text);
    const Rendered tb = render(items, c8, ReportFormat::Text);
    BOOST_CHECK_MESSAGE(ta.out == tb.out && !ta.out.empty(), "text --blocks output differs" << SEED_MSG);
}

BOOST_AUTO_TEST_CASE(jobs_output_in_sorted_path_order_not_completion_order)
{
    constexpr std::size_t kN = 120, kBlocked = 5;
    std::mutex m;
    std::condition_variable cv;
    std::vector<std::size_t> completion;
    std::size_t late = 0;
    bool timed_out = false;
    const auto analyze = [&](const std::string& path, const ScanOptions&) {
        const std::size_t idx = index_of(path);
        std::unique_lock<std::mutex> lock(m);
        if (idx < kBlocked && !timed_wait(cv, lock, std::chrono::seconds(15), [&] { return late >= 20; })) timed_out = true;
        completion.push_back(idx);
        if (idx >= kBlocked) ++late;
        cv.notify_all();
        return ok_analysis();
    };
    const Rendered r = render(fake_items(kN), config_with(8, analyze), ReportFormat::Jsonl);
    BOOST_REQUIRE(!timed_out);
    BOOST_REQUIRE_EQUAL(completion.size(), kN);
    // The seam really reordered completion: the first blocked items finished after later ones.
    BOOST_CHECK_GE(completion.front(), kBlocked);
    const Strings lines = lines_of(r.out);
    BOOST_REQUIRE_EQUAL(lines.size(), kN);
    for (std::size_t i = 0; i < kN; ++i) {
        char path[32];
        std::snprintf(path, sizeof path, "\"path\":\"f%05zu\"", i);
        BOOST_CHECK_MESSAGE(contains(lines[i], path) && seq_of(lines[i]) == static_cast<long>(i), "line " << i);
    }
}

BOOST_AUTO_TEST_CASE(jobs_jsonl_seq_field_is_input_index)
{
    Dir d;
    make_files(d, 150);
    const Rendered r = render(walk(d), config_with(8), ReportFormat::Jsonl);
    const Strings lines = lines_of(r.out);
    BOOST_REQUIRE_EQUAL(lines.size(), 150u);
    std::set<long> seen;
    for (const std::string& l : lines) {
        const long s = seq_of(l);
        BOOST_REQUIRE_MESSAGE(s >= 0, "line without seq: " << l);
        BOOST_CHECK(seen.insert(s).second); // no duplicates
    }
    BOOST_CHECK_EQUAL(seen.size(), 150u);
    BOOST_CHECK_EQUAL(*seen.begin(), 0);
    BOOST_CHECK_EQUAL(*seen.rbegin(), 149); // no gaps
}

BOOST_AUTO_TEST_CASE(jobs_jsonl_seq_sorted_after_stable_sort_equals_jobs1)
{
    Dir d;
    make_files(d, 100);
    const std::vector<WorkItem> items = walk(d);
    const Rendered one = render(items, config_with(1), ReportFormat::Jsonl);
    const Rendered eight = render(items, config_with(8), ReportFormat::Jsonl);
    Strings lines = lines_of(eight.out);
    // std::sort (seqs are unique): stable_sort's temporary buffer trips the alloc_counter operator new/delete replacement under ASan
    std::sort(lines.begin(), lines.end(), [](const std::string& a, const std::string& b) { return seq_of(a) < seq_of(b); });
    std::string sorted;
    for (const std::string& l : lines) sorted += l + "\n";
    BOOST_CHECK_MESSAGE(sorted == one.out, "sorted jobs-8 jsonl differs from jobs-1" << SEED_MSG);
    BOOST_CHECK_MESSAGE(eight.out == one.out, "ruling A9: jsonl is already in seq order for every --jobs");
}

BOOST_AUTO_TEST_CASE(jobs_jsonl_emits_as_ready)
{
    // Ruling A9: jsonl is delivered in seq order (reorder buffer), so while item 0 is blocked nothing is
    // written even though later items finished; `seq` is present on every line.
    constexpr std::size_t kN = 60;
    std::mutex m;
    std::condition_variable cv;
    std::size_t late = 0;
    std::atomic<std::size_t> delivered{0};
    std::atomic<std::size_t> delivered_when_released{999};
    bool timed_out = false;
    const auto analyze = [&](const std::string& path, const ScanOptions&) {
        const std::size_t idx = index_of(path);
        std::unique_lock<std::mutex> lock(m);
        if (idx == 0) {
            if (!timed_wait(cv, lock, std::chrono::seconds(15), [&] { return late >= 10; })) timed_out = true;
            delivered_when_released = delivered.load();
        } else {
            ++late;
            cv.notify_all();
        }
        return ok_analysis();
    };
    std::ostringstream out, diag;
    const auto renderer = make_batch_renderer(ReportFormat::Jsonl, out, diag);
    const BatchOutcome o = run_batch(fake_items(kN), config_with(4, analyze), [&](const BatchRow& row) {
        ++delivered;
        renderer->write(row);
    });
    BOOST_REQUIRE(!timed_out);
    BOOST_CHECK_EQUAL(delivered_when_released.load(), 0u);
    BOOST_CHECK_EQUAL(o.rows.size(), kN);
    const Strings lines = lines_of(out.str());
    BOOST_REQUIRE_EQUAL(lines.size(), kN);
    for (std::size_t i = 0; i < kN; ++i) BOOST_CHECK_EQUAL(seq_of(lines[i]), static_cast<long>(i));
}

BOOST_AUTO_TEST_CASE(jobs_seq_field_absent_or_stable_in_json_csv)
{
    // docs/output_schema.md: `seq` is always present (json, jsonl, csv column) and equals the output index,
    // whatever --jobs is.
    Dir d;
    make_files(d, 40);
    const std::vector<WorkItem> items = walk(d);
    const Rendered j = render(items, config_with(8), ReportFormat::Json);
    const Strings jl = lines_of(j.out);
    long expected = 0;
    for (const std::string& l : jl) {
        if (l == "[" || l == "]") continue;
        BOOST_CHECK_EQUAL(seq_of(l), expected++);
    }
    BOOST_CHECK_EQUAL(expected, 40);
    const Rendered c = render(items, config_with(8), ReportFormat::Csv);
    const Strings cl = lines_of(c.out);
    BOOST_REQUIRE_EQUAL(cl.size(), 41u);
    BOOST_CHECK(contains(cl[0], "schema,seq,path"));
    for (std::size_t i = 1; i < cl.size(); ++i) {
        BOOST_CHECK_MESSAGE(cl[i].compare(0, 2 + std::to_string(i - 1).size() + 1, "1," + std::to_string(i - 1) + ",") == 0, cl[i]);
    }
}

BOOST_AUTO_TEST_CASE(jobs_same_run_repeated_20_times_is_identical)
{
    Dir d;
    make_files(d, 60);
    const std::vector<WorkItem> items = walk(d);
    const std::string first = render(items, config_with(8), ReportFormat::Json).out;
    for (int i = 0; i < 20; ++i) {
        BOOST_REQUIRE_MESSAGE(render(items, config_with(8), ReportFormat::Json).out == first, "run " << i << " differs" << SEED_MSG);
    }
}

// ============================================================================================
// Option handling
// ============================================================================================

BOOST_AUTO_TEST_CASE(jobs_default_is_hardware_concurrency)
{
    const unsigned hw = std::thread::hardware_concurrency();
    BOOST_CHECK_EQUAL(default_jobs(), hw == 0 ? 1u : hw);
    BOOST_CHECK_EQUAL(default_jobs(0), 1u); // unknown core count: serial
    BOOST_CHECK_EQUAL(default_jobs(12), 12u);
    BOOST_CHECK_EQUAL(resolve_jobs(0, 1000, 12), 12u);
    BOOST_CHECK_EQUAL(resolve_jobs(0, 1000, 0), 1u);
    BOOST_CHECK_EQUAL(resolve_jobs(0, 1000, 1024), kMaxJobs);
    // Unset --jobs is "auto".
    CommandLineParams p;
    char prog[] = "entropy_calculator", f[] = "-f", file[] = "x";
    char* argv[] = {prog, f, file};
    p.read_params(3, argv);
    BOOST_CHECK_EQUAL(p.jobs(), 0u);
    // And the pool really uses that many workers (bounded by the item count).
    const BatchOutcome o = run_batch(fake_items(2000), config_with(0, [](const std::string&, const ScanOptions&) { return ok_analysis(); }));
    BOOST_CHECK_EQUAL(o.rows.size(), 2000u);
    BOOST_CHECK_EQUAL(o.workers, hw <= 1 ? 0u : std::min<std::size_t>(hw, kMaxJobs));
}

BOOST_AUTO_TEST_CASE(jobs_zero_means_default)
{
    BOOST_CHECK_EQUAL(parse_jobs("0"), 0u);
    CommandLineParams p;
    char prog[] = "entropy_calculator", j[] = "--jobs", zero[] = "0", f[] = "-f", file[] = "x";
    char* argv[] = {prog, j, zero, f, file};
    BOOST_CHECK_NO_THROW(p.read_params(5, argv));
    BOOST_CHECK_EQUAL(p.jobs(), 0u);
    BOOST_CHECK_EQUAL(resolve_jobs(0, 100, 6), 6u);
#if !defined(_WIN32)
    Dir d;
    make_files(d, 5);
    const Proc r = run({"-q", "--jobs", "0", "--format", "jsonl", "-f", d.root().string()});
    CHECK_PROC(r.exit_code == 0 && lines_of(r.out).size() == 5, r);
#endif
}

BOOST_AUTO_TEST_CASE(jobs_one_runs_serial_on_calling_path)
{
    Dir d;
    make_files(d, 30);
    const std::vector<WorkItem> items = walk(d);
    std::atomic<int> spawns{0};
    std::set<std::thread::id> threads;
    std::mutex m;
    BatchScanConfig c = config_with(1, [&](const std::string& path, const ScanOptions& o) {
        const std::lock_guard<std::mutex> lock(m);
        threads.insert(std::this_thread::get_id());
        return analyze_file(path, o);
    });
    c.thread_spawn_hook = [&](std::size_t) { ++spawns; };
    const Rendered r = render(items, c, ReportFormat::Json);
    BOOST_CHECK_EQUAL(spawns.load(), 0);
    BOOST_CHECK_EQUAL(r.outcome.workers, 0u);
    BOOST_REQUIRE_EQUAL(threads.size(), 1u);
    BOOST_CHECK(*threads.begin() == std::this_thread::get_id());
    // Equals the plain serial 05.1 result (default config: no jobs set).
    BatchScanConfig serial;
    BOOST_CHECK(render(items, serial, ReportFormat::Json).out == r.out);
}

BOOST_AUTO_TEST_CASE(jobs_n_larger_than_files_spawns_at_most_file_count)
{
    std::atomic<int> spawns{0}, in_flight{0}, peak{0};
    BatchScanConfig c = config_with(64, [&](const std::string&, const ScanOptions&) {
        const int now = ++in_flight;
        int p = peak.load();
        while (now > p && !peak.compare_exchange_weak(p, now)) {}
        std::this_thread::yield();
        --in_flight;
        return ok_analysis();
    });
    c.thread_spawn_hook = [&](std::size_t) { ++spawns; };
    const BatchOutcome o = run_batch(fake_items(3), c);
    BOOST_CHECK_EQUAL(o.rows.size(), 3u);
    BOOST_CHECK_LE(spawns.load(), 3);
    BOOST_CHECK_LE(o.workers, 3u);
    BOOST_CHECK_LE(peak.load(), 3);
    BOOST_CHECK_EQUAL(resolve_jobs(64, 3), 3u);
}

BOOST_AUTO_TEST_CASE(jobs_huge_value_is_clamped)
{
    BOOST_CHECK_EQUAL(parse_jobs("1000000"), 1000000u);
    BOOST_CHECK_EQUAL(parse_jobs("18446744073709551615"), UINT64_MAX);
    BOOST_CHECK_THROW(parse_jobs("18446744073709551616"), BatchOptionError);
    BOOST_CHECK_THROW(parse_jobs("99999999999999999999999"), BatchOptionError);
    BOOST_CHECK_EQUAL(resolve_jobs(1000000, 5000), kMaxJobs);
    BOOST_CHECK_EQUAL(resolve_jobs(UINT64_MAX, 5000), kMaxJobs);
    for (std::uint64_t jobs : {std::uint64_t{1000000}, std::uint64_t{UINT64_MAX}}) {
        std::atomic<int> spawns{0};
        BatchScanConfig c = config_with(jobs, [](const std::string&, const ScanOptions&) { return ok_analysis(); });
        c.thread_spawn_hook = [&](std::size_t) { ++spawns; };
        const BatchOutcome o = run_batch(fake_items(1000), c);
        BOOST_CHECK_EQUAL(o.rows.size(), 1000u);
        BOOST_CHECK_LE(static_cast<std::size_t>(spawns.load()), kMaxJobs);
    }
#if !defined(_WIN32)
    Dir d;
    make_files(d, 4);
    for (const char* v : {"1000000", "18446744073709551615"}) {
        const Proc r = run({"-q", "--jobs", v, "--format", "jsonl", "-f", d.root().string()});
        CHECK_PROC(r.exit_code == 0 && lines_of(r.out).size() == 4, r);
    }
    const Proc bad = run({"-q", "--jobs", "99999999999999999999999", "-f", d.root().string()});
    CHECK_PROC(bad.exit_code == 1 && contains(bad.err, "--jobs") && bad.out.empty(), bad);
#endif
}

BOOST_AUTO_TEST_CASE(jobs_negative_or_non_numeric_is_usage_error)
{
    for (const char* v : {"-1", "abc", "", "4x", " 4", "+4", "1.5", "0x10"}) {
        BOOST_CHECK_THROW(parse_jobs(v), BatchOptionError);
    }
#if !defined(_WIN32)
    Dir d;
    make_files(d, 2);
    for (const char* v : {"-1", "abc", ""}) {
        const Proc r = run({"-q", "--jobs", v, "-f", d.root().string()});
        CHECK_PROC(r.exit_code == 1, r);
        const Proc eq = run({"-q", std::string("--jobs=") + v, "-f", d.root().string()});
        CHECK_PROC(eq.exit_code == 1, eq);
    }
#endif
}

BOOST_AUTO_TEST_CASE(jobs_with_single_file_is_accepted)
{
    Dir d;
    const std::string path = d.file("big.bin", random_bytes(300000, kSeed));
    std::atomic<int> calls{0};
    std::vector<std::uint64_t> offsets;
    BatchScanConfig c = config_with(8, [&](const std::string& p, const ScanOptions& o) {
        ++calls;
        return analyze_file(p, o);
    });
    c.scan.chunk_size = 4096;
    c.scan.progress = [&](std::uint64_t done, std::uint64_t) { offsets.push_back(done); };
    WorkItem item;
    item.path = path;
    const BatchOutcome o = run_batch({item}, c);
    BOOST_CHECK_EQUAL(calls.load(), 1);
    BOOST_CHECK_EQUAL(o.rows.size(), 1u);
    BOOST_CHECK_EQUAL(o.workers, 0u); // one file: nothing to parallelise
    BOOST_CHECK(std::is_sorted(offsets.begin(), offsets.end()));
    BOOST_CHECK(!offsets.empty() && offsets.back() == 300000u);
#if !defined(_WIN32)
    const Proc r = run({"-q", "--jobs", "4", "--format", "json", "-f", path});
    CHECK_PROC(r.exit_code == 0 && contains(r.out, "\"status\":\"ok\""), r);
#endif
}

BOOST_AUTO_TEST_CASE(jobs_thread_creation_failure_degrades_gracefully)
{
    const auto analyze = [](const std::string&, const ScanOptions&) { return ok_analysis(); };
    const std::vector<WorkItem> items = fake_items(300);
    const Rendered base = render(items, config_with(1, analyze), ReportFormat::Jsonl);

    BatchScanConfig third = config_with(8, analyze);
    third.thread_spawn_hook = [](std::size_t i) {
        if (i == 2) throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again));
    };
    const Rendered a = render(items, third, ReportFormat::Jsonl);
    BOOST_CHECK_EQUAL(a.outcome.workers, 2u);
    BOOST_CHECK(a.out == base.out);

    BatchScanConfig first = config_with(8, analyze);
    first.thread_spawn_hook = [](std::size_t) {
        throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again));
    };
    const std::size_t threads_before = thread_baseline();
    const Rendered b = render(items, first, ReportFormat::Jsonl);
    BOOST_CHECK_EQUAL(b.outcome.workers, 0u); // fell back to the calling thread
    BOOST_CHECK(b.out == base.out);
    BOOST_CHECK_EQUAL(thread_count_settled(threads_before), threads_before); // nothing leaked
    BOOST_CHECK_EQUAL(batch_exit_code(b.outcome), 0);
}

// ============================================================================================
// Pool and correctness under concurrency
// ============================================================================================

BOOST_AUTO_TEST_CASE(pool_every_path_processed_exactly_once)
{
    constexpr std::size_t kN = 1000;
    std::vector<std::atomic<int>> counters(kN);
    for (auto& c : counters) c = 0;
    const BatchOutcome o = run_batch(fake_items(kN), config_with(8, [&](const std::string& path, const ScanOptions&) {
        ++counters[index_of(path)];
        return ok_analysis();
    }));
    BOOST_CHECK_EQUAL(o.rows.size(), kN);
    for (std::size_t i = 0; i < kN; ++i) BOOST_REQUIRE_MESSAGE(counters[i].load() == 1, "item " << i << " processed " << counters[i].load() << " times");
    for (std::size_t i = 0; i < kN; ++i) BOOST_REQUIRE_EQUAL(o.rows[i].seq, i);
}

BOOST_AUTO_TEST_CASE(pool_empty_input_returns_immediately)
{
    const std::size_t before = thread_baseline();
    std::atomic<int> spawns{0};
    BatchScanConfig c = config_with(8);
    c.thread_spawn_hook = [&](std::size_t) { ++spawns; };
    auto fut = std::async(std::launch::async, [&] { return run_batch({}, c); });
    BOOST_REQUIRE(fut.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
    const BatchOutcome o = fut.get();
    BOOST_CHECK(o.rows.empty() && !o.cancelled);
    BOOST_CHECK_EQUAL(spawns.load(), 0);
    BOOST_CHECK_EQUAL(thread_count_settled(before), before);
    const Rendered r = render({}, c, ReportFormat::Json);
    BOOST_CHECK_EQUAL(r.out, "[]\n");
}

BOOST_AUTO_TEST_CASE(pool_exception_in_one_task_becomes_error_row)
{
    const auto analyze = [](const std::string& path, const ScanOptions&) -> FileAnalysis {
        const std::size_t idx = index_of(path);
        if (idx == 7) throw std::runtime_error("seam failure");
        if (idx == 13) throw std::bad_alloc();
        return ok_analysis();
    };
    const std::size_t before = thread_baseline();
    const BatchOutcome o = run_batch(fake_items(40), config_with(8, analyze));
    BOOST_REQUIRE_EQUAL(o.rows.size(), 40u);
    for (std::size_t i = 0; i < 40; ++i) {
        if (i == 7 || i == 13) {
            BOOST_CHECK(o.rows[i].status == RowStatus::Error);
            BOOST_CHECK_EQUAL(o.rows[i].reason, row_reason::kUnreadable);
            BOOST_CHECK(contains(o.rows[i].error, "internal error"));
        } else {
            BOOST_CHECK_MESSAGE(o.rows[i].status == RowStatus::Ok, "row " << i);
        }
    }
    BOOST_CHECK(contains(o.rows[7].error, "seam failure"));
    BOOST_CHECK_EQUAL(batch_exit_code(o), 2);
    BOOST_CHECK_EQUAL(thread_count_settled(before), before); // pool joined
    // Same result serially.
    const BatchOutcome s = run_batch(fake_items(40), config_with(1, analyze));
    BOOST_CHECK_EQUAL(s.rows[13].error, o.rows[13].error);
}

BOOST_AUTO_TEST_CASE(pool_destructor_joins_workers_without_deadlock)
{
    // Early-exit path: the consumer callback throws while many items are still queued; the pool must stop and
    // join its workers and let the exception out, within a timeout.
    const std::size_t before = thread_baseline();
    const auto analyze = [](const std::string&, const ScanOptions&) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return ok_analysis();
    };
    auto fut = std::async(std::launch::async, [&] {
        run_batch(fake_items(2000), config_with(8, analyze), [](const BatchRow& row) {
            if (row.seq == 3) throw std::runtime_error("sink failed");
        });
    });
    BOOST_REQUIRE(fut.wait_for(std::chrono::seconds(20)) == std::future_status::ready);
    BOOST_CHECK_THROW(fut.get(), std::runtime_error);
    BOOST_CHECK_EQUAL(thread_count_settled(before), before);
}

BOOST_AUTO_TEST_CASE(pool_no_data_race_on_shared_result_slots)
{
    constexpr std::size_t kN = 10000;
    const BatchOutcome o = run_batch(fake_items(kN), config_with(16, [](const std::string&, const ScanOptions&) { return ok_analysis(); }));
    BOOST_REQUIRE_EQUAL(o.rows.size(), kN);
    BOOST_CHECK_EQUAL(o.workers, 16u);
    for (std::size_t i = 0; i < kN; ++i) {
        BOOST_REQUIRE_EQUAL(o.rows[i].seq, i);
        BOOST_REQUIRE_EQUAL(index_of(o.rows[i].path), i);
    }
}

BOOST_AUTO_TEST_CASE(pool_per_file_state_is_not_shared)
{
    Dir d;
    for (int i = 0; i < 12; ++i) {
        d.file("a" + std::to_string(100 + i) + ".bin", random_bytes(70000, kSeed + static_cast<std::uint32_t>(i)));
        d.file("b" + std::to_string(100 + i) + ".bin", Bytes(70000, static_cast<std::uint8_t>(i)));
        Bytes ramp(70000);
        for (std::size_t k = 0; k < ramp.size(); ++k) ramp[k] = static_cast<std::uint8_t>(k + static_cast<std::size_t>(i));
        d.file("c" + std::to_string(100 + i) + ".bin", ramp); // strongly serially correlated
    }
    const std::vector<WorkItem> items = walk(d);
    BatchScanConfig c1 = config_with(1), c4 = config_with(4);
    c1.scan.chunk_size = c4.scan.chunk_size = 8192;
    const Rendered a = render(items, c1, ReportFormat::Json);
    const Rendered b = render(items, c4, ReportFormat::Json);
    BOOST_CHECK_MESSAGE(a.out == b.out, "parallel statistics differ from serial" << SEED_MSG);
    BOOST_REQUIRE_EQUAL(b.outcome.rows.size(), items.size());
    // Serial correlation (04.2) of the ramp files is high and of the random files low: not mixed up.
    double random_corr = 0, ramp_corr = 0;
    for (const BatchRow& row : b.outcome.rows) {
        BOOST_REQUIRE(row.report.has_value());
        const double sc = row.report->serial_correlation;
        if (row.path.find("/a1") != std::string::npos) random_corr = std::max(random_corr, std::abs(sc));
        if (row.path.find("/c1") != std::string::npos) ramp_corr = std::max(ramp_corr, sc);
    }
    BOOST_CHECK_LT(random_corr, 0.1);
    BOOST_CHECK_GT(ramp_corr, 0.9);
}

BOOST_AUTO_TEST_CASE(pool_cancel_handler_flag_is_atomic)
{
    // (a) Another thread raises the flag while workers poll it.
    {
        BatchScanConfig c = config_with(8, [&](const std::string&, const ScanOptions& o) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return o.cancel->load() ? cancelled_analysis() : ok_analysis();
        });
        std::thread setter([flag = c.scan.cancel] {
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            flag->store(true);
        });
        const BatchOutcome o = run_batch(fake_items(100000), c);
        setter.join();
        BOOST_CHECK(o.cancelled);
        BOOST_CHECK_LT(o.rows.size(), 100000u);
    }
#if !defined(_WIN32)
    // (b) The real CancelHandler: SIGINT raised on the consumer thread while the workers run.
    {
        BatchScanConfig c = config_with(8, [&](const std::string&, const ScanOptions& o) {
            std::this_thread::sleep_for(std::chrono::microseconds(200));
            return o.cancel->load() ? cancelled_analysis() : ok_analysis();
        });
        CancelHandler handler(*c.scan.cancel);
        const BatchOutcome o = run_batch(fake_items(100000), c, [](const BatchRow& row) {
            if (row.seq == 20) ::raise(SIGINT);
        });
        BOOST_CHECK(o.cancelled);
        BOOST_CHECK_GE(o.rows.size(), 21u);
    }
#endif
}

BOOST_AUTO_TEST_CASE(pool_peak_threads_never_exceed_jobs)
{
    for (std::uint64_t jobs : {2u, 5u, 8u}) {
        std::atomic<int> in_flight{0}, peak{0};
        const BatchOutcome o = run_batch(fake_items(400), config_with(jobs, [&](const std::string&, const ScanOptions&) {
            const int now = ++in_flight;
            int p = peak.load();
            while (now > p && !peak.compare_exchange_weak(p, now)) {}
            std::this_thread::sleep_for(std::chrono::microseconds(100));
            --in_flight;
            return ok_analysis();
        }));
        BOOST_CHECK_EQUAL(o.rows.size(), 400u);
        BOOST_CHECK_LE(peak.load(), static_cast<int>(jobs));
        BOOST_CHECK_LE(o.workers, jobs);
    }
}

BOOST_AUTO_TEST_CASE(pool_backpressure_bounds_the_reorder_buffer)
{
    // A slow first item must not let the workers run arbitrarily far ahead: at most kWindowPerWorker * jobs
    // items are claimed beyond the first undelivered one.
    constexpr std::size_t kJobs = 4, kN = 2000;
    std::mutex m;
    std::condition_variable cv;
    std::atomic<std::size_t> started{0};
    std::size_t started_at_release = 0;
    bool release = false, timed_out = false;
    const auto analyze = [&](const std::string& path, const ScanOptions&) {
        ++started;
        if (index_of(path) == 0) {
            std::unique_lock<std::mutex> lock(m);
            // give the other workers ample time to run ahead as far as the window allows
            timed_wait(cv, lock, std::chrono::milliseconds(300), [&] { return release; });
            started_at_release = started.load();
        }
        return ok_analysis();
    };
    const BatchOutcome o = run_batch(fake_items(kN), config_with(kJobs, analyze));
    (void)timed_out;
    BOOST_CHECK_EQUAL(o.rows.size(), kN);
    BOOST_CHECK_LE(started_at_release, detail::kWindowPerWorker * kJobs);
    BOOST_CHECK_GT(started_at_release, 1u);
}

BOOST_AUTO_TEST_CASE(pool_large_file_not_split)
{
    Dir d;
    d.file("big0.bin", random_bytes(3u << 20, kSeed));
    d.file("big1.bin", random_bytes(2u << 20, kSeed + 1));
    d.file("small.bin", random_bytes(5000, kSeed + 2));
    const std::vector<WorkItem> items = walk(d);
    std::mutex m;
    struct Pass {
        int calls = 0;
        std::set<std::thread::id> threads;
        std::vector<std::uint64_t> offsets;
    };
    std::map<std::string, Pass> passes;
    BatchScanConfig c = config_with(4, [&](const std::string& path, const ScanOptions& o) {
        {
            const std::lock_guard<std::mutex> lock(m);
            ++passes[path].calls;
        }
        ScanOptions local = o;
        local.chunk_size = 64 * 1024;
        local.progress = [&](std::uint64_t done, std::uint64_t) {
            const std::lock_guard<std::mutex> lock(m);
            passes[path].threads.insert(std::this_thread::get_id());
            passes[path].offsets.push_back(done);
        };
        return analyze_file(path, local);
    });
    const BatchOutcome o = run_batch(items, c);
    BOOST_REQUIRE_EQUAL(o.rows.size(), 3u);
    BOOST_REQUIRE_EQUAL(passes.size(), 3u);
    for (const auto& kv : passes) {
        BOOST_CHECK_EQUAL(kv.second.calls, 1);
        BOOST_CHECK_EQUAL(kv.second.threads.size(), 1u); // one worker reads the whole file
        BOOST_CHECK(std::is_sorted(kv.second.offsets.begin(), kv.second.offsets.end()));
    }
    BOOST_CHECK_GT(passes[d.path("big0.bin")].offsets.size(), 40u); // several chunks, one sequential pass
    BOOST_CHECK_EQUAL(passes[d.path("big0.bin")].offsets.back(), 3u << 20);
}

#if !defined(_WIN32)
BOOST_AUTO_TEST_CASE(pool_memory_per_worker_bounded)
{
    // Pending A11: instead of the allocation counter (which counts calls, not bytes) the peak RSS of the CLI
    // is bounded: 8 x 16 MiB of sparse files (128 MiB), --jobs 4, 1 MiB chunks.
    if (kUnderTsan) {
        BOOST_TEST_MESSAGE("skipped under ThreadSanitizer (shadow memory dominates RSS)");
        return;
    }
    Dir d;
    for (int i = 0; i < 8; ++i) {
        const std::string p = d.file("sparse" + std::to_string(i) + ".bin", {});
        fs::resize_file(p, 16u << 20);
    }
    const Proc r = run({"-q", "--jobs", "4", "--format", "jsonl", "-f", d.root().string()});
    CHECK_PROC(r.exit_code == 0 && lines_of(r.out).size() == 8, r);
    BOOST_TEST_MESSAGE("peak RSS of the child: " << r.max_rss_kb << " KiB for 131072 KiB of input, 4 workers");
    BOOST_CHECK_MESSAGE(r.max_rss_kb > 0 && r.max_rss_kb < 96 * 1024, "peak RSS " << r.max_rss_kb << " KiB");
}
#endif

// ============================================================================================
// Cancellation
// ============================================================================================

BOOST_AUTO_TEST_CASE(cancel_before_start_runs_nothing)
{
    std::atomic<int> calls{0};
    BatchScanConfig c = config_with(8, [&](const std::string&, const ScanOptions&) {
        ++calls;
        return ok_analysis();
    });
    c.scan.cancel->store(true);
    std::atomic<int> spawns{0};
    c.thread_spawn_hook = [&](std::size_t) { ++spawns; };
    const Rendered r = render(fake_items(50), c, ReportFormat::Json);
    BOOST_CHECK_EQUAL(calls.load(), 0);
    BOOST_CHECK(r.outcome.cancelled && r.outcome.rows.empty());
    BOOST_CHECK_EQUAL(r.out, "[]\n"); // a valid, empty array
    BOOST_CHECK_EQUAL(batch_exit_code(r.outcome), 130);
}

BOOST_AUTO_TEST_CASE(cancel_mid_pool_flushes_completed_results)
{
    constexpr std::size_t kN = 600;
    std::atomic<int> finished{0};
    BatchScanConfig c = config_with(8);
    const auto flag = c.scan.cancel;
    c.analyze = [&](const std::string&, const ScanOptions& o) {
        if (o.cancel->load()) return cancelled_analysis(); // what the real scan does between chunks
        if (++finished == 40) o.cancel->store(true);        // seam: cancel after K files completed
        return ok_analysis();
    };
    const Rendered r = render(fake_items(kN), c, ReportFormat::Json);
    BOOST_CHECK(r.outcome.cancelled);
    BOOST_CHECK(flag->load()); // never reset
    const std::size_t k = r.outcome.rows.size();
    BOOST_CHECK_LT(k, kN);
    BOOST_CHECK_GT(k, 0u);
    for (std::size_t i = 0; i < k; ++i) BOOST_REQUIRE_EQUAL(index_of(r.outcome.rows[i].path), i); // contiguous prefix
    BOOST_CHECK_MESSAGE(is_json_array_of_rows(r.out, k), "output is not a complete JSON array of " << k << " rows");
    BOOST_CHECK_EQUAL(batch_exit_code(r.outcome), 130);
    // csv too: header plus k records.
    std::atomic<int> finished2{0};
    BatchScanConfig c2 = config_with(8);
    c2.analyze = [&](const std::string&, const ScanOptions& o) {
        if (o.cancel->load()) return cancelled_analysis();
        if (++finished2 == 40) o.cancel->store(true);
        return ok_analysis();
    };
    const Rendered csv = render(fake_items(kN), c2, ReportFormat::Csv);
    BOOST_CHECK_EQUAL(lines_of(csv.out).size(), csv.outcome.rows.size() + 1);
}

BOOST_AUTO_TEST_CASE(cancel_mid_pool_never_prints_partial_row)
{
    // Item 5 is "interrupted mid-read": it blocks until the flag is up and then reports Cancelled.
    BatchScanConfig c = config_with(4);
    std::mutex m;
    std::condition_variable cv;
    std::size_t later = 0;
    bool timed_out = false;
    c.analyze = [&](const std::string& path, const ScanOptions& o) {
        const std::size_t idx = index_of(path);
        if (idx == 5) {
            {
                std::unique_lock<std::mutex> lock(m);
                if (!timed_wait(cv, lock, std::chrono::seconds(15), [&] { return later >= 3; })) timed_out = true;
            }
            o.cancel->store(true);
            return cancelled_analysis();
        }
        if (idx > 5) {
            const std::lock_guard<std::mutex> lock(m);
            ++later;
            cv.notify_all();
        }
        return o.cancel->load() ? cancelled_analysis() : ok_analysis();
    };
    const Rendered r = render(fake_items(100), c, ReportFormat::Jsonl);
    BOOST_REQUIRE(!timed_out);
    BOOST_CHECK(r.outcome.cancelled);
    BOOST_REQUIRE_EQUAL(r.outcome.rows.size(), 5u); // items 0..4 only
    for (const BatchRow& row : r.outcome.rows) BOOST_CHECK(row.status == RowStatus::Ok); // no Error row for the cancelled item
    BOOST_CHECK(!contains(r.out, "\"status\":\"error\""));
    BOOST_CHECK(!contains(r.out, "f00005"));
}

BOOST_AUTO_TEST_CASE(cancel_mid_pool_completed_rows_after_gap_policy)
{
    // Policy (A9/A11, documented in batch_scan.h and the 05.3 detail section of status.md): only the contiguous
    // completed prefix is emitted. Item 3 stays unfinished while items 4..9 complete; they are dropped.
    BatchScanConfig c = config_with(4);
    std::mutex m;
    std::condition_variable cv;
    std::set<std::size_t> done_later;
    bool timed_out = false;
    c.analyze = [&](const std::string& path, const ScanOptions& o) {
        const std::size_t idx = index_of(path);
        if (idx == 3) {
            std::unique_lock<std::mutex> lock(m);
            if (!timed_wait(cv, lock, std::chrono::seconds(15), [&] { return done_later.size() >= 6; })) timed_out = true;
            lock.unlock();
            o.cancel->store(true);
            return cancelled_analysis();
        }
        if (idx >= 4 && idx <= 9) {
            const std::lock_guard<std::mutex> lock(m);
            done_later.insert(idx);
            cv.notify_all();
            return ok_analysis();
        }
        return o.cancel->load() ? cancelled_analysis() : ok_analysis();
    };
    const Rendered r = render(fake_items(60), c, ReportFormat::Jsonl);
    BOOST_REQUIRE(!timed_out);
    BOOST_CHECK(r.outcome.cancelled);
    BOOST_CHECK_EQUAL(r.outcome.rows.size(), 3u);
    BOOST_CHECK_EQUAL(lines_of(r.out).size(), 3u);
    BOOST_CHECK_EQUAL(batch_exit_code(r.outcome), 130);
}

BOOST_AUTO_TEST_CASE(cancel_jsonl_lines_already_flushed_remain_valid)
{
    std::atomic<int> finished{0};
    BatchScanConfig c = config_with(8);
    c.analyze = [&](const std::string&, const ScanOptions& o) {
        if (o.cancel->load()) return cancelled_analysis();
        if (++finished == 70) o.cancel->store(true);
        return ok_analysis();
    };
    const Rendered r = render(fake_items(500), c, ReportFormat::Jsonl);
    BOOST_CHECK(r.outcome.cancelled);
    BOOST_CHECK(r.out.empty() || r.out.back() == '\n');
    const Strings lines = lines_of(r.out);
    BOOST_CHECK_EQUAL(lines.size(), r.outcome.rows.size());
    long expected = 0;
    for (const std::string& l : lines) {
        BOOST_REQUIRE_MESSAGE(l.size() > 2 && l.front() == '{' && l.back() == '}', "broken line: " << l);
        BOOST_CHECK_EQUAL(seq_of(l), expected++);
    }
}

BOOST_AUTO_TEST_CASE(cancel_all_workers_stop_within_bound)
{
    constexpr auto kChunk = std::chrono::milliseconds(5);
    std::atomic<int> started{0};
    BatchScanConfig c = config_with(8);
    c.analyze = [&](const std::string&, const ScanOptions& o) {
        ++started;
        while (!o.cancel->load()) std::this_thread::sleep_for(kChunk); // "reading chunks"
        return cancelled_analysis();
    };
    Clock::time_point raised;
    std::thread setter([&] {
        while (started.load() < 8) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        raised = Clock::now();
        c.scan.cancel->store(true);
    });
    const BatchOutcome o = run_batch(fake_items(500), c);
    const auto back = Clock::now();
    setter.join();
    const auto latency = std::chrono::duration_cast<std::chrono::milliseconds>(back - raised).count();
    BOOST_CHECK(o.cancelled && o.rows.empty());
    BOOST_CHECK_MESSAGE(latency <= 200, "run_batch returned " << latency << " ms after the cancel flag");
}

#if !defined(_WIN32)
namespace {
/// 8 large sparse files; reading them takes seconds, so SIGINT lands mid-scan.
void make_sparse_tree(const Dir& d, std::uint64_t size)
{
    for (int i = 0; i < 8; ++i) {
        const std::string p = d.file("big" + std::to_string(i) + ".bin", {});
        fs::resize_file(p, size);
    }
}
} // namespace

BOOST_AUTO_TEST_CASE(cancel_sigint_posix_exit_130_with_pool)
{
    Dir d;
    make_sparse_tree(d, std::uint64_t{4} << 30);
    const Proc r = run({"-q", "--jobs", "4", "--format", "json", "-f", d.root().string()}, nullptr, [](pid_t pid) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        ::kill(pid, SIGINT);
    });
    CHECK_PROC(r.exit_code == 130 && !r.timed_out, r);
    BOOST_CHECK_MESSAGE(contains(r.err, "cancelled"), r.all());
    BOOST_CHECK_MESSAGE(r.out == "[]\n" || is_json_array_of_rows(r.out, lines_of(r.out).size() >= 2 ? lines_of(r.out).size() - 2 : 0),
                        "stdout is not a valid array: " << r.out.substr(0, 500));
}

BOOST_AUTO_TEST_CASE(cancel_second_sigint_does_not_deadlock)
{
    Dir d;
    make_sparse_tree(d, std::uint64_t{4} << 30);
    const Proc r = run({"-q", "--jobs", "4", "--format", "jsonl", "-f", d.root().string()}, nullptr, [](pid_t pid) {
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        for (int i = 0; i < 3; ++i) {
            ::kill(pid, SIGINT);
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
        }
    }, 60);
    CHECK_PROC(r.exit_code == 130 && !r.timed_out, r);
}
#endif

BOOST_AUTO_TEST_CASE(cancel_exit_code_130_precedence_over_2)
{
    std::vector<WorkItem> items = fake_items(80);
    items[0].action = WorkItem::Action::Fail; // an error row that is delivered before the cancel
    items[0].reason = row_reason::kNotFound;
    items[0].message = "cannot read file: f00000";
    std::atomic<int> finished{0};
    BatchScanConfig c = config_with(4);
    c.analyze = [&](const std::string&, const ScanOptions& o) {
        if (o.cancel->load()) return cancelled_analysis();
        if (++finished == 20) o.cancel->store(true);
        return ok_analysis();
    };
    const BatchOutcome o = run_batch(items, c);
    BOOST_REQUIRE(!o.rows.empty());
    BOOST_CHECK(o.rows[0].status == RowStatus::Error);
    BOOST_CHECK(o.cancelled);
    BOOST_CHECK_EQUAL(batch_exit_code(o), 130);
}

BOOST_AUTO_TEST_CASE(cancel_flag_shared_not_reset_between_files)
{
    BatchScanConfig c = config_with(8);
    std::mutex m;
    std::set<const std::atomic<bool>*> flags;
    std::atomic<int> finished{0};
    c.analyze = [&](const std::string&, const ScanOptions& o) {
        {
            const std::lock_guard<std::mutex> lock(m);
            flags.insert(o.cancel.get());
        }
        if (o.cancel->load()) return cancelled_analysis();
        if (++finished == 30) o.cancel->store(true);
        return ok_analysis();
    };
    const BatchOutcome o = run_batch(fake_items(400), c);
    BOOST_CHECK(o.cancelled);
    BOOST_REQUIRE_EQUAL(flags.size(), 1u); // one flag instance for the whole run, no per-file copy
    BOOST_CHECK(*flags.begin() == c.scan.cancel.get());
    BOOST_CHECK(c.scan.cancel->load()); // run_batch never resets it
}

// ============================================================================================
// Resilience
// ============================================================================================

BOOST_AUTO_TEST_CASE(unreadable_file_in_pool_does_not_stop_others)
{
    Dir d;
    make_files(d, 50);
    const std::vector<WorkItem> items = walk(d);
    fs::remove(d.root() / "f00023.bin"); // vanished after listing
    const std::unique_ptr<FileSystem> fs_impl = make_boost_file_system();
    BatchScanConfig c = config_with(8);
    c.fs = fs_impl.get();
    const Rendered r = render(items, c, ReportFormat::Jsonl);
    BOOST_REQUIRE_EQUAL(r.outcome.rows.size(), 50u);
    int errors = 0;
    for (const BatchRow& row : r.outcome.rows) {
        if (row.status == RowStatus::Error) {
            ++errors;
            BOOST_CHECK_EQUAL(row.seq, 23u);
            BOOST_CHECK_EQUAL(row.reason, row_reason::kNotFound);
        }
    }
    BOOST_CHECK_EQUAL(errors, 1);
    BOOST_CHECK_EQUAL(batch_exit_code(r.outcome), 2);
}

#if !defined(_WIN32)
BOOST_AUTO_TEST_CASE(jobs_with_stdin_files_from_stream)
{
    Dir d;
    make_files(d, 40);
    std::string list;
    for (const WorkItem& w : walk(d)) list += w.path + "\n";
    const Proc one = run({"-q", "--jobs", "1", "--format", "jsonl", "--files-from", "-"}, &list);
    const Proc eight = run({"-q", "--jobs", "8", "--format", "jsonl", "--files-from", "-"}, &list);
    CHECK_PROC(one.exit_code == 0 && lines_of(one.out).size() == 40, one);
    CHECK_PROC(eight.exit_code == 0 && eight.out == one.out, eight);

    // The stdin item itself is scanned first on the main thread, never in parallel with the pool.
    const Bytes data = random_bytes(20000, kSeed);
    const std::string payload(data.begin(), data.end());
    const std::string list_file = d.file("list.txt", Bytes(list.begin(), list.end()));
    const Proc s1 = run({"-q", "--jobs", "1", "--format", "jsonl", "-", "--files-from", list_file}, &payload);
    const Proc s8 = run({"-q", "--jobs", "8", "--format", "jsonl", "-", "--files-from", list_file}, &payload);
    CHECK_PROC(s1.exit_code == 0 && s8.exit_code == 0 && s1.out == s8.out, s8);
    BOOST_CHECK(contains(lines_of(s8.out).at(0), "\"path\":\"-\""));
    BOOST_CHECK_EQUAL(lines_of(s8.out).size(), 41u);
}
#endif

BOOST_AUTO_TEST_CASE(jobs_progress_output_on_stderr_not_interleaved_with_stdout)
{
    // Workers report progress through one serialised sink: the callback is never entered concurrently.
    Dir d;
    make_files(d, 40);
    std::atomic<int> inside{0}, max_inside{0}, calls{0};
    BatchScanConfig c = config_with(8);
    c.scan.chunk_size = 1024;
    c.scan.progress = [&](std::uint64_t, std::uint64_t) {
        const int now = ++inside;
        int p = max_inside.load();
        while (now > p && !max_inside.compare_exchange_weak(p, now)) {}
        ++calls;
        std::this_thread::yield();
        --inside;
    };
    const std::vector<WorkItem> items = walk(d);
    const Rendered r = render(items, c, ReportFormat::Jsonl);
    BOOST_CHECK_GT(calls.load(), 40);
    BOOST_CHECK_EQUAL(max_inside.load(), 1);
    BatchScanConfig quiet = config_with(1);
    BOOST_CHECK_MESSAGE(r.out == render(items, quiet, ReportFormat::Jsonl).out, "progress must not change stdout");
#if !defined(_WIN32)
    const Proc p = run({"--jobs", "8", "--format", "jsonl", "-f", d.root().string()});
    const Proc q = run({"-q", "--jobs", "1", "--format", "jsonl", "-f", d.root().string()});
    CHECK_PROC(p.exit_code == 0 && p.out == q.out && !contains(p.out, "\r") && !contains(p.out, "Progress"), p);
#endif
}

namespace {
/// Stream buffer that records which threads write to it.
class ThreadRecordingBuf : public std::streambuf {
public:
    std::set<std::thread::id> threads;
    std::string data;

protected:
    std::streamsize xsputn(const char* s, std::streamsize n) override
    {
        const std::lock_guard<std::mutex> lock(m_);
        threads.insert(std::this_thread::get_id());
        data.append(s, static_cast<std::size_t>(n));
        return n;
    }
    int_type overflow(int_type ch) override
    {
        if (ch != traits_type::eof()) {
            const std::lock_guard<std::mutex> lock(m_);
            threads.insert(std::this_thread::get_id());
            data.push_back(static_cast<char>(ch));
        }
        return traits_type::not_eof(ch);
    }

private:
    std::mutex m_;
};
} // namespace

BOOST_AUTO_TEST_CASE(jobs_stderr_diagnostics_are_whole_lines)
{
    // Text mode writes `Error:` lines on the diagnostics sink: only from the consumer (calling) thread, so
    // concurrent failures can never interleave inside a line.
    std::vector<WorkItem> items = fake_items(200);
    for (std::size_t i = 0; i < items.size(); i += 2) {
        items[i].action = WorkItem::Action::Fail;
        items[i].reason = row_reason::kNotFound;
        items[i].message = "cannot read file: " + items[i].path + " (No such file or directory)";
    }
    BatchScanConfig c = config_with(8, [](const std::string& path, const ScanOptions&) -> FileAnalysis {
        if (index_of(path) % 3 == 0) throw std::runtime_error("boom " + path);
        return ok_analysis();
    });
    ThreadRecordingBuf diag_buf;
    std::ostream diag(&diag_buf);
    std::ostringstream out;
    const auto renderer = make_batch_renderer(ReportFormat::Text, out, diag, true);
    run_batch(items, c, [&](const BatchRow& row) { renderer->write(row); });
    BOOST_REQUIRE_EQUAL(diag_buf.threads.size(), 1u);
    BOOST_CHECK(*diag_buf.threads.begin() == std::this_thread::get_id());
    const Strings lines = lines_of(diag_buf.data);
    BOOST_CHECK_GE(lines.size(), 100u);
    for (const std::string& l : lines) BOOST_CHECK_MESSAGE(l.compare(0, 6, "Error:") == 0, "partial line: " << l);
    BOOST_CHECK(diag_buf.data.empty() || diag_buf.data.back() == '\n');
}

// ============================================================================================
// Manual (ENTROPY_RUN_LONG=1; docs/dev/batch_manual_runs.md): never an assertion on speed
// ============================================================================================

#if !defined(_WIN32)
namespace {
bool run_long()
{
    const char* v = std::getenv("ENTROPY_RUN_LONG");
    return v != nullptr && std::string(v) == "1";
}

double seconds_of(const Strings& args, std::string* out = nullptr)
{
    const auto t0 = Clock::now();
    const Proc r = run(args, nullptr, {}, 600);
    const double s = std::chrono::duration<double>(Clock::now() - t0).count();
    if (out != nullptr) *out = r.out;
    BOOST_CHECK_MESSAGE(r.exit_code == 0, r.all());
    return s;
}
} // namespace

BOOST_AUTO_TEST_CASE(manual_parallel_speedup_1000_files)
{
    if (!run_long()) {
        BOOST_TEST_MESSAGE("skipped (manual): set ENTROPY_RUN_LONG=1; see docs/dev/batch_manual_runs.md");
        return;
    }
    const char* size_env = std::getenv("ENTROPY_MANUAL_FILE_KIB");
    const std::size_t kib = size_env != nullptr ? std::strtoul(size_env, nullptr, 10) : 256;
    Dir d;
    for (int i = 0; i < 1000; ++i) {
        char name[32];
        std::snprintf(name, sizeof name, "f%04d.bin", i);
        d.file(name, random_bytes(kib * 1024, kSeed + static_cast<std::uint32_t>(i)));
    }
    BOOST_TEST_MESSAGE("cores (hardware_concurrency): " << std::thread::hardware_concurrency() << ", 1000 files of " << kib << " KiB");
    std::string out1;
    seconds_of({"-q", "--format", "jsonl", "-f", d.root().string()}); // warm the page cache
    double best[3] = {1e9, 1e9, 1e9};
    const char* jobs[3] = {"1", "4", "8"};
    for (int k = 0; k < 3; ++k) {
        for (int rep = 0; rep < 3; ++rep) {
            std::string out;
            best[k] = std::min(best[k], seconds_of({"-q", "--jobs", jobs[k], "--format", "jsonl", "-f", d.root().string()}, &out));
            if (k == 0) out1 = out; else BOOST_CHECK(out == out1);
        }
        BOOST_TEST_MESSAGE("--jobs " << jobs[k] << ": best of 3 = " << best[k] << " s");
    }
    BOOST_TEST_MESSAGE("speedup jobs4/jobs1 = " << best[0] / best[1] << ", jobs8/jobs1 = " << best[0] / best[2]);
}

BOOST_AUTO_TEST_CASE(manual_tsan_full_batch_run)
{
    if (!run_long()) {
        BOOST_TEST_MESSAGE("skipped (manual): set ENTROPY_RUN_LONG=1 in the ThreadSanitizer build; see docs/dev/batch_manual_runs.md");
        return;
    }
    Dir d;
    for (int sub = 0; sub < 10; ++sub) {
        fs::create_directories(d.root() / ("d" + std::to_string(sub)));
        for (int i = 0; i < 1000; ++i) {
            char name[48];
            std::snprintf(name, sizeof name, "d%d/f%04d.bin", sub, i);
            d.file(name, random_bytes(512 + static_cast<std::size_t>(i % 7) * 100, kSeed + static_cast<std::uint32_t>(sub * 1000 + i)));
        }
    }
    const Proc r = run({"-q", "-R", "--jobs", "16", "--format", "jsonl", "-f", d.root().string()}, nullptr, {}, 900);
    CHECK_PROC(r.exit_code == 0 && lines_of(r.out).size() == 10000 && !contains(r.err, "ThreadSanitizer"), r);
}
#endif

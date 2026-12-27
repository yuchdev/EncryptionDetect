#pragma once
/// @file batch_scan.h
/// @brief Scan stage of batch scanning (stories 05.1/05.3): turns `WorkItem`s into `BatchRow`s. Header-only.
///
/// With `BatchScanConfig::jobs == 1` items are processed sequentially on the calling thread; with more, a fixed
/// `std::thread` pool scans whole files in parallel (a file is never split) while the calling thread delivers
/// the rows strictly in item order through a bounded reorder buffer. `Skip` and `Fail` items
/// become rows without opening anything; `Scan` items go through the
/// injectable `analyze` function (default `analyze_file`, the single streaming pass of 04.6). A file that
/// cannot be read - including one that vanished after it was listed - becomes an `Error` row; the run
/// continues. Cancellation (`ScanOptions::cancel`) stops the run, keeps the rows already complete and sets
/// `BatchOutcome::cancelled`.

#include <entropy_calculator/batch_fs.h>
#include <entropy_calculator/batch_options.h>
#include <entropy_calculator/batch_row.h>
#include <entropy_calculator/batch_walker.h>
#include <entropy_calculator/report.h>
#include <entropy_calculator/report_scan.h>

#include <entropy/block_entropy.h>
#include <entropy/classifier.h>
#include <entropy/region_summary.h>
#include <entropy/statistics.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace entropy {

/// Signature of the per-file analysis step (the test seam for failures and cancellation).
using AnalyzeFunction = std::function<FileAnalysis(const std::string& path, const ScanOptions& options)>;

/// Called once for every finished row, in output order.
using RowCallback = std::function<void(const BatchRow&)>;

/// `--blocks` (0003) per file: block entropy and regions, nested into the row (05.2).
struct BlocksScanConfig {
    BlockOptions block;                          ///< block size and stride
    bool raw = false;                            ///< every block as its own region (min == mean == max)
    double tolerance = kDefaultRegionTolerance;  ///< region merge tolerance, ignored with `raw`
    bool with_report = false;                    ///< also run the full report pass (json/jsonl rows need it)
    bool classify = false;                       ///< fill `Region::data_class` (json/jsonl; re-reads the regions)
};

/// Fill `Region::data_class` by streaming each region's byte range from `path` (bounded memory; the same
/// statistics as `classify_regions` on the whole file). Returns false when the file cannot be read or
/// `cancel` was raised (`cancelled` tells which).
inline bool classify_regions_from_file(const std::string& path, std::vector<Region>& regions,
                                       const std::shared_ptr<std::atomic<bool>>& cancel, bool& cancelled,
                                       std::size_t chunk_size = 1u << 20)
{
    cancelled = false;
    std::ifstream file(path, std::ios::in | std::ios::binary);
    if (!file) return false;
    std::vector<std::uint8_t> buf(chunk_size != 0 ? chunk_size : 1u << 20);
    for (Region& r : regions) {
        r.data_class = DataClass::Unknown;
        if (r.length < kMinRegionClassBytes) continue;
        file.clear();
        file.seekg(static_cast<std::streamoff>(r.offset), std::ios::beg);
        if (!file) return false;
        StatisticsAccumulator acc;
        std::uint64_t left = r.length;
        while (left != 0) {
            if (cancel && cancel->load(std::memory_order_relaxed)) {
                cancelled = true;
                return false;
            }
            const auto want = static_cast<std::size_t>(std::min<std::uint64_t>(left, buf.size()));
            file.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(want));
            const auto got = static_cast<std::size_t>(file.gcount());
            acc.update(buf.data(), got);
            left -= got;
            if (got < want) break; // region reaches past the end: classify what exists
        }
        r.data_class = classify_region(acc.finish());
    }
    return true;
}

/// Scans standard input for a `WorkItem::Action::Stdin` item (05.4; see `scan_stdin_row`). Returns the row
/// (its `seq` is set by `run_batch`); sets `cancelled` when the scan was interrupted (the row is then
/// discarded). Stdin is one stream: 05.3 must call this on one thread, never in parallel.
using StdinScanFunction = std::function<BatchRow(bool& cancelled)>;

/// Configuration of `run_batch`.
struct BatchScanConfig {
    StdinScanFunction stdin_scan;     ///< handles `Action::Stdin` items; empty = such an item is an error row
    std::optional<BlocksScanConfig> blocks; ///< set: scan with `--blocks` and fill `BatchRow::regions`
    ScanOptions scan;                 ///< cancel flag, progress callback, chunk size
    AnalyzeFunction analyze;          ///< empty = `analyze_file`
    const FileSystem* fs = nullptr;   ///< used only to explain a failed read; may be null
    /// Requested worker threads (05.3): 0 = automatic (`default_jobs()`), 1 = serial on the calling thread (the
    /// default for library users). Clamped by `resolve_jobs` to the item count and `kMaxJobs`. `analyze`, `fs`
    /// and the blocks scan are called from several threads when this is > 1 and must be thread-safe.
    std::uint64_t jobs = 1;
    /// Test seam: called on the calling thread right before each worker thread is created (argument: worker
    /// index). It may throw `std::system_error` to simulate a thread-creation failure; the pool then carries
    /// on with the workers it already has (none: it falls back to serial).
    std::function<void(std::size_t)> thread_spawn_hook;
};

/// Result of scanning one item: the row, or `cancelled` (the item was interrupted: it has no row).
struct ItemResult {
    BatchRow row;
    bool cancelled = false;
};

/// Scan ONE item into a row. Pure with respect to shared state (it only reads `config`), so any number of
/// threads may call it for different items; it is not itself exception-safe (see `scan_batch_item_safe`).
/// A `Stdin` item must not be scanned from two threads at once (one stream).
inline ItemResult scan_batch_item(const WorkItem& item, const BatchScanConfig& config, const ScanOptions& scan)
{
    ItemResult result;
    BatchRow& row = result.row;
    {
        row.path = item.path;
        switch (item.action) {
        case WorkItem::Action::Skip:
            row.status = RowStatus::Skipped;
            row.reason = item.reason;
            row.size_bytes = item.size;
            break;
        case WorkItem::Action::Fail:
            row.status = RowStatus::Error;
            row.reason = item.reason;
            row.error = item.message;
            break;
        case WorkItem::Action::Stdin: {
            if (!config.stdin_scan) {
                row.status = RowStatus::Error;
                row.reason = row_reason::kUnreadable;
                row.error = "cannot read standard input";
                break;
            }
            bool was_cancelled = false;
            row = config.stdin_scan(was_cancelled);
            if (was_cancelled) {
                result.cancelled = true;
                return result; // no partial row for the interrupted stream
            }
            break;
        }
        case WorkItem::Action::Scan: {
            ScanStatus status = ScanStatus::Ok;
            BlockScanResult block_result;
            if (config.blocks) {
                block_result = block_entropy_file(item.path, config.blocks->block, scan);
                status = block_result.status;
            }
            FileAnalysis a;
            if (status == ScanStatus::Ok && (!config.blocks || config.blocks->with_report)) {
                ScanOptions report_scan = scan;
                if (config.blocks) report_scan.progress = nullptr; // one progress bar per file
                a = config.analyze ? config.analyze(item.path, report_scan) : analyze_file(item.path, report_scan);
                status = a.status;
            }
            if (status == ScanStatus::Cancelled) {
                result.cancelled = true;
                return result; // no partial row for the interrupted file
            }
            if (status != ScanStatus::Ok) {
                row.status = RowStatus::Error;
                row.reason = row_reason::kUnreadable;
                std::string detail;
                if (config.fs) {
                    std::string ignored;
                    if (config.fs->kind(item.path, true, ignored) == FileKind::Missing) {
                        row.reason = row_reason::kNotFound;
                        detail = "No such file or directory";
                    } else {
                        detail = config.fs->open_error(item.path);
                    }
                }
                row.error = "cannot read file: " + item.path + (detail.empty() ? std::string() : " (" + detail + ")");
                break;
            }
            row.status = RowStatus::Ok;
            if (!config.blocks || config.blocks->with_report) {
                const Verdict verdict = classify(a.stats, a.format);
                row.report = make_report(ReportSourceKind::File, item.path, verdict);
            }
            if (config.blocks) {
                std::vector<Region> regions;
                if (config.blocks->raw) {
                    regions.reserve(block_result.blocks.size());
                    for (const BlockResult& b : block_result.blocks) {
                        regions.push_back(Region{b.offset, b.length, b.entropy, b.entropy, b.entropy, b.partial});
                    }
                } else {
                    regions = summarise(block_result.blocks, config.blocks->tolerance);
                }
                if (config.blocks->classify) {
                    bool was_cancelled = false;
                    if (!classify_regions_from_file(item.path, regions, scan.cancel, was_cancelled, scan.chunk_size)) {
                        if (was_cancelled) {
                            result.cancelled = true;
                            return result;
                        }
                        row.status = RowStatus::Error;
                        row.reason = row_reason::kUnreadable;
                        row.error = "cannot read file: " + item.path;
                        row.report.reset();
                        return result;
                    }
                }
                row.regions = std::move(regions);
            }
            break;
        }
        }
    }
    return result;
}

/// `scan_batch_item` that never throws: an exception from a scan step (`std::bad_alloc`, a failing seam, ...)
/// becomes an `Error` row (reason `unreadable`, message `internal error: ...`), so one bad file can neither
/// terminate a worker thread nor the run (exit code 2 through the error row).
inline ItemResult scan_batch_item_safe(const WorkItem& item, const BatchScanConfig& config, const ScanOptions& scan) noexcept
{
    std::string what;
    try {
        return scan_batch_item(item, config, scan);
    } catch (const std::exception& e) {
        try { what = e.what(); } catch (...) { what = "unknown"; }
    } catch (...) {
        what = "unknown exception";
    }
    ItemResult result;
    try {
        result.row.path = item.path;
        result.row.status = RowStatus::Error;
        result.row.reason = row_reason::kUnreadable;
        result.row.error = "internal error while scanning " + item.path + ": " + what;
    } catch (...) {
        // out of memory while describing the failure: an Error row with the static reason is enough
        result.row.status = RowStatus::Error;
        result.row.reason = row_reason::kUnreadable;
    }
    return result;
}

namespace detail {

/// Reorder-window factor of the parallel run: at most `kWindowPerWorker * workers` items are claimed beyond the
/// first undelivered one, which bounds the number of finished-but-undelivered rows (backpressure).
inline constexpr std::size_t kWindowPerWorker = 4;

/// How often a blocked thread re-checks the cancel flag (a signal handler cannot notify a condition variable).
inline constexpr std::chrono::milliseconds kPollInterval{20};

/// Timed condition-variable wait. Deliberately `wait_until` on the *system* clock: libstdc++ implements
/// `wait_for`/steady-clock waits with `pthread_cond_clockwait`, which ThreadSanitizer before GCC 12 does not
/// intercept (it then reports a bogus "double lock of a mutex"). `pthread_cond_timedwait` is intercepted. The
/// wait is only a poll interval, so a wall-clock step merely shortens or lengthens one poll.
inline void timed_wait(std::condition_variable& cv, std::unique_lock<std::mutex>& lock, std::chrono::milliseconds d)
{
    cv.wait_until(lock, std::chrono::system_clock::now() + d);
}

/// Sequential processing of `items[first..]` on the calling thread.
inline void run_serial(const std::vector<WorkItem>& items, std::size_t first, const BatchScanConfig& config,
                       const RowCallback& on_row, BatchOutcome& outcome)
{
    for (std::size_t i = first; i < items.size(); ++i) {
        if (config.scan.cancel && config.scan.cancel->load(std::memory_order_relaxed)) {
            outcome.cancelled = true;
            return;
        }
        ItemResult r = scan_batch_item_safe(items[i], config, config.scan);
        if (r.cancelled) {
            outcome.cancelled = true;
            return; // no partial row for the interrupted item
        }
        r.row.seq = outcome.rows.size();
        outcome.rows.push_back(std::move(r.row));
        if (on_row) on_row(outcome.rows.back());
    }
}

/// Fixed pool over `items[first..]`; the calling thread is the single consumer that hands rows to `on_row` in
/// seq order. Returns the number of worker threads that were started (0: none could be created and nothing was
/// processed; the caller falls back to `run_serial`).
inline std::size_t run_pool(const std::vector<WorkItem>& items, std::size_t first, std::size_t workers,
                            const BatchScanConfig& config, const RowCallback& on_row, BatchOutcome& outcome)
{
    const std::size_t n = items.size();
    const std::size_t window = kWindowPerWorker * workers;

    // Workers share one progress sink; serialise it so output from several files is never interleaved.
    ScanOptions scan = config.scan;
    if (scan.progress) {
        auto progress_mutex = std::make_shared<std::mutex>();
        scan.progress = [inner = config.scan.progress, progress_mutex](std::uint64_t done, std::uint64_t total) {
            const std::lock_guard<std::mutex> lock(*progress_mutex);
            inner(done, total);
        };
    }
    const auto cancel_requested = [&] { return config.scan.cancel && config.scan.cancel->load(std::memory_order_relaxed); };

    std::mutex m;                    // guards everything below
    std::condition_variable cv;
    std::size_t next_claim = first;  // next item a worker may take
    std::size_t delivered = first;   // next item the consumer will deliver
    std::map<std::size_t, ItemResult> done;
    std::size_t live_workers = 0;
    bool stop = false;
    std::mutex stdin_mutex;          // a (never expected) non-leading stdin item must not run in parallel

    const auto worker = [&] {
        for (;;) {
            std::size_t idx = 0;
            {
                std::unique_lock<std::mutex> lock(m);
                for (;;) {
                    if (stop || cancel_requested() || next_claim >= n) {
                        --live_workers;
                        cv.notify_all();
                        return;
                    }
                    if (next_claim < delivered + window) {
                        idx = next_claim++;
                        break;
                    }
                    detail::timed_wait(cv, lock, kPollInterval);
                }
            }
            ItemResult r;
            if (items[idx].action == WorkItem::Action::Stdin) {
                const std::lock_guard<std::mutex> lock(stdin_mutex);
                r = scan_batch_item_safe(items[idx], config, scan);
            } else {
                r = scan_batch_item_safe(items[idx], config, scan);
            }
            const bool was_cancelled = r.cancelled;
            {
                const std::lock_guard<std::mutex> lock(m);
                done.emplace(idx, std::move(r));
                if (was_cancelled) --live_workers;
            }
            cv.notify_all();
            if (was_cancelled) return;
        }
    };

    std::vector<std::thread> threads;
    threads.reserve(workers);
    // Whatever happens below (also an exception from `on_row`), the workers are stopped and joined.
    struct Joiner {
        std::mutex& m;
        std::condition_variable& cv;
        bool& stop;
        std::vector<std::thread>& threads;
        ~Joiner()
        {
            {
                const std::lock_guard<std::mutex> lock(m);
                stop = true;
            }
            cv.notify_all();
            for (std::thread& t : threads) {
                if (t.joinable()) t.join();
            }
        }
    } joiner{m, cv, stop, threads};

    for (std::size_t i = 0; i < workers; ++i) {
        {
            const std::lock_guard<std::mutex> lock(m);
            ++live_workers;
        }
        try {
            if (config.thread_spawn_hook) config.thread_spawn_hook(i);
            threads.emplace_back(worker);
        } catch (const std::system_error&) {
            const std::lock_guard<std::mutex> lock(m);
            --live_workers; // degrade: carry on with the workers that exist
            break;
        }
    }
    if (threads.empty()) return 0;

    std::unique_lock<std::mutex> lock(m);
    while (delivered < n) {
        const auto it = done.find(delivered);
        if (it != done.end()) {
            ItemResult r = std::move(it->second);
            done.erase(it);
            if (r.cancelled) {
                outcome.cancelled = true; // the interrupted item has no row; later rows are not emitted
                break;
            }
            ++delivered; // opens the window for the next item
            cv.notify_all();
            lock.unlock();
            r.row.seq = outcome.rows.size();
            outcome.rows.push_back(std::move(r.row));
            if (on_row) on_row(outcome.rows.back()); // consumer thread only
            lock.lock();
            continue;
        }
        if (live_workers == 0) {
            outcome.cancelled = true; // nobody will produce this item: the run was cancelled before it started
            break;
        }
        detail::timed_wait(cv, lock, kPollInterval);
    }
    lock.unlock();
    return threads.size();
}

} // namespace detail

/// Process `items` and return the rows in item order. `on_row` (optional) is invoked after each row is final,
/// always on the calling thread and strictly in `seq` order, whatever `config.jobs` is.
///
/// A leading `Stdin` item runs first on the calling thread, before any worker exists. The remaining items go
/// through a fixed pool of `resolve_jobs(config.jobs, count)` threads (1 = no thread is created); a row is
/// delivered only when all earlier rows were. On cancellation the contiguous completed prefix is delivered,
/// the interrupted item and everything after the first gap are dropped, and `BatchOutcome::cancelled` is set.
inline BatchOutcome run_batch(const std::vector<WorkItem>& items, const BatchScanConfig& config,
                              const RowCallback& on_row = RowCallback())
{
    BatchOutcome outcome;
    outcome.rows.reserve(items.size());

    std::size_t first = 0;
    if (!items.empty() && items.front().action == WorkItem::Action::Stdin) {
        // One stream, one thread, first (ruling A10/A11).
        detail::run_serial(std::vector<WorkItem>{items.front()}, 0, config, on_row, outcome);
        if (outcome.cancelled) return outcome;
        first = 1;
    }
    const std::size_t remaining = items.size() - first;
    const std::size_t workers = resolve_jobs(config.jobs, remaining);
    if (workers > 1) {
        outcome.workers = detail::run_pool(items, first, workers, config, on_row, outcome);
        if (outcome.workers != 0) return outcome;
    }
    detail::run_serial(items, first, config, on_row, outcome);
    return outcome;
}

} // namespace entropy

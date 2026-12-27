#pragma once
/// @file stdin_scan.h
/// @brief Streaming analysis of standard input (story 05.4). Header-only, no Boost.
///
/// `-` as the input path reads stdin in binary mode through the same analysis as a file - one pass feeding
/// `StatisticsAccumulator`, the first `kMagicWindow` bytes for `detect()`, and (with `--blocks`) the block
/// engine - without a temporary file and without buffering the whole input. Memory is the read chunk
/// (`ScanOptions::chunk_size`, 1 MiB) plus, only for json/jsonl `--blocks`, one block.
///
/// Layers (05.3 only needs the last one):
///  - `make_fd_reader()`  : a `ReadFunction` over a file descriptor (binary mode, EINTR/short reads, cancel poll);
///  - `scan_stdin_row()`  : reads a `ReadFunction` to the end and returns the `BatchRow` labelled `-`;
///  - `StdinScanSettings` : its configuration; wire it as `BatchScanConfig::stdin_scan`.
///
/// Row semantics: ok row (`report.source == "-"`, `SourceHint::File`); empty input is an ordinary empty-stream
/// result; `--max-size N` stops after N+1 bytes and gives a `skipped` row (`exceeds-max-size`, size unknown);
/// a read error gives an `error` row (`unreadable`) and no verdict from partial data; cancel is reported
/// through `cancelled` (no row).

#include <entropy_calculator/batch_row.h>
#include <entropy_calculator/batch_scan.h>
#include <entropy_calculator/batch_walker.h>
#include <entropy_calculator/report.h>

#include <entropy/block_entropy.h>
#include <entropy/byte_histogram.h>
#include <entropy/classifier.h>
#include <entropy/file_scanner.h>
#include <entropy/magic.h>
#include <entropy/region_summary.h>
#include <entropy/statistics.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <exception>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#else
#include <poll.h>
#include <unistd.h>
#endif

namespace entropy {

/// Puts descriptor @p fd into binary mode (Windows: `_setmode(fd, _O_BINARY)`, so no CRLF translation and no
/// Ctrl+Z end of file); a no-op on POSIX, where every descriptor is binary.
inline void set_binary_mode(int fd)
{
#if defined(_WIN32)
    _setmode(fd, _O_BINARY);
#else
    (void)fd;
#endif
}

/// `ReadFunction` over a file descriptor. Copies share state (the last error), so it can be stored in a
/// `std::function`. The binary-mode hook runs once, in the constructor, i.e. before the first read.
///
/// `read()` is retried by the caller on `kReadInterrupted` (EINTR). When a cancel flag is given on POSIX, the
/// descriptor is polled in 100 ms steps (also reported as `kReadInterrupted`) so a signal that arrives just
/// before a blocking read can never leave the process stuck: the caller re-checks the flag every 100 ms.
class FdReader {
public:
    /// @param fd         descriptor to read (0 = standard input); not owned, not closed
    /// @param cancel     optional flag; enables the poll steps
    /// @param set_binary hook called once with @p fd before the first read (default `set_binary_mode`)
    explicit FdReader(int fd = 0, std::shared_ptr<std::atomic<bool>> cancel = {},
                      const std::function<void(int)>& set_binary = &set_binary_mode)
        : state_(std::make_shared<State>())
    {
        state_->fd = fd;
        state_->cancel = std::move(cancel);
        if (set_binary) set_binary(fd);
    }

    /// Read at most @p capacity bytes (see `ReadFunction`).
    std::ptrdiff_t operator()(std::uint8_t* buffer, std::size_t capacity) const
    {
        State& s = *state_;
#if defined(_WIN32)
        const unsigned int want = static_cast<unsigned int>(std::min<std::size_t>(capacity, 1u << 30));
        const int n = _read(s.fd, buffer, want);
        if (n < 0) {
            s.error = errno;
            return -1;
        }
        return n;
#else
        if (s.cancel) {
            pollfd p;
            p.fd = s.fd;
            p.events = POLLIN;
            p.revents = 0;
            const int r = ::poll(&p, 1, 100);
            if (r < 0) {
                if (errno == EINTR) return kReadInterrupted;
                s.error = errno;
                return -1;
            }
            if (r == 0) return kReadInterrupted; // timeout: let the caller look at the cancel flag
        }
        const ssize_t n = ::read(s.fd, buffer, capacity);
        if (n < 0) {
            if (errno == EINTR) return kReadInterrupted;
            s.error = errno;
            return -1;
        }
        return static_cast<std::ptrdiff_t>(n);
#endif
    }

    /// `errno` of the last failed read (0 when none).
    int last_error() const { return state_->error; }

    /// Human message of `last_error()` (OS text only, never data).
    std::string last_error_text() const
    {
        return state_->error == 0 ? std::string() : std::string(std::strerror(state_->error));
    }

private:
    struct State {
        int fd = 0;
        std::shared_ptr<std::atomic<bool>> cancel;
        mutable int error = 0;
    };
    std::shared_ptr<State> state_;
};

namespace stdin_detail {

/// Online region classification for `stride == block_size` (blocks are contiguous): decides block by block
/// whether it merges into the open region with the same rule as `summarise()` (strict `|e - e_prev| < tol`,
/// NaN never merges; `raw` = every block its own region) and feeds the region's bytes to a
/// `StatisticsAccumulator`, so each region is classified with `classify_region()` exactly as
/// `classify_regions_from_file()` does, without a second pass over the input. Holds one block of bytes.
class RegionClassifier {
public:
    RegionClassifier(std::size_t block_size, bool raw, double tolerance)
        : block_(block_size), raw_(raw), tolerance_(tolerance)
    {}

    void feed(const std::uint8_t* data, std::size_t size)
    {
        while (size != 0) {
            const std::size_t take = std::min(block_ - cur_.size(), size);
            cur_.insert(cur_.end(), data, data + take);
            data += take;
            size -= take;
            if (cur_.size() == block_) end_block();
        }
    }

    /// Classes of all regions in order (call once, after the last feed()).
    std::vector<DataClass> finish()
    {
        if (!cur_.empty()) end_block();
        if (open_) classes_.push_back(classify_region(acc_.finish()));
        open_ = false;
        return std::move(classes_);
    }

private:
    void end_block()
    {
        ByteHistogram h;
        h.update(cur_.data(), cur_.size());
        const double e = h.entropy();
        const bool join = open_ && !raw_ && std::fabs(e - prev_) < tolerance_;
        if (!join) {
            if (open_) classes_.push_back(classify_region(acc_.finish()));
            acc_ = StatisticsAccumulator();
            open_ = true;
        }
        acc_.update(cur_.data(), cur_.size());
        prev_ = e;
        cur_.clear();
    }

    std::size_t block_;
    bool raw_;
    double tolerance_;
    bool open_ = false;
    double prev_ = 0.0;
    StatisticsAccumulator acc_;
    std::vector<std::uint8_t> cur_;
    std::vector<DataClass> classes_;
};

} // namespace stdin_detail

/// Configuration of `scan_stdin_row()`.
struct StdinScanSettings {
    ReadFunction read;                          ///< byte source (usually an `FdReader` over fd 0)
    ScanOptions scan;                           ///< cancel flag, progress callback `(done, 0)`, chunk size
    std::optional<std::uint64_t> max_size;      ///< `--max-size`: stop after `max_size + 1` bytes -> skipped row
    std::optional<BlocksScanConfig> blocks;     ///< `--blocks`: block entropy (+ classified regions when `classify`)
    std::function<std::string()> error_text;    ///< OS message of the last read error (optional)
};

/// Read `settings.read` to the end and return the row labelled `-` (`kStdinLabel`; `seq` is left 0).
/// Cancellation sets @p cancelled and returns an empty error row that callers must discard.
/// With `blocks->classify` the stride must equal the block size (checked by the CLI parser; here a mismatch
/// is an error row) because regions are classified in the same single pass.
inline BatchRow scan_stdin_row(const StdinScanSettings& settings, bool& cancelled)
{
    cancelled = false;
    BatchRow row;
    row.path = kStdinLabel;
    row.status = RowStatus::Error;
    row.reason = row_reason::kUnreadable;
    const ScanOptions& scan = settings.scan;
    const auto is_cancelled = [&] { return scan.cancel && scan.cancel->load(std::memory_order_relaxed); };

    const bool want_report = !settings.blocks || settings.blocks->with_report;
    const bool want_classes = settings.blocks && settings.blocks->classify;
    if (want_classes && settings.blocks->block.stride != settings.blocks->block.block_size) {
        row.error = "cannot classify regions of standard input when --stride differs from --blocks";
        return row;
    }

    std::optional<BlockStreamer> streamer;
    std::optional<stdin_detail::RegionClassifier> classifier;
    try {
        if (settings.blocks) {
            streamer.emplace(settings.blocks->block);
            if (want_classes) {
                classifier.emplace(settings.blocks->block.block_size, settings.blocks->raw,
                                   settings.blocks->tolerance);
            }
        }
    } catch (const std::exception& e) {
        row.error = std::string("cannot start block analysis: ") + e.what();
        return row;
    }

    const std::size_t chunk = scan.chunk_size != 0 ? scan.chunk_size : ScanOptions().chunk_size;
    std::vector<std::uint8_t> buffer;
    try {
        buffer.resize(chunk);
    } catch (const std::bad_alloc&) {
        row.error = "cannot read standard input (out of memory)";
        return row;
    }

    StatisticsAccumulator acc;
    std::uint8_t head[kMagicWindow];
    std::size_t head_len = 0;
    std::uint64_t done = 0;
    bool exceeded = false;
    bool eof = false;
    // --max-size N: the stream is too big as soon as byte N+1 exists, so never read more than N+1 bytes.
    std::optional<std::uint64_t> limit;
    if (settings.max_size && *settings.max_size != UINT64_MAX) limit = *settings.max_size + 1;
    while (!eof && !exceeded) {
        // Fill the chunk: a short read (pipe, slow writer) is normal and never ends the stream.
        std::size_t have = 0;
        while (have < buffer.size()) {
            if (is_cancelled()) {
                cancelled = true;
                return row;
            }
            std::size_t cap = buffer.size() - have;
            if (limit) {
                const std::uint64_t allowed = *limit - done - have; // N+1 bytes in total
                if (allowed == 0) break;
                cap = static_cast<std::size_t>(std::min<std::uint64_t>(cap, allowed));
            }
            const std::ptrdiff_t got = settings.read(buffer.data() + have, cap);
            if (got == kReadInterrupted) continue;
            if (got < 0) {
                row.error = "cannot read standard input";
                if (settings.error_text) {
                    const std::string detail = settings.error_text();
                    if (!detail.empty()) row.error += " (" + detail + ")";
                }
                return row; // no verdict from partial data
            }
            if (got == 0) {
                eof = true;
                break;
            }
            have += static_cast<std::size_t>(got);
        }
        if (have != 0) {
            if (want_report) acc.update(buffer.data(), have);
            if (head_len < kMagicWindow) {
                const std::size_t take = std::min(kMagicWindow - head_len, have);
                std::copy_n(buffer.data(), take, head + head_len);
                head_len += take;
            }
            if (streamer) streamer->feed(buffer.data(), have);
            if (classifier) classifier->feed(buffer.data(), have);
            done += have;
            if (scan.progress) scan.progress(done, 0);
        }
        if (limit && done >= *limit) exceeded = true;
    }

    if (exceeded) {
        row.status = RowStatus::Skipped;
        row.reason = row_reason::kExceedsMaxSize;
        return row;
    }

    row.status = RowStatus::Ok;
    row.reason.clear();
    if (want_report) {
        const Verdict verdict = classify(acc.finish(), detect(head, head_len));
        row.report = make_report(ReportSourceKind::File, kStdinLabel, verdict);
    }
    if (streamer) {
        const std::vector<BlockResult> blocks = streamer->finish();
        std::vector<Region> regions;
        if (settings.blocks->raw) {
            regions.reserve(blocks.size());
            for (const BlockResult& b : blocks) regions.push_back(Region{b.offset, b.length, b.entropy, b.entropy, b.entropy, b.partial});
        } else {
            regions = summarise(blocks, settings.blocks->tolerance);
        }
        if (classifier) {
            const std::vector<DataClass> classes = classifier->finish();
            if (classes.size() != regions.size()) {
                row.status = RowStatus::Error;
                row.reason = row_reason::kUnreadable;
                row.error = "internal error: region classification mismatch on standard input";
                row.report.reset();
                return row;
            }
            for (std::size_t i = 0; i < regions.size(); ++i) regions[i].data_class = classes[i];
        }
        row.regions = std::move(regions);
    }
    return row;
}

} // namespace entropy

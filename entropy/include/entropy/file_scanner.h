#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include <entropy/byte_histogram.h>

namespace entropy {

/// @brief Per-call options of scan_file(). There is no static state: every scan
/// owns its own options, so two scans never influence each other.
struct ScanOptions {
    /// @brief Called once per chunk read with (bytes_done, bytes_total).
    /// `bytes_done` is monotonic and never exceeds `bytes_total` (the file size
    /// at open time). Streaming entry points (block_entropy_stream, the CLI's stdin reader) pass
    /// `bytes_total == 0`, meaning "total unknown": show bytes, not a percentage.
    /// Empty means "no progress reporting". Invoked on the calling thread.
    std::function<void(uint64_t bytes_done, uint64_t bytes_total)> progress;

    /// @brief Optional cancellation flag. When it becomes true the scan stops before
    /// reading the next chunk and returns ScanStatus::Cancelled. The caller (e.g. the
    /// CLI's signal handler) owns setting it; the library installs no handlers.
    std::shared_ptr<std::atomic<bool>> cancel;

    /// @brief Read buffer size in bytes (default 1 MiB). 0 is treated as the default.
    std::size_t chunk_size = std::size_t{1} << 20;
};

/// @brief Outcome of a scan.
enum class ScanStatus {
    Ok,         ///< whole file read, histogram is complete
    Cancelled,  ///< cancel flag observed; no partial result is exposed
    IoError     ///< file missing/unreadable or a read failed
};

/// @brief Result of scan_file(). `histogram` and `bytes_read` are meaningful only
/// when `status == ScanStatus::Ok`; otherwise the histogram is empty and `bytes_read` is 0.
struct ScanResult {
    ScanStatus status = ScanStatus::IoError;
    ByteHistogram histogram;
    uint64_t bytes_read = 0;
};

/// @brief Read a file in binary mode in `options.chunk_size` chunks and build its byte histogram.
/// Does not throw for I/O problems (they are reported as ScanStatus::IoError).
/// @param path file path
/// @param options progress callback, cancel flag and chunk size
ScanResult scan_file(const std::string& path, const ScanOptions& options = ScanOptions());

} // namespace entropy

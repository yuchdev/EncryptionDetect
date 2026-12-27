#pragma once
/// @file report_scan.h
/// @brief CLI-side single-pass file reader for the report: feeds every chunk to a
///        `StatisticsAccumulator` and keeps the first `kMagicWindow` bytes for `detect()`.
///
/// `scan_file()` returns only a histogram, which cannot give the serial correlation (it needs byte
/// order), so the report reads the file itself - once - with the same semantics (status codes, cancel
/// flag checked before every read, progress after every chunk, directories are `IoError`).

#include <entropy/file_scanner.h>
#include <entropy/magic.h>
#include <entropy/statistics.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <ios>
#include <new>
#include <optional>
#include <string>
#include <vector>

namespace entropy {

/// Result of analyze_file(). `stats`/`format` are meaningful only when `status == ScanStatus::Ok`.
struct FileAnalysis {
    ScanStatus status = ScanStatus::IoError;
    Statistics stats;
    std::optional<Magic> format;
};

/// Read `path` once and compute the statistics and the magic match of its first 64 bytes.
/// `options.cancel`, `options.progress` and `options.chunk_size` behave as in scan_file().
inline FileAnalysis analyze_file(const std::string& path, const ScanOptions& options = ScanOptions(),
                                 const StatisticsOptions& stats_options = StatisticsOptions())
{
    const auto cancelled = [&] { return options.cancel && options.cancel->load(std::memory_order_relaxed); };
    const auto failure = [](ScanStatus s) {
        FileAnalysis a;
        a.status = s;
        return a;
    };
    if (cancelled()) return failure(ScanStatus::Cancelled);

    std::ifstream file(path, std::ios::in | std::ios::binary);
    if (!file) return failure(ScanStatus::IoError);
    file.seekg(0, std::ios::end);
    const std::streamoff end_pos = file.tellg();
    if (!file || end_pos < 0) return failure(ScanStatus::IoError); // e.g. a directory
    file.seekg(0, std::ios::beg);
    if (!file) return failure(ScanStatus::IoError);
    const std::uint64_t total = static_cast<std::uint64_t>(end_pos);

    const std::size_t chunk = options.chunk_size != 0 ? options.chunk_size : ScanOptions().chunk_size;
    std::vector<std::uint8_t> buffer;
    try {
        buffer.resize(chunk);
    } catch (const std::bad_alloc&) {
        return failure(ScanStatus::IoError);
    }

    StatisticsAccumulator acc(stats_options);
    std::uint8_t head[kMagicWindow];
    std::size_t head_len = 0;
    std::uint64_t done = 0;
    while (true) {
        if (cancelled()) return failure(ScanStatus::Cancelled);
        file.read(reinterpret_cast<char*>(buffer.data()), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize got = file.gcount();
        if (got > 0) {
            const auto n = static_cast<std::size_t>(got);
            acc.update(buffer.data(), n);
            if (head_len < kMagicWindow) {
                const std::size_t take = std::min(kMagicWindow - head_len, n);
                std::copy_n(buffer.data(), take, head + head_len);
                head_len += take;
            }
            done += static_cast<std::uint64_t>(got);
            if (options.progress) options.progress(std::min(done, total), total);
        }
        if (file.eof()) break;
        if (!file) return failure(ScanStatus::IoError);
    }

    FileAnalysis a;
    a.status = ScanStatus::Ok;
    a.stats = acc.finish();
    a.format = detect(head, head_len);
    return a;
}

} // namespace entropy

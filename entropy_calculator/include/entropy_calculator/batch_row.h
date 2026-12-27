#pragma once
/// @file batch_row.h
/// @brief Row model of batch scanning (story 05.1; rendered as json/jsonl/csv by 05.2, produced in
///        parallel by 05.3, fed from stdin by 05.4). Header-only, no Boost.
///
/// One `BatchRow` per *input item* (a file found by a walk, a line of `--files-from`, or the `-f` file):
///  - `Ok`      - scanned; `report` holds the 04.6 `Report`;
///  - `Error`   - could not be scanned; `reason` is a stable machine code, `error` the human message
///                (path + OS message only, never file content); no report;
///  - `Skipped` - deliberately not scanned (limits, special files, links); `reason` says why and
///                `size_bytes` carries the real size when it is known.
/// `seq` is the zero-based index of the row in output order (sorted relative-path order for walks, input
/// order for `--files-from`), so renderers and reorder buffers can rely on it.

#include <entropy_calculator/report.h>

#include <entropy/region_summary.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace entropy {

/// Outcome of one input item.
enum class RowStatus { Ok, Error, Skipped };

/// Stable lower-case name (`ok`, `error`, `skipped`) used by every output format.
inline const char* to_string(RowStatus s) noexcept
{
    switch (s) {
    case RowStatus::Ok: return "ok";
    case RowStatus::Error: return "error";
    case RowStatus::Skipped: return "skipped";
    }
    return "error";
}

/// Stable machine-readable reason codes of `Error` and `Skipped` rows.
namespace row_reason {
inline constexpr const char* kNotFound = "not-found";               ///< error: path does not exist
inline constexpr const char* kUnreadable = "unreadable";            ///< error: open/read/list failed (permission, I/O)
inline constexpr const char* kIsDirectory = "is-a-directory";       ///< error: a directory where a file was expected
inline constexpr const char* kDanglingSymlink = "dangling-symlink"; ///< error: followed link has no target
inline constexpr const char* kExceedsMaxSize = "exceeds-max-size";  ///< skipped: larger than `--max-size`
inline constexpr const char* kNotRegularFile = "not-regular-file";  ///< skipped: FIFO, device, socket, procfs file
inline constexpr const char* kSymlinkNotFollowed = "symlink-not-followed"; ///< skipped: link, no `--follow-symlinks`
inline constexpr const char* kSymlinkLoop = "symlink-loop";         ///< skipped: link back to an ancestor directory
inline constexpr const char* kAlreadyVisited = "already-visited";   ///< skipped: directory already walked via another link
} // namespace row_reason

/// One result row. Plain value type.
struct BatchRow {
    std::size_t seq = 0;                       ///< index in output order
    std::string path;                          ///< path as shown: as given, or `<root>/<relative path>` for walks
    RowStatus status = RowStatus::Error;
    std::string reason;                        ///< `row_reason::*`; empty for `Ok`
    std::string error;                         ///< human message for `Error` rows (path + OS message); empty otherwise
    std::optional<std::uint64_t> size_bytes;   ///< real size of a `Skipped` row when known (an `Ok` row: `report->size_bytes`)
    std::optional<Report> report;              ///< set when `status == Ok` (absent only for text-format `--blocks` rows)
    /// `--blocks` (05.2): the regions (or raw blocks, as regions with min == mean == max) of an `Ok` row.
    /// Absent without `--blocks` (the output then has no `regions` key); empty for an empty file.
    std::optional<std::vector<Region>> regions;
};

/// Result of a batch run: the rows in output order and whether the run was cancelled (Ctrl+C) before
/// all items were processed (rows already complete are kept).
struct BatchOutcome {
    std::vector<BatchRow> rows;
    bool cancelled = false;
    std::size_t workers = 0; ///< worker threads started by `run_batch` (0 = everything ran on the calling thread)

    /// True when any row has status `Error`.
    bool any_error() const noexcept
    {
        for (const BatchRow& r : rows) {
            if (r.status == RowStatus::Error) return true;
        }
        return false;
    }
};

/// Exit code of a batch run (ruling A2): 130 when cancelled, else 2 when any row is an error, else 0.
/// Usage errors (exit 1) never reach this function.
inline int batch_exit_code(const BatchOutcome& outcome) noexcept
{
    if (outcome.cancelled) return 130;
    return outcome.any_error() ? 2 : 0;
}

} // namespace entropy

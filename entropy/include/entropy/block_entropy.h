#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <entropy/file_scanner.h>

namespace entropy {

/// @brief Entropy of one block of a buffer or file.
struct BlockResult {
    uint64_t offset;   ///< byte offset of the block start (always `index * stride`)
    uint64_t length;   ///< bytes actually in the block (`< block_size` only when partial)
    double entropy;    ///< Shannon entropy in bits/byte, 0.0 .. 8.0 (never -0.0)
    bool partial;      ///< true for the truncated tail block (callers may discard it)
};

/// @brief Block geometry. Both values must be non-zero (otherwise std::invalid_argument).
struct BlockOptions {
    std::size_t block_size = 4096;   ///< bytes per block
    std::size_t stride = 4096;       ///< distance between block starts; < block_size overlaps, > block_size leaves gaps
};

/// @brief Result of block_entropy_file(). `blocks` is empty unless `status == ScanStatus::Ok`,
/// so a cancelled or failed scan can never be mistaken for a (short) complete one.
/// An empty file is `Ok` with no blocks.
struct BlockScanResult {
    ScanStatus status = ScanStatus::IoError;
    std::vector<BlockResult> blocks;
};

/// @brief Per-block entropy of a memory buffer.
///
/// Block `i` starts at `i * stride` and holds `block_size` bytes. Tail rule: a block is
/// emitted only if it starts before the end of the data; at most one block is partial
/// (flagged, truncated to the bytes present, entropy computed from those bytes). With
/// `stride < block_size` the partial block is emitted only when bytes beyond the last full
/// block exist, so it never merely repeats bytes already reported. `stride > block_size`
/// bytes in the gaps are not counted. Empty input yields no blocks.
/// Overlapping windows use an O(n) rolling update on integer counts; entropy is recomputed
/// from the counts for every block, so no floating-point drift accumulates.
/// @param data pointer to @p size bytes; may be null only when @p size is 0
/// @param size number of bytes
/// @param options block geometry
/// @throws std::invalid_argument if `block_size == 0`, `stride == 0`, or data is null with size > 0
std::vector<BlockResult> block_entropy(const uint8_t* data, std::size_t size, BlockOptions options = BlockOptions());

/// @brief Per-block entropy of a file, read in `scan.chunk_size` chunks with window state
/// carried across chunk boundaries. Results are identical to block_entropy() on the file's bytes.
/// Zero sizes throw std::invalid_argument before the file is opened; I/O problems are reported
/// as ScanStatus::IoError and cancellation as ScanStatus::Cancelled (no blocks in both cases).
/// Progress/cancel semantics are those of scan_file().
BlockScanResult block_entropy_file(const std::string& path,
                                   BlockOptions options = BlockOptions(),
                                   const ScanOptions& scan = ScanOptions());

/// @brief Value returned by a ReadFunction when the read was interrupted (e.g. `EINTR`, a poll timeout)
/// and no bytes were transferred: the caller re-checks its cancel flag and calls again. Not an error.
constexpr std::ptrdiff_t kReadInterrupted = -2;

/// @brief Pull-style byte source of the streaming entry points (stdin, pipes, sockets, tests).
///
/// Called with a buffer and its capacity (> 0). Returns the number of bytes stored (1..capacity; a short
/// read is normal and does NOT mean end of input), 0 at end of input, `kReadInterrupted` for an interrupted
/// read, or any other negative value for a read error. Invoked on the calling thread only.
using ReadFunction = std::function<std::ptrdiff_t(uint8_t* buffer, std::size_t capacity)>;

/// @brief Incremental block-entropy engine: feed consecutive byte ranges, then finish().
///
/// This is the engine behind block_entropy(), block_entropy_file() and block_entropy_stream(), so every
/// variant yields byte-identical results for the same bytes. Use it directly to run the block pass in the
/// same loop as other consumers of a stream. Memory: O(1) for `stride >= block_size`, O(block_size) ring
/// buffer when windows overlap; never O(input). Not thread-safe; movable, not copyable.
class BlockStreamer {
public:
    /// @throws std::invalid_argument if `block_size == 0` or `stride == 0`
    explicit BlockStreamer(BlockOptions options = BlockOptions());
    ~BlockStreamer();
    BlockStreamer(BlockStreamer&&) noexcept;
    BlockStreamer& operator=(BlockStreamer&&) noexcept;
    BlockStreamer(const BlockStreamer&) = delete;
    BlockStreamer& operator=(const BlockStreamer&) = delete;

    /// @brief Add the next bytes of the stream. @p data may be null only when @p size is 0.
    /// @throws std::invalid_argument if data is null with size > 0
    void feed(const uint8_t* data, std::size_t size);

    /// @brief Emit the tail block (if any) and return all blocks. Call once, after the last feed().
    std::vector<BlockResult> finish();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

/// @brief Per-block entropy of a stream of unknown length, read through @p read in `scan.chunk_size`
/// pieces; results are identical to block_entropy() on the same bytes (and to block_entropy_file()).
/// The input is never buffered as a whole. `scan.progress` is called after every chunk with
/// `(bytes_done, 0)`: a total of 0 means "unknown". `scan.cancel` is checked before every read;
/// `kReadInterrupted` re-checks it and reads again. A read error gives ScanStatus::IoError and no blocks.
/// Zero sizes throw std::invalid_argument before anything is read. Empty input is `Ok` with no blocks.
BlockScanResult block_entropy_stream(const ReadFunction& read,
                                     BlockOptions options = BlockOptions(),
                                     const ScanOptions& scan = ScanOptions());

namespace detail {
/// @brief Test seam: block_entropy() forced onto the rolling-window path even when
/// `stride >= block_size`. Results must equal block_entropy(). Not part of the stable API.
std::vector<BlockResult> block_entropy_rolling(const uint8_t* data, std::size_t size, BlockOptions options);
} // namespace detail

} // namespace entropy

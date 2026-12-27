#include <entropy/block_entropy.h>

#include <algorithm>
#include <fstream>
#include <ios>
#include <memory>
#include <new>
#include <stdexcept>

namespace entropy {

namespace {

void validate(const BlockOptions& o)
{
    if (o.block_size == 0) {
        throw std::invalid_argument("block_entropy: block_size must be > 0");
    }
    if (o.stride == 0) {
        throw std::invalid_argument("block_entropy: stride must be > 0");
    }
}

/// Streaming block engine fed with consecutive byte ranges; the same code serves the buffer
/// (one feed) and file (one feed per chunk) variants, so they cannot disagree.
///
/// - Reset path (`!rolling`, stride >= block_size): at most one block is open at a time;
///   bytes between blocks are skipped; the histogram is reset per block.
/// - Rolling path (stride < block_size, or forced): the histogram always holds the last
///   min(pos, block_size) bytes (integer counts); a ring buffer remembers those bytes so the
///   ones leaving the window can be subtracted.
class BlockEngine {
public:
    BlockEngine(const BlockOptions& o, bool force_rolling)
        : block_(o.block_size),
          stride_(o.stride),
          rolling_(force_rolling || o.stride < o.block_size),
          next_start_(0),
          next_end_(o.block_size)
    {
    }

    void feed(const uint8_t* data, std::size_t size)
    {
        if (rolling_) {
            feed_rolling(data, size);
        }
        else {
            feed_reset(data, size);
        }
    }

    /// Emit the tail block (if any) and return all blocks.
    std::vector<BlockResult> finish()
    {
        if (rolling_) {
            finish_rolling();
        }
        else if (open_len_ > 0) {
            emit(next_start_, open_len_, true);
        }
        return std::move(out_);
    }

private:
    void emit(uint64_t offset, uint64_t length, bool partial)
    {
        out_.push_back(BlockResult{offset, length, hist_.entropy(), partial});
    }

    void feed_reset(const uint8_t* data, std::size_t size)
    {
        std::size_t i = 0;
        while (i < size) {
            if (pos_ < next_start_) {
                const uint64_t gap = next_start_ - pos_;
                const std::size_t skip = static_cast<std::size_t>(std::min<uint64_t>(gap, size - i));
                i += skip;
                pos_ += skip;
                continue;
            }
            const uint64_t room = block_ - open_len_;
            const std::size_t take = static_cast<std::size_t>(std::min<uint64_t>(room, size - i));
            hist_.update(data + i, take);
            i += take;
            pos_ += take;
            open_len_ += take;
            if (open_len_ == block_) {
                emit(next_start_, open_len_, false);
                hist_.reset();
                open_len_ = 0;
                next_start_ += stride_;
            }
        }
    }

    void feed_rolling(const uint8_t* data, std::size_t size)
    {
        for (std::size_t i = 0; i < size; ++i) {
            const uint8_t b = data[i];
            const std::size_t slot = static_cast<std::size_t>(pos_ % block_);
            if (ring_.size() <= slot) {
                ring_.push_back(b);            // window not yet full: grows lazily
            }
            else {
                hist_.remove(ring_[slot]);     // byte leaving the window
                ring_[slot] = b;
            }
            hist_.update(b);
            ++pos_;
            if (pos_ == next_end_) {
                emit(next_end_ - block_, block_, false);
                ++full_;
                last_end_ = next_end_;
                next_end_ += stride_;
            }
        }
    }

    void finish_rolling()
    {
        const uint64_t start = full_ * stride_;          // start of the next block
        if (start >= pos_ || (full_ > 0 && pos_ <= last_end_)) {
            return;                                      // starts at/after EOF, or no uncovered bytes
        }
        // Window is [max(0,pos-block), pos); drop the bytes before `start`.
        const uint64_t window_start = pos_ > block_ ? pos_ - block_ : 0;
        for (uint64_t p = window_start; p < start; ++p) {
            hist_.remove(ring_[static_cast<std::size_t>(p % block_)]);
        }
        emit(start, pos_ - start, true);
    }

    uint64_t block_;
    uint64_t stride_;
    bool rolling_;
    uint64_t pos_ = 0;          ///< absolute offset of the next byte
    uint64_t next_start_;       ///< reset path: start of the next block
    uint64_t next_end_;         ///< rolling path: end offset of the next full block
    uint64_t open_len_ = 0;     ///< reset path: bytes in the open block
    uint64_t full_ = 0;         ///< rolling path: full blocks emitted
    uint64_t last_end_ = 0;     ///< rolling path: end of the last full block
    ByteHistogram hist_;
    std::vector<uint8_t> ring_;
    std::vector<BlockResult> out_;
};

bool cancelled(const ScanOptions& options)
{
    return options.cancel && options.cancel->load(std::memory_order_relaxed);
}

BlockScanResult failure(ScanStatus status)
{
    BlockScanResult r;
    r.status = status;
    return r;
}

std::vector<BlockResult> run_buffer(const uint8_t* data, std::size_t size, const BlockOptions& options, bool force_rolling)
{
    validate(options);
    if (size > 0 && data == nullptr) {
        throw std::invalid_argument("block_entropy: null data with non-zero size");
    }
    BlockEngine engine(options, force_rolling);
    engine.feed(data, size);
    return engine.finish();
}

} // namespace

std::vector<BlockResult> block_entropy(const uint8_t* data, std::size_t size, BlockOptions options)
{
    return run_buffer(data, size, options, false);
}

struct BlockStreamer::Impl {
    explicit Impl(const BlockOptions& o) : engine(o, false) {}
    BlockEngine engine;
};

BlockStreamer::BlockStreamer(BlockOptions options)
{
    validate(options);
    impl_ = std::make_unique<Impl>(options);
}
BlockStreamer::~BlockStreamer() = default;
BlockStreamer::BlockStreamer(BlockStreamer&&) noexcept = default;
BlockStreamer& BlockStreamer::operator=(BlockStreamer&&) noexcept = default;

void BlockStreamer::feed(const uint8_t* data, std::size_t size)
{
    if (size > 0 && data == nullptr) {
        throw std::invalid_argument("block_entropy: null data with non-zero size");
    }
    impl_->engine.feed(data, size);
}

std::vector<BlockResult> BlockStreamer::finish()
{
    return impl_->engine.finish();
}

BlockScanResult block_entropy_stream(const ReadFunction& read, BlockOptions options, const ScanOptions& scan)
{
    validate(options);   // before any read

    const std::size_t chunk = scan.chunk_size != 0 ? scan.chunk_size : ScanOptions().chunk_size;
    std::vector<uint8_t> buffer;
    try {
        buffer.resize(chunk);
    }
    catch (const std::bad_alloc&) {
        return failure(ScanStatus::IoError);
    }

    BlockStreamer streamer(options);
    uint64_t done = 0;
    while (true) {
        if (cancelled(scan)) {
            return failure(ScanStatus::Cancelled);
        }
        const std::ptrdiff_t got = read(buffer.data(), buffer.size());
        if (got == kReadInterrupted) {
            continue;
        }
        if (got < 0) {
            return failure(ScanStatus::IoError);
        }
        if (got == 0) {
            break;
        }
        streamer.feed(buffer.data(), static_cast<std::size_t>(got));
        done += static_cast<uint64_t>(got);
        if (scan.progress) {
            scan.progress(done, 0);
        }
    }

    BlockScanResult result;
    result.status = ScanStatus::Ok;
    result.blocks = streamer.finish();
    return result;
}

namespace detail {
std::vector<BlockResult> block_entropy_rolling(const uint8_t* data, std::size_t size, BlockOptions options)
{
    return run_buffer(data, size, options, true);
}
} // namespace detail

BlockScanResult block_entropy_file(const std::string& path, BlockOptions options, const ScanOptions& scan)
{
    validate(options);   // before any file access

    if (cancelled(scan)) {
        return failure(ScanStatus::Cancelled);
    }

    std::ifstream file(path, std::ios::in | std::ios::binary);
    if (!file) {
        return failure(ScanStatus::IoError);
    }
    file.seekg(0, std::ios::end);
    const std::streamoff end_pos = file.tellg();
    if (!file || end_pos < 0) {
        return failure(ScanStatus::IoError);   // e.g. a directory
    }
    file.seekg(0, std::ios::beg);
    if (!file) {
        return failure(ScanStatus::IoError);
    }
    const uint64_t total = static_cast<uint64_t>(end_pos);

    const std::size_t chunk = scan.chunk_size != 0 ? scan.chunk_size : ScanOptions().chunk_size;
    std::vector<uint8_t> buffer;
    try {
        buffer.resize(chunk);
    }
    catch (const std::bad_alloc&) {
        return failure(ScanStatus::IoError);
    }

    BlockEngine engine(options, false);
    uint64_t done = 0;
    while (true) {
        if (cancelled(scan)) {
            return failure(ScanStatus::Cancelled);
        }
        file.read(reinterpret_cast<char*>(buffer.data()), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize got = file.gcount();
        if (got > 0) {
            engine.feed(buffer.data(), static_cast<std::size_t>(got));
            done += static_cast<uint64_t>(got);
            if (scan.progress) {
                scan.progress(std::min(done, total), total);
            }
        }
        if (file.eof()) {
            break;
        }
        if (!file) {
            return failure(ScanStatus::IoError);
        }
    }

    BlockScanResult result;
    result.status = ScanStatus::Ok;
    result.blocks = engine.finish();
    return result;
}

} // namespace entropy

#include <entropy/file_scanner.h>

#include <algorithm>
#include <fstream>
#include <ios>
#include <new>
#include <vector>

namespace entropy {

namespace {

bool cancelled(const ScanOptions& options)
{
    return options.cancel && options.cancel->load(std::memory_order_relaxed);
}

ScanResult failure(ScanStatus status)
{
    ScanResult r;
    r.status = status;
    return r;
}

} // namespace

ScanResult scan_file(const std::string& path, const ScanOptions& options)
{
    if (cancelled(options)) {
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

    const std::size_t chunk = options.chunk_size != 0 ? options.chunk_size : ScanOptions().chunk_size;
    std::vector<uint8_t> buffer;
    try {
        buffer.resize(chunk);
    }
    catch (const std::bad_alloc&) {
        return failure(ScanStatus::IoError);
    }

    ScanResult result;
    uint64_t done = 0;
    while (true) {
        if (cancelled(options)) {
            return failure(ScanStatus::Cancelled);
        }

        file.read(reinterpret_cast<char*>(buffer.data()), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize got = file.gcount();
        if (got > 0) {
            result.histogram.update(buffer.data(), static_cast<std::size_t>(got));
            done += static_cast<uint64_t>(got);
            if (options.progress) {
                options.progress(std::min(done, total), total);
            }
        }
        if (file.eof()) {
            break;
        }
        if (!file) {
            return failure(ScanStatus::IoError);
        }
    }

    result.status = ScanStatus::Ok;
    result.bytes_read = done;
    return result;
}

} // namespace entropy

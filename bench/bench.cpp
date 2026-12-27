// Micro-benchmark (story 02.4): throughput of ByteHistogram::update on an in-memory
// buffer and of the full entropy::scan_file path on a temporary file.
//
// Output (stdout) is line based, "key: value". The two throughput lines are
//   byte_histogram_update_MiB_per_s: <number>
//   file_scan_MiB_per_s: <number>
// and are the only lines containing "MiB_per_s". Each figure is the BEST (fastest)
// of ENTROPY_BENCH_REPEATS timed runs: best-of-N filters scheduler/page-cache noise
// and reports the achievable rate.
//
// Environment overrides (all optional; used by tests to keep runs fast):
//   ENTROPY_BENCH_MIB     data size in MiB            (default 1024 = 1 GiB)
//   ENTROPY_BENCH_REPEATS timed runs per measurement  (default 3)
//   ENTROPY_BENCH_DATA    "random" (default) or "constant" (all bytes equal; the
//                         worst case for histogram store-to-load dependencies)
//   ENTROPY_BENCH_TMPDIR  directory for the temporary file (default: system temp dir)
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#include <entropy/byte_histogram.h>
#include <entropy/file_scanner.h>

namespace {

namespace fs = std::filesystem;

/// Fixed seed of the pseudo-random data; printed so runs are repeatable.
constexpr std::uint64_t kSeed = 0x0E17C0DE2024ULL;

std::uint64_t env_u64(const char* name, std::uint64_t fallback)
{
    const char* v = std::getenv(name);
    if (!v || !*v) {
        return fallback;
    }
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(v, &end, 10);
    if (*end != '\0' || parsed == 0) {
        std::fprintf(stderr, "invalid value for %s: '%s'\n", name, v);
        std::exit(2);
    }
    return parsed;
}

/// Deterministic fill: raw mt19937_64 words (no std::*_distribution, whose output is
/// implementation-defined), so the data is identical across standard libraries.
void fill_random(std::vector<std::uint8_t>& buf, std::uint64_t seed)
{
    std::mt19937_64 gen(seed);
    std::size_t i = 0;
    for (; i + 8 <= buf.size(); i += 8) {
        const std::uint64_t w = gen();
        std::memcpy(buf.data() + i, &w, 8);
    }
    if (i < buf.size()) {
        const std::uint64_t w = gen();
        std::memcpy(buf.data() + i, &w, buf.size() - i);
    }
}

/// FNV-1a over the 256 counts: cheap, deterministic fingerprint of the data.
std::uint64_t fingerprint(const entropy::ByteHistogram& h)
{
    std::uint64_t x = 1469598103934665603ULL;
    for (std::size_t b = 0; b < entropy::ByteHistogram::kBins; ++b) {
        x = (x ^ h.count(static_cast<std::uint8_t>(b))) * 1099511628211ULL;
    }
    return x;
}

/// Best (smallest) of @p repeats timings of @p fn, in seconds.
template <typename Fn>
double best_seconds(std::uint64_t repeats, Fn&& fn)
{
    double best = 1e300;
    for (std::uint64_t r = 0; r < repeats; ++r) {
        const auto t0 = std::chrono::steady_clock::now();
        fn();
        const auto t1 = std::chrono::steady_clock::now();
        best = std::min(best, std::chrono::duration<double>(t1 - t0).count());
    }
    return best;
}

/// Removes the temporary file on every exit path (RAII).
struct TempFile {
    fs::path path;
    ~TempFile()
    {
        std::error_code ec;
        if (!path.empty()) {
            fs::remove(path, ec);
        }
    }
};

} // namespace

int main()
{
    try {
        const std::uint64_t mib = env_u64("ENTROPY_BENCH_MIB", 1024);
        const std::uint64_t repeats = env_u64("ENTROPY_BENCH_REPEATS", 3);
        const char* data_env = std::getenv("ENTROPY_BENCH_DATA");
        const std::string data_kind = (data_env && *data_env) ? data_env : "random";
        if (data_kind != "random" && data_kind != "constant") {
            std::fprintf(stderr, "ENTROPY_BENCH_DATA must be 'random' or 'constant'\n");
            return 2;
        }
        const std::size_t bytes = static_cast<std::size_t>(mib) * (std::size_t{1} << 20);

        std::printf("seed: %llu\n", static_cast<unsigned long long>(kSeed));
        std::printf("data: %s\n", data_kind.c_str());
        std::printf("size_MiB: %llu\n", static_cast<unsigned long long>(mib));
        std::printf("best_of: %llu\n", static_cast<unsigned long long>(repeats));

        std::vector<std::uint8_t> buf(bytes);
        if (data_kind == "random") {
            fill_random(buf, kSeed);
        } else {
            std::fill(buf.begin(), buf.end(), std::uint8_t{0x41});
        }

        // 1) ByteHistogram::update on the in-memory buffer.
        entropy::ByteHistogram last;
        const double upd_s = best_seconds(repeats, [&] {
            entropy::ByteHistogram h;
            h.update(buf.data(), buf.size());
            last = h;
        });
        std::printf("data_fingerprint: %016llx\n", static_cast<unsigned long long>(fingerprint(last)));
        std::printf("byte_histogram_update_MiB_per_s: %.1f\n", static_cast<double>(mib) / upd_s);

        // 2) Full file-scan path on a temporary file (written once, page cache warm).
        fs::path dir;
        if (const char* d = std::getenv("ENTROPY_BENCH_TMPDIR"); d && *d) {
            dir = d;
        } else {
            dir = fs::temp_directory_path();
        }
        TempFile tmp;
        tmp.path = dir / ("entropy_bench_" + std::to_string(kSeed) + "_" +
                          std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".bin");
        {
            std::ofstream out(tmp.path, std::ios::binary | std::ios::trunc);
            out.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
            out.flush();
            if (!out) {
                std::fprintf(stderr, "cannot write temporary file\n");
                return 1;
            }
        }
        buf = std::vector<std::uint8_t>(); // release the buffer before scanning

        bool scan_ok = true;
        const std::string path = tmp.path.string();
        const double scan_s = best_seconds(repeats, [&] {
            const entropy::ScanResult r = entropy::scan_file(path);
            if (r.status != entropy::ScanStatus::Ok || r.bytes_read != bytes) {
                scan_ok = false;
            }
        });
        if (!scan_ok) {
            std::fprintf(stderr, "file scan failed\n");
            return 1;
        }
        std::printf("file_scan_MiB_per_s: %.1f\n", static_cast<double>(mib) / scan_s);
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "bench error: %s\n", e.what());
        return 1;
    }
}

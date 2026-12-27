#include <entropy/region_summary.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace entropy {

namespace {

/// Accumulates one region; finish() produces the Region.
struct Accumulator {
    uint64_t offset = 0;
    uint64_t end = 0;
    double min = 0.0;
    double max = 0.0;
    long double weighted_sum = 0.0L;
    long double plain_sum = 0.0L;
    long double weight = 0.0L;
    std::size_t count = 0;
    bool partial = false;

    explicit Accumulator(const BlockResult& b)
        : offset(b.offset), end(b.offset + b.length), min(b.entropy), max(b.entropy)
    {
        add_stats(b);
    }

    void add_stats(const BlockResult& b)
    {
        weighted_sum += static_cast<long double>(b.entropy) * static_cast<long double>(b.length);
        plain_sum += static_cast<long double>(b.entropy);
        weight += static_cast<long double>(b.length);
        ++count;
        partial = partial || b.partial;
    }

    void add(const BlockResult& b)
    {
        end = std::max(end, b.offset + b.length);
        min = std::min(min, b.entropy);
        max = std::max(max, b.entropy);
        add_stats(b);
    }

    Region finish() const
    {
        long double m = weight > 0.0L ? weighted_sum / weight
                                      : plain_sum / static_cast<long double>(count);
        double mean = static_cast<double>(m);
        mean = std::min(std::max(mean, min), max);   // guard against rounding outside [min, max]
        // "+ 0.0" turns -0.0 into +0.0.
        return Region{offset, end > offset ? end - offset : 0, min + 0.0, mean + 0.0, max + 0.0, partial,
                      DataClass::Unknown};
    }
};

} // namespace

std::vector<Region> summarise(const std::vector<BlockResult>& blocks, double tolerance)
{
    if (!std::isfinite(tolerance) || tolerance < 0.0) {
        throw std::invalid_argument("summarise: tolerance must be finite and >= 0");
    }
    std::vector<Region> regions;
    if (blocks.empty()) return regions;

    Accumulator cur(blocks.front());
    for (std::size_t i = 1; i < blocks.size(); ++i) {
        if (std::fabs(blocks[i].entropy - blocks[i - 1].entropy) < tolerance) {
            cur.add(blocks[i]);
        } else {
            regions.push_back(cur.finish());
            cur = Accumulator(blocks[i]);
        }
    }
    regions.push_back(cur.finish());
    return regions;
}

void classify_regions(std::vector<Region>& regions, const uint8_t* data, std::size_t size)
{
    if (data == nullptr && size > 0) {
        throw std::invalid_argument("classify_regions: null data with non-zero size");
    }
    for (Region& r : regions) {
        r.data_class = DataClass::Unknown;
        if (r.offset >= size || r.length < kMinRegionClassBytes) continue;
        const uint64_t len = std::min<uint64_t>(r.length, size - r.offset);
        StatisticsAccumulator acc;
        acc.update(data + r.offset, static_cast<std::size_t>(len));
        r.data_class = classify_region(acc.finish());
    }
}

} // namespace entropy

#pragma once

#include <cstdint>
#include <vector>

#include <entropy/block_entropy.h>
#include <entropy/classifier.h>

namespace entropy {

/// @brief A run of adjacent blocks of similar entropy.
///
/// `data_class` (added by 04.4) is the last member, so existing 6-value aggregate initialisation keeps
/// compiling. summarise() leaves it `Unknown`; fill it with classify_regions().
struct Region {
    uint64_t offset;   ///< offset of the first merged block
    uint64_t length;   ///< covered range: first block's offset to the end of the furthest block end
                       ///< (overlaps are not double counted; gaps between blocks are included)
    double min;        ///< lowest block entropy in the region (never -0.0)
    double mean;       ///< block-length-weighted mean entropy, clamped to [min, max] (never -0.0)
    double max;        ///< highest block entropy in the region (never -0.0)
    bool partial;      ///< true if the region contains a partial (truncated tail) block
    DataClass data_class = DataClass::Unknown; ///< class of the region's bytes (see classify_regions)
};

/// @brief Default merge tolerance in bits/byte.
constexpr double kDefaultRegionTolerance = 0.25;

/// @brief Merge adjacent blocks of similar entropy into regions.
///
/// Block `i` joins the current region iff `|entropy[i] - entropy[i-1]| < tolerance` (strict;
/// compared with the previous *block*, not the region mean or start). Consequently a slow
/// ramp can chain into one region whose min..max span exceeds the tolerance (chaining drift).
/// A partial block follows the same rule and flags its region `partial`. Input order is kept;
/// blocks are expected in ascending offset order. Empty input gives empty output.
/// A NaN block entropy never merges.
/// @param blocks per-block results (not modified)
/// @param tolerance bits/byte; must be finite and >= 0 (0 merges only identical entropies)
/// @throws std::invalid_argument if @p tolerance is negative, NaN or infinite
std::vector<Region> summarise(const std::vector<BlockResult>& blocks,
                              double tolerance = kDefaultRegionTolerance);

/// @brief Fill Region::data_class from the bytes the regions were computed from.
///
/// Each region's covered range [offset, offset+length) is clamped to the buffer and fed through a
/// StatisticsAccumulator; regions shorter than kMinRegionClassBytes (4 KiB) or starting beyond the buffer
/// get `Unknown`. Runs classify_region() (no magic, default options). Statistics are recomputed from the
/// bytes rather than from an aggregated histogram because the serial-correlation test needs byte order.
/// Streaming callers can build a Statistics themselves and call classify_region().
/// @param data the same buffer (or file contents) the blocks were taken from; may be null iff size == 0
/// @throws std::invalid_argument if data is null with size > 0
void classify_regions(std::vector<Region>& regions, const uint8_t* data, std::size_t size);

} // namespace entropy

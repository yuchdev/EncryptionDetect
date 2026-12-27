#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace entropy {

/// Generate `sequence_size` bytes uniformly distributed over 0..255 (seeded from std::random_device).
std::vector<uint8_t> generate_uniform_distribution(std::size_t sequence_size);

/// Generate `sequence_size` bytes from a normal distribution.
/// `mean` and `std_dev` are expressed in byte units (0..255); each sample is
/// rounded and clamped to 0..255. Deterministic (default-seeded engine).
std::vector<uint8_t> generate_normal_distribution(std::size_t sequence_size, double mean, double std_dev);

} // namespace entropy

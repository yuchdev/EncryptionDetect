// Story 02.3 checker_not_marked_deprecated: build-only TU, compiled with
// -Werror=deprecated-declarations (/we4996 on MSVC). It uses only the non-deprecated
// surface of ShannonEncryptionChecker, so it must compile: the class stays the stable facade.
// On failure first check for a [[deprecated]] on the class or on a method used below.
#include <entropy/shannon_entropy.h>

#include <cstddef>
#include <cstdint>
#include <string>

double entropy_test_checker_not_deprecated(const std::uint8_t* data, std::size_t size)
{
    entropy::ShannonEncryptionChecker checker;
    const double e = checker.get_sequence_entropy(data, size) + checker.get_file_entropy(std::string{});
    const auto verdict = checker.information_entropy_estimation(e, size);
    // 04.1: the threshold policy switch and accessors are not deprecated (only the LegacyThreshold value is)
    const entropy::ShannonEncryptionChecker principled(entropy::ThresholdPolicy::MillerMadow);
    return e + principled.randomness_threshold(size) + principled.safety_factor() +
           static_cast<double>(principled.threshold_policy() == entropy::ThresholdPolicy::MillerMadow) +
           static_cast<double>(checker.min_compressed_size(e, size)) +
           static_cast<double>(checker.get_information_description(verdict).size());
}

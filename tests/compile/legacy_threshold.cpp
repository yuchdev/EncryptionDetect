// Story 04.1 legacy_threshold_marked_for_removal: ThresholdPolicy::LegacyThreshold is [[deprecated]].
// Control build silences the warning and must compile; the probe build
// (ENTROPY_TRY_LEGACY_THRESHOLD, deprecation as error) must NOT compile.
// On failure first check the [[deprecated]] on the LegacyThreshold enumerator in
// entropy/include/entropy/shannon_entropy.h.
#include <entropy/shannon_entropy.h>

#if !defined(ENTROPY_TRY_LEGACY_THRESHOLD)
#define ENTROPY_CONTROL_BUILD
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#else
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif
#endif

double entropy_test_legacy_threshold_probe()
{
    const entropy::ShannonEncryptionChecker legacy(entropy::ThresholdPolicy::LegacyThreshold);
    return legacy.randomness_threshold(1024);
}

#if defined(ENTROPY_CONTROL_BUILD)
#if defined(_MSC_VER)
#pragma warning(pop)
#else
#pragma GCC diagnostic pop
#endif
#endif

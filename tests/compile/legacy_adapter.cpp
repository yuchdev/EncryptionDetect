// Story 04.4 legacy_adapter_is_deprecated_attribute: entropy::to_legacy_estimation is [[deprecated]].
// Control build silences the warning and must compile; the probe build (ENTROPY_TRY_LEGACY_ADAPTER,
// deprecation as error) must NOT compile.
// On failure first check the [[deprecated]] on to_legacy_estimation in entropy/classifier.h.
#include <entropy/classifier.h>

#if !defined(ENTROPY_TRY_LEGACY_ADAPTER)
#define ENTROPY_CONTROL_BUILD
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#else
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif
#endif

int entropy_test_legacy_adapter_probe(const entropy::Statistics& s)
{
    const entropy::Verdict v = entropy::classify(s);
    const int plain = static_cast<int>(v.data_class) + static_cast<int>(entropy::classify_region(s));
    return plain + static_cast<int>(entropy::to_legacy_estimation(v));
}

#if defined(ENTROPY_CONTROL_BUILD)
#if defined(_MSC_VER)
#pragma warning(pop)
#else
#pragma GCC diagnostic pop
#endif
#endif

// 02.2: ShannonEncryptionChecker::interrupt() and set_callback() are [[deprecated]].
// The control target calls both with the warning silenced locally and must compile.
// Each probe target defines one ENTROPY_TRY_DEPRECATED_* macro, calls only that function
// without silencing, and (built with the deprecation warning as an error) must NOT compile.
#include <entropy/shannon_entropy.h>

#include <cstdint>

namespace {
void noop_callback(std::uintmax_t) {}
}

#if !defined(ENTROPY_TRY_DEPRECATED_INTERRUPT) && !defined(ENTROPY_TRY_DEPRECATED_SET_CALLBACK)
#define ENTROPY_CONTROL_BUILD
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#else
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif
#endif

void entropy_test_deprecated_probe()
{
    entropy::ShannonEncryptionChecker checker;
#if defined(ENTROPY_CONTROL_BUILD) || defined(ENTROPY_TRY_DEPRECATED_SET_CALLBACK)
    checker.set_callback(&noop_callback);
#endif
#if defined(ENTROPY_CONTROL_BUILD) || defined(ENTROPY_TRY_DEPRECATED_INTERRUPT)
    entropy::ShannonEncryptionChecker::interrupt();
#endif
}

#if defined(ENTROPY_CONTROL_BUILD)
#if defined(_MSC_VER)
#pragma warning(pop)
#else
#pragma GCC diagnostic pop
#endif
#endif

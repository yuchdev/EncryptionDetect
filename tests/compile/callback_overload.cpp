// 01.3: the callback overload of shannon_entropy was removed.
// Control target compiles the 2-arg call; the "fail" target defines
// ENTROPY_TRY_CALLBACK_OVERLOAD and must fail to compile (ctest WILL_FAIL).
#include <entropy/shannon_entropy.h>

#include <cstdint>
#include <vector>

struct EntropyTestCallback {
    void init(std::uintmax_t) {}
    void operator()(std::uintmax_t) {}
};

double entropy_test_overload_probe()
{
    std::vector<double> p(256, 1.0 / 256.0);
#ifdef ENTROPY_TRY_CALLBACK_OVERLOAD
    EntropyTestCallback cb;
    return entropy::shannon_entropy(p.begin(), p.end(), cb);
#else
    return entropy::shannon_entropy(p.begin(), p.end());
#endif
}

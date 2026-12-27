// Counting replacement of the global allocation functions (behaves like malloc/free), used by
// statistics_accumulator_state_is_o1 (story 04.2). Kept in its own TU: replacing operator new in a
// TU that also inlines std::allocator trips -Wmismatched-new-delete under -Werror.
#include <atomic>
#include <cstdlib>
#include <new>

namespace {
std::atomic<unsigned long long> g_new_calls{0};

void* counted_alloc(std::size_t n)
{
    g_new_calls.fetch_add(1, std::memory_order_relaxed);
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
} // namespace

unsigned long long entropy_test_new_calls() { return g_new_calls.load(std::memory_order_relaxed); }

void* operator new(std::size_t n) { return counted_alloc(n); }
void* operator new[](std::size_t n) { return counted_alloc(n); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

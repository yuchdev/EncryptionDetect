#include <boost/test/unit_test.hpp>

/// Deliberately failing test. Registered in CMake with WILL_FAIL TRUE to prove
/// that ctest detects a failed BOOST_CHECK (see tests/CMakeLists.txt).
BOOST_AUTO_TEST_CASE(deliberate_failure_sentinel)
{
    BOOST_CHECK_MESSAGE(1 == 2, "deliberate failure: this assertion must be detected by ctest");
}

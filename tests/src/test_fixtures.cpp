#include <boost/test/unit_test.hpp>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr std::uintmax_t kMaxFixtureSize = 64 * 1024;

std::vector<fs::path> fixture_files()
{
    std::vector<fs::path> files;
    for (const auto& e : fs::directory_iterator(ENTROPY_FIXTURES_DIR)) {
        if (e.is_regular_file()) files.push_back(e.path());
    }
    return files;
}

std::vector<char> read_all(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

} // namespace

BOOST_AUTO_TEST_CASE(fixtures_present_and_small)
{
    const auto files = fixture_files();
    BOOST_REQUIRE_MESSAGE(!files.empty(), "no fixtures found in " << ENTROPY_FIXTURES_DIR);
    for (const auto& f : files) {
        BOOST_CHECK_MESSAGE(fs::exists(f), f << " missing");
        BOOST_CHECK_MESSAGE(fs::file_size(f) < kMaxFixtureSize, f << " is not under 64 KiB");
    }
}

BOOST_AUTO_TEST_CASE(fixtures_are_deterministic)
{
    for (const auto& f : fixture_files()) {
        const auto first = read_all(f);
        const auto second = read_all(f);
        BOOST_CHECK_MESSAGE(first == second, f << " yields different bytes on two reads");
    }
}

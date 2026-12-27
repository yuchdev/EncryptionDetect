#include <entropy_calculator/batch_fs.h>

#include <boost/filesystem.hpp>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <limits>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <sys/types.h>
#endif
#if defined(__linux__)
#include <sys/vfs.h>
#endif

namespace entropy {
namespace {

namespace bfs = boost::filesystem;

/// procfs / sysfs / debugfs / tracefs files report `S_IFREG` with size 0 but are not ordinary files.
bool is_pseudo_file_system(const std::string& path)
{
#if defined(__linux__)
    struct statfs s;
    if (::statfs(path.c_str(), &s) != 0) return false;
    const auto magic = static_cast<unsigned long>(s.f_type);
    return magic == 0x9fa0UL        // PROC_SUPER_MAGIC
           || magic == 0x62656572UL // SYSFS_MAGIC
           || magic == 0x64626720UL // DEBUGFS_MAGIC
           || magic == 0x74726163UL; // TRACEFS_MAGIC
#else
    (void)path;
    return false;
#endif
}

class BoostFileSystem final : public FileSystem {
public:
    FileKind kind(const std::string& path, bool follow, std::string& error) const override
    {
        boost::system::error_code ec;
        const bfs::file_status st = follow ? bfs::status(bfs::path(path), ec) : bfs::symlink_status(bfs::path(path), ec);
        error.clear();
        switch (st.type()) {
        case bfs::regular_file:
            return is_pseudo_file_system(path) ? FileKind::Special : FileKind::Regular;
        case bfs::directory_file: return FileKind::Directory;
        case bfs::symlink_file: return FileKind::Symlink;
        case bfs::file_not_found:
            error = ec ? ec.message() : std::string("No such file or directory");
            return FileKind::Missing;
        case bfs::status_error:
            error = ec ? ec.message() : std::string("cannot examine file");
            return FileKind::Error;
        default: return FileKind::Special;
        }
    }

    bool list_directory(const std::string& path, std::vector<std::string>& names, std::string& error) const override
    {
        names.clear();
        error.clear();
        boost::system::error_code ec;
        bfs::directory_iterator it(bfs::path(path), ec);
        if (ec) {
            error = ec.message();
            return false;
        }
        const bfs::directory_iterator end;
        while (it != end) {
            names.push_back(it->path().filename().string());
            it.increment(ec);
            if (ec) {
                error = ec.message();
                return false;
            }
        }
        return true;
    }

    std::optional<std::uint64_t> file_size(const std::string& path, std::string& error) const override
    {
        error.clear();
        boost::system::error_code ec;
        const std::uintmax_t size = bfs::file_size(bfs::path(path), ec);
        if (ec || size == static_cast<std::uintmax_t>(-1)) {
            error = ec ? ec.message() : std::string("cannot determine file size");
            return std::nullopt;
        }
        return static_cast<std::uint64_t>(size);
    }

    std::string identity(const std::string& path, std::string& error) const override
    {
        error.clear();
#if !defined(_WIN32)
        struct stat st;
        if (::stat(path.c_str(), &st) != 0) {
            error = std::strerror(errno);
            return std::string();
        }
        return std::to_string(static_cast<unsigned long long>(st.st_dev)) + ":" +
               std::to_string(static_cast<unsigned long long>(st.st_ino));
#else
        boost::system::error_code ec;
        const bfs::path canonical = bfs::canonical(bfs::path(path), ec);
        if (ec) {
            error = ec.message();
            return std::string();
        }
        return canonical.generic_string();
#endif
    }

    std::string open_error(const std::string& path) const override
    {
        errno = 0;
        std::FILE* f = std::fopen(path.c_str(), "rb");
        if (f == nullptr) return errno != 0 ? std::strerror(errno) : "cannot open file";
        std::fclose(f);
        return "read error";
    }
};

} // namespace

std::unique_ptr<FileSystem> make_boost_file_system()
{
    return std::make_unique<BoostFileSystem>();
}

} // namespace entropy

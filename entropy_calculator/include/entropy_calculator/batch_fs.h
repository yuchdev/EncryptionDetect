#pragma once
/// @file batch_fs.h
/// @brief Thin file-system seam for the batch walker (story 05.1). The walker and the tests only see
///        this interface, so replacing Boost.Filesystem by `std::filesystem` (story 06.3) means
///        re-implementing `make_boost_file_system()` in `src/batch_fs.cpp` and nothing else. Tests inject
///        fakes (shuffled listings, vanishing files, Windows-style identities).
///
/// Errors are reported as OS message text in an out-parameter (empty on success); no Boost or
/// `std::filesystem` type appears in this header.

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace entropy {

/// What a path is, as seen by the walker.
enum class FileKind {
    Regular,   ///< ordinary file (pseudo files such as `/proc/*` are reported as `Special`)
    Directory,
    Symlink,   ///< only returned when the link itself was asked for (`follow == false`)
    Special,   ///< FIFO, socket, block/character device, procfs/sysfs file: never opened
    Missing,   ///< does not exist (or a dangling link when following)
    Error      ///< exists or may exist but cannot be examined (e.g. permission denied)
};

/// Abstract file-system operations used by the batch walker. Implementations need not be thread-safe.
class FileSystem {
public:
    virtual ~FileSystem() = default;

    /// Kind of `path`; with `follow == false` a symbolic link is `Symlink`, otherwise it is resolved.
    /// `error` receives the OS message for `Missing` and `Error`.
    virtual FileKind kind(const std::string& path, bool follow, std::string& error) const = 0;

    /// Names (not paths) of the entries of directory `path`, in unspecified order, without `.`/`..`.
    /// Returns false and fills `error` when the directory cannot be listed.
    virtual bool list_directory(const std::string& path, std::vector<std::string>& names, std::string& error) const = 0;

    /// Size in bytes of the regular file `path` (links are resolved); `nullopt` + `error` on failure.
    virtual std::optional<std::uint64_t> file_size(const std::string& path, std::string& error) const = 0;

    /// Identity of the object `path` resolves to, used for loop/duplicate detection: `"<dev>:<inode>"` on
    /// POSIX, the canonical path where inodes are unavailable (Windows). Empty string + `error` on failure.
    virtual std::string identity(const std::string& path, std::string& error) const = 0;

    /// OS message explaining why opening `path` for reading failed (e.g. `Permission denied`).
    virtual std::string open_error(const std::string& path) const = 0;
};

/// The production implementation (Boost.Filesystem + POSIX `stat`). Stateless.
std::unique_ptr<FileSystem> make_boost_file_system();

} // namespace entropy

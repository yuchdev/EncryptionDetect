#pragma once
/// @file batch_walker.h
/// @brief Directory walker and item classifier of batch scanning (story 05.1). Produces a list of
///        `WorkItem`s - it never reads file content. Header-only; all file-system access goes through the
///        `FileSystem` seam (`batch_fs.h`).
///
/// Rules (rulings A6-A9):
///  - items are returned in byte-wise sorted *relative path* order, independent of the order in which the
///    directory iterator lists entries (names are sorted before descending, the result is sorted again);
///  - without `recursive` only the direct children of the root are considered (sub-directories are not
///    entered and produce no row);
///  - `exclude` is applied first, to files and directories (a matching directory is pruned, not entered);
///    then `include` (files only; directories are always entered); exclude beats include;
///  - symbolic links are not followed by default and produce a `Skipped` row; with `follow_symlinks` a link
///    is resolved (dangling -> `Error` row) and directories are tracked in a visited set keyed by
///    `FileSystem::identity()` so loops terminate and a directory reached twice is walked once (the
///    first path in sorted order is kept, the others are `Skipped`);
///  - FIFOs, sockets, devices and procfs/sysfs files are never opened: `Skipped` (`not-regular-file`);
///  - a regular file larger than `max_size` is `Skipped` (`exceeds-max-size`) with its real size;
///  - an unreadable directory is one `Error` row naming the directory; the walk continues.

#include <entropy_calculator/batch_fs.h>
#include <entropy_calculator/batch_row.h>
#include <entropy_calculator/glob.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace entropy {

/// What the scan stage must do with an item.
struct WorkItem {
    /// `Stdin` (05.4): read standard input through `BatchScanConfig::stdin_scan`; `path` is the row label `-`.
    enum class Action { Scan, Skip, Fail, Stdin };
    std::string path;                       ///< path to open and to show
    std::string relative_path;              ///< relative to the walk root ('/' separated); equals `path` for explicit items
    Action action = Action::Scan;
    std::string reason;                     ///< `row_reason::*` for `Skip`/`Fail`
    std::string message;                    ///< human message for `Fail`
    std::optional<std::uint64_t> size;      ///< size when known
};

/// Walk configuration (the compiled form of `-R`, `--include`, `--exclude`, `--max-size`, `--follow-symlinks`).
struct WalkOptions {
    bool recursive = false;
    GlobSet include;                        ///< empty = every file
    GlobSet exclude;
    std::optional<std::uint64_t> max_size;  ///< inclusive limit in bytes
    bool follow_symlinks = false;
};

/// Receives one-line diagnostics (symlink loops); the CLI writes them to stderr.
using WalkWarning = std::function<void(const std::string&)>;

namespace batch_detail {

inline std::string join_path(const std::string& dir, const std::string& name)
{
    if (dir.empty() || dir.back() == '/') return dir + name;
    return dir + "/" + name;
}

inline WorkItem fail_item(std::string path, std::string rel, const char* reason, const std::string& what,
                          const std::string& detail)
{
    WorkItem w;
    w.message = what + ": " + path + (detail.empty() ? std::string() : " (" + detail + ")");
    w.path = std::move(path);
    w.relative_path = std::move(rel);
    w.action = WorkItem::Action::Fail;
    w.reason = reason;
    return w;
}

inline WorkItem skip_item(std::string path, std::string rel, const char* reason,
                          std::optional<std::uint64_t> size = std::nullopt)
{
    WorkItem w;
    w.path = std::move(path);
    w.relative_path = std::move(rel);
    w.action = WorkItem::Action::Skip;
    w.reason = reason;
    w.size = size;
    return w;
}

/// Item for a path already known to resolve to a regular file: size check against `--max-size`.
inline WorkItem regular_file_item(const std::string& path, const std::string& rel, const WalkOptions& opt,
                                  const FileSystem& fs)
{
    std::string err;
    const std::optional<std::uint64_t> size = fs.file_size(path, err);
    if (!size) return fail_item(path, rel, row_reason::kUnreadable, "cannot read file", err);
    if (opt.max_size && *size > *opt.max_size) return skip_item(path, rel, row_reason::kExceedsMaxSize, size);
    WorkItem w;
    w.path = path;
    w.relative_path = rel;
    w.action = WorkItem::Action::Scan;
    w.size = size;
    return w;
}

class Walker {
public:
    Walker(const WalkOptions& opt, const FileSystem& fs, const WalkWarning& warn) : opt_(opt), fs_(fs), warn_(warn) {}

    std::vector<WorkItem> run(const std::string& root)
    {
        if (opt_.follow_symlinks) {
            std::string err;
            const std::string id = fs_.identity(root, err);
            if (!id.empty()) {
                visited_.insert(id);
                ancestors_.insert(id);
            }
        }
        visit(root, std::string());
        // Relative paths are unique within one walk, so a plain sort is deterministic (and avoids
        // stable_sort's nothrow temporary buffer).
        std::sort(items_.begin(), items_.end(),
                  [](const WorkItem& a, const WorkItem& b) { return a.relative_path < b.relative_path; });
        return std::move(items_);
    }

private:
    void visit(const std::string& dir, const std::string& rel_prefix)
    {
        std::vector<std::string> names;
        std::string err;
        if (!fs_.list_directory(dir, names, err)) {
            items_.push_back(fail_item(dir, rel_prefix.empty() ? std::string(".") : rel_prefix, row_reason::kUnreadable,
                                       "cannot read directory", err));
            return;
        }
        std::sort(names.begin(), names.end());
        for (const std::string& name : names) {
            const std::string path = join_path(dir, name);
            const std::string rel = rel_prefix.empty() ? name : rel_prefix + "/" + name;
            if (!opt_.exclude.empty() && opt_.exclude.matches(name, rel)) continue; // also prunes directories
            const bool included = opt_.include.empty() || opt_.include.matches(name, rel);

            FileKind k = fs_.kind(path, false, err);
            if (k == FileKind::Symlink) {
                if (!opt_.follow_symlinks) {
                    if (included) items_.push_back(skip_item(path, rel, row_reason::kSymlinkNotFollowed));
                    continue;
                }
                k = fs_.kind(path, true, err);
                if (k == FileKind::Missing || k == FileKind::Error) {
                    if (included) items_.push_back(fail_item(path, rel, row_reason::kDanglingSymlink, "cannot read file", err));
                    continue;
                }
            }
            switch (k) {
            case FileKind::Directory: enter(path, rel); break;
            case FileKind::Regular:
                if (included) items_.push_back(regular_file_item(path, rel, opt_, fs_));
                break;
            case FileKind::Special:
                if (included) items_.push_back(skip_item(path, rel, row_reason::kNotRegularFile));
                break;
            case FileKind::Missing: // vanished between listing and inspection
                if (included) items_.push_back(fail_item(path, rel, row_reason::kNotFound, "cannot read file", err));
                break;
            case FileKind::Error:
                if (included) items_.push_back(fail_item(path, rel, row_reason::kUnreadable, "cannot read file", err));
                break;
            case FileKind::Symlink: break; // unreachable: resolved above
            }
        }
    }

    void enter(const std::string& path, const std::string& rel)
    {
        if (!opt_.recursive) return;
        std::string id;
        if (opt_.follow_symlinks) {
            std::string err;
            id = fs_.identity(path, err);
            if (!id.empty()) {
                if (ancestors_.count(id) != 0) {
                    if (warn_) warn_("symlink loop: " + path + " leads back to an ancestor directory; not followed");
                    items_.push_back(skip_item(path, rel, row_reason::kSymlinkLoop));
                    return;
                }
                if (visited_.count(id) != 0) {
                    items_.push_back(skip_item(path, rel, row_reason::kAlreadyVisited));
                    return;
                }
                visited_.insert(id);
                ancestors_.insert(id);
            }
        }
        visit(path, rel);
        if (!id.empty()) ancestors_.erase(id);
    }

    const WalkOptions& opt_;
    const FileSystem& fs_;
    const WalkWarning& warn_;
    std::set<std::string> visited_, ancestors_;
    std::vector<WorkItem> items_;
};

} // namespace batch_detail

/// Walk directory `root` (see the file comment for the rules). Never throws for file-system problems;
/// they become `Fail` items. `warn` may be empty.
inline std::vector<WorkItem> walk_directory(const std::string& root, const WalkOptions& options, const FileSystem& fs,
                                            const WalkWarning& warn = WalkWarning())
{
    batch_detail::Walker w(options, fs, warn);
    return w.run(root);
}

/// Classify one explicit path (the `-f` file or a `--files-from` line): symbolic links are resolved
/// (the user named the path), a directory is a `Fail` (`is-a-directory`), special files are `Skip`,
/// `--max-size` applies. `--include/--exclude` do not apply to explicit items.
inline WorkItem classify_explicit_path(const std::string& path, const WalkOptions& options, const FileSystem& fs)
{
    std::string err;
    switch (fs.kind(path, true, err)) {
    case FileKind::Regular: return batch_detail::regular_file_item(path, path, options, fs);
    case FileKind::Directory:
        return batch_detail::fail_item(path, path, row_reason::kIsDirectory, "cannot read file", "Is a directory");
    case FileKind::Special: return batch_detail::skip_item(path, path, row_reason::kNotRegularFile);
    case FileKind::Missing: return batch_detail::fail_item(path, path, row_reason::kNotFound, "cannot read file", err);
    case FileKind::Error:
    case FileKind::Symlink: break;
    }
    return batch_detail::fail_item(path, path, row_reason::kUnreadable, "cannot read file", err);
}

/// Row label of standard input (`-` on the command line); a file literally named `-` is written `./-`.
inline constexpr const char* kStdinLabel = "-";

/// The work item of the `-` argument (05.4): scanned by `BatchScanConfig::stdin_scan`, never by path.
inline WorkItem stdin_item()
{
    WorkItem w;
    w.path = kStdinLabel;
    w.relative_path = kStdinLabel;
    w.action = WorkItem::Action::Stdin;
    return w;
}

} // namespace entropy

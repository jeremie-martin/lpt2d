#include "staged_file.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;

std::optional<FileStamp> file_stamp(const fs::path& file) {
    struct stat info;
    if (stat(file.c_str(), &info) != 0 || !S_ISREG(info.st_mode)) return {};
    return FileStamp{info.st_dev, info.st_ino, info.st_size, info.st_ctim.tv_sec, info.st_ctim.tv_nsec};
}

FileVersion version_of(const fs::path& file) {
    std::string stem = file.stem().string();
    const size_t pos = stem.rfind("_v");
    if (pos != std::string::npos && pos > 0) {
        uint64_t number;
        const char* end = stem.data() + stem.size();
        const auto [next, ec] = std::from_chars(stem.data() + pos + 2, end, number);
        if (next == end && ec == std::errc{}) return {stem.substr(0, pos), number};
    }
    return {stem};
}

namespace {

// Publish in one step without replacing a file that appeared after the dialog.
// A no-replace rename also works on filesystems that do not support hard links.
std::error_code publish_new(const fs::path& staged, const fs::path& target) {
#ifdef RENAME_NOREPLACE
    if (renameat2(AT_FDCWD, staged.c_str(), AT_FDCWD, target.c_str(), RENAME_NOREPLACE) == 0) return {};
    if (errno != ENOSYS && errno != EINVAL && errno != EOPNOTSUPP) return {errno, std::generic_category()};
#endif
    std::error_code ec;
    fs::create_hard_link(staged, target, ec);
    return ec;
}

// The listing gives us a starting number. A sibling can still appear before
// we publish the file, so claim its name with an operation that cannot replace.
std::error_code publish_version(const fs::path& folder, const fs::path& staged, fs::path& target) {
    std::error_code ec;
    FileVersion last = version_of(target);
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().extension() != ".json") continue;
        const FileVersion other = version_of(it->path());
        if (other.stem == last.stem) last.number = std::max(last.number, other.number);
    }
    if (ec) return ec;
    do {
        if (++last.number == 0) return std::make_error_code(std::errc::value_too_large);
        target.replace_filename(std::format("{}_v{:03}.json", last.stem, last.number));
        ec = publish_new(staged, target);
    } while (ec == std::errc::file_exists);
    return ec;
}

std::error_code replace_file(const fs::path& staged, const fs::path& target, const FileStamp& original) {
    std::error_code ec;
    const auto status = fs::symlink_status(target, ec);
    if (ec) return ec;
    if (!fs::is_regular_file(status)) return std::make_error_code(std::errc::invalid_argument);
    if (access(target.c_str(), W_OK) != 0) return {errno, std::generic_category()};
    fs::permissions(staged, status.permissions(), ec);
    if (ec) return ec;
    if (file_stamp(target) != original) throw std::runtime_error("Destination changed while writing " + target.string());
    fs::rename(staged, target, ec);
    return ec;
}

} // namespace

StagedFile::StagedFile(const std::string& path, const Saving& how) : mode_(how.mode), original_(how.over), target_(path) {
    if (path.empty() || path.find('\0') != std::string::npos) throw std::invalid_argument("Invalid output path");
    if (mode_ == SaveMode::Replace) {
        if (fs::is_symlink(target_)) target_ = fs::canonical(target_);
        if (!original_) original_ = file_stamp(target_);
        if (!original_) {
            if (fs::exists(target_)) throw std::runtime_error("Not a regular file: " + path);
            mode_ = SaveMode::Create;
        }
    }
    const fs::path dir = target_.has_parent_path() ? target_.parent_path() : ".";
    std::string pattern = (dir / ".lpt2d-XXXXXX").string();
    if (!mkdtemp(pattern.data())) throw std::system_error(errno, std::generic_category(), path);
    // Keep the requested extension so external encoders choose the same format.
    file_ = fs::path(pattern) / ("output" + fs::path(path).extension().string());
}

StagedFile::~StagedFile() {
    std::error_code ignored;
    fs::remove(file_, ignored);
    fs::remove(file_.parent_path(), ignored);
}

std::string StagedFile::publish() {
    std::error_code ec;
    switch (mode_) {
    case SaveMode::Create: ec = publish_new(file_, target_); break;
    case SaveMode::Replace: ec = replace_file(file_, target_, *original_); break;
    case SaveMode::Version: ec = publish_version(file_.parent_path().parent_path(), file_, target_); break;
    }
    if (ec) throw std::system_error(ec, target_.string());
    return target_.string();
}

bool write_file(const std::string& path, const std::function<void(std::ostream&)>& write,
                std::string* error, const Saving& how, std::string* published) {
    if (error) error->clear();
    try {
        StagedFile staged(path, how);
        std::ofstream out(staged.path(), std::ios::binary);
        if (!out) throw std::runtime_error("Cannot open " + path);
        write(out);
        out.close();
        if (!out) throw std::runtime_error("Cannot write " + path);
        std::string name = staged.publish();
        if (published) *published = std::move(name);
        return true;
    } catch (const std::exception& e) {
        if (error) *error = e.what();
        else std::cerr << e.what() << "\n";
        return false;
    }
}

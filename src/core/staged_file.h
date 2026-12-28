#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <iosfwd>
#include <optional>
#include <string>

// A replacement can preserve both the name and modification time. Check the
// identity and change time before reusing a thumbnail or a user's confirmation.
struct FileStamp {
    uintmax_t device, inode;
    int64_t size, seconds, nanoseconds;
    bool operator==(const FileStamp&) const = default;
};
std::optional<FileStamp> file_stamp(const std::filesystem::path& file);

// The browser and the writer must agree on which files belong to a shot.
struct FileVersion {
    std::string stem;
    uint64_t number = 0;
};
FileVersion version_of(const std::filesystem::path& file);

// Create never replaces a file, even one that appears during a render.
// Replace checks that the destination still matches the one at staging time.
// Version claims the next available _vNNN.json in the same way.
enum class SaveMode { Create, Replace, Version };

// A private file beside the destination, also for encoders that need a path.
// Only publish after the writer has closed successfully. Otherwise the staged
// file goes away with this object and the destination stays as it was.
class StagedFile {
public:
    explicit StagedFile(const std::string& path, SaveMode mode = SaveMode::Replace);
    ~StagedFile();
    StagedFile(const StagedFile&) = delete;
    StagedFile& operator=(const StagedFile&) = delete;

    std::string path() const { return file_.string(); }
    std::string publish();

private:
    SaveMode mode_;
    std::optional<FileStamp> original_;
    std::filesystem::path target_, file_;
};

// Write and close the stream before publication. On failure return false and
// report why. On success 'published' receives the actual name of a version.
bool write_file(const std::string& path, const std::function<void(std::ostream&)>& write,
                std::string* error = nullptr, SaveMode mode = SaveMode::Replace, std::string* published = nullptr);

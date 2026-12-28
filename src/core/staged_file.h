#pragma once

#include <filesystem>
#include <functional>
#include <iosfwd>
#include <string>

// Create never replaces a file, even one that appears during a render.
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
    std::filesystem::path target_, file_;
};

// Write and close the stream before publication. On failure return false and
// report why. On success 'published' receives the actual name of a version.
bool write_file(const std::string& path, const std::function<void(std::ostream&)>& write,
                std::string* error = nullptr, SaveMode mode = SaveMode::Replace, std::string* published = nullptr);

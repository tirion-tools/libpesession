// SPDX-License-Identifier: MIT
// Read-only memory-mapped file view. Backs the zip reader so miniz
// reads from mmap'd pages instead of through buffered file I/O.
#pragma once

#include <cstddef>
#include <string>

namespace pesession {

class FileView {
public:
    // Throws std::runtime_error on failure. Empty files map to
    // (nullptr, 0); mmap rejects length 0.
    explicit FileView(const std::string& path);
    ~FileView();

    FileView(const FileView&)            = delete;
    FileView& operator=(const FileView&) = delete;
    FileView(FileView&& other) noexcept;
    FileView& operator=(FileView&& other) noexcept;

    const void* data() const noexcept { return data_; }
    size_t      size() const noexcept { return size_; }
    bool        empty() const noexcept { return size_ == 0; }

private:
    void reset() noexcept;

    void*  data_ = nullptr;
    size_t size_ = 0;
#ifdef _WIN32
    // void* erases the HANDLE type so consumers don't drag in
    // windows.h transitively.
    void*  file_ = nullptr;
    void*  map_  = nullptr;
#else
    int    fd_ = -1;
#endif
};

}  // namespace pesession

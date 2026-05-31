// SPDX-License-Identifier: MIT
#include "file_view.h"

#include <stdexcept>
#include <string>

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#else
#  include <fcntl.h>
#  include <sys/mman.h>
#  include <sys/stat.h>
#  include <unistd.h>
#endif

namespace pesession {

#ifdef _WIN32

FileView::FileView(const std::string& path) {
    // Paths arrive UTF-8; route through CreateFileW so non-ASCII
    // filenames survive on Windows installs whose ANSI code page
    // isn't UTF-8.
    int wlen = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1,
                                   nullptr, 0);
    if (wlen <= 0) {
        throw std::runtime_error("FileView: bad UTF-8 path: " + path);
    }
    std::wstring wpath(static_cast<size_t>(wlen - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1,
                        wpath.data(), wlen);

    HANDLE f = CreateFileW(wpath.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        throw std::runtime_error("FileView: cannot open " + path);
    }
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(f, &sz)) {
        CloseHandle(f);
        throw std::runtime_error("FileView: cannot stat " + path);
    }
    if (sz.QuadPart == 0) {
        // CreateFileMapping rejects zero-byte files.
        file_ = f;
        return;
    }
    HANDLE m = CreateFileMappingW(f, nullptr, PAGE_READONLY,
                                  sz.HighPart, sz.LowPart, nullptr);
    if (!m) {
        CloseHandle(f);
        throw std::runtime_error("FileView: CreateFileMapping " + path);
    }
    void* p = MapViewOfFile(m, FILE_MAP_READ, 0, 0,
                            static_cast<SIZE_T>(sz.QuadPart));
    if (!p) {
        CloseHandle(m);
        CloseHandle(f);
        throw std::runtime_error("FileView: MapViewOfFile " + path);
    }
    file_ = f;
    map_  = m;
    data_ = p;
    size_ = static_cast<size_t>(sz.QuadPart);
}

FileView::~FileView() {
    reset();
}

void FileView::reset() noexcept {
    if (data_) UnmapViewOfFile(data_);
    if (map_)  CloseHandle(map_);
    if (file_) CloseHandle(file_);
    data_ = nullptr;
    map_  = nullptr;
    file_ = nullptr;
    size_ = 0;
}

FileView::FileView(FileView&& o) noexcept
    : data_(o.data_), size_(o.size_), file_(o.file_), map_(o.map_) {
    o.data_ = nullptr;
    o.map_  = nullptr;
    o.file_ = nullptr;
    o.size_ = 0;
}

FileView& FileView::operator=(FileView&& o) noexcept {
    if (this != &o) {
        reset();
        data_ = o.data_; size_ = o.size_;
        file_ = o.file_; map_  = o.map_;
        o.data_ = nullptr; o.map_ = nullptr;
        o.file_ = nullptr; o.size_ = 0;
    }
    return *this;
}

#else  // POSIX

FileView::FileView(const std::string& path) {
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        throw std::runtime_error("FileView: cannot open " + path);
    }
    struct stat st{};
    if (::fstat(fd, &st) != 0) {
        ::close(fd);
        throw std::runtime_error("FileView: cannot stat " + path);
    }
    if (st.st_size == 0) {
        // mmap rejects length 0.
        fd_ = fd;
        return;
    }
    void* p = ::mmap(nullptr, static_cast<size_t>(st.st_size),
                     PROT_READ, MAP_PRIVATE, fd, 0);
    if (p == MAP_FAILED) {
        ::close(fd);
        throw std::runtime_error("FileView: mmap " + path);
    }
    fd_   = fd;
    data_ = p;
    size_ = static_cast<size_t>(st.st_size);
}

FileView::~FileView() {
    reset();
}

void FileView::reset() noexcept {
    if (data_ && size_ > 0) ::munmap(data_, size_);
    if (fd_ >= 0) ::close(fd_);
    data_ = nullptr;
    size_ = 0;
    fd_   = -1;
}

FileView::FileView(FileView&& o) noexcept
    : data_(o.data_), size_(o.size_), fd_(o.fd_) {
    o.data_ = nullptr;
    o.size_ = 0;
    o.fd_   = -1;
}

FileView& FileView::operator=(FileView&& o) noexcept {
    if (this != &o) {
        reset();
        data_ = o.data_; size_ = o.size_; fd_ = o.fd_;
        o.data_ = nullptr; o.size_ = 0; o.fd_ = -1;
    }
    return *this;
}

#endif

}  // namespace pesession

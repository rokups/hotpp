// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

#pragma once

#include <filesystem>
#include <string>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace hot
{

// An exclusive lock on "<path>.lock" between processes and threads, for a read-merge-write of "path".
// The lock is on a second file, because an atomic write replaces "path".
// A lock file that cannot open gives no lock: the write in that directory fails too.
class FileLock
{
public:
    explicit FileLock(const std::string& path)
    {
#ifdef _WIN32
        file_ = CreateFileW(std::filesystem::path(path + ".lock").c_str(), GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        OVERLAPPED at{};
        if (file_ != INVALID_HANDLE_VALUE)
            LockFileEx(file_, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &at);
#else
        file_ = ::open((path + ".lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0666);
        while (file_ >= 0 && ::flock(file_, LOCK_EX) != 0 && errno == EINTR)
        {
        }
#endif
    }

    // The close releases the lock.
    ~FileLock()
    {
#ifdef _WIN32
        if (file_ != INVALID_HANDLE_VALUE)
            CloseHandle(file_);
#else
        if (file_ >= 0)
            ::close(file_);
#endif
    }

    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;

private:
#ifdef _WIN32
    HANDLE file_;
#else
    int file_;
#endif
};

} // namespace hot

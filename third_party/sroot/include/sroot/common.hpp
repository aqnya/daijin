// SPDX-License-Identifier: MIT
#pragma once

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

namespace sroot {

constexpr size_t kPathMax = 4096;
constexpr size_t kMaxSymlinks = 40;

class UniqueFd {
public:
    UniqueFd() = default;
    explicit UniqueFd(int fd) : fd_(fd) {}
    ~UniqueFd() { reset(); }

    UniqueFd(const UniqueFd&) = delete;
    UniqueFd& operator=(const UniqueFd&) = delete;

    UniqueFd(UniqueFd&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }
    UniqueFd& operator=(UniqueFd&& other) noexcept {
        if (this != &other) {
            reset(other.fd_);
            other.fd_ = -1;
        }
        return *this;
    }

    int get() const { return fd_; }
    explicit operator bool() const { return fd_ >= 0; }
    bool valid() const { return fd_ >= 0; }

    int release() {
        int fd = fd_;
        fd_ = -1;
        return fd;
    }

    void reset(int fd = -1) {
        if (fd_ >= 0 && fd_ != fd) {
            ::close(fd_);
        }
        fd_ = fd;
    }

private:
    int fd_ = -1;
};

struct ScopedUmask {
    mode_t old = 0;
    bool active = false;

    explicit ScopedUmask(mode_t value) : old(::umask(value)), active(true) {}
    ~ScopedUmask() {
        if (active) {
            ::umask(old);
        }
    }

    ScopedUmask(const ScopedUmask&) = delete;
    ScopedUmask& operator=(const ScopedUmask&) = delete;
};

std::string errno_message(int err);

// Reads a symlink into *out. Returns false and sets *err on failure.
bool readlink_path(const std::string& path, std::string* out, int* err);

// Splits a path into non-empty components. "." and ".." are preserved.
std::vector<std::string> split_components(std::string_view path);

// Splits an absolute host path into components. Non-absolute input yields an
// error. No lexical normalization is done beyond dropping empty components.
bool split_absolute_path(const std::string& path, std::vector<std::string>* out, int* err);

std::string join_host_path(const std::string& prefix, const std::vector<std::string>& suffix);

// Normalizes a guest path. The result always starts with '/'; ".." is clamped
// at the virtual root. Returns an empty string if path is not absolute.
std::string normalize_guest_path(std::string_view path);

bool path_has_prefix(const std::vector<std::string>& path,
                     const std::vector<std::string>& prefix);

bool host_path_under(const std::string& path, const std::string& prefix);

// realpath(3) wrapper. On failure returns an empty string and sets *err.
std::string canonical_host_path(const std::string& path, int* err);

std::string proc_path(pid_t tid, const std::string& suffix);

// Reads the "Umask:" field of /proc/<tid>/status. Returns false if unavailable.
bool read_tracee_umask(pid_t tid, mode_t* out);

bool read_file_prefix(const std::string& path, size_t max, std::string* out, int* err);

std::string dirname_of(const std::string& path);

}  // namespace sroot

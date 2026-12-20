// SPDX-License-Identifier: MIT
#include "sroot/common.hpp"

#include <fcntl.h>
#include <limits.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <algorithm>
#include <cstdlib>

namespace sroot {

std::string errno_message(int err) {
    return std::string(::strerror(err));
}

bool readlink_path(const std::string& path, std::string* out, int* err) {
    size_t size = 256;
    std::vector<char> buffer;
    for (int attempt = 0; attempt < 16; ++attempt) {
        buffer.resize(size);
        ssize_t n = ::readlink(path.c_str(), buffer.data(), buffer.size());
        if (n < 0) {
            if (err) *err = errno;
            return false;
        }
        if (static_cast<size_t>(n) < buffer.size()) {
            out->assign(buffer.data(), static_cast<size_t>(n));
            return true;
        }
        if (size >= (1u << 20)) {
            if (err) *err = ENAMETOOLONG;
            return false;
        }
        size *= 2;
    }
    if (err) *err = ENAMETOOLONG;
    return false;
}

std::vector<std::string> split_components(std::string_view path) {
    std::vector<std::string> parts;
    size_t i = 0;
    while (i < path.size()) {
        while (i < path.size() && path[i] == '/') ++i;
        size_t start = i;
        while (i < path.size() && path[i] != '/') ++i;
        if (i > start) {
            parts.emplace_back(path.substr(start, i - start));
        }
    }
    return parts;
}

bool split_absolute_path(const std::string& path, std::vector<std::string>* out, int* err) {
    if (path.empty() || path[0] != '/') {
        if (err) *err = EINVAL;
        return false;
    }
    *out = split_components(path);
    return true;
}

std::string join_host_path(const std::string& prefix, const std::vector<std::string>& suffix) {
    std::string result = prefix.empty() ? std::string("/") : prefix;
    for (const std::string& part : suffix) {
        if (result.empty() || result.back() != '/') result.push_back('/');
        result += part;
    }
    if (result.empty()) result = "/";
    return result;
}

std::string normalize_guest_path(std::string_view path) {
    if (path.empty() || path[0] != '/') return {};
    std::vector<std::string> stack;
    for (std::string part : split_components(path)) {
        if (part == ".") continue;
        if (part == "..") {
            if (!stack.empty()) stack.pop_back();
            continue;
        }
        stack.push_back(std::move(part));
    }
    std::string result = "/";
    for (size_t i = 0; i < stack.size(); ++i) {
        if (i) result.push_back('/');
        result += stack[i];
    }
    return result;
}

bool path_has_prefix(const std::vector<std::string>& path,
                     const std::vector<std::string>& prefix) {
    if (path.size() < prefix.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i) {
        if (path[i] != prefix[i]) return false;
    }
    return true;
}

bool host_path_under(const std::string& path, const std::string& prefix) {
    if (prefix == "/") return !path.empty() && path[0] == '/';
    if (path == prefix) return true;
    if (path.size() < prefix.size() + 1) return false;
    if (path.compare(0, prefix.size(), prefix) != 0) return false;
    return path[prefix.size()] == '/';
}

std::string canonical_host_path(const std::string& path, int* err) {
    std::vector<char> buffer(PATH_MAX);
    if (::realpath(path.c_str(), buffer.data()) == nullptr) {
        if (err) *err = errno;
        return {};
    }
    return std::string(buffer.data());
}

std::string proc_path(pid_t tid, const std::string& suffix) {
    std::string result = "/proc/" + std::to_string(static_cast<long long>(tid));
    result += suffix;
    return result;
}

bool read_file_prefix(const std::string& path, size_t max, std::string* out, int* err) {
    UniqueFd fd(::open(path.c_str(), O_RDONLY | O_CLOEXEC));
    if (!fd.valid()) {
        if (err) *err = errno;
        return false;
    }
    out->clear();
    out->resize(max);
    size_t used = 0;
    while (used < max) {
        ssize_t n = ::read(fd.get(), out->data() + used, max - used);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (err) *err = errno;
            return false;
        }
        if (n == 0) break;
        used += static_cast<size_t>(n);
    }
    out->resize(used);
    return true;
}

bool read_tracee_umask(pid_t tid, mode_t* out) {
    std::string status;
    int err = 0;
    if (!read_file_prefix(proc_path(tid, "/status"), 8192, &status, &err)) {
        return false;
    }
    size_t pos = status.find("Umask:");
    if (pos == std::string::npos) return false;
    pos += 6;
    while (pos < status.size() && (status[pos] == ' ' || status[pos] == '\t')) ++pos;
    if (pos >= status.size()) return false;
    char* end = nullptr;
    unsigned long value = std::strtoul(status.c_str() + pos, &end, 8);
    if (end == status.c_str() + pos) return false;
    *out = static_cast<mode_t>(value & 0777);
    return true;
}

std::string dirname_of(const std::string& path) {
    size_t pos = path.find_last_of('/');
    if (pos == std::string::npos) return ".";
    if (pos == 0) return "/";
    return path.substr(0, pos);
}

}  // namespace sroot

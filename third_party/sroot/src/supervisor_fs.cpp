// SPDX-License-Identifier: MIT
// Supervisor filesystem path syscall handlers
#include "supervisor_internal.hpp"

#include "sroot/loader.hpp"

namespace {

bool link_error_allows_copy_fallback(int error) {
    return error == EACCES || error == EPERM || error == EOPNOTSUPP || error == EXDEV;
}

// Android SELinux policies deny hard links in app-private storage with EACCES.
// Emulate the link by copying the source contents when the host refuses to
// create a second directory entry. This is enough for callers such as dpkg
// that use link() to snapshot a file before atomically replacing it.
bool copy_fd_to_path(int source_fd, const std::string& destination, int* out_error) {
    int in_fd = source_fd;
    sroot::UniqueFd reopened;
    int fl = ::fcntl(source_fd, F_GETFL);
    if (fl < 0 || (fl & O_PATH) || (fl & O_ACCMODE) == O_WRONLY) {
        std::string proc_fd_path = "/proc/self/fd/" + std::to_string(source_fd);
        reopened.reset(::open(proc_fd_path.c_str(), O_RDONLY | O_CLOEXEC));
        if (!reopened.valid()) {
            *out_error = errno;
            return false;
        }
        in_fd = reopened.get();
    }

    struct stat st {};
    if (::fstat(in_fd, &st) != 0) {
        *out_error = errno;
        return false;
    }
    if (!S_ISREG(st.st_mode)) {
        *out_error = EOPNOTSUPP;
        return false;
    }

    int out = ::open(destination.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC,
                     st.st_mode & 07777);
    if (out < 0) {
        *out_error = errno;
        return false;
    }

    bool ok = true;
    int saved_error = 0;
    char buffer[65536];
    off_t offset = 0;
    for (;;) {
        ssize_t rd = ::pread(in_fd, buffer, sizeof buffer, offset);
        if (rd < 0) {
            if (errno == EINTR) continue;
            ok = false;
            saved_error = errno;
            break;
        }
        if (rd == 0) break;
        ssize_t written = 0;
        while (written < rd) {
            ssize_t wr = ::write(out, buffer + written, static_cast<size_t>(rd - written));
            if (wr < 0) {
                if (errno == EINTR) continue;
                ok = false;
                saved_error = errno;
                break;
            }
            if (wr == 0) {
                ok = false;
                saved_error = EIO;
                break;
            }
            written += wr;
        }
        if (!ok) break;
        offset += rd;
    }

    if (ok) {
        (void)::fchmod(out, st.st_mode & 07777);
        struct timespec times[2] = {st.st_atim, st.st_mtim};
        (void)::futimens(out, times);
    }
    if (::close(out) != 0 && ok) {
        ok = false;
        saved_error = errno;
    }
    if (!ok) {
        ::unlink(destination.c_str());
        *out_error = saved_error ? saved_error : EIO;
        return false;
    }
    return true;
}

bool copy_path_to_path(const std::string& source, const std::string& destination,
                       bool follow_symlink, int* out_error) {
    struct stat st {};
    if ((follow_symlink ? ::stat : ::lstat)(source.c_str(), &st) != 0) {
        *out_error = errno;
        return false;
    }
    if (S_ISLNK(st.st_mode)) {
        char target[sroot::kPathMax];
        ssize_t length = ::readlink(source.c_str(), target, sizeof target);
        if (length < 0) {
            *out_error = errno;
            return false;
        }
        if (static_cast<size_t>(length) >= sizeof target) {
            *out_error = ENAMETOOLONG;
            return false;
        }
        std::string target_path(target, static_cast<size_t>(length));
        if (::symlink(target_path.c_str(), destination.c_str()) != 0) {
            *out_error = errno;
            return false;
        }
        return true;
    }
    if (!S_ISREG(st.st_mode)) {
        *out_error = EOPNOTSUPP;
        return false;
    }
    int in_fd = ::open(source.c_str(), O_RDONLY | O_CLOEXEC | (follow_symlink ? 0 : O_NOFOLLOW));
    if (in_fd < 0) {
        *out_error = errno;
        return false;
    }
    sroot::UniqueFd guard(in_fd);
    return copy_fd_to_path(in_fd, destination, out_error);
}

}  // namespace

namespace sroot {

void Supervisor::open_and_inject(const Request& request, const std::string& host_path,
                                 uint64_t flags, uint64_t mode, bool is_creation, bool use_openat2) {
    std::optional<ScopedUmask> umask_guard;
    if (is_creation) {
        mode_t tracee_umask = 0;
        if (read_tracee_umask(static_cast<pid_t>(request.tid), &tracee_umask)) {
            umask_guard.emplace(tracee_umask);
        }
    }

    auto open_local = [&](uint64_t open_flags, bool openat2_call) -> int {
#ifdef SYS_openat2
        if (openat2_call) {
            struct open_how how {};
            how.flags = open_flags;
            how.mode = mode;
            how.resolve = 0;
            return static_cast<int>(::syscall(SYS_openat2, AT_FDCWD, host_path.c_str(), &how,
                                              sizeof(how)));
        }
#else
        (void)openat2_call;
#endif
        return static_cast<int>(::syscall(SYS_openat, AT_FDCWD, host_path.c_str(),
                                          static_cast<int>(open_flags), mode));
    };

    uint64_t supervisor_flags = flags | O_CLOEXEC;
    int fd = open_local(supervisor_flags, use_openat2);
    if (fd < 0) {
        reply_error(request, errno);
        return;
    }

    int newfd = -1;
    int inject_flags = (flags & O_CLOEXEC) ? O_CLOEXEC : 0;
    if (inject_fd_send(request, fd, inject_flags, &newfd)) {
        ::close(fd);
        return;  // ADDFD_FLAG_SEND already sent the response
    }
    if (inject_fd(request, fd, inject_flags, &newfd)) {
        ::close(fd);
        reply_value(request, static_cast<uint64_t>(newfd));
        return;
    }

    int inject_error = errno;
    // Kernels before the O_PATH ADDFD support return EBADF here. There is no
    // way to inject an O_PATH descriptor through seccomp on those kernels, so
    // use a read-only descriptor with the same path identity when possible.
    if ((inject_error == EBADF || inject_error == EINVAL) && (flags & O_PATH)) {
        ::close(fd);
        uint64_t fallback_flags = (flags & ~static_cast<uint64_t>(O_PATH | O_ACCMODE)) | O_RDONLY |
                                  O_CLOEXEC;
        int fallback = open_local(fallback_flags, use_openat2);
        if (fallback < 0) {
            reply_error(request, errno);
            return;
        }
        int fallback_newfd = -1;
        if (inject_fd_send(request, fallback, inject_flags, &fallback_newfd)) {
            ::close(fallback);
            return;
        }
        if (inject_fd(request, fallback, inject_flags, &fallback_newfd)) {
            ::close(fallback);
            reply_value(request, static_cast<uint64_t>(fallback_newfd));
            return;
        }
        int fallback_error = errno;
        ::close(fallback);
        reply_error(request, fallback_error);
        return;
    }

    ::close(fd);
    reply_error(request, inject_error);
}

void Supervisor::invalidate_static_patch(const std::string& host_path) {
    auto cached = static_patch_cache_.find(host_path);
    if (cached == static_patch_cache_.end()) return;
    if (!cached->second.empty()) ::unlink(cached->second.c_str());
    static_patch_cache_.erase(cached);
}

void Supervisor::clear_static_patch_cache() {
    for (const auto& entry : static_patch_cache_) {
        if (!entry.second.empty()) ::unlink(entry.second.c_str());
    }
    static_patch_cache_.clear();
}

void Supervisor::invalidate_filesystem_caches() {
    paths_.clear_path_cache();
    clear_static_patch_cache();
}

std::string Supervisor::patched_static_executable(const std::string& host_path) {
    if (trapped_syscalls_.empty()) return {};

    auto cached = static_patch_cache_.find(host_path);
    if (cached != static_patch_cache_.end()) {
        return cached->second;
    }

    struct stat st {};
    if (::stat(host_path.c_str(), &st) != 0) return {};
    if (!S_ISREG(st.st_mode) || (st.st_mode & 0111) == 0) {
        if (static_patch_cache_.size() >= 1024) clear_static_patch_cache();
        static_patch_cache_.emplace(host_path, std::string());
        return {};
    }

    std::string patched;
    std::string error;
    if (!create_patched_static_executable(host_path, trapped_syscalls_, &patched, &error)) {
        patched.clear();
    }
    if (static_patch_cache_.size() >= 1024) clear_static_patch_cache();
    static_patch_cache_[host_path] = patched;
    return patched;
}

void Supervisor::handle_openat(const Request& request, bool openat2) {
    int dirfd = static_cast<int>(request.args[0]);
    uint64_t path_pointer = request.args[1];
    std::string path;
    int err = 0;
    if (!read_path(request, path_pointer, &path, &err)) {
        reply_error(request, err);
        return;
    }
    if (path.empty()) {
        reply_error(request, ENOENT);
        return;
    }

    uint64_t flags = 0;
    uint64_t mode = 0;
    ResolveOptions options;
    options.follow_trailing = true;

    if (openat2) {
        uint64_t how_size = request.args[3];
        if (how_size < sizeof(struct open_how)) {
            reply_error(request, EINVAL);
            return;
        }
        if (how_size > 4096) {
            reply_error(request, E2BIG);
            return;
        }
        std::vector<char> raw(static_cast<size_t>(how_size));
        TraceeMemory memory(static_cast<pid_t>(request.tid));
        int read_err = 0;
        if (!memory.read(request.args[2], raw.data(), raw.size(), &read_err)) {
            reply_error(request, EFAULT);
            return;
        }
        struct open_how how {};
        std::memcpy(&how, raw.data(), sizeof(how));
        for (size_t i = sizeof(how); i < raw.size(); ++i) {
            if (raw[i] != 0) {
                reply_error(request, E2BIG);
                return;
            }
        }
        if (how.resolve & ~static_cast<uint64_t>(0x3f)) {
            reply_error(request, EINVAL);
            return;
        }
        if ((how.resolve & RESOLVE_BENEATH) && (how.resolve & RESOLVE_IN_ROOT)) {
            reply_error(request, EINVAL);
            return;
        }
        flags = how.flags;
        mode = how.mode;
        options.beneath = (how.resolve & RESOLVE_BENEATH) != 0;
        options.in_root = (how.resolve & RESOLVE_IN_ROOT) != 0;
        options.no_symlinks = (how.resolve & RESOLVE_NO_SYMLINKS) != 0;
        options.procfs_direct = how.resolve == 0;
        // RESOLVE_NO_XDEV, RESOLVE_NO_MAGICLINKS and RESOLVE_CACHED are not
        // fully enforceable with a userspace path resolver. They are
        // deliberately not forwarded to the host openat2 call because the host
        // path has different mount/namespace semantics.
    } else {
        flags = static_cast<uint32_t>(request.args[2]);
        mode = request.args[3];
    }

    options.follow_final = (flags & O_NOFOLLOW) == 0;
    // A trailing slash forces lookup through the final symlink. The host open
    // call still has O_NOFOLLOW, but after resolution the final component is
    // the target, which is what Linux does for "link/".
    ResolvedPath resolved = resolve_path(request, dirfd, path, options);
    if (resolved.error) {
        reply_error(request, resolved.error);
        return;
    }

    std::string open_host_path = resolved.host_path;
    bool mutating_open = (flags & O_ACCMODE) != O_RDONLY ||
                         (flags & (O_CREAT | O_TRUNC | O_APPEND)) != 0;
    if (!mutating_open &&
        (flags & (O_DIRECTORY | O_PATH)) == 0) {
        std::string patched = patched_static_executable(open_host_path);
        if (!patched.empty()) open_host_path = patched;
    } else if (mutating_open) {
        invalidate_static_patch(open_host_path);
    }
    open_and_inject(request, open_host_path, flags, mode, is_create_flags(flags), openat2);
}

void Supervisor::handle_newfstatat(const Request& request) {
    int dirfd = static_cast<int>(request.args[0]);
    uint64_t path_pointer = request.args[1];
    uint64_t stat_pointer = request.args[2];
    int flags = static_cast<int>(request.args[3]);

    struct stat st {};
    TraceeMemory memory(static_cast<pid_t>(request.tid));

    std::string path;
    int err = 0;
    if (!read_path(request, path_pointer, &path, &err)) {
        reply_error(request, err);
        return;
    }

    if (path.empty()) {
        if ((flags & AT_EMPTY_PATH) == 0) {
            reply_error(request, ENOENT);
            return;
        }
        if (dirfd == AT_FDCWD) {
            std::string cwd;
            if (!readlink_path(proc_path(static_cast<pid_t>(request.tid), "/cwd"), &cwd, &err)) {
                reply_error(request, err);
                return;
            }
            if (::stat(cwd.c_str(), &st) != 0) {
                reply_error(request, errno);
                return;
            }
        } else {
            int duplicate = dup_tracee_fd(static_cast<pid_t>(request.tid), dirfd);
            if (duplicate < 0) {
                reply_error(request, -duplicate);
                return;
            }
            if (::fstat(duplicate, &st) != 0) {
                int saved = errno;
                ::close(duplicate);
                reply_error(request, saved);
                return;
            }
            ::close(duplicate);
        }
        remap_stat_ids(&st);
        if (!memory.write(stat_pointer, &st, sizeof(st), &err)) {
            reply_error(request, EFAULT);
            return;
        }
        reply_value(request, 0);
        return;
    }

    ResolveOptions options;
    options.follow_final = (flags & AT_SYMLINK_NOFOLLOW) == 0;
    options.follow_trailing = true;
    ResolvedPath resolved = resolve_path(request, dirfd, path, options);
    if (resolved.error) {
        reply_error(request, resolved.error);
        return;
    }

    int host_flags = 0;
    if (flags & AT_SYMLINK_NOFOLLOW) host_flags |= AT_SYMLINK_NOFOLLOW;
    if (::syscall(SYS_newfstatat, AT_FDCWD, resolved.host_path.c_str(), &st, host_flags) != 0) {
        reply_error(request, errno);
        return;
    }
    remap_stat_ids(&st);
        if (!memory.write(stat_pointer, &st, sizeof(st), &err)) {
        reply_error(request, EFAULT);
        return;
    }
    reply_value(request, 0);
}

void Supervisor::handle_statx(const Request& request) {
#ifdef SYS_statx
    int dirfd = static_cast<int>(request.args[0]);
    uint64_t path_pointer = request.args[1];
    int flags = static_cast<int>(request.args[2]);
    uint32_t mask = static_cast<uint32_t>(request.args[3]);
    uint64_t statx_pointer = request.args[4];

    struct statx stx {};
    TraceeMemory memory(static_cast<pid_t>(request.tid));
    std::string path;
    int err = 0;
    if (!read_path(request, path_pointer, &path, &err)) {
        reply_error(request, err);
        return;
    }

    if (path.empty() && (flags & AT_EMPTY_PATH)) {
        if (dirfd == AT_FDCWD) {
            std::string cwd;
            if (!readlink_path(proc_path(static_cast<pid_t>(request.tid), "/cwd"), &cwd, &err)) {
                reply_error(request, err);
                return;
            }
            if (::syscall(SYS_statx, AT_FDCWD, cwd.c_str(), 0, mask, &stx) != 0) {
                reply_error(request, errno);
                return;
            }
        } else {
            int duplicate = dup_tracee_fd(static_cast<pid_t>(request.tid), dirfd);
            if (duplicate < 0) {
                reply_error(request, -duplicate);
                return;
            }
            if (::syscall(SYS_statx, duplicate, "", AT_EMPTY_PATH, mask, &stx) != 0) {
                int saved = errno;
                ::close(duplicate);
                reply_error(request, saved);
                return;
            }
            ::close(duplicate);
        }
        remap_statx_ids(&stx);
        if (!memory.write(statx_pointer, &stx, sizeof(stx), &err)) {
            reply_error(request, EFAULT);
            return;
        }
        reply_value(request, 0);
        return;
    }

    ResolveOptions options;
    options.follow_final = (flags & AT_SYMLINK_NOFOLLOW) == 0;
    options.follow_trailing = true;
    ResolvedPath resolved = resolve_path(request, dirfd, path, options);
    if (resolved.error) {
        reply_error(request, resolved.error);
        return;
    }
    int host_flags = 0;
    if (flags & AT_SYMLINK_NOFOLLOW) host_flags |= AT_SYMLINK_NOFOLLOW;
    if (::syscall(SYS_statx, AT_FDCWD, resolved.host_path.c_str(), host_flags, mask, &stx) != 0) {
        reply_error(request, errno);
        return;
    }
    remap_statx_ids(&stx);
        if (!memory.write(statx_pointer, &stx, sizeof(stx), &err)) {
        reply_error(request, EFAULT);
        return;
    }
    reply_value(request, 0);
#else
    reply_error(request, ENOSYS);
#endif
}

void Supervisor::handle_readlinkat(const Request& request) {
    int dirfd = static_cast<int>(request.args[0]);
    uint64_t path_pointer = request.args[1];
    uint64_t buffer_pointer = request.args[2];
    size_t buffer_size = static_cast<size_t>(request.args[3]);

    if (buffer_size == 0) {
        reply_error(request, EINVAL);
        return;
    }

    std::string path;
    int err = 0;
    if (!read_path(request, path_pointer, &path, &err)) {
        reply_error(request, err);
        return;
    }

    std::vector<char> buffer(std::min<size_t>(buffer_size, kPathMax));
    ssize_t length = -1;
    bool passthrough = false;

    if (path.empty()) {
        if (dirfd == AT_FDCWD) {
            reply_error(request, ENOENT);
            return;
        }
        int duplicate = dup_tracee_fd(static_cast<pid_t>(request.tid), dirfd);
        if (duplicate < 0) {
            reply_error(request, -duplicate);
            return;
        }
        length = ::readlinkat(duplicate, "", buffer.data(), buffer.size());
        int saved = errno;
        ::close(duplicate);
        if (length < 0) {
            reply_error(request, saved);
            return;
        }
    } else {
        ResolveOptions options;
        options.follow_final = false;
        options.follow_trailing = true;
        ResolvedPath resolved = resolve_path(request, dirfd, path, options);
        if (resolved.error) {
            reply_error(request, resolved.error);
            return;
        }
        passthrough = resolved.passthrough;
        length = ::readlinkat(AT_FDCWD, resolved.host_path.c_str(), buffer.data(), buffer.size());
        if (length < 0) {
            reply_error(request, errno);
            return;
        }
    }

    std::string result(buffer.data(), static_cast<size_t>(length));
    bool deleted_suffix = result.size() > 10 && result.compare(result.size() - 10, 10,
                                                               " (deleted)") == 0;
    if (passthrough && !result.empty() && result[0] == '/' && !deleted_suffix) {
        std::string virtual_target;
        if (paths_.host_to_virtual(result, &virtual_target)) result = std::move(virtual_target);
    }
    size_t write_length = std::min(result.size(), buffer.size());
    TraceeMemory memory(static_cast<pid_t>(request.tid));
    if (write_length > 0 && !memory.write(buffer_pointer, result.data(), write_length, &err)) {
        reply_error(request, EFAULT);
        return;
    }
    reply_value(request, static_cast<uint64_t>(write_length));
}

void Supervisor::handle_faccessat(const Request& request, bool with_flags) {
    int dirfd = static_cast<int>(request.args[0]);
    uint64_t path_pointer = request.args[1];
    int mode = static_cast<int>(request.args[2]);
    int flags = with_flags ? static_cast<int>(request.args[3]) : 0;

    std::string path;
    int err = 0;
    if (!read_path(request, path_pointer, &path, &err)) {
        reply_error(request, err);
        return;
    }

    if (path.empty()) {
        if ((flags & AT_EMPTY_PATH) == 0) {
            reply_error(request, ENOENT);
            return;
        }
        if (dirfd == AT_FDCWD) {
            std::string cwd;
            if (!readlink_path(proc_path(static_cast<pid_t>(request.tid), "/cwd"), &cwd, &err)) {
                reply_error(request, err);
                return;
            }
            int result = with_flags ? static_cast<int>(::syscall(SYS_faccessat2, AT_FDCWD,
                                                                 cwd.c_str(), mode, flags))
                                    : ::access(cwd.c_str(), mode);
            if (result != 0) {
                reply_error(request, errno);
                return;
            }
            reply_value(request, 0);
            return;
        }
        int duplicate = dup_tracee_fd(static_cast<pid_t>(request.tid), dirfd);
        if (duplicate < 0) {
            reply_error(request, -duplicate);
            return;
        }
#ifdef SYS_faccessat2
        int result = static_cast<int>(
            ::syscall(SYS_faccessat2, duplicate, "", mode, flags | AT_EMPTY_PATH));
#else
        int result = ::faccessat(duplicate, "", mode, AT_EMPTY_PATH);
#endif
        int saved = errno;
        ::close(duplicate);
        if (result != 0) {
            reply_error(request, saved);
            return;
        }
        reply_value(request, 0);
        return;
    }

    ResolveOptions options;
    options.follow_final = with_flags ? (flags & AT_SYMLINK_NOFOLLOW) == 0 : true;
    options.follow_trailing = true;
    ResolvedPath resolved = resolve_path(request, dirfd, path, options);
    if (resolved.error) {
        reply_error(request, resolved.error);
        return;
    }

    int host_flags = 0;
    if (with_flags) {
        if (flags & AT_EACCESS) host_flags |= AT_EACCESS;
        if (flags & AT_SYMLINK_NOFOLLOW) host_flags |= AT_SYMLINK_NOFOLLOW;
    }
#ifdef SYS_faccessat2
    int result = with_flags
                     ? static_cast<int>(::syscall(SYS_faccessat2, AT_FDCWD,
                                                  resolved.host_path.c_str(), mode, host_flags))
                     : static_cast<int>(::syscall(SYS_faccessat, AT_FDCWD,
                                                  resolved.host_path.c_str(), mode));
#else
    int result = ::faccessat(AT_FDCWD, resolved.host_path.c_str(), mode, host_flags);
#endif
    if (result != 0) {
        reply_error(request, errno);
        return;
    }
    reply_value(request, 0);
}

void Supervisor::handle_statfs(const Request& request) {
    std::string path;
    int err = 0;
    if (!read_path(request, request.args[0], &path, &err)) {
        reply_error(request, err);
        return;
    }
    ResolveOptions options;
    options.follow_final = true;
    ResolvedPath resolved = resolve_path(request, AT_FDCWD, path, options);
    if (resolved.error) {
        reply_error(request, resolved.error);
        return;
    }
    struct statfs st {};
    if (::statfs(resolved.host_path.c_str(), &st) != 0) {
        reply_error(request, errno);
        return;
    }
    TraceeMemory memory(static_cast<pid_t>(request.tid));
    if (!memory.write(request.args[1], &st, sizeof(st), &err)) {
        reply_error(request, EFAULT);
        return;
    }
    reply_value(request, 0);
}

void Supervisor::handle_unlinkat(const Request& request) {
    int dirfd = static_cast<int>(request.args[0]);
    std::string path;
    int err = 0;
    if (!read_path(request, request.args[1], &path, &err)) {
        reply_error(request, err);
        return;
    }
    ResolveOptions options;
    options.follow_final = false;
    options.follow_trailing = false;
    ResolvedPath resolved = resolve_path(request, dirfd, path, options);
    if (resolved.error) {
        reply_error(request, resolved.error);
        return;
    }
    if (::syscall(SYS_unlinkat, AT_FDCWD, resolved.host_path.c_str(),
                  static_cast<int>(request.args[2])) != 0) {
        reply_error(request, errno);
        return;
    }
    invalidate_filesystem_caches();
    reply_value(request, 0);
}

void Supervisor::handle_mkdirat(const Request& request) {
    int dirfd = static_cast<int>(request.args[0]);
    std::string path;
    int err = 0;
    if (!read_path(request, request.args[1], &path, &err)) {
        reply_error(request, err);
        return;
    }
    mode_t mode = static_cast<mode_t>(request.args[2]);
    ResolveOptions options;
    options.follow_final = false;
    options.follow_trailing = false;
    ResolvedPath resolved = resolve_path(request, dirfd, path, options);
    if (resolved.error) {
        reply_error(request, resolved.error);
        return;
    }
    mode_t tracee_umask = 0;
    std::optional<ScopedUmask> guard;
    if (read_tracee_umask(static_cast<pid_t>(request.tid), &tracee_umask)) {
        guard.emplace(tracee_umask);
    }
    if (::syscall(SYS_mkdirat, AT_FDCWD, resolved.host_path.c_str(), mode) != 0) {
        reply_error(request, errno);
        return;
    }
    invalidate_filesystem_caches();
    reply_value(request, 0);
}

void Supervisor::handle_mknodat(const Request& request) {
    int dirfd = static_cast<int>(request.args[0]);
    std::string path;
    int err = 0;
    if (!read_path(request, request.args[1], &path, &err)) {
        reply_error(request, err);
        return;
    }
    mode_t mode = static_cast<mode_t>(request.args[2]);
    ResolveOptions options;
    options.follow_final = false;
    options.follow_trailing = false;
    ResolvedPath resolved = resolve_path(request, dirfd, path, options);
    if (resolved.error) {
        reply_error(request, resolved.error);
        return;
    }
    mode_t tracee_umask = 0;
    std::optional<ScopedUmask> guard;
    if (read_tracee_umask(static_cast<pid_t>(request.tid), &tracee_umask)) {
        guard.emplace(tracee_umask);
    }
    if (::syscall(SYS_mknodat, AT_FDCWD, resolved.host_path.c_str(), mode, request.args[3]) != 0) {
        reply_error(request, errno);
        return;
    }
    invalidate_filesystem_caches();
    reply_value(request, 0);
}

void Supervisor::handle_renameat(const Request& request, bool with_flags) {
    int olddirfd = static_cast<int>(request.args[0]);
    int newdirfd = static_cast<int>(request.args[2]);
    std::string old_path;
    std::string new_path;
    int err = 0;
    if (!read_path(request, request.args[1], &old_path, &err)) {
        reply_error(request, err);
        return;
    }
    if (!read_path(request, request.args[3], &new_path, &err)) {
        reply_error(request, err);
        return;
    }
    ResolveOptions options;
    options.follow_final = false;
    options.follow_trailing = false;
    ResolvedPath old_resolved = resolve_path(request, olddirfd, old_path, options);
    if (old_resolved.error) {
        reply_error(request, old_resolved.error);
        return;
    }
    ResolvedPath new_resolved = resolve_path(request, newdirfd, new_path, options);
    if (new_resolved.error) {
        reply_error(request, new_resolved.error);
        return;
    }
    int result;
    if (with_flags) {
        result = static_cast<int>(::syscall(SYS_renameat2, AT_FDCWD, old_resolved.host_path.c_str(),
                                             AT_FDCWD, new_resolved.host_path.c_str(),
                                             static_cast<unsigned int>(request.args[4])));
    } else {
        result = static_cast<int>(::syscall(SYS_renameat, AT_FDCWD, old_resolved.host_path.c_str(),
                                             AT_FDCWD, new_resolved.host_path.c_str()));
    }
    if (result != 0) {
        reply_error(request, errno);
        return;
    }
    invalidate_filesystem_caches();
    reply_value(request, 0);
}

void Supervisor::handle_linkat(const Request& request) {
    int olddirfd = static_cast<int>(request.args[0]);
    int newdirfd = static_cast<int>(request.args[2]);
    int flags = static_cast<int>(request.args[4]);
    std::string old_path;
    std::string new_path;
    int err = 0;
    if (!read_path(request, request.args[1], &old_path, &err)) {
        reply_error(request, err);
        return;
    }
    if (!read_path(request, request.args[3], &new_path, &err)) {
        reply_error(request, err);
        return;
    }

    std::string old_host;
    bool old_empty = old_path.empty() && (flags & AT_EMPTY_PATH);
    UniqueFd old_duplicate;
    if (old_empty) {
        if (olddirfd == AT_FDCWD) {
            if (!readlink_path(proc_path(static_cast<pid_t>(request.tid), "/cwd"), &old_host,
                               &err)) {
                reply_error(request, err);
                return;
            }
            old_empty = false;
        } else {
            int duplicate = dup_tracee_fd(static_cast<pid_t>(request.tid), olddirfd);
            if (duplicate < 0) {
                reply_error(request, -duplicate);
                return;
            }
            old_duplicate.reset(duplicate);
        }
    } else {
        ResolveOptions options;
        options.follow_final = (flags & AT_SYMLINK_FOLLOW) != 0;
        options.follow_trailing = true;
        ResolvedPath resolved = resolve_path(request, olddirfd, old_path, options);
        if (resolved.error) {
            reply_error(request, resolved.error);
            return;
        }
        old_host = resolved.host_path;
    }

    ResolveOptions new_options;
    new_options.follow_final = false;
    new_options.follow_trailing = false;
    ResolvedPath new_resolved = resolve_path(request, newdirfd, new_path, new_options);
    if (new_resolved.error) {
        reply_error(request, new_resolved.error);
        return;
    }

    // apk names an O_TMPFILE with linkat("/proc/self/fd/N", ..., AT_SYMLINK_FOLLOW).
    // Following that procfs magic link with the host linkat may be denied
    // (EACCES) on Android; use the file descriptor directly with AT_EMPTY_PATH
    // (the O_TMPFILE linking form) instead.
    int proc_fd = -1;
    if (!old_empty) {
        std::vector<std::string> comps = split_components(old_path);
        bool looks_proc_fd = comps.size() >= 4 && comps[0] == "proc" && comps[2] == "fd" &&
                             (comps[1] == "self" || comps[1] == "thread-self" ||
                              name_is_number(comps[1]));
        if (looks_proc_fd) {
            char* end = nullptr;
            long value = std::strtol(comps[3].c_str(), &end, 10);
            if (end != comps[3].c_str() && *end == '\0' && value >= 0 && value <= INT_MAX)
                proc_fd = static_cast<int>(value);
        }
    }
    int proc_fd_dup = -1;
    if (proc_fd >= 0) {
        proc_fd_dup = dup_tracee_fd(static_cast<pid_t>(request.tid), proc_fd);
        if (proc_fd_dup < 0) proc_fd_dup = -1;
    }

    int host_flags = 0;
    if (old_empty) host_flags |= AT_EMPTY_PATH;
    if (!old_empty && (flags & AT_SYMLINK_FOLLOW)) host_flags |= AT_SYMLINK_FOLLOW;
    int result;
    int link_error = 0;
    if (old_empty) {
        result = static_cast<int>(::syscall(SYS_linkat, old_duplicate.get(), "", AT_FDCWD,
                                             new_resolved.host_path.c_str(), host_flags));
        if (result != 0) link_error = errno;
    } else {
        result = static_cast<int>(::syscall(SYS_linkat, AT_FDCWD, old_host.c_str(), AT_FDCWD,
                                             new_resolved.host_path.c_str(), host_flags));
        if (result != 0) link_error = errno;
        if (result != 0 && proc_fd_dup >= 0 &&
            (link_error == EACCES || link_error == EPERM || link_error == EXDEV)) {
            // Android denies following this procfs magic link; use the fd itself
            // with the O_TMPFILE linking form (AT_EMPTY_PATH).
            result = static_cast<int>(::syscall(SYS_linkat, proc_fd_dup, "", AT_FDCWD,
                                                 new_resolved.host_path.c_str(), AT_EMPTY_PATH));
            if (result != 0) link_error = errno;
        }
    }
    const bool fd_source = old_empty || proc_fd_dup >= 0;
    if (result != 0 &&
        (link_error_allows_copy_fallback(link_error) ||
         (fd_source && link_error == ENOENT))) {
        // Android can refuse hard links entirely (EACCES) or refuse to link an
        // O_TMPFILE inode (ENOENT via AT_EMPTY_PATH). Fall back to copying the
        // source contents so callers such as dpkg and apk can still create
        // their files and backups.
        int copy_error = 0;
        bool copied = false;
        if (proc_fd_dup >= 0) {
            copied = copy_fd_to_path(proc_fd_dup, new_resolved.host_path, &copy_error);
        } else if (old_empty) {
            copied = copy_fd_to_path(old_duplicate.get(), new_resolved.host_path, &copy_error);
        } else {
            copied = copy_path_to_path(old_host, new_resolved.host_path,
                                       (flags & AT_SYMLINK_FOLLOW) != 0, &copy_error);
        }
        if (copied) {
            result = 0;
        } else if (copy_error != 0 && copy_error != EOPNOTSUPP) {
            link_error = copy_error;
        }
    }
    if (proc_fd_dup >= 0) ::close(proc_fd_dup);
    if (result != 0) {
        reply_error(request, link_error != 0 ? link_error : EIO);
        return;
    }
    invalidate_filesystem_caches();
    reply_value(request, 0);
}

void Supervisor::handle_symlinkat(const Request& request) {
    std::string target;
    std::string link_path;
    int err = 0;
    if (!read_path(request, request.args[0], &target, &err)) {
        reply_error(request, err);
        return;
    }
    if (!read_path(request, request.args[2], &link_path, &err)) {
        reply_error(request, err);
        return;
    }
    ResolveOptions options;
    options.follow_final = false;
    options.follow_trailing = false;
    ResolvedPath resolved =
        resolve_path(request, static_cast<int>(request.args[1]), link_path, options);
    if (resolved.error) {
        reply_error(request, resolved.error);
        return;
    }
    if (::syscall(SYS_symlinkat, target.c_str(), AT_FDCWD, resolved.host_path.c_str()) != 0) {
        reply_error(request, errno);
        return;
    }
    invalidate_filesystem_caches();
    reply_value(request, 0);
}

void Supervisor::handle_fchmodat(const Request& request, bool with_flags) {
    int dirfd = static_cast<int>(request.args[0]);
    std::string path;
    int err = 0;
    if (!read_path(request, request.args[1], &path, &err)) {
        reply_error(request, err);
        return;
    }
    mode_t mode = static_cast<mode_t>(request.args[2]);
    int flags = with_flags ? static_cast<int>(request.args[3]) : 0;

    ResolveOptions options;
    options.follow_final = with_flags ? (flags & AT_SYMLINK_NOFOLLOW) == 0 : true;
    options.follow_trailing = true;
    ResolvedPath resolved = resolve_path(request, dirfd, path, options);
    if (resolved.error) {
        reply_error(request, resolved.error);
        return;
    }
    int result;
    if (with_flags) {
#ifdef SYS_fchmodat2
        result = static_cast<int>(::syscall(SYS_fchmodat2, AT_FDCWD, resolved.host_path.c_str(),
                                            mode, flags));
#else
        result = -1;
        errno = ENOSYS;
#endif
    } else {
        result = static_cast<int>(
            ::syscall(SYS_fchmodat, AT_FDCWD, resolved.host_path.c_str(), mode));
    }
    if (result != 0) {
        reply_error(request, errno);
        return;
    }
    invalidate_static_patch(resolved.host_path);
    reply_value(request, 0);
}

void Supervisor::handle_fchownat(const Request& request) {
    int dirfd = static_cast<int>(request.args[0]);
    uint64_t path_pointer = request.args[1];
    int flags = static_cast<int>(request.args[4]);
    std::string path;
    int err = 0;
    // fchown(2) is canonicalized to fchownat(fd, NULL, ..., AT_EMPTY_PATH);
    // accept the null path for that internal form.
    const bool empty_path = path_pointer == 0 &&
                            (flags & AT_EMPTY_PATH) != 0 && dirfd != AT_FDCWD;
    if (!empty_path && !read_path(request, path_pointer, &path, &err)) {
        reply_error(request, err);
        return;
    }

    int result = 0;
    bool fake_root = fake_id_ &&
                     fake_cred_for(static_cast<pid_t>(request.tid)).euid == 0;
    if (path.empty() && (flags & AT_EMPTY_PATH) && dirfd != AT_FDCWD) {
        int duplicate = dup_tracee_fd(static_cast<pid_t>(request.tid), dirfd);
        if (duplicate < 0) {
            reply_error(request, -duplicate);
            return;
        }
        if (fake_root) {
            // fake-root: ownership changes are faked as succeeding (the real
            // kernel would return EPERM for the unprivileged process)
            ::close(duplicate);
            reply_value(request, 0);
            return;
        }
        result = static_cast<int>(::syscall(SYS_fchownat, duplicate, "", request.args[2],
                                             request.args[3], flags));
        int saved = errno;
        ::close(duplicate);
        if (result != 0) {
            reply_error(request, saved);
            return;
        }
        reply_value(request, 0);
        return;
    }

    ResolveOptions options;
    options.follow_final = (flags & AT_SYMLINK_NOFOLLOW) == 0;
    options.follow_trailing = true;
    ResolvedPath resolved = resolve_path(request, dirfd, path, options);
    if (resolved.error) {
        reply_error(request, resolved.error);
        return;
    }
    if (fake_root) {
        reply_value(request, 0);
        return;
    }
    int host_flags = 0;
    if (flags & AT_SYMLINK_NOFOLLOW) host_flags |= AT_SYMLINK_NOFOLLOW;
    result = static_cast<int>(::syscall(SYS_fchownat, AT_FDCWD, resolved.host_path.c_str(),
                                        request.args[2], request.args[3], host_flags));
    if (result != 0) {
        reply_error(request, errno);
        return;
    }
    reply_value(request, 0);
}

void Supervisor::handle_utimensat(const Request& request) {
    int dirfd = static_cast<int>(request.args[0]);
    uint64_t path_pointer = request.args[1];
    uint64_t times_pointer = request.args[2];
    int flags = static_cast<int>(request.args[3]);
    TraceeMemory memory(static_cast<pid_t>(request.tid));

    struct timespec times[2] {};
    struct timespec* times_arg = nullptr;
    if (times_pointer != 0) {
        int read_err = 0;
        if (!memory.read(times_pointer, times, sizeof(times), &read_err)) {
            reply_error(request, EFAULT);
            return;
        }
        times_arg = times;
    }

    if (path_pointer == 0) {
        if (flags != 0) {
            reply_error(request, EINVAL);
            return;
        }
        if (dirfd == AT_FDCWD) {
            std::string cwd;
            int err = 0;
            if (!readlink_path(proc_path(static_cast<pid_t>(request.tid), "/cwd"), &cwd, &err)) {
                reply_error(request, err);
                return;
            }
            if (::syscall(SYS_utimensat, AT_FDCWD, cwd.c_str(), times_arg, 0) != 0) {
                reply_error(request, errno);
                return;
            }
            reply_value(request, 0);
            return;
        }
        int duplicate = dup_tracee_fd(static_cast<pid_t>(request.tid), dirfd);
        if (duplicate < 0) {
            reply_error(request, -duplicate);
            return;
        }
        int result = static_cast<int>(::syscall(SYS_utimensat, duplicate, nullptr, times_arg, 0));
        int saved = errno;
        ::close(duplicate);
        if (result != 0) {
            reply_error(request, saved);
            return;
        }
        reply_value(request, 0);
        return;
    }

    std::string path;
    int err = 0;
    if (!read_path(request, path_pointer, &path, &err)) {
        reply_error(request, err);
        return;
    }

    if (path.empty() && (flags & AT_EMPTY_PATH) && dirfd != AT_FDCWD) {
        int duplicate = dup_tracee_fd(static_cast<pid_t>(request.tid), dirfd);
        if (duplicate < 0) {
            reply_error(request, -duplicate);
            return;
        }
        int result = static_cast<int>(::syscall(SYS_utimensat, duplicate, "", times_arg, flags));
        int saved = errno;
        ::close(duplicate);
        if (result != 0) {
            reply_error(request, saved);
            return;
        }
        reply_value(request, 0);
        return;
    }

    ResolveOptions options;
    options.follow_final = (flags & AT_SYMLINK_NOFOLLOW) == 0;
    options.follow_trailing = true;
    ResolvedPath resolved = resolve_path(request, dirfd, path, options);
    if (resolved.error) {
        reply_error(request, resolved.error);
        return;
    }
    int host_flags = 0;
    if (flags & AT_SYMLINK_NOFOLLOW) host_flags |= AT_SYMLINK_NOFOLLOW;
    if (::syscall(SYS_utimensat, AT_FDCWD, resolved.host_path.c_str(), times_arg, host_flags) !=
        0) {
        reply_error(request, errno);
        return;
    }
    reply_value(request, 0);
}

void Supervisor::handle_truncate(const Request& request) {
    std::string path;
    int err = 0;
    if (!read_path(request, request.args[0], &path, &err)) {
        reply_error(request, err);
        return;
    }
    ResolveOptions options;
    options.follow_final = true;
    options.follow_trailing = true;
    ResolvedPath resolved = resolve_path(request, AT_FDCWD, path, options);
    if (resolved.error) {
        reply_error(request, resolved.error);
        return;
    }
    if (::truncate(resolved.host_path.c_str(), static_cast<off_t>(request.args[1])) != 0) {
        reply_error(request, errno);
        return;
    }
    invalidate_static_patch(resolved.host_path);
    reply_value(request, 0);
}

void Supervisor::handle_getcwd(const Request& request) {
    uint64_t buffer_pointer = request.args[0];
    size_t buffer_size = static_cast<size_t>(request.args[1]);
    if (buffer_size == 0) {
        reply_error(request, EINVAL);
        return;
    }
    if (buffer_pointer == 0) {
        reply_error(request, EFAULT);
        return;
    }

    std::string host_cwd;
    int err = 0;
    if (!readlink_path(proc_path(static_cast<pid_t>(request.tid), "/cwd"), &host_cwd, &err)) {
        reply_error(request, err);
        return;
    }
    struct stat st {};
    if (::stat(host_cwd.c_str(), &st) != 0) {
        reply_error(request, errno);
        return;
    }
    std::string path;
    if (!paths_.host_to_virtual(host_cwd, &path)) path = host_cwd;
    if (path.size() + 1 > buffer_size) {
        reply_error(request, ERANGE);
        return;
    }
    TraceeMemory memory(static_cast<pid_t>(request.tid));
    if (!memory.write(buffer_pointer, path.c_str(), path.size() + 1, &err)) {
        reply_error(request, EFAULT);
        return;
    }
    reply_value(request, static_cast<uint64_t>(path.size() + 1));
}

void Supervisor::handle_chdir(const Request& request) {
    std::string path;
    int err = 0;
    if (!read_path(request, request.args[0], &path, &err)) {
        reply_error(request, err);
        return;
    }
    // A raw chdir is only safe when the caller already passed a host path that
    // is inside the mapped tree and the kernel can validate it. The preload
    // shim implements guest chdir with openat + fchdir instead.
    if (!path.empty() && path[0] == '/' && can_continue_host_path(request, path)) {
        struct stat st {};
        if (::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
            paths_.invalidate_cwd_cache();
            reply_continue(request);
            return;
        }
    }
    reply_error(request, ENOSYS);
}

void Supervisor::handle_chroot(const Request& request) {
    (void)request;
    reply_error(request, EPERM);
}


}  // namespace sroot

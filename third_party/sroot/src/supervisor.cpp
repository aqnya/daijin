// SPDX-License-Identifier: MIT
// Supervisor core: lifecycle, reply helpers, dispatcher, run loop
#include "supervisor_internal.hpp"

#include "sroot/loader.hpp"

namespace sroot {

Supervisor::Supervisor(const Config& config, const PathResolver& paths, int listener_fd,
                       pid_t initial_child)
    : paths_(paths),
      listener_fd_(listener_fd),
      initial_child_(initial_child),
      verbose_(config.verbose),
      fake_id_(config.fake_id),
      fake_uid_(config.fake_uid),
      fake_gid_(config.fake_gid),
      real_uid_(::getuid()),
      real_gid_(::getgid()) {
#ifdef SYS_set_robust_list
    if (host_traps_syscall(SYS_set_robust_list)) {
        trapped_syscalls_.push_back(SYS_set_robust_list);
    }
#endif
#ifdef SYS_rseq
    if (host_traps_syscall(SYS_rseq)) {
        trapped_syscalls_.push_back(SYS_rseq);
    }
#endif
}

Supervisor::~Supervisor() {
    clear_static_patch_cache();
}

bool Supervisor::id_valid(uint64_t id) const {
    uint64_t value = id;
    return ::ioctl(listener_fd_, SECCOMP_IOCTL_NOTIF_ID_VALID, &value) == 0;
}

bool Supervisor::reply_value(const Request& request, uint64_t value) {
    struct seccomp_notif_resp response {};
    response.id = request.id;
    response.val = static_cast<int64_t>(value);
    response.error = 0;
    return ::ioctl(listener_fd_, SECCOMP_IOCTL_NOTIF_SEND, &response) == 0;
}

bool Supervisor::reply_error(const Request& request, int error) {
    if (error <= 0) error = EIO;
    struct seccomp_notif_resp response {};
    response.id = request.id;
    response.val = 0;
    response.error = -error;
    return ::ioctl(listener_fd_, SECCOMP_IOCTL_NOTIF_SEND, &response) == 0;
}

bool Supervisor::reply_continue(const Request& request) {
    struct seccomp_notif_resp response {};
    response.id = request.id;
    response.flags = SECCOMP_USER_NOTIF_FLAG_CONTINUE;
    return ::ioctl(listener_fd_, SECCOMP_IOCTL_NOTIF_SEND, &response) == 0;
}

bool Supervisor::inject_fd(const Request& request, int local_fd, int newfd_flags, int* injected) {
    struct seccomp_notif_addfd add {};
    add.id = request.id;
    add.flags = 0;
    add.srcfd = static_cast<uint32_t>(local_fd);
    add.newfd = 0;
    add.newfd_flags = static_cast<uint32_t>(newfd_flags);
    int ret = static_cast<int>(::ioctl(listener_fd_, SECCOMP_IOCTL_NOTIF_ADDFD, &add));
    if (ret < 0) return false;
    if (injected) *injected = ret;
    return true;
}

bool Supervisor::inject_fd_send(const Request& request, int local_fd, int newfd_flags,
                                int* injected) {
#ifdef SECCOMP_ADDFD_FLAG_SEND
    // Like inject_fd, but ADDFD also sends the notification response
    // atomically (SECCOMP_ADDFD_FLAG_SEND): one ioctl instead of two for the
    // common open path.
    struct seccomp_notif_addfd add {};
    add.id = request.id;
    add.flags = SECCOMP_ADDFD_FLAG_SEND;
    add.srcfd = static_cast<uint32_t>(local_fd);
    add.newfd = 0;
    add.newfd_flags = static_cast<uint32_t>(newfd_flags);
    int ret = static_cast<int>(::ioctl(listener_fd_, SECCOMP_IOCTL_NOTIF_ADDFD, &add));
    if (ret < 0) return false;
    if (injected) *injected = ret;
    return true;
#else
    (void)request; (void)local_fd; (void)newfd_flags; (void)injected;
    return false;
#endif
}

bool Supervisor::read_path(const Request& request, uint64_t address, std::string* path,
                           int* err) const {
    TraceeMemory memory(static_cast<pid_t>(request.tid));
    int read_err = 0;
    if (!memory.read_cstring(address, path, kPathMax, &read_err)) {
        if (err) *err = read_err ? read_err : EFAULT;
        return false;
    }
    return true;
}

ResolvedPath Supervisor::resolve_path(const Request& request, int dirfd, const std::string& path,
                                      const ResolveOptions& options) const {
    return paths_.resolve_at(static_cast<pid_t>(request.tid), dirfd, path, options);
}

bool Supervisor::can_continue_host_path(const Request& request,
                                         const std::string& host_path) const {
    (void)request;
    if (host_path.empty() || host_path[0] != '/') return false;
    return paths_.host_path_allowed(host_path);
}

void Supervisor::handle_request(const Request& request) {
    if (verbose_) {
        std::fprintf(stderr, "sroot: syscall nr=%d tid=%u\n", request.nr, request.tid);
    }
    switch (request.nr) {
        case SYS_openat:
            handle_openat(request, false);
            return;
#ifdef SYS_openat2
        case SYS_openat2:
            handle_openat(request, true);
            return;
#endif
        case SYS_newfstatat:
            handle_newfstatat(request);
            return;
#ifdef SYS_statx
        case SYS_statx:
            handle_statx(request);
            return;
#endif
        case SYS_readlinkat:
            handle_readlinkat(request);
            return;
        case SYS_faccessat:
            handle_faccessat(request, false);
            return;
#ifdef SYS_faccessat2
        case SYS_faccessat2:
            handle_faccessat(request, true);
            return;
#endif
        case SYS_statfs:
            handle_statfs(request);
            return;
        case SYS_unlinkat:
            handle_unlinkat(request);
            return;
        case SYS_mkdirat:
            handle_mkdirat(request);
            return;
        case SYS_mknodat:
            handle_mknodat(request);
            return;
        case SYS_renameat:
            handle_renameat(request, false);
            return;
#ifdef SYS_renameat2
        case SYS_renameat2:
            handle_renameat(request, true);
            return;
#endif
        case SYS_linkat:
            handle_linkat(request);
            return;
        case SYS_symlinkat:
            handle_symlinkat(request);
            return;
        case SYS_fchmodat:
            handle_fchmodat(request, false);
            return;
#ifdef SYS_fchmodat2
        case SYS_fchmodat2:
            handle_fchmodat(request, true);
            return;
#endif
        case SYS_fchownat:
            handle_fchownat(request);
            return;
#ifdef SYS_fchown
        case SYS_fchown: {
            Request canonical = request;
            canonical.nr = SYS_fchownat;
            canonical.args[0] = request.args[0];
            canonical.args[1] = 0;  // empty path with AT_EMPTY_PATH
            canonical.args[2] = request.args[1];
            canonical.args[3] = request.args[2];
            canonical.args[4] = AT_EMPTY_PATH;
            canonical.args[5] = 0;
            handle_fchownat(canonical);
            return;
        }
#endif
        case SYS_utimensat:
            handle_utimensat(request);
            return;
        case SYS_truncate:
            handle_truncate(request);
            return;
        case SYS_getcwd:
            handle_getcwd(request);
            return;
        case SYS_chdir:
            handle_chdir(request);
            return;
#ifdef SYS_fchdir
        case SYS_fchdir:
            paths_.invalidate_cwd_cache();
            reply_continue(request);
            return;
#endif
        case SYS_chroot:
            handle_chroot(request);
            return;
        case SYS_execve:
            handle_execve(request);
            return;
#ifdef SYS_execveat
        case SYS_execveat:
            handle_execveat(request);
            return;
#endif
        case SYS_rt_sigprocmask:
            handle_rt_sigprocmask(request);
            return;
#ifdef SYS_getdents64
        case SYS_getdents64:
            handle_getdents64(request);
            return;
#endif
        case SYS_getuid:
        case SYS_geteuid:
        case SYS_getgid:
        case SYS_getegid:
        case SYS_getresuid:
        case SYS_getresgid:
        case SYS_getgroups:
        case SYS_setuid:
        case SYS_setgid:
#ifdef SYS_seteuid
        case SYS_seteuid:
        case SYS_setegid:
#endif
        case SYS_setreuid:
        case SYS_setregid:
        case SYS_setresuid:
        case SYS_setresgid:
        case SYS_setfsuid:
        case SYS_setfsgid:
        case SYS_setgroups:
            handle_fake_cred(request);
            return;
#if defined(__x86_64__)
        case SYS_open: {
            Request canonical = request;
            canonical.nr = SYS_openat;
            canonical.args[0] = AT_FDCWD;
            canonical.args[1] = request.args[0];
            canonical.args[2] = request.args[1];
            canonical.args[3] = request.args[2];
            canonical.args[4] = 0;
            canonical.args[5] = 0;
            handle_openat(canonical, false);
            return;
        }
#ifdef SYS_creat
        case SYS_creat: {
            Request canonical = request;
            canonical.nr = SYS_openat;
            canonical.args[0] = AT_FDCWD;
            canonical.args[1] = request.args[0];
            canonical.args[2] = O_CREAT | O_WRONLY | O_TRUNC;
            canonical.args[3] = request.args[1];
            canonical.args[4] = 0;
            canonical.args[5] = 0;
            handle_openat(canonical, false);
            return;
        }
#endif
        case SYS_stat: {
            Request canonical = request;
            canonical.nr = SYS_newfstatat;
            canonical.args[0] = AT_FDCWD;
            canonical.args[1] = request.args[0];
            canonical.args[2] = request.args[1];
            canonical.args[3] = 0;
            handle_newfstatat(canonical);
            return;
        }
        case SYS_lstat: {
            Request canonical = request;
            canonical.nr = SYS_newfstatat;
            canonical.args[0] = AT_FDCWD;
            canonical.args[1] = request.args[0];
            canonical.args[2] = request.args[1];
            canonical.args[3] = AT_SYMLINK_NOFOLLOW;
            handle_newfstatat(canonical);
            return;
        }
        case SYS_access: {
            Request canonical = request;
            canonical.nr = SYS_faccessat;
            canonical.args[0] = AT_FDCWD;
            canonical.args[1] = request.args[0];
            canonical.args[2] = request.args[1];
            canonical.args[3] = 0;
            handle_faccessat(canonical, false);
            return;
        }
        case SYS_readlink: {
            Request canonical = request;
            canonical.nr = SYS_readlinkat;
            canonical.args[0] = AT_FDCWD;
            canonical.args[1] = request.args[0];
            canonical.args[2] = request.args[1];
            canonical.args[3] = request.args[2];
            handle_readlinkat(canonical);
            return;
        }
        case SYS_rename: {
            Request canonical = request;
            canonical.nr = SYS_renameat;
            canonical.args[0] = AT_FDCWD;
            canonical.args[1] = request.args[0];
            canonical.args[2] = AT_FDCWD;
            canonical.args[3] = request.args[1];
            canonical.args[4] = 0;
            canonical.args[5] = 0;
            handle_renameat(canonical, false);
            return;
        }
        case SYS_mkdir: {
            Request canonical = request;
            canonical.nr = SYS_mkdirat;
            canonical.args[0] = AT_FDCWD;
            canonical.args[1] = request.args[0];
            canonical.args[2] = request.args[1];
            handle_mkdirat(canonical);
            return;
        }
        case SYS_rmdir: {
            Request canonical = request;
            canonical.nr = SYS_unlinkat;
            canonical.args[0] = AT_FDCWD;
            canonical.args[1] = request.args[0];
            canonical.args[2] = AT_REMOVEDIR;
            canonical.args[3] = 0;
            canonical.args[4] = 0;
            canonical.args[5] = 0;
            handle_unlinkat(canonical);
            return;
        }
        case SYS_unlink: {
            Request canonical = request;
            canonical.nr = SYS_unlinkat;
            canonical.args[0] = AT_FDCWD;
            canonical.args[1] = request.args[0];
            canonical.args[2] = 0;
            canonical.args[3] = 0;
            canonical.args[4] = 0;
            canonical.args[5] = 0;
            handle_unlinkat(canonical);
            return;
        }
        case SYS_symlink: {
            Request canonical = request;
            canonical.nr = SYS_symlinkat;
            canonical.args[0] = request.args[0];
            canonical.args[1] = AT_FDCWD;
            canonical.args[2] = request.args[1];
            handle_symlinkat(canonical);
            return;
        }
        case SYS_link: {
            Request canonical = request;
            canonical.nr = SYS_linkat;
            canonical.args[0] = AT_FDCWD;
            canonical.args[1] = request.args[0];
            canonical.args[2] = AT_FDCWD;
            canonical.args[3] = request.args[1];
            canonical.args[4] = 0;
            canonical.args[5] = 0;
            handle_linkat(canonical);
            return;
        }
        case SYS_chmod: {
            Request canonical = request;
            canonical.nr = SYS_fchmodat;
            canonical.args[0] = AT_FDCWD;
            canonical.args[1] = request.args[0];
            canonical.args[2] = request.args[1];
            canonical.args[3] = 0;
            handle_fchmodat(canonical, false);
            return;
        }
        case SYS_chown: {
            Request canonical = request;
            canonical.nr = SYS_fchownat;
            canonical.args[0] = AT_FDCWD;
            canonical.args[1] = request.args[0];
            canonical.args[2] = request.args[1];
            canonical.args[3] = request.args[2];
            canonical.args[4] = 0;
            canonical.args[5] = 0;
            handle_fchownat(canonical);
            return;
        }
        case SYS_lchown: {
            Request canonical = request;
            canonical.nr = SYS_fchownat;
            canonical.args[0] = AT_FDCWD;
            canonical.args[1] = request.args[0];
            canonical.args[2] = request.args[1];
            canonical.args[3] = request.args[2];
            canonical.args[4] = AT_SYMLINK_NOFOLLOW;
            canonical.args[5] = 0;
            handle_fchownat(canonical);
            return;
        }
        case SYS_mknod: {
            Request canonical = request;
            canonical.nr = SYS_mknodat;
            canonical.args[0] = AT_FDCWD;
            canonical.args[1] = request.args[0];
            canonical.args[2] = request.args[1];
            canonical.args[3] = request.args[2];
            handle_mknodat(canonical);
            return;
        }
#endif
        default:
            reply_error(request, ENOSYS);
            return;
    }
}

int Supervisor::run() {
    UniqueFd listener(listener_fd_);
    ::signal(SIGPIPE, SIG_IGN);

    bool have_children = true;
    bool need_reap = true;
    unsigned requests_since_reap = 0;

    auto reap_children = [&]() {
        // Reap every exited direct child.  As a subreaper, orphaned
        // descendants are reparented here while the initial process is still
        // running; waiting only for the initial PID would let those zombies
        // accumulate.
        for (;;) {
            int status = 0;
            pid_t reaped = ::waitpid(-1, &status, WNOHANG);
            if (reaped > 0) {
                if (reaped == initial_child_) {
                    initial_done_ = true;
                    initial_status_ = status;
                }
                continue;
            }
            if (reaped == 0) {
                have_children = true;
                break;
            }
            if (errno == EINTR) continue;
            if (errno == ECHILD) {
                have_children = false;
                if (!initial_done_) {
                    initial_done_ = true;
                    initial_status_ = 0;
                }
            } else {
                std::fprintf(stderr, "sroot: waitpid: %s\n", errno_message(errno).c_str());
            }
            break;
        }
        need_reap = false;
    };

    for (;;) {
        if (need_reap) reap_children();
        if (initial_done_ && !have_children) break;

        struct pollfd poller {};
        poller.fd = listener.get();
        poller.events = POLLIN;
        int ready = ::poll(&poller, 1, 50);
        if (ready < 0) {
            if (errno == EINTR) {
                need_reap = true;
                continue;
            }
            std::fprintf(stderr, "sroot: poll listener: %s\n", errno_message(errno).c_str());
            break;
        }
        if (ready == 0) {
            need_reap = true;
            continue;
        }
        if ((poller.revents & (POLLERR | POLLNVAL)) != 0) {
            std::fprintf(stderr, "sroot: listener error (revents=%#x)\n", poller.revents);
            break;
        }
        if ((poller.revents & POLLIN) == 0) continue;

        struct seccomp_notif notification {};
        if (::ioctl(listener.get(), SECCOMP_IOCTL_NOTIF_RECV, &notification) != 0) {
            if (errno == EINTR) {
                need_reap = true;
                continue;
            }
            if (errno == ENOENT) continue;
            std::fprintf(stderr, "sroot: receive notification: %s\n",
                         errno_message(errno).c_str());
            break;
        }

        Request request;
        request.id = notification.id;
        request.tid = notification.pid;
        request.nr = notification.data.nr;
        for (int i = 0; i < 6; ++i) request.args[i] = notification.data.args[i];

        handle_request(request);
        if (++requests_since_reap >= 256) {
            requests_since_reap = 0;
            need_reap = true;
        }
    }

    if (initial_done_) {
        if (WIFEXITED(initial_status_)) return WEXITSTATUS(initial_status_);
        if (WIFSIGNALED(initial_status_)) {
            int signal_number = WTERMSIG(initial_status_);
            if (verbose_ || signal_number == SIGSYS || signal_number == SIGSEGV ||
                signal_number == SIGBUS || signal_number == SIGILL) {
                std::fprintf(stderr, "sroot: initial guest terminated by signal %d%s\n",
                             signal_number,
                             signal_number == SIGSYS
                                 ? " (SIGSYS; a host/Android seccomp filter may be blocking a syscall)"
                                 : "");
            }
            return 128 + signal_number;
        }
    }
    return 0;
}

}  // namespace sroot

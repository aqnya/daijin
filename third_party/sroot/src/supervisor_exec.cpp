// SPDX-License-Identifier: MIT
// Supervisor execve/execveat handlers
#include "supervisor_internal.hpp"

namespace sroot {

void Supervisor::handle_execve(const Request& request) {
    std::string path;
    int err = 0;
    if (!read_path(request, request.args[0], &path, &err)) {
        reply_error(request, err);
        return;
    }
    if (!path.empty() && path[0] == '/' && can_continue_host_path(request, path)) {
        reply_continue(request);
        return;
    }
    reply_error(request, ENOSYS);
}

void Supervisor::handle_execveat(const Request& request) {
#ifdef SYS_execveat
    int flags = static_cast<int>(request.args[4]);
    if (flags & ~(AT_EMPTY_PATH | AT_SYMLINK_NOFOLLOW)) {
        reply_error(request, EINVAL);
        return;
    }
    std::string path;
    int err = 0;
    if (!read_path(request, request.args[1], &path, &err)) {
        reply_error(request, err);
        return;
    }
    if (path.empty() && (flags & AT_EMPTY_PATH)) {
        reply_continue(request);
        return;
    }
    if (!path.empty() && path[0] == '/' && can_continue_host_path(request, path)) {
        reply_continue(request);
        return;
    }
    reply_error(request, ENOSYS);
#else
    reply_error(request, ENOSYS);
#endif
}

// The guest's signal mask must never include SIGSYS: Android's app seccomp
// policy traps some syscalls (e.g. setgid at musl startup) with
// SECCOMP_RET_TRAP, and a blocked SIGSYS is not delivered to the shim's
// handler -- the kernel kills the thread.  libc startup does
// rt_sigprocmask(SIG_BLOCK, ~[], ...) which would block it, so intercept the
// mask syscall and clear the SIGSYS bit from the set before the kernel sees
// it (fake-chroot-ng virtualizes rt_sigprocmask the same way).

}  // namespace sroot

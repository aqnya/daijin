// SPDX-License-Identifier: MIT
#include "sroot/seccomp.hpp"

#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace sroot {
namespace {

#if defined(__aarch64__)
constexpr uint32_t kAuditArch = AUDIT_ARCH_AARCH64;
#elif defined(__x86_64__)
constexpr uint32_t kAuditArch = AUDIT_ARCH_X86_64;
#else
#error "sroot supports 64-bit AArch64 and x86_64 Linux only"
#endif

#ifndef SECCOMP_FILTER_FLAG_NEW_LISTENER
#define SECCOMP_FILTER_FLAG_NEW_LISTENER (1UL << 3)
#endif
#ifndef SECCOMP_RET_USER_NOTIF
#define SECCOMP_RET_USER_NOTIF 0x7fc00000U
#endif

// Values from the UAPI. They are guarded because older NDK/libc headers do
// not always expose the newest syscall numbers.
#ifndef SYS_openat2
#if defined(__aarch64__) || defined(__x86_64__)
#define SYS_openat2 437
#endif
#endif
#ifndef SYS_faccessat2
#define SYS_faccessat2 439
#endif
#ifndef SYS_fchmodat2
#define SYS_fchmodat2 452
#endif
#ifndef SYS_renameat2
#if defined(__aarch64__)
#define SYS_renameat2 276
#elif defined(__x86_64__)
#define SYS_renameat2 316
#endif
#endif
#ifndef SYS_statx
#define SYS_statx 291
#endif
#ifndef SYS_execveat
#if defined(__aarch64__)
#define SYS_execveat 281
#elif defined(__x86_64__)
#define SYS_execveat 322
#endif
#endif

void add(std::vector<int>& nrs, int nr) {
    if (nr >= 0) nrs.push_back(nr);
}

}  // namespace

std::vector<int> filtered_syscall_numbers() {
    std::vector<int> nrs;

    // Core path resolution and file-descriptor-producing calls.
    add(nrs, SYS_openat);
#ifdef SYS_openat2
    add(nrs, SYS_openat2);
#endif
#ifdef SYS_creat
    add(nrs, SYS_creat);
#endif
    add(nrs, SYS_newfstatat);
#ifdef SYS_statx
    add(nrs, SYS_statx);
#endif
    add(nrs, SYS_readlinkat);
    add(nrs, SYS_faccessat);
#ifdef SYS_faccessat2
    add(nrs, SYS_faccessat2);
#endif
    add(nrs, SYS_statfs);

    // Namespace-changing and file-system mutation calls.
    add(nrs, SYS_unlinkat);
    add(nrs, SYS_mkdirat);
    add(nrs, SYS_mknodat);
    add(nrs, SYS_renameat);
#ifdef SYS_renameat2
    add(nrs, SYS_renameat2);
#endif
    add(nrs, SYS_linkat);
    add(nrs, SYS_symlinkat);
    add(nrs, SYS_fchmodat);
#ifdef SYS_fchmodat2
    add(nrs, SYS_fchmodat2);
#endif
    add(nrs, SYS_fchownat);
#ifdef SYS_fchown
    // aarch64 has the legacy fchown(2) number (libc's fchown(3), used by
    // GNU tar, calls it directly) even though fchownat is preferred.
    add(nrs, SYS_fchown);
#endif
    add(nrs, SYS_utimensat);
    add(nrs, SYS_truncate);

    // Signal-mask control. Android's app seccomp policy traps some syscalls
    // (for example setgid) and a blocked SIGSYS cannot be delivered: the
    // kernel kills the thread instead of running its handler. The guest (in
    // its libc startup) calls rt_sigprocmask(SIG_BLOCK, ~[], ...) and would
    // block SIGSYS. We intercept the mask syscall here and clear SIGSYS from
    // the requested set, the way fake-chroot-ng virtualizes it.
    add(nrs, SYS_rt_sigprocmask);

    // Directory listings of the synthesized special directories (/dev, ...).
#ifdef SYS_getdents64
    add(nrs, SYS_getdents64);
#endif

    // Credential identity (emulated only when --fake-id is active; otherwise
    // the notification is CONTINUE'd to the kernel).
#ifdef SYS_getuid
    add(nrs, SYS_getuid);
    add(nrs, SYS_geteuid);
    add(nrs, SYS_getgid);
    add(nrs, SYS_getegid);
    add(nrs, SYS_getresuid);
    add(nrs, SYS_getresgid);
    add(nrs, SYS_getgroups);
    add(nrs, SYS_setuid);
    add(nrs, SYS_setgid);
    add(nrs, SYS_setreuid);
    add(nrs, SYS_setregid);
    add(nrs, SYS_setresuid);
    add(nrs, SYS_setresgid);
    add(nrs, SYS_setfsuid);
    add(nrs, SYS_setfsgid);
    add(nrs, SYS_setgroups);
#endif
#ifdef SYS_seteuid
    add(nrs, SYS_seteuid);
    add(nrs, SYS_setegid);
#endif

    // Filesystem metadata and process-state calls that need special handling.
    add(nrs, SYS_getcwd);
    add(nrs, SYS_chdir);
#ifdef SYS_fchdir
    add(nrs, SYS_fchdir);
#endif
    add(nrs, SYS_chroot);
    add(nrs, SYS_execve);
#ifdef SYS_execveat
    add(nrs, SYS_execveat);
#endif

#if defined(__x86_64__)
    // The native x86_64 ABI still has the pre-*at syscalls. They are
    // translated to their *at equivalents by the supervisor.
    add(nrs, SYS_open);
    add(nrs, SYS_stat);
    add(nrs, SYS_lstat);
    add(nrs, SYS_access);
    add(nrs, SYS_readlink);
    add(nrs, SYS_rename);
    add(nrs, SYS_mkdir);
    add(nrs, SYS_rmdir);
    add(nrs, SYS_unlink);
    add(nrs, SYS_symlink);
    add(nrs, SYS_link);
    add(nrs, SYS_chmod);
    add(nrs, SYS_chown);
    add(nrs, SYS_lchown);
    add(nrs, SYS_mknod);
#endif

    std::sort(nrs.begin(), nrs.end());
    nrs.erase(std::unique(nrs.begin(), nrs.end()), nrs.end());
    return nrs;
}

int install_user_notif_filter(int* err) {
    std::vector<struct sock_filter> filter;

    // Verify the architecture first. Compat (32-bit) syscalls are rejected so
    // they cannot bypass the path translation.
    filter.push_back(BPF_STMT(BPF_LD | BPF_W | BPF_ABS,
                              offsetof(struct seccomp_data, arch)));
    filter.push_back(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, kAuditArch, 1, 0));
    filter.push_back(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS));
    filter.push_back(BPF_STMT(BPF_LD | BPF_W | BPF_ABS,
                              offsetof(struct seccomp_data, nr)));

#if defined(__x86_64__)
    // The x32 ABI uses the high bit in the syscall number. It is a different
    // pointer ABI and must not be allowed to bypass the filter.
    filter.push_back(BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, 0x40000000U, 0, 1));
    filter.push_back(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS));
#endif

    for (int nr : filtered_syscall_numbers()) {
        filter.push_back(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, static_cast<uint32_t>(nr), 0, 1));
        filter.push_back(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_USER_NOTIF));
    }
    filter.push_back(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW));

    struct sock_fprog program;
    program.len = static_cast<unsigned short>(filter.size());
    program.filter = filter.data();

    int fd = static_cast<int>(::syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER,
                                        SECCOMP_FILTER_FLAG_NEW_LISTENER, &program));
    if (fd < 0) {
        if (err) *err = errno;
        return -1;
    }
    return fd;
}

int send_fd_with_payload(int sock, int fd, const void* payload, size_t length) {
    struct iovec iov {
        const_cast<void*>(payload), length
    };
    char control[CMSG_SPACE(sizeof(int))];
    std::memset(control, 0, sizeof(control));
    struct msghdr msg {};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    if (fd >= 0) {
        msg.msg_control = control;
        msg.msg_controllen = sizeof(control);
        struct cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
        cmsg->cmsg_level = SOL_SOCKET;
        cmsg->cmsg_type = SCM_RIGHTS;
        cmsg->cmsg_len = CMSG_LEN(sizeof(int));
        std::memcpy(CMSG_DATA(cmsg), &fd, sizeof(fd));
    }
    ssize_t n;
    do {
        n = ::sendmsg(sock, &msg, MSG_NOSIGNAL);
    } while (n < 0 && errno == EINTR);
    if (n < 0) return -errno;
    if (static_cast<size_t>(n) != length) return -EIO;
    return 0;
}

int recv_fd_with_payload(int sock, void* payload, size_t length, int* fd) {
    if (fd) *fd = -1;
    struct iovec iov {
        payload, length
    };
    char control[CMSG_SPACE(sizeof(int))];
    std::memset(control, 0, sizeof(control));
    struct msghdr msg {};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control;
    msg.msg_controllen = sizeof(control);
    ssize_t n;
    do {
#ifdef MSG_CMSG_CLOEXEC
        n = ::recvmsg(sock, &msg, MSG_CMSG_CLOEXEC);
#else
        n = ::recvmsg(sock, &msg, 0);
#endif
    } while (n < 0 && errno == EINTR);
    if (n < 0) return -errno;
    if (static_cast<size_t>(n) != length) return -EIO;
    for (struct cmsghdr* cmsg = CMSG_FIRSTHDR(&msg); cmsg != nullptr;
         cmsg = CMSG_NXTHDR(&msg, cmsg)) {
        if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS &&
            cmsg->cmsg_len >= CMSG_LEN(sizeof(int))) {
            int received = -1;
            std::memcpy(&received, CMSG_DATA(cmsg), sizeof(received));
            if (fd) *fd = received;
            break;
        }
    }
    return 0;
}

}  // namespace sroot

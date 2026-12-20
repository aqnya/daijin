// SPDX-License-Identifier: MIT
// Internal declarations shared by the supervisor translation units.
#pragma once

#include "sroot/supervisor.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <linux/openat2.h>
#include <linux/seccomp.h>
#include <linux/stat.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <climits>
#include <map>
#include <set>
#include <csignal>
#include <cstdio>
#include <ctime>
#include <cstring>
#include <optional>
#include <vector>

#include "sroot/exec.hpp"
#include "sroot/memory.hpp"

#ifndef AT_EMPTY_PATH
#define AT_EMPTY_PATH 0x1000
#endif
#ifndef AT_EACCESS
#define AT_EACCESS 0x200
#endif
#ifndef O_PATH
#define O_PATH 010000000
#endif
#ifndef O_TMPFILE
#define O_TMPFILE 020200000
#endif
#ifndef SYS_openat2
#define SYS_openat2 437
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
#ifndef SECCOMP_USER_NOTIF_FLAG_CONTINUE
#define SECCOMP_USER_NOTIF_FLAG_CONTINUE (1UL << 0)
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
#ifndef RESOLVE_NO_XDEV
#define RESOLVE_NO_XDEV 0x01
#define RESOLVE_NO_MAGICLINKS 0x02
#define RESOLVE_NO_SYMLINKS 0x04
#define RESOLVE_BENEATH 0x08
#define RESOLVE_IN_ROOT 0x10
#define RESOLVE_CACHED 0x20
#endif


namespace sroot {

// Small helpers shared between the supervisor modules (supervisor_util.cpp).
size_t dirent64_reclen(size_t name_len);
bool name_is_number(const std::string& name);
pid_t read_proc_tgid(pid_t tid);
pid_t read_proc_ppid(pid_t pid);
std::set<pid_t> guest_pid_set(pid_t initial_child);
bool is_create_flags(uint64_t flags);

constexpr size_t kDirent64NameOffset = 19;  // 8 ino + 8 off + 2 reclen + 1 type
constexpr uint8_t kDtDir = 4;
constexpr uint8_t kDtChr = 2;
constexpr uint8_t kDtLnk = 10;

}  // namespace sroot

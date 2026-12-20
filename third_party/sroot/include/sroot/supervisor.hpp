// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include <sys/stat.h>

#include "sroot/common.hpp"
#include "sroot/config.hpp"
#include "sroot/path.hpp"

namespace sroot {

// A canonicalized view of one intercepted syscall.
struct Request {
    uint64_t id = 0;
    uint32_t tid = 0;  // thread that triggered the notification
    int nr = 0;
    uint64_t args[6] = {0, 0, 0, 0, 0, 0};
};

class Supervisor {
public:
    Supervisor(const Config& config, const PathResolver& paths, int listener_fd,
               pid_t initial_child);
    ~Supervisor();

    // Runs until the initial process and all of its reparented descendants
    // have exited. Returns the exit status the launcher should exit with.
    int run();

private:
    bool id_valid(uint64_t id) const;
    bool reply_value(const Request& request, uint64_t value);
    bool reply_error(const Request& request, int error);
    bool reply_continue(const Request& request);
    bool inject_fd(const Request& request, int local_fd, int newfd_flags, int* injected);
    bool inject_fd_send(const Request& request, int local_fd, int newfd_flags, int* injected);

    bool read_path(const Request& request, uint64_t address, std::string* path, int* err) const;
    ResolvedPath resolve_path(const Request& request, int dirfd, const std::string& path,
                              const ResolveOptions& options) const;

    void handle_request(const Request& request);

    void handle_openat(const Request& request, bool openat2);
    void handle_newfstatat(const Request& request);
    void handle_statx(const Request& request);
    void handle_readlinkat(const Request& request);
    void handle_faccessat(const Request& request, bool with_flags);
    void handle_statfs(const Request& request);
    void handle_unlinkat(const Request& request);
    void handle_mkdirat(const Request& request);
    void handle_mknodat(const Request& request);
    void handle_renameat(const Request& request, bool with_flags);
    void handle_linkat(const Request& request);
    void handle_symlinkat(const Request& request);
    void handle_fchmodat(const Request& request, bool with_flags);
    void handle_fchownat(const Request& request);
    void handle_utimensat(const Request& request);
    void handle_truncate(const Request& request);
    void handle_getcwd(const Request& request);
    void handle_chdir(const Request& request);
    void handle_chroot(const Request& request);
    void handle_execve(const Request& request);
    void handle_execveat(const Request& request);
    void handle_rt_sigprocmask(const Request& request);
    void handle_getdents64(const Request& request);
    void handle_fake_cred(const Request& request);
    void remap_stat_ids(struct stat* st) const;
    void remap_statx_ids(struct statx* stx) const;

    struct FakeCred {
        uint32_t ruid = 0, euid = 0, suid = 0, fsuid = 0;
        uint32_t rgid = 0, egid = 0, sgid = 0, fsgid = 0;
        std::vector<uint32_t> groups;
    };
    FakeCred& fake_cred_for(pid_t tid);

    // Opens host_path with tracee-compatible flags and injects the resulting
    // descriptor. Handles the kernels that reject O_PATH in ADDFD.
    void open_and_inject(const Request& request, const std::string& host_path, uint64_t flags,
                         uint64_t mode, bool is_creation, bool use_openat2);

    bool can_continue_host_path(const Request& request, const std::string& host_path) const;

    // Returns a host path to a patched copy of a static ELF executable if the
    // host traps its startup syscalls, or an empty string otherwise.
    std::string patched_static_executable(const std::string& host_path);
    void invalidate_static_patch(const std::string& host_path);
    void clear_static_patch_cache();
    void invalidate_filesystem_caches();

    std::vector<int> trapped_syscalls_;
    std::map<std::string, std::string> static_patch_cache_;

    const PathResolver& paths_;
    int listener_fd_;
    pid_t initial_child_;
    bool initial_done_ = false;
    int initial_status_ = 0;
    bool verbose_;
    bool fake_id_ = false;
    uint32_t fake_uid_ = 0;
    uint32_t fake_gid_ = 0;
    uid_t real_uid_ = 0;
    gid_t real_gid_ = 0;
    std::map<pid_t, FakeCred> fake_creds_;
    std::map<pid_t, pid_t> tid_to_tgid_;
};

}  // namespace sroot

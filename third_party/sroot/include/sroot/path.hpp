// SPDX-License-Identifier: MIT
#pragma once

#include <map>
#include <unordered_map>
#include <string>
#include <string_view>
#include <vector>

#include "sroot/common.hpp"

namespace sroot {

struct Bind {
    std::string guest;  // canonical virtual path, starts with '/'
    std::string host;   // canonical host path
};

struct ResolveOptions {
    bool follow_final = true;
    bool beneath = false;
    bool in_root = false;
    bool no_symlinks = false;
    // Some syscalls (unlink/rename) must not follow a trailing slash on a
    // symlink. Lookup syscalls (open/stat/readlink) do follow it.
    bool follow_trailing = true;
    // Let kernel magic links under a procfs bind be resolved by the host
    // kernel instead of userspace readlink emulation (openat2 RESOLVE_* flags
    // disable this).
    bool procfs_direct = true;
};

struct ResolvedPath {
    int error = 0;
    std::string host_path;
    // True when host_path came from an explicit host-backed namespace (the
    // procfs bind passthrough or the /@sroot/fd alias) rather than from
    // ordinary virtual-root resolution.
    bool passthrough = false;
};

class PathResolver {
public:
    PathResolver(std::string root, std::vector<Bind> binds, std::string shim_host_path,
                 std::string magic_prefix = "/@sroot", bool proc_enabled = true,
                 bool dev_enabled = true);

    bool valid() const { return error_ == 0; }
    int error() const { return error_; }

    ResolvedPath resolve_at(pid_t tid, int dirfd, std::string_view path,
                            const ResolveOptions& options) const;

    // Used by the launcher before a tracee exists. cwd_virtual is e.g. "/".
    ResolvedPath resolve_virtual(std::string_view cwd_virtual, std::string_view path,
                                 const ResolveOptions& options) const;

    // Maps a host path below the root or a bind source back to the virtual
    // namespace. Returns false when the host path is outside all mappings.
    bool host_to_virtual(const std::string& host_path, std::string* virtual_path) const;

    // Returns a host path for a canonical absolute virtual path.
    std::string host_for_virtual(const std::string& virtual_path) const;

    // True if execve/chdir may CONTINUE with this host path. The path is
    // resolved with realpath first, so "root/../x" never passes.
    bool host_path_allowed(const std::string& host_path) const;

    // Redirects resolution of original_host (the guest's glibc loader) to a
    // patched host copy and permits executing that copy.
    void set_loader_override(const std::string& original_host,
                             const std::string& patched_host);

    const std::string& root() const { return root_; }
    const std::string& shim_host_path() const { return shim_host_; }
    const std::string& magic_prefix() const { return magic_prefix_; }
    const std::vector<Bind>& binds() const { return binds_; }
    bool proc_enabled() const { return proc_enabled_; }
    bool dev_enabled() const { return dev_enabled_; }
    // True when the auto /dev whitelist was applied (no user bind covered /dev).
    bool dev_special_active() const { return dev_special_; }
    // Names the synthetic /dev directory should list (whitelist entries).
    const std::vector<std::string>& dev_dir_entries() const { return dev_dir_entries_; }
    // /dev/stdin -> /proc/self/fd/0 style aliases (name -> virtual target).
    bool dev_alias(const std::string& name, std::string* target) const;
    // Drop the cached AT_FDCWD cwd (called after chdir/fchdir is handled).
    void invalidate_cwd_cache() const {
        cwd_cache_tid_ = -1;
        cwd_cache_host_.clear();
    }
    // Drop cached guest-to-host path resolutions after filesystem mutations.
    void clear_path_cache() const { resolution_cache_.clear(); }

private:
    bool host_for_parts(bool virtual_ns, const std::vector<std::string>& parts,
                        std::string* out) const;
    bool classify_host_path(const std::string& host, bool* virtual_ns,
                            std::vector<std::string>* parts) const;
    bool get_dirfd_base(pid_t tid, int dirfd, bool* virtual_ns,
                        std::vector<std::string>* parts, int* err) const;
    ResolvedPath resolve_from(bool virtual_ns, std::vector<std::string> parts,
                              std::vector<std::string> scope,
                              std::vector<std::string> queue, bool require_dir,
                              const ResolveOptions& options) const;
    ResolvedPath resolve_magic(pid_t tid, std::string_view path,
                               const ResolveOptions& options) const;
    bool try_resolve_procfs(pid_t tid, std::string_view path, ResolvedPath* out) const;

    std::vector<std::string> root_parts_;
    std::vector<Bind> binds_;
    std::vector<std::vector<std::string>> bind_guest_parts_;
    std::vector<std::vector<std::string>> bind_host_parts_;
    std::vector<bool> bind_procfs_;
    mutable pid_t cwd_cache_tid_ = -1;
    mutable std::string cwd_cache_host_;
    // First guest/host component -> bind indexes (avoids scanning every bind
    // on each host_for_parts / classify_host_path call).
    std::unordered_map<std::string, std::vector<size_t>> bind_by_guest_first_;
    std::unordered_map<std::string, std::vector<size_t>> bind_by_host_first_;
    bool proc_enabled_ = true;
    bool dev_enabled_ = true;
    bool dev_special_ = false;
    std::vector<std::string> dev_dir_entries_;
    std::map<std::string, std::string> dev_aliases_;
    // Guest virtual path (+ options/base) -> resolved host path. Only paths
    // under the private rootfs are cached; dynamic bind mounts are excluded.
    mutable std::unordered_map<std::string, std::string> resolution_cache_;
    std::string root_;
    std::string shim_host_;
    std::string loader_original_host_;
    std::string loader_patched_host_;
    std::string magic_prefix_;
    int error_ = 0;
};

}  // namespace sroot

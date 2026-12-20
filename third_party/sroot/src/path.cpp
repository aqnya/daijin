// SPDX-License-Identifier: MIT
#include "sroot/path.hpp"

#include <fcntl.h>
#include <limits.h>
#include <sys/stat.h>
#include <sys/vfs.h>

#include <algorithm>
#include <cstdlib>
#include <deque>
#include <utility>

namespace sroot {
namespace {

constexpr unsigned long kProcSuperMagic = 0x9fa0UL;
constexpr unsigned long kSysfsMagic = 0x62656572UL;

ResolvedPath make_error(int err) {
    ResolvedPath result;
    result.error = err;
    return result;
}

ResolvedPath make_success(std::string host, bool passthrough = false) {
    ResolvedPath result;
    result.host_path = std::move(host);
    result.passthrough = passthrough;
    return result;
}

uint8_t resolution_cache_flags(const ResolveOptions& options) {
    return static_cast<uint8_t>((options.follow_final ? 1u : 0u) |
                                (options.follow_trailing ? 2u : 0u) |
                                (options.no_symlinks ? 4u : 0u) |
                                (options.procfs_direct ? 8u : 0u));
}

std::string make_resolution_cache_key(uint8_t flags, std::string_view base,
                                      std::string_view path) {
    std::string key;
    key.reserve(base.size() + path.size() + 3);
    key.push_back(static_cast<char>(flags));
    if (base.empty()) {
        key.push_back('A');
    } else {
        key.push_back('R');
        key.append(base.data(), base.size());
    }
    key.push_back('\0');
    key.append(path.data(), path.size());
    return key;
}

std::string join_virtual_parts(const std::vector<std::string>& parts) {
    if (parts.empty()) return "/";
    std::string result;
    for (const std::string& part : parts) {
        result.push_back('/');
        result.append(part);
    }
    return result;
}

}  // namespace

PathResolver::PathResolver(std::string root, std::vector<Bind> binds, std::string shim_host_path,
                           std::string magic_prefix, bool proc_enabled, bool dev_enabled)
    : proc_enabled_(proc_enabled), dev_enabled_(dev_enabled), magic_prefix_(std::move(magic_prefix)) {
    int err = 0;
    root_ = canonical_host_path(root, &err);
    if (root_.empty()) {
        error_ = err ? err : EINVAL;
        return;
    }
    struct stat st {};
    if (::stat(root_.c_str(), &st) != 0) {
        error_ = errno;
        return;
    }
    if (!S_ISDIR(st.st_mode)) {
        error_ = ENOTDIR;
        return;
    }
    if (!split_absolute_path(root_, &root_parts_, &err)) {
        error_ = err ? err : EINVAL;
        return;
    }

    if (magic_prefix_.empty() || magic_prefix_[0] != '/' || magic_prefix_.back() == '/') {
        error_ = EINVAL;
        return;
    }

    if (!shim_host_path.empty()) {
        std::string canonical = canonical_host_path(shim_host_path, &err);
        if (canonical.empty()) {
            error_ = err ? err : EINVAL;
            return;
        }
        if (::stat(canonical.c_str(), &st) != 0) {
            error_ = errno;
            return;
        }
        if (!S_ISREG(st.st_mode)) {
            error_ = EINVAL;
            return;
        }
        shim_host_ = std::move(canonical);
    }

    // ---- special directories: /proc and /dev -----------------------------
    // These are not user-visible binds: they make a rootfs usable without
    // requiring "--bind /proc:/proc --bind /dev:/dev". A user bind under the
    // same top-level directory wins and disables the automatic handling.
    bool proc_covered = false;
    bool dev_covered = false;
    bool sys_covered = false;
    for (const Bind& bind : binds) {
        std::string g = normalize_guest_path(bind.guest);
        size_t top_len = g.find('/', 1);
        std::string top = g.substr(0, top_len);
        if (top == "/proc") proc_covered = true;
        if (top == "/dev") dev_covered = true;
        if (top == "/sys") sys_covered = true;
    }

    if (proc_enabled && !proc_covered) {
        // Host /proc is a procfs (statfs f_type PROCFS_SUPER_MAGIC). The
        // existing procfs_direct path already rewrites /proc/self and
        // /proc/thread-self to the tracee's ids and lets the kernel resolve
        // the magic links.
        struct statfs pfs {};
        if (::statfs("/proc", &pfs) == 0 &&
            static_cast<unsigned long>(pfs.f_type) == kProcSuperMagic) {
            binds.push_back(Bind{"/proc", "/proc"});
        }
    }

    if (proc_enabled && !sys_covered) {
        // sysfs: a plain read-mostly view. No magic links / self rewriting.
        struct statfs sfs {};
        if (::statfs("/sys", &sfs) == 0 &&
            static_cast<unsigned long>(sfs.f_type) == kSysfsMagic) {
            binds.push_back(Bind{"/sys", "/sys"});
        }
    }

    if (dev_enabled && !dev_covered) {
        // A fixed whitelist of device nodes: everything else under /dev comes
        // from the rootfs itself. These are single-file binds to the host's
        // nodes (mknod needs privileges an app does not have).
        static const char* const kDevNames[] = {"null", "zero", "full", "random",
                                                 "urandom", "tty", "ptmx", "console"};
        for (const char* name : kDevNames) {
            std::string host = std::string("/dev/") + name;
            struct stat dst {};
            if (::stat(host.c_str(), &dst) != 0) continue;
            binds.push_back(Bind{std::string("/dev/") + name, host});
            dev_dir_entries_.push_back(name);
        }
        static const char* const kDevDirs[] = {"pts", "shm"};
        for (const char* name : kDevDirs) {
            std::string host = std::string("/dev/") + name;
            struct stat dst {};
            if (::stat(host.c_str(), &dst) != 0 || !S_ISDIR(dst.st_mode)) continue;
            binds.push_back(Bind{std::string("/dev/") + name, host});
            dev_dir_entries_.push_back(name);
        }
        // /dev/stdin etc are really procfs fd links, resolved relative to the
        // tracee (substituted in try_resolve_procfs).
        dev_aliases_["stdin"] = "/proc/self/fd/0";
        dev_aliases_["stdout"] = "/proc/self/fd/1";
        dev_aliases_["stderr"] = "/proc/self/fd/2";
        dev_aliases_["fd"] = "/proc/self/fd";
        for (const auto& kv : dev_aliases_) dev_dir_entries_.push_back(kv.first);
        dev_special_ = true;
    }

    binds_.reserve(binds.size());
    bind_guest_parts_.reserve(binds.size());
    bind_host_parts_.reserve(binds.size());
    bind_procfs_.reserve(binds.size());
    for (Bind& bind : binds) {
        if (bind.guest.empty() || bind.guest[0] != '/') {
            error_ = EINVAL;
            return;
        }
        std::string guest = normalize_guest_path(bind.guest);
        if (guest.empty()) {
            error_ = EINVAL;
            return;
        }
        if (guest == "/") {
            // The root itself is already mappable; an overlay at "/" makes the
            // command line ambiguous, so reject it.
            error_ = EINVAL;
            return;
        }
        std::string host = canonical_host_path(bind.host, &err);
        if (host.empty()) {
            error_ = err ? err : EINVAL;
            return;
        }
        if (::stat(host.c_str(), &st) != 0) {
            error_ = errno;
            return;
        }
        std::vector<std::string> guest_parts;
        std::vector<std::string> host_parts;
        if (!split_absolute_path(guest, &guest_parts, &err) ||
            !split_absolute_path(host, &host_parts, &err)) {
            error_ = err ? err : EINVAL;
            return;
        }
        struct statfs fs {};
        bool is_procfs = ::statfs(host.c_str(), &fs) == 0 &&
                         static_cast<unsigned long>(fs.f_type) == kProcSuperMagic;
        bind.guest = guest;
        bind.host = host;
        binds_.push_back(bind);
        bind_guest_parts_.push_back(std::move(guest_parts));
        bind_host_parts_.push_back(std::move(host_parts));
        bind_procfs_.push_back(is_procfs);
    }
    for (size_t i = 0; i < binds_.size(); ++i) {
        if (!bind_guest_parts_[i].empty())
            bind_by_guest_first_[bind_guest_parts_[i][0]].push_back(i);
        if (!bind_host_parts_[i].empty())
            bind_by_host_first_[bind_host_parts_[i][0]].push_back(i);
    }
}

bool PathResolver::host_for_parts(bool virtual_ns, const std::vector<std::string>& parts,
                                  std::string* out) const {
    if (!virtual_ns) {
        *out = join_host_path("/", parts);
        if (out->size() >= kPathMax) {
            errno = ENAMETOOLONG;
            return false;
        }
        return true;
    }

    const Bind* best = nullptr;
    const std::vector<std::string>* best_parts = nullptr;
    if (!parts.empty()) {
        auto found = bind_by_guest_first_.find(parts[0]);
        if (found != bind_by_guest_first_.end()) {
            for (size_t i : found->second) {
                const std::vector<std::string>& guest = bind_guest_parts_[i];
                if (guest.size() > parts.size()) continue;
                if (!path_has_prefix(parts, guest)) continue;
                if (best_parts == nullptr || guest.size() > best_parts->size()) {
                    best = &binds_[i];
                    best_parts = &guest;
                }
            }
        }
    }

    if (best != nullptr) {
        std::vector<std::string> suffix(parts.begin() + static_cast<long>(best_parts->size()),
                                        parts.end());
        *out = join_host_path(best->host, suffix);
    } else {
        *out = join_host_path(root_, parts);
    }
    if (out->size() >= kPathMax) {
        errno = ENAMETOOLONG;
        return false;
    }
    return true;
}

bool PathResolver::classify_host_path(const std::string& host, bool* virtual_ns,
                                      std::vector<std::string>* parts) const {
    if (host.empty() || host[0] != '/') return false;

    // Fast path: the host is below the virtual root and no bind has a host
    // path starting with the same first component (the common case for a
    // dirfd/cwd lookup).  Skip the full component split + bind scan.
    {
        size_t slash = host.find('/', 1);
        std::string first = host.substr(1, slash == std::string::npos ? std::string::npos : slash - 1);
        if (bind_by_host_first_.find(first) == bind_by_host_first_.end() &&
            host.compare(0, root_.size(), root_) == 0 &&
            (host.size() == root_.size() || host[root_.size()] == '/' || root_ == "/")) {
            *virtual_ns = true;
            *parts = split_components(std::string_view(host).substr(root_.size()));
            return true;
        }
    }

    std::vector<std::string> host_parts = split_components(host);

    const std::vector<std::string>* best_host = nullptr;
    std::vector<std::string> best_parts;
    if (path_has_prefix(host_parts, root_parts_)) {
        best_host = &root_parts_;
        best_parts.assign(host_parts.begin() + static_cast<long>(root_parts_.size()),
                          host_parts.end());
    }

    // A bind source may live outside the root directory. It still needs to map
    // back to its virtual mount point when it is reached through a dirfd/cwd.
    if (!host_parts.empty()) {
        auto found = bind_by_host_first_.find(host_parts[0]);
        if (found != bind_by_host_first_.end()) {
            for (size_t i : found->second) {
                const std::vector<std::string>& hp = bind_host_parts_[i];
                if (hp.size() > host_parts.size()) continue;
                if (!path_has_prefix(host_parts, hp)) continue;
                if (best_host != nullptr && hp.size() <= best_host->size()) continue;
                std::vector<std::string> guest_parts = bind_guest_parts_[i];
                guest_parts.insert(guest_parts.end(),
                                   host_parts.begin() + static_cast<long>(hp.size()),
                                   host_parts.end());
                best_host = &hp;
                best_parts = std::move(guest_parts);
            }
        }
    }

    if (best_host == nullptr) return false;
    *virtual_ns = true;
    *parts = std::move(best_parts);
    return true;
}

bool PathResolver::get_dirfd_base(pid_t tid, int dirfd, bool* virtual_ns,
                                  std::vector<std::string>* parts, int* err) const {
    std::string host;
    int link_err = 0;
    if (dirfd == AT_FDCWD) {
        if (cwd_cache_tid_ == tid && !cwd_cache_host_.empty()) {
            host = cwd_cache_host_;
        } else {
            if (!readlink_path(proc_path(tid, "/cwd"), &host, &link_err)) {
                *err = link_err;
                return false;
            }
            cwd_cache_tid_ = tid;
            cwd_cache_host_ = host;
        }
    } else if (dirfd >= 0) {
        if (!readlink_path(proc_path(tid, "/fd/" + std::to_string(dirfd)), &host, &link_err)) {
            *err = (link_err == ENOENT) ? EBADF : link_err;
            return false;
        }
    } else {
        *err = EBADF;
        return false;
    }

    if (host.empty() || host[0] != '/') {
        *err = ENOTDIR;
        return false;
    }

    if (!classify_host_path(host, virtual_ns, parts)) {
        *err = ENOENT;
        return false;
    }

    struct stat st {};
    if (::stat(host.c_str(), &st) != 0) {
        *err = errno;
        return false;
    }
    if (!S_ISDIR(st.st_mode)) {
        *err = ENOTDIR;
        return false;
    }
    return true;
}

ResolvedPath PathResolver::resolve_magic(pid_t tid, std::string_view path,
                                         const ResolveOptions& options) const {
    const std::string prefix = magic_prefix_;
    if (path.size() < prefix.size() || path.compare(0, prefix.size(), prefix) != 0) {
        return make_error(ENOENT);
    }
    if (path.size() > prefix.size() && path[prefix.size()] != '/') {
        return make_error(ENOENT);
    }
    std::string rest(path.substr(prefix.size()));
    std::vector<std::string> comps = split_components(rest);
    if (comps.empty()) return make_error(ENOENT);

    if (comps[0] == "shim") {
        if (comps.size() != 1 || shim_host_.empty()) return make_error(ENOENT);
        if (path.back() == '/') {
            // A trailing slash on a regular file is not a directory.
            return make_error(ENOTDIR);
        }
        return make_success(shim_host_, true);
    }

    if (comps[0] == "fd") {
        if (tid <= 0 || comps.size() < 2) return make_error(ENOENT);
        char* end = nullptr;
        errno = 0;
        long value = std::strtol(comps[1].c_str(), &end, 10);
        if (errno != 0 || end == comps[1].c_str() || *end != '\0' || value < 0 || value > INT_MAX) {
            return make_error(EBADF);
        }
        std::string host = proc_path(tid, "/fd/" + std::to_string(value));
        if (comps.size() == 2) {
            if (path.back() == '/') host.push_back('/');
            return make_success(host, true);
        }
        std::vector<std::string> base_parts;
        int err = 0;
        if (!split_absolute_path(host, &base_parts, &err)) return make_error(err ? err : EINVAL);
        std::vector<std::string> suffix(comps.begin() + 2, comps.end());
        bool require_dir = !path.empty() && path.back() == '/';
        ResolveOptions host_options = options;
        host_options.beneath = false;
        host_options.in_root = false;
        return resolve_from(false, base_parts, {}, suffix, require_dir, host_options);
    }

    return make_error(ENOENT);
}

ResolvedPath PathResolver::resolve_from(bool virtual_ns, std::vector<std::string> parts,
                                        std::vector<std::string> scope,
                                        std::vector<std::string> queue, bool require_dir,
                                        const ResolveOptions& options) const {
    std::deque<std::string> pending(queue.begin(), queue.end());
    size_t links = 0;

    auto with_trailing = [&](std::string host) {
        if (!loader_patched_host_.empty() && host == loader_original_host_) {
            host = loader_patched_host_;
        }
        if (require_dir && !host.empty() && host.back() != '/') host.push_back('/');
        return make_success(std::move(host));
    };

    while (!pending.empty()) {
        std::string comp = std::move(pending.front());
        pending.pop_front();

        if (comp == ".") {
            continue;
        }
        if (comp == "..") {
            if (parts.size() > scope.size()) {
                parts.pop_back();
            } else if (options.beneath) {
                return make_error(EXDEV);
            }
            continue;
        }

        bool final = pending.empty();
        std::vector<std::string> candidate = parts;
        candidate.push_back(comp);

        std::string host;
        if (!host_for_parts(virtual_ns, candidate, &host)) {
            return make_error(errno);
        }

        struct stat st {};
        if (::lstat(host.c_str(), &st) != 0) {
            int err = errno;
            if (err == ENOENT && final) {
                return with_trailing(host);
            }
            return make_error(err);
        }

        if (S_ISLNK(st.st_mode)) {
            if (++links > kMaxSymlinks) return make_error(ELOOP);
            if (options.no_symlinks) return make_error(ELOOP);

            bool follow = options.follow_final;
            if (final && require_dir && options.follow_trailing) follow = true;
            if (final && !follow) {
                return with_trailing(host);
            }

            std::string target;
            int err = 0;
            if (!readlink_path(host, &target, &err)) {
                return make_error(err ? err : EINVAL);
            }
            if (target.empty()) return make_error(ENOENT);

            // proot --link2symlink stores absolute symlinks pointing at the
            // host path of a file inside the rootfs. Map those targets back to
            // guest-absolute paths so rootfs trees extracted that way work
            // under sroot too.
            if (target[0] == '/' && !root_.empty() && root_ != "/" &&
                target.size() >= root_.size() &&
                target.compare(0, root_.size(), root_) == 0 &&
                (target.size() == root_.size() || target[root_.size()] == '/')) {
                target = target.substr(root_.size());
                if (target.empty()) target = "/";
            }

            bool target_abs = target[0] == '/';
            bool target_dir = target.back() == '/';
            std::vector<std::string> target_parts = split_components(target);

            if (target_abs) {
                if (options.beneath) return make_error(EXDEV);
                if (options.in_root) {
                    parts = scope;
                } else {
                    parts.clear();
                }
            }

            std::deque<std::string> next(target_parts.begin(), target_parts.end());
            next.insert(next.end(), pending.begin(), pending.end());
            pending.swap(next);

            if (target_dir && pending.empty()) {
                require_dir = true;
            }
            continue;
        }

        if (final) {
            return with_trailing(host);
        }
        if (!S_ISDIR(st.st_mode)) {
            return make_error(ENOTDIR);
        }
        parts.push_back(comp);
    }

    std::string host;
    if (!host_for_parts(virtual_ns, parts, &host)) {
        return make_error(errno);
    }
    return with_trailing(host);
}

bool PathResolver::try_resolve_procfs(pid_t tid, std::string_view path, ResolvedPath* out) const {
    if (tid <= 0) return false;
    std::vector<std::string> parts = split_components(path);
    if (parts.empty()) return false;

    bool under_procfs = false;
    for (size_t i = 0; i < binds_.size(); ++i) {
        if (!bind_procfs_[i]) continue;
        if (path_has_prefix(parts, bind_guest_parts_[i])) {
            under_procfs = true;
            break;
        }
    }
    if (!under_procfs) return false;

    // Magic links such as /proc/self/fd/N are interpreted by the kernel
    // relative to the process doing the lookup.  The supervisor is a different
    // process, so substitute the tracee's ids and let the host kernel do the
    // rest.  Components containing "." or ".." go through the ordinary path
    // resolver, because collapsing them lexically would change magic-link
    // semantics.
    for (const std::string& part : parts) {
        if (part == "." || part == "..") return false;
    }

    pid_t tgid = tid;
    std::string status;
    int status_err = 0;
    if (read_file_prefix(proc_path(tid, "/status"), 8192, &status, &status_err)) {
        size_t pos = status.find("Tgid:");
        if (pos != std::string::npos) {
            pos += 5;
            while (pos < status.size() && (status[pos] == ' ' || status[pos] == '\t')) ++pos;
            char* end = nullptr;
            long value = std::strtol(status.c_str() + pos, &end, 10);
            if (end != status.c_str() + pos && value > 0 && value <= INT_MAX) {
                tgid = static_cast<pid_t>(value);
            }
        }
    }

    for (std::string& part : parts) {
        if (part == "self") {
            part = std::to_string(static_cast<long long>(tgid));
        } else if (part == "thread-self") {
            part = std::to_string(static_cast<long long>(tid));
        }
    }

    std::string host;
    if (!host_for_parts(true, parts, &host)) {
        out->error = errno;
        out->host_path.clear();
        return true;
    }
    if (!path.empty() && path.back() == '/' && !host.empty() && host.back() != '/') host.push_back('/');
    out->error = 0;
    out->host_path = std::move(host);
    out->passthrough = true;
    return true;
}

ResolvedPath PathResolver::resolve_at(pid_t tid, int dirfd, std::string_view path,
                                      const ResolveOptions& options) const {
    if (!valid()) return make_error(error_);
    if (path.empty()) return make_error(ENOENT);
    if (path.size() >= kPathMax) return make_error(ENAMETOOLONG);

    bool absolute = path[0] == '/';
    bool scoped = options.beneath || options.in_root;
    bool require_dir = path.back() == '/';

    if (absolute && !scoped && dev_special_) {
        // /dev/stdin -> /proc/self/fd/0, /dev/fd -> /proc/self/fd
        std::vector<std::string> comps = split_components(path);
        if (comps.size() >= 2 && comps[0] == "dev") {
            std::string target;
            if (dev_alias(comps[1], &target)) {
                std::string rewritten = target;
                for (size_t i = 2; i < comps.size(); ++i) rewritten += "/" + comps[i];
                if (!path.empty() && path.back() == '/') rewritten.push_back('/');
                return resolve_at(tid, AT_FDCWD, rewritten, options);
            }
        }
    }

    if (absolute && !scoped) {
        if (path.size() >= magic_prefix_.size() &&
            path.compare(0, magic_prefix_.size(), magic_prefix_) == 0) {
            return resolve_magic(tid, path, options);
        }
        if (!options.no_symlinks && options.procfs_direct) {
            ResolvedPath procfs;
            if (try_resolve_procfs(tid, path, &procfs)) return procfs;
        }

        bool cacheable = !options.no_symlinks && !options.beneath && !options.in_root;
        std::string cache_key;
        if (cacheable) {
            // Do not cache paths under a bind mount (e.g. /proc, /sys, /dev):
            // their contents can change without a guest filesystem mutation.
            std::string_view path_view(path);
            size_t start = 1;
            while (start < path_view.size() && path_view[start] == '/') ++start;
            size_t slash = path_view.find('/', start);
            std::string first(path_view.substr(
                start, slash == std::string_view::npos ? std::string_view::npos : slash - start));
            if (!first.empty() &&
                bind_by_guest_first_.find(first) == bind_by_guest_first_.end()) {
                cache_key = make_resolution_cache_key(resolution_cache_flags(options), {}, path);
                auto cached = resolution_cache_.find(cache_key);
                if (cached != resolution_cache_.end()) {
                    return make_success(cached->second);
                }
            } else if (first.empty() && path == "/") {
                cache_key = make_resolution_cache_key(resolution_cache_flags(options), {}, path);
                auto cached = resolution_cache_.find(cache_key);
                if (cached != resolution_cache_.end()) {
                    return make_success(cached->second);
                }
            }
        }

        std::vector<std::string> queue = split_components(path);
        ResolvedPath resolved = resolve_from(true, {}, {}, std::move(queue), require_dir, options);
        if (!cache_key.empty() && resolved.error == 0) {
            if (resolution_cache_.size() >= 8192) resolution_cache_.clear();
            resolution_cache_.emplace(std::move(cache_key), resolved.host_path);
        }
        return resolved;
    }

    if (absolute && options.beneath) {
        return make_error(EXDEV);
    }

    bool base_virtual = true;
    std::vector<std::string> base_parts;
    int err = 0;
    if (!get_dirfd_base(tid, dirfd, &base_virtual, &base_parts, &err)) {
        return make_error(err);
    }

    if (absolute) {
        // The only remaining absolute case is RESOLVE_IN_ROOT.
        std::vector<std::string> queue = split_components(path);
        if (options.beneath) return make_error(EXDEV);
        return resolve_from(base_virtual, base_parts, base_parts, std::move(queue), require_dir,
                            options);
    }

    bool cacheable = base_virtual && !options.no_symlinks && !options.beneath &&
                     !options.in_root;
    std::string cache_key;
    if (cacheable) {
        bool under_bind = false;
        if (!base_parts.empty()) {
            under_bind = bind_by_guest_first_.find(base_parts[0]) != bind_by_guest_first_.end();
        }
        if (!under_bind) {
            std::string base = join_virtual_parts(base_parts);
            cache_key = make_resolution_cache_key(resolution_cache_flags(options), base, path);
            auto cached = resolution_cache_.find(cache_key);
            if (cached != resolution_cache_.end()) {
                return make_success(cached->second);
            }
        }
    }

    std::vector<std::string> queue = split_components(path);
    std::vector<std::string> scope;
    if (scoped) scope = base_parts;
    ResolvedPath resolved = resolve_from(base_virtual, base_parts, std::move(scope),
                                         std::move(queue), require_dir, options);
    if (!cache_key.empty() && resolved.error == 0) {
        if (resolution_cache_.size() >= 8192) resolution_cache_.clear();
        resolution_cache_.emplace(std::move(cache_key), resolved.host_path);
    }
    return resolved;
}

ResolvedPath PathResolver::resolve_virtual(std::string_view cwd_virtual, std::string_view path,
                                           const ResolveOptions& options) const {
    if (!valid()) return make_error(error_);
    if (path.empty()) return make_error(ENOENT);
    if (path.size() >= kPathMax) return make_error(ENAMETOOLONG);

    bool absolute = path[0] == '/';
    bool scoped = options.beneath || options.in_root;
    bool require_dir = path.back() == '/';

    if (absolute && !scoped) {
        if (path.size() >= magic_prefix_.size() &&
            path.compare(0, magic_prefix_.size(), magic_prefix_) == 0) {
            return resolve_magic(-1, path, options);
        }
        return resolve_from(true, {}, {}, split_components(path), require_dir, options);
    }
    if (absolute && options.beneath) {
        return make_error(EXDEV);
    }

    std::string normalized = normalize_guest_path(cwd_virtual);
    if (normalized.empty()) return make_error(EINVAL);
    std::vector<std::string> base_parts = split_components(normalized);

    std::string base_host;
    if (!host_for_parts(true, base_parts, &base_host)) return make_error(errno);
    struct stat st {};
    if (::stat(base_host.c_str(), &st) != 0) return make_error(errno);
    if (!S_ISDIR(st.st_mode)) return make_error(ENOTDIR);

    if (absolute) {
        if (options.beneath) return make_error(EXDEV);
        return resolve_from(true, base_parts, base_parts, split_components(path), require_dir,
                            options);
    }

    std::vector<std::string> scope;
    if (scoped) scope = base_parts;
    return resolve_from(true, base_parts, std::move(scope), split_components(path), require_dir,
                        options);
}

bool PathResolver::dev_alias(const std::string& name, std::string* target) const {
    auto it = dev_aliases_.find(name);
    if (it == dev_aliases_.end()) return false;
    *target = it->second;
    return true;
}

bool PathResolver::host_to_virtual(const std::string& host_path, std::string* virtual_path) const {
    bool virtual_ns = false;
    std::vector<std::string> parts;
    if (!classify_host_path(host_path, &virtual_ns, &parts) || !virtual_ns) return false;
    std::string result = "/";
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) result.push_back('/');
        result += parts[i];
    }
    *virtual_path = std::move(result);
    return true;
}

std::string PathResolver::host_for_virtual(const std::string& virtual_path) const {
    if (virtual_path.empty() || virtual_path[0] != '/') return {};
    std::vector<std::string> parts = split_components(virtual_path);
    std::string host;
    if (!host_for_parts(true, parts, &host)) return {};
    return host;
}

bool PathResolver::host_path_allowed(const std::string& host_path) const {
    int err = 0;
    std::string canonical = canonical_host_path(host_path, &err);
    if (canonical.empty()) return false;
    if (!loader_patched_host_.empty() && canonical == loader_patched_host_) return true;
    if (host_path_under(canonical, root_)) return true;
    for (const Bind& bind : binds_) {
        if (host_path_under(canonical, bind.host)) return true;
    }
    return false;
}

void PathResolver::set_loader_override(const std::string& original_host,
                                       const std::string& patched_host) {
    loader_original_host_ = original_host;
    loader_patched_host_ = patched_host;
    resolution_cache_.clear();
}

}  // namespace sroot

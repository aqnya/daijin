// SPDX-License-Identifier: MIT
#include "sroot/exec.hpp"

#include <elf.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <vector>

namespace sroot {
namespace {

constexpr int kMaxInterpDepth = 4;

bool pread_full(int fd, void* buffer, size_t length, off_t offset) {
    size_t done = 0;
    while (done < length) {
        ssize_t n = ::pread(fd, static_cast<char*>(buffer) + done, length - done,
                            offset + static_cast<off_t>(done));
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) {
            errno = ENOEXEC;
            return false;
        }
        done += static_cast<size_t>(n);
    }
    return true;
}

std::string basename_of(const std::string& path) {
    size_t pos = path.find_last_of('/');
    return pos == std::string::npos ? path : path.substr(pos + 1);
}

bool interpreter_supports_argv0(const std::string& interpreter) {
    std::string name = basename_of(interpreter);
    return name.rfind("ld-linux", 0) == 0 || name.rfind("ld-musl", 0) == 0;
}

bool is_executable_regular(const std::string& host, int* err) {
    struct stat st {};
    if (::stat(host.c_str(), &st) != 0) {
        if (err) *err = errno;
        return false;
    }
    if (!S_ISREG(st.st_mode)) {
        if (err) *err = EACCES;
        return false;
    }
    if (::access(host.c_str(), X_OK) != 0) {
        if (err) *err = errno;
        return false;
    }
    return true;
}

}  // namespace

LibcKind host_libc_kind() {
#if defined(__BIONIC__)
    return LibcKind::Bionic;
#elif defined(__GLIBC__)
    return LibcKind::Glibc;
#else
    return LibcKind::Musl;
#endif
}

const char* libc_kind_name(LibcKind kind) {
    switch (kind) {
        case LibcKind::Bionic:
            return "bionic";
        case LibcKind::Glibc:
            return "glibc";
        case LibcKind::Musl:
            return "musl";
        default:
            return "unknown";
    }
}

LibcKind classify_loader(const std::string& loader_path) {
    const std::string name = basename_of(loader_path);
    if (name.find("ld-musl") != std::string::npos) return LibcKind::Musl;
    if (name.find("ld-linux") != std::string::npos || name == "ld.so" || name == "ld.so.1") {
        return LibcKind::Glibc;
    }
    if (name.find("linker64") != std::string::npos || name == "linker") {
        return LibcKind::Bionic;
    }
    return LibcKind::Unknown;
}

bool read_elf_interpreter(int fd, std::string* interpreter, bool* is_elf, int* err) {
    interpreter->clear();
    *is_elf = false;
    Elf64_Ehdr eh {};
    if (!pread_full(fd, &eh, sizeof(eh), 0)) {
        if (err) *err = errno ? errno : ENOEXEC;
        return false;
    }
    if (std::memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0) {
        return true;
    }
    *is_elf = true;
    if (eh.e_ident[EI_CLASS] != ELFCLASS64 || eh.e_ident[EI_DATA] != ELFDATA2LSB ||
        (eh.e_type != ET_EXEC && eh.e_type != ET_DYN)) {
        if (err) *err = ENOEXEC;
        return false;
    }
    if (eh.e_phentsize < sizeof(Elf64_Phdr) || eh.e_phnum > 1024) {
        if (err) *err = ENOEXEC;
        return false;
    }
    if (eh.e_phnum == 0) return true;

    uint64_t ph_size = static_cast<uint64_t>(eh.e_phentsize) * eh.e_phnum;
    if (ph_size > 4 * 1024 * 1024) {
        if (err) *err = ENOEXEC;
        return false;
    }
    std::vector<char> table(static_cast<size_t>(ph_size));
    if (!pread_full(fd, table.data(), table.size(), static_cast<off_t>(eh.e_phoff))) {
        if (err) *err = errno ? errno : ENOEXEC;
        return false;
    }
    for (uint16_t i = 0; i < eh.e_phnum; ++i) {
        Elf64_Phdr ph {};
        std::memcpy(&ph, table.data() + static_cast<size_t>(i) * eh.e_phentsize, sizeof(ph));
        if (ph.p_type != PT_INTERP) continue;
        if (ph.p_filesz == 0 || ph.p_filesz >= kPathMax) {
            if (err) *err = ENOEXEC;
            return false;
        }
        std::vector<char> buffer(static_cast<size_t>(ph.p_filesz) + 1);
        if (!pread_full(fd, buffer.data(), static_cast<size_t>(ph.p_filesz),
                        static_cast<off_t>(ph.p_offset))) {
            if (err) *err = errno ? errno : ENOEXEC;
            return false;
        }
        buffer[static_cast<size_t>(ph.p_filesz)] = '\0';
        size_t length = std::strlen(buffer.data());
        if (length == 0) {
            if (err) *err = ENOEXEC;
            return false;
        }
        interpreter->assign(buffer.data(), length);
        return true;
    }
    return true;
}

bool read_shebang(int fd, std::string* interpreter, std::string* optional_arg, bool* is_script,
                  int* err) {
    interpreter->clear();
    optional_arg->clear();
    *is_script = false;
    char buffer[256] = {0};
    ssize_t n = ::pread(fd, buffer, sizeof(buffer) - 1, 0);
    if (n < 0) {
        if (err) *err = errno;
        return false;
    }
    if (n < 2 || buffer[0] != '#' || buffer[1] != '!') return true;

    size_t end = 0;
    while (end < static_cast<size_t>(n) && buffer[end] != '\n' && buffer[end] != '\0') ++end;
    size_t i = 2;
    while (i < end && (buffer[i] == ' ' || buffer[i] == '\t')) ++i;
    size_t start = i;
    while (i < end && buffer[i] != ' ' && buffer[i] != '\t') ++i;
    if (start == i) return true;
    interpreter->assign(buffer + start, i - start);

    while (i < end && (buffer[i] == ' ' || buffer[i] == '\t')) ++i;
    size_t arg_start = i;
    while (i < end) ++i;
    while (i > arg_start && (buffer[i - 1] == ' ' || buffer[i - 1] == '\t')) --i;
    if (i > arg_start) optional_arg->assign(buffer + arg_start, i - arg_start);
    *is_script = true;
    return true;
}

ExecPlanner::ExecPlanner(const PathResolver& paths, std::string cwd, std::string env_path)
    : paths_(paths), cwd_(std::move(cwd)), env_path_(std::move(env_path)) {
    if (env_path_.empty()) {
        env_path_ = "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin";
    }
}

bool ExecPlanner::find_command(const std::string& command, std::string* virtual_path,
                               int* err) const {
    if (command.empty()) {
        if (err) *err = ENOENT;
        return false;
    }

    auto accept = [&](const std::string& host) -> bool {
        struct stat st {};
        if (::stat(host.c_str(), &st) != 0) return false;
        if (!S_ISREG(st.st_mode)) return false;
        if (::access(host.c_str(), X_OK) != 0) return false;
        std::string virtual_name;
        if (!paths_.host_to_virtual(host, &virtual_name)) return false;
        *virtual_path = std::move(virtual_name);
        return true;
    };

    if (command.find('/') != std::string::npos) {
        ResolveOptions options;
        options.follow_final = true;
        ResolvedPath resolved = paths_.resolve_virtual(cwd_, command, options);
        if (resolved.error) {
            if (err) *err = resolved.error;
            return false;
        }
        if (!accept(resolved.host_path)) {
            if (err) *err = EACCES;
            return false;
        }
        return true;
    }

    int saved_err = ENOENT;
    size_t start = 0;
    for (;;) {
        size_t colon = env_path_.find(':', start);
        std::string dir = env_path_.substr(start, colon == std::string::npos ? std::string::npos
                                                                            : colon - start);
        std::string base = dir.empty() ? "." : dir;
        std::string candidate;
        if (base[0] == '/') {
            candidate = base;
            if (candidate.back() != '/') candidate.push_back('/');
            candidate += command;
        } else {
            candidate = cwd_;
            if (candidate.empty() || candidate.back() != '/') candidate.push_back('/');
            candidate += base;
            if (candidate.back() != '/') candidate.push_back('/');
            candidate += command;
        }
        ResolveOptions options;
        options.follow_final = true;
        ResolvedPath resolved = paths_.resolve_virtual(cwd_, candidate, options);
        if (!resolved.error) {
            if (accept(resolved.host_path)) return true;
            saved_err = EACCES;
        } else if (resolved.error != ENOENT && resolved.error != ENOTDIR) {
            saved_err = resolved.error;
        }
        if (colon == std::string::npos) break;
        start = colon + 1;
    }
    if (err) *err = saved_err;
    return false;
}

bool ExecPlanner::plan(const std::string& virtual_path, const std::vector<std::string>& argv,
                       ExecPlan* out, int* err) const {
    return plan_exec(virtual_path, argv, 0, {}, out, err);
}

bool ExecPlanner::plan_exec(const std::string& virtual_path,
                            const std::vector<std::string>& argv, int depth,
                            const std::vector<int>& inherited, ExecPlan* out, int* err) const {
    if (depth > kMaxInterpDepth) {
        if (err) *err = ELOOP;
        return false;
    }

    ResolveOptions options;
    options.follow_final = true;
    ResolvedPath resolved = paths_.resolve_virtual(cwd_, virtual_path, options);
    if (resolved.error) {
        if (err) *err = resolved.error;
        return false;
    }
    const std::string host = resolved.host_path;

    int exec_err = 0;
    if (!is_executable_regular(host, &exec_err)) {
        if (err) *err = exec_err;
        return false;
    }

    UniqueFd fd(::open(host.c_str(), O_RDONLY | O_CLOEXEC));
    if (!fd.valid()) {
        if (err) *err = errno;
        return false;
    }

    std::string interp;
    std::string shebang_arg;
    bool is_script = false;
    if (!read_shebang(fd.get(), &interp, &shebang_arg, &is_script, err)) return false;

    if (is_script) {
        std::vector<std::string> interp_argv;
        interp_argv.push_back(interp);
        if (!shebang_arg.empty()) interp_argv.push_back(shebang_arg);
        // The interpreter opens the script itself, so seccomp translates this
        // path.  Passing the original virtual path (instead of an fd alias)
        // also preserves the shell's $0.
        interp_argv.push_back(virtual_path);
        interp_argv.insert(interp_argv.end(), argv.begin() + (argv.empty() ? 0 : 1), argv.end());

        ExecPlan recursive;
        int recursive_err = 0;
        if (plan_exec(interp, interp_argv, depth + 1, inherited, &recursive, &recursive_err)) {
            if (recursive.libc == LibcKind::Unknown) recursive.libc = classify_loader(interp);
            *out = std::move(recursive);
            return true;
        }
        if (recursive_err != ENOENT && recursive_err != ENOTDIR) {
            if (err) *err = recursive_err;
            return false;
        }
        // Fall back to the kernel's shebang handling. It may be able to use an
        // interpreter present in the host namespace (notably Termux's linker).
        out->host_executable = host;
        out->argv = argv;
        out->inherited_fds = inherited;
        out->libc = host_libc_kind();
        return true;
    }

    bool is_elf = false;
    if (!read_elf_interpreter(fd.get(), &interp, &is_elf, err)) return false;
    if (!is_elf) {
        out->host_executable = host;
        out->argv = argv;
        out->inherited_fds = inherited;
        out->libc = LibcKind::Unknown;
        return true;
    }

    if (interp.empty()) {
        out->host_executable = host;
        out->argv = argv;
        out->inherited_fds = inherited;
        out->static_elf = true;
        out->libc = LibcKind::Unknown;
        return true;
    }

    // Prefer the interpreter inside the virtual root. If it is not present
    // there, let the kernel try the host-visible interpreter (useful for
    // Android/Termux binaries whose linker lives in /system/bin).
    ResolveOptions interp_options;
    interp_options.follow_final = true;
    ResolvedPath interp_resolved = paths_.resolve_virtual(cwd_, interp, interp_options);
    if (interp_resolved.error) {
        if (interp_resolved.error == ENOENT || interp_resolved.error == ENOTDIR) {
            out->host_executable = host;
            out->argv = argv;
            out->inherited_fds = inherited;
            out->libc = host_libc_kind();
            return true;
        }
        if (err) *err = interp_resolved.error;
        return false;
    }
    if (!is_executable_regular(interp_resolved.host_path, err)) return false;

    std::vector<int> added;
    if (::fcntl(fd.get(), F_SETFD, 0) != 0) {
        if (err) *err = errno;
        return false;
    }
    int target_fd = fd.release();
    added.push_back(target_fd);
    // The dynamic linker derives $ORIGIN from the path passed for the program
    // (DT_RPATH entries like "$ORIGIN/../lib", as java uses).  Prefer the
    // canonical guest path over the /@sroot/fd/N alias so $ORIGIN is right;
    // fall back to the alias if it cannot be mapped back.
    std::string target_arg;
    {
        std::string canonical_virtual;
        if (paths_.host_to_virtual(host, &canonical_virtual) && !canonical_virtual.empty()) {
            target_arg = canonical_virtual;
        } else {
            target_arg = paths_.magic_prefix() + "/fd/" + std::to_string(target_fd);
        }
    }

    std::vector<std::string> loader_argv;
    loader_argv.push_back(interp);
    if (interpreter_supports_argv0(interp) && !argv.empty()) {
        loader_argv.push_back("--argv0");
        loader_argv.push_back(argv[0]);
    }
    loader_argv.push_back(target_arg);
    if (argv.size() > 1) {
        loader_argv.insert(loader_argv.end(), argv.begin() + 1, argv.end());
    }

    std::vector<int> next_inherited = inherited;
    next_inherited.insert(next_inherited.end(), added.begin(), added.end());

    ExecPlan recursive;
    int recursive_err = 0;
    if (plan_exec(interp, loader_argv, depth + 1, next_inherited, &recursive, &recursive_err)) {
        if (recursive.libc == LibcKind::Unknown) recursive.libc = classify_loader(interp);
        *out = std::move(recursive);
        return true;
    }
    for (int added_fd : added) ::close(added_fd);
    if (recursive_err != ENOENT && recursive_err != ENOTDIR) {
        if (err) *err = recursive_err;
        return false;
    }
    out->host_executable = host;
    out->argv = argv;
    out->inherited_fds = inherited;
    out->libc = host_libc_kind();
    return true;
}

}  // namespace sroot

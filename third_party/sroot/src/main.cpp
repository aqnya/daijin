// SPDX-License-Identifier: MIT
#include "sroot/config.hpp"
#include "sroot/exec.hpp"
#include "sroot/loader.hpp"
#include "sroot/path.hpp"
#include "sroot/seccomp.hpp"
#include "sroot/supervisor.hpp"

#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

extern char** environ;

#ifndef PR_SET_CHILD_SUBREAPER
#define PR_SET_CHILD_SUBREAPER 36
#endif
#ifndef PR_SET_NO_NEW_PRIVS
#define PR_SET_NO_NEW_PRIVS 38
#endif
#ifndef SYS_execveat
#if defined(__aarch64__)
#define SYS_execveat 281
#elif defined(__x86_64__)
#define SYS_execveat 322
#endif
#endif
#ifndef SYS_set_robust_list
#if defined(__aarch64__)
#define SYS_set_robust_list 99
#elif defined(__x86_64__)
#define SYS_set_robust_list 273
#endif
#endif
#ifndef SYS_rseq
#if defined(__aarch64__)
#define SYS_rseq 293
#elif defined(__x86_64__)
#define SYS_rseq 334
#endif
#endif

namespace {

constexpr const char* kVersion = "0.1.11";
constexpr uint32_t kStartMagic = 0x53524F54U;  // "SROT"

struct StartMessage {
    uint32_t magic;
    int32_t error;
};

struct TempFileCleanup {
    std::string path;
    ~TempFileCleanup() {
        if (!path.empty()) ::unlink(path.c_str());
    }
};

int exit_code_for_error(int error) {
    if (error == ENOENT || error == ENOTDIR) return 127;
    if (error == EACCES || error == EPERM || error == ENOEXEC) return 126;
    return 1;
}

std::string executable_path(const char* argv0) {
    std::string path;
    int err = 0;
    if (sroot::readlink_path("/proc/self/exe", &path, &err) && !path.empty()) return path;
    return argv0 ? argv0 : "sroot";
}

void set_env(std::map<std::string, std::string>* values, const std::string& key,
             const std::string& value) {
    (*values)[key] = value;
}


// --fake-id is on by default.  Derive the guest-visible identity environment
// from the guest's /etc/passwd (USER/LOGNAME/HOME/SHELL) so tools like "id"
// and shell prompts agree with getuid()/geteuid().
bool read_guest_passwd_entry(const sroot::Config& config, uint32_t uid, std::string* name,
                             std::string* home, std::string* shell) {
    std::string path = config.root;
    if (path.empty() || path.back() != '/') path += '/';
    path += "etc/passwd";
    std::string text;
    int err = 0;
    if (!sroot::read_file_prefix(path, 262144, &text, &err)) return false;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t eol = text.find('\n', pos);
        if (eol == std::string::npos) eol = text.size();
        std::string line = text.substr(pos, eol - pos);
        pos = eol + 1;
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> fields;
        size_t start = 0;
        for (;;) {
            size_t colon = line.find(':', start);
            fields.push_back(line.substr(start, colon == std::string::npos ? std::string::npos
                                                                              : colon - start));
            if (colon == std::string::npos) break;
            start = colon + 1;
        }
        if (fields.size() < 7) continue;
        char* end = nullptr;
        unsigned long field_uid = std::strtoul(fields[2].c_str(), &end, 10);
        if (end == fields[2].c_str() || field_uid != uid) continue;
        *name = fields[0];
        *home = fields[5];
        *shell = fields[6];
        return true;
    }
    return false;
}

std::map<std::string, std::string> build_environment(const sroot::Config& config) {
    std::map<std::string, std::string> values;
    if (environ != nullptr) {
        for (char** entry = environ; *entry != nullptr; ++entry) {
            std::string setting(*entry);
            size_t equals = setting.find('=');
            if (equals == std::string::npos) continue;
            values[setting.substr(0, equals)] = setting.substr(equals + 1);
        }
    }
    // A host LD_PRELOAD such as Termux's termux-exec is loaded into sroot
    // itself, but it must not leak into a guest with a different libc and it
    // must not make the guest's exec calls look like host exec calls.  The
    // guest gets only the sroot shim (or an explicit -e LD_PRELOAD override).
    values.erase("LD_PRELOAD");
    values.erase("TERMUX_EXEC__PROC_SELF_EXE");

    if (config.fake_id) {
        std::string name, home, shell;
        if (read_guest_passwd_entry(config, config.fake_uid, &name, &home, &shell)) {
            set_env(&values, "USER", name);
            set_env(&values, "LOGNAME", name);
            if (!home.empty()) set_env(&values, "HOME", home);
            if (!shell.empty()) set_env(&values, "SHELL", shell);
        } else if (config.fake_uid == 0) {
            set_env(&values, "USER", "root");
            set_env(&values, "LOGNAME", "root");
            set_env(&values, "HOME", "/root");
            set_env(&values, "SHELL", "/bin/sh");
        }
    }

    bool path_overridden = false;
    for (const auto& entry : config.env) {
        set_env(&values, entry.first, entry.second);
        if (entry.first == "PATH") path_overridden = true;
    }
    if (!path_overridden) {
        // The host PATH often points at the Termux prefix or other paths that
        // are meaningless after root translation.  Use a conventional guest
        // PATH unless the caller explicitly supplies one.
        set_env(&values, "PATH",
                "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin");
    }
    set_env(&values, "PWD", config.cwd);
    return values;
}

void disable_glibc_rseq(std::map<std::string, std::string>& environment) {
    // Android's app seccomp policy traps rseq with SIGSYS. glibc registers
    // rseq during startup before LD_PRELOAD constructors (and the shim's
    // SIGSYS handler) run, so disable it through glibc's documented tunable.
    auto existing = environment.find("GLIBC_TUNABLES");
    if (existing == environment.end() || existing->second.empty()) {
        environment["GLIBC_TUNABLES"] = "glibc.pthread.rseq=0";
    } else if (existing->second.find("glibc.pthread.rseq") == std::string::npos) {
        existing->second += ":glibc.pthread.rseq=0";
    }
}

// The initial child must not go through libc's interposable execve:
// Termux's termux-exec LD_PRELOAD, for example, rewrites libc execve and probes
// the already-translated host path with access()/open(), which the seccomp
// supervisor would then translate a second time as a guest path.  Use raw
// syscalls and try execveat as a fallback (new Android bionic prefers it).
int raw_execve(const char* path, char* const argv[], char* const envp[]) {
    int first_error = 0;
    if (::syscall(SYS_execve, path, argv, envp) == 0) return 0;
    first_error = errno;
#ifdef SYS_execveat
    if (::syscall(SYS_execveat, AT_FDCWD, path, argv, envp, 0) == 0) return 0;
    int second_error = errno;
    if (second_error != ENOSYS && second_error != EOPNOTSUPP) {
        errno = second_error;
        return -1;
    }
#endif
    errno = first_error;
    return -1;
}

void close_extra_fds(int keep_socket, const std::vector<int>& keep_fds) {
    std::set<int> keep;
    keep.insert(0);
    keep.insert(1);
    keep.insert(2);
    keep.insert(keep_socket);
    for (int fd : keep_fds) keep.insert(fd);

    long maximum = ::sysconf(_SC_OPEN_MAX);
    if (maximum < 0) maximum = 1024;
    if (maximum > 65536) maximum = 65536;
    for (int fd = 3; fd < maximum; ++fd) {
        if (keep.find(fd) != keep.end()) continue;
        ::close(fd);
    }
}

void child_fail(int socket_fd, int error) {
    StartMessage message {kStartMagic, static_cast<int32_t>(error)};
    sroot::send_fd_with_payload(socket_fd, -1, &message, sizeof(message));
    _exit(127);
}

}  // namespace

int main(int argc, char** argv) {
    sroot::Config config;
    sroot::CliResult cli = sroot::parse_cli(argc, argv, &config);
    if (cli.help) {
        std::fputs(sroot::usage_text().c_str(), stdout);
        return 0;
    }
    if (cli.version) {
        std::printf("sroot %s\n", kVersion);
        return 0;
    }
    if (!cli.ok) {
        std::fprintf(stderr, "sroot: %s\n", cli.error.c_str());
        return 2;
    }

    std::string exe = executable_path(argv[0]);
    if (config.use_shim) {
        std::string found;
        std::string error;
        if (!sroot::locate_shim(exe, config.shim_path, &found, &error)) {
            std::fprintf(stderr, "sroot: %s\n", error.c_str());
            return 1;
        }
        if (found.empty()) {
            config.use_shim = false;
            config.shim_path.clear();
            std::fprintf(stderr,
                         "sroot: warning: no sroot shim found; raw execve/chdir will be rejected\n");
        } else {
            config.shim_path = found;
            const char* env_shim = ::getenv("SROOT_SHIM");
            if (env_shim != nullptr && *env_shim != '\0') config.shim_explicit = true;
        }
    }

    sroot::PathResolver paths(config.root, config.binds, config.shim_path, "/@sroot",
                               config.proc_enabled, config.dev_enabled);
    if (!paths.valid()) {
        std::fprintf(stderr, "sroot: invalid root/bind mapping: %s\n",
                     sroot::errno_message(paths.error()).c_str());
        return 1;
    }

    std::string cwd_host = paths.host_for_virtual(config.cwd);
    struct stat cwd_stat {};
    if (cwd_host.empty() || ::stat(cwd_host.c_str(), &cwd_stat) != 0 ||
        !S_ISDIR(cwd_stat.st_mode)) {
        std::fprintf(stderr, "sroot: guest working directory '%s' is not accessible\n",
                     config.cwd.c_str());
        return 1;
    }

    std::map<std::string, std::string> environment = build_environment(config);
    std::string env_path;
    auto path_iter = environment.find("PATH");
    if (path_iter != environment.end()) env_path = path_iter->second;

    sroot::ExecPlanner planner(paths, config.cwd, env_path);
    std::string virtual_command;
    int plan_error = 0;
    if (!planner.find_command(config.command[0], &virtual_command, &plan_error)) {
        std::fprintf(stderr, "sroot: %s: %s\n", config.command[0].c_str(),
                     sroot::errno_message(plan_error).c_str());
        return exit_code_for_error(plan_error);
    }

    sroot::ExecPlan plan;
    if (!planner.plan(virtual_command, config.command, &plan, &plan_error)) {
        std::fprintf(stderr, "sroot: %s: %s\n", config.command[0].c_str(),
                     sroot::errno_message(plan_error).c_str());
        return exit_code_for_error(plan_error);
    }
    if (plan.libc == sroot::LibcKind::Glibc) {
        disable_glibc_rseq(environment);
    }

    TempFileCleanup patched_loader_cleanup;
    sroot::LibcKind host_libc = sroot::host_libc_kind();
    bool guest_abi_matches_host =
        plan.libc == sroot::LibcKind::Unknown || plan.libc == host_libc;
    if (config.use_shim && !config.shim_path.empty() && !guest_abi_matches_host &&
        !config.shim_explicit) {
        // A shim compiled for the host libc cannot generally be preloaded into a
        // guest with a different C library (for example a bionic sroot running
        // an Alpine/musl or Ubuntu/glibc rootfs).  Prefer an installed shim
        // built for the guest libc; otherwise start the guest without a shim
        // rather than failing inside its loader.
        std::string guest_shim;
        if (sroot::locate_guest_libc_shim(exe, config.shim_path,
                                           sroot::libc_kind_name(plan.libc), &guest_shim)) {
            config.shim_path = guest_shim;
            sroot::PathResolver updated_paths(config.root, config.binds, config.shim_path, "/@sroot",
                                               config.proc_enabled, config.dev_enabled);
            if (!updated_paths.valid()) {
                std::fprintf(stderr, "sroot: invalid guest shim mapping: %s\n",
                             sroot::errno_message(updated_paths.error()).c_str());
                return 1;
            }
            paths = std::move(updated_paths);
            if (config.verbose) {
                std::fprintf(stderr, "sroot: using %s shim %s\n",
                             sroot::libc_kind_name(plan.libc), config.shim_path.c_str());
            }
        } else {
            config.use_shim = false;
            std::fprintf(stderr,
                         "sroot: warning: guest uses %s but sroot/shim were built for %s, "
                         "and no %s-compatible shim was found. External execve/chdir will fail. "
                         "Build/install a %s shim and pass --shim, or use --no-shim.\n",
                         sroot::libc_kind_name(plan.libc), sroot::libc_kind_name(host_libc),
                         sroot::libc_kind_name(plan.libc), sroot::libc_kind_name(plan.libc));
        }
    }
    if (config.use_shim && !config.shim_path.empty()) {
        auto preload = environment.find("LD_PRELOAD");
        if (preload != environment.end() && !preload->second.empty()) {
            preload->second = "/@sroot/shim:" + preload->second;
        } else {
            environment["LD_PRELOAD"] = "/@sroot/shim";
        }
    }

    bool patch_glibc_loader = plan.libc == sroot::LibcKind::Glibc;
    bool patch_static_elf = plan.libc == sroot::LibcKind::Unknown && plan.static_elf;
    if (patch_glibc_loader || patch_static_elf) {
        std::vector<int> trapped;
#ifdef SYS_set_robust_list
        if (sroot::host_traps_syscall(SYS_set_robust_list)) {
            trapped.push_back(SYS_set_robust_list);
        }
#endif
#ifdef SYS_rseq
        if (sroot::host_traps_syscall(SYS_rseq)) {
            trapped.push_back(SYS_rseq);
        }
#endif
        if (!trapped.empty()) {
            std::string patched;
            bool patched_any = false;
            std::string error;
            if (sroot::create_patched_loader(plan.host_executable, trapped, &patched,
                                             &patched_any, &error)) {
                int err = 0;
                std::string original = sroot::canonical_host_path(plan.host_executable, &err);
                std::string canonical_patched = sroot::canonical_host_path(patched, &err);
                if (!original.empty() && !canonical_patched.empty()) {
                    paths.set_loader_override(original, canonical_patched);
                    plan.host_executable = canonical_patched;
                    patched_loader_cleanup.path = patched;
                    if (config.verbose) {
                        std::fprintf(stderr, "sroot: patched %s for early trapped syscalls\n",
                                     patch_glibc_loader ? "glibc loader" : "static executable");
                    }
                } else {
                    ::unlink(patched.c_str());
                }
            } else if (patch_glibc_loader) {
                std::fprintf(stderr, "sroot: warning: %s\n", error.c_str());
            }
        }
    }

    if (config.verbose) {
        std::fprintf(stderr, "sroot: exec %s (guest libc=%s, host libc=%s, shim=%s)\n",
                     plan.host_executable.c_str(), sroot::libc_kind_name(plan.libc),
                     sroot::libc_kind_name(host_libc),
                     config.use_shim && !config.shim_path.empty() ? config.shim_path.c_str()
                                                                   : "<none>");
    }

    std::vector<std::string> environment_strings;
    environment_strings.reserve(environment.size());
    for (const auto& entry : environment) {
        environment_strings.push_back(entry.first + "=" + entry.second);
    }
    std::vector<char*> env_pointers;
    env_pointers.reserve(environment_strings.size() + 1);
    for (std::string& entry : environment_strings) env_pointers.push_back(entry.data());
    env_pointers.push_back(nullptr);

    std::vector<char*> argv_pointers;
    argv_pointers.reserve(plan.argv.size() + 1);
    for (std::string& argument : plan.argv) argv_pointers.push_back(argument.data());
    argv_pointers.push_back(nullptr);

    int sockets[2] = {-1, -1};
    if (::socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sockets) != 0) {
        std::fprintf(stderr, "sroot: socketpair: %s\n", sroot::errno_message(errno).c_str());
        return 1;
    }
    ::fcntl(sockets[0], F_SETFD, FD_CLOEXEC);
    ::fcntl(sockets[1], F_SETFD, FD_CLOEXEC);

    bool have_subreaper = ::prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) == 0;
    if (!have_subreaper) {
        // Not fatal: without it the supervisor simply stops when the initial
        // process exits and cannot wait for orphaned descendants.
        std::fprintf(stderr, "sroot: warning: PR_SET_CHILD_SUBREAPER unavailable\n");
    }

    pid_t child = ::fork();
    if (child < 0) {
        std::fprintf(stderr, "sroot: fork: %s\n", sroot::errno_message(errno).c_str());
        ::close(sockets[0]);
        ::close(sockets[1]);
        for (int fd : plan.inherited_fds) ::close(fd);
        return 1;
    }

    if (child == 0) {
        ::close(sockets[0]);
        ::signal(SIGPIPE, SIG_DFL);
        if (::prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) != 0) {
            child_fail(sockets[1], errno);
        }
        if (::getppid() == 1) _exit(127);

        if (::chdir(cwd_host.c_str()) != 0) {
            child_fail(sockets[1], errno);
        }

        close_extra_fds(sockets[1], plan.inherited_fds);

        if (::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) {
            child_fail(sockets[1], errno);
        }

        int seccomp_error = 0;
        int listener = sroot::install_user_notif_filter(&seccomp_error);
        if (listener < 0) {
            child_fail(sockets[1], seccomp_error);
        }

        StartMessage ready {kStartMagic, 0};
        int send_error = sroot::send_fd_with_payload(sockets[1], listener, &ready, sizeof(ready));
        ::close(listener);
        if (send_error != 0) child_fail(sockets[1], -send_error);

        char acknowledgement = 0;
        ssize_t n;
        do {
            n = ::read(sockets[1], &acknowledgement, 1);
        } while (n < 0 && errno == EINTR);
        if (n != 1 || acknowledgement != 'G') _exit(127);
        ::close(sockets[1]);

        raw_execve(plan.host_executable.c_str(), argv_pointers.data(), env_pointers.data());
        std::fprintf(stderr, "sroot: exec %s: %s\n", plan.host_executable.c_str(),
                     sroot::errno_message(errno).c_str());
        _exit(127);
    }

    ::close(sockets[1]);
    for (int fd : plan.inherited_fds) ::close(fd);

    StartMessage ready {};
    int listener = -1;
    int receive_error = sroot::recv_fd_with_payload(sockets[0], &ready, sizeof(ready), &listener);
    if (receive_error != 0) {
        std::fprintf(stderr, "sroot: failed to receive listener: %s\n",
                     sroot::errno_message(-receive_error).c_str());
        ::close(sockets[0]);
        int status = 0;
        ::waitpid(child, &status, 0);
        return 1;
    }
    if (ready.magic != kStartMagic || ready.error != 0 || listener < 0) {
        int error = ready.magic == kStartMagic ? ready.error : EIO;
        if (ready.magic != kStartMagic) {
            std::fprintf(stderr, "sroot: bad startup message\n");
        } else {
            std::fprintf(stderr, "sroot: child setup failed: %s\n",
                         sroot::errno_message(error ? error : EIO).c_str());
        }
        if (listener >= 0) ::close(listener);
        ::close(sockets[0]);
        int status = 0;
        ::waitpid(child, &status, 0);
        return 1;
    }

    if (::write(sockets[0], "G", 1) != 1) {
        std::fprintf(stderr, "sroot: failed to acknowledge child\n");
        ::close(sockets[0]);
        ::close(listener);
        int status = 0;
        ::waitpid(child, &status, 0);
        return 1;
    }
    ::close(sockets[0]);

    sroot::Supervisor supervisor(config, paths, listener, child);
    int status = supervisor.run();
    return status;
}

/*
 * SPDX-License-Identifier: MIT
 *
 * LD_PRELOAD helper for sroot.
 *
 * SECCOMP_RET_USER_NOTIF cannot rewrite the arguments of a syscall.  The
 * supervisor can emulate openat/stat/readlink, but chdir(2) and execve(2)
 * change the state of the calling process itself and therefore need code in
 * the tracee.  This library provides that small amount of in-process glue:
 *
 *   chdir(path)  -> openat(path, O_PATH|O_DIRECTORY) + fchdir(fd)
 *   execve(path) -> openat(path) + execveat(fd, "", AT_EMPTY_PATH)
 *
 * The openat calls are still translated by the seccomp supervisor.  When a
 * guest PT_INTERP is present inside the virtual root, it is started explicitly
 * through execveat(2), so the kernel does not try to open the interpreter from
 * the host root.
 *
 * Load this object only through sroot's LD_PRELOAD=/@sroot/shim mechanism (or
 * an ABI-compatible build for the guest libc).  It is not a security boundary.
 */
#define _GNU_SOURCE 1

#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

#ifndef AT_EMPTY_PATH
#define AT_EMPTY_PATH 0x1000
#endif
#ifndef O_PATH
#define O_PATH 010000000
#endif
#ifndef SYS_execveat
#if defined(__aarch64__)
#define SYS_execveat 281
#elif defined(__x86_64__)
#define SYS_execveat 322
#endif
#endif




/*
 * Android app seccomp policy traps some syscalls (SECCOMP_RET_TRAP -> SIGSYS)
 * instead of returning an error; the default SIGSYS action kills the process.
 * The classic case is the credential setters musl's loader calls at startup
 * (e.g. setgid(10331) in an Alpine rootfs).
 *
 * The handler answers a trapped call in the interrupted context: x0 gets the
 * result and sigreturn resumes the guest after its svc.  This follows
 * sylirre/fake-chroot-ng (src/monitor/sigsys.c): a blocked credential setter
 * is emulated in place -- a setter that leaves the identity unchanged
 * succeeds with 0, any other identity change is EPERM (what a non-root app
 * gets from the kernel), unknown trapped calls get ENOSYS so the guest can
 * fall back.
 *
 * It lives in the shim because signal dispositions do not survive execve: a
 * handler installed by sroot in its child would be reset by the exec.  The
 * shim is loaded into the guest image itself.
 *
 * A blocked SIGSYS is never delivered (the kernel kills the thread), so the
 * sroot supervisor also clears the SIGSYS bit from rt_sigprocmask requests.
 */
#if defined(__aarch64__)
#ifndef SYS_SECCOMP
#define SYS_SECCOMP 1 /* si_code of a seccomp-trapped SIGSYS (linux/seccomp.h) */
#endif
static void sroot_sigsys_handler(int sig, siginfo_t *si, void *ucv) {
    (void)sig;
    if (si->si_code != SYS_SECCOMP) {
        signal(SIGSYS, SIG_DFL);
        raise(SIGSYS);
        return;
    }
    ucontext_t *uc = (ucontext_t *)ucv;
    const int nr = (int)si->si_syscall;
    unsigned long long *x = (unsigned long long *)uc->uc_mcontext.regs;
    const unsigned long long arg0 = x[0], arg1 = x[1], arg2 = x[2];

    switch (nr) {
    case SYS_setuid:
        x[0] = (arg0 == (unsigned long long)(uid_t)getuid()) ? 0 : (unsigned long long)-EPERM;
        break;
    case SYS_setgid:
        x[0] = (arg0 == (unsigned long long)(gid_t)getgid()) ? 0 : (unsigned long long)-EPERM;
        break;
    case SYS_setresuid: {
        const unsigned long long u = (unsigned long long)(uid_t)getuid();
        const int same = (arg0 == ~0ULL || arg0 == u) && (arg1 == ~0ULL || arg1 == u) &&
                         (arg2 == ~0ULL || arg2 == u);
        x[0] = same ? 0 : (unsigned long long)-EPERM;
        break;
    }
    case SYS_setresgid: {
        const unsigned long long g = (unsigned long long)(gid_t)getgid();
        const int same = (arg0 == ~0ULL || arg0 == g) && (arg1 == ~0ULL || arg1 == g) &&
                         (arg2 == ~0ULL || arg2 == g);
        x[0] = same ? 0 : (unsigned long long)-EPERM;
        break;
    }
    case SYS_setreuid: {
        const unsigned long long u = (unsigned long long)(uid_t)getuid();
        const int same = (arg0 == ~0ULL || arg0 == u) && (arg1 == ~0ULL || arg1 == u);
        x[0] = same ? 0 : (unsigned long long)-EPERM;
        break;
    }
    case SYS_setregid: {
        const unsigned long long g = (unsigned long long)(gid_t)getgid();
        const int same = (arg0 == ~0ULL || arg0 == g) && (arg1 == ~0ULL || arg1 == g);
        x[0] = same ? 0 : (unsigned long long)-EPERM;
        break;
    }
    case SYS_setgroups:
        x[0] = (unsigned long long)-EPERM; /* an app cannot change its groups */
        break;
    default:
        x[0] = (unsigned long long)-ENOSYS; /* let the guest fall back */
        break;
    }
}

__attribute__((constructor)) static void sroot_install_sigsys(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = sroot_sigsys_handler;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSYS, &sa, NULL);
}
#endif

extern char** environ;

enum {
    EXEC_IS_NOT_ELF = 0,
    EXEC_IS_STATIC = 1,
    EXEC_IS_DYNAMIC = 2,
};

static int raw_execveat(int dirfd, const char* path, char* const argv[],
                        char* const envp[], int flags) {
#ifdef SYS_execveat
    return (int)syscall(SYS_execveat, dirfd, path, argv, envp, flags);
#else
    (void)dirfd;
    (void)path;
    (void)argv;
    (void)envp;
    (void)flags;
    errno = ENOSYS;
    return -1;
#endif
}

static int pread_full(int fd, void* buffer, size_t length, off_t offset) {
    size_t done = 0;
    while (done < length) {
        ssize_t n = pread(fd, (char*)buffer + done, length - done, offset + (off_t)done);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) {
            errno = ENOEXEC;
            return -1;
        }
        done += (size_t)n;
    }
    return 0;
}

static int exec_read_elf_interp(int fd, char* interp, size_t capacity) {
    interp[0] = '\0';
    Elf64_Ehdr eh;
    if (pread_full(fd, &eh, sizeof(eh), 0) != 0) {
        if (errno == ESPIPE || errno == EINVAL || errno == EIO) return EXEC_IS_NOT_ELF;
        return -1;
    }
    if (memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0) return EXEC_IS_NOT_ELF;
    if (eh.e_ident[EI_CLASS] != ELFCLASS64 || eh.e_ident[EI_DATA] != ELFDATA2LSB ||
        (eh.e_type != ET_EXEC && eh.e_type != ET_DYN)) {
        errno = ENOEXEC;
        return -1;
    }
    if (eh.e_phentsize < sizeof(Elf64_Phdr) || eh.e_phnum > 1024) {
        errno = ENOEXEC;
        return -1;
    }
    if (eh.e_phnum == 0) return EXEC_IS_STATIC;
    uint64_t table_size = (uint64_t)eh.e_phentsize * (uint64_t)eh.e_phnum;
    if (table_size > 4u * 1024u * 1024u) {
        errno = ENOEXEC;
        return -1;
    }
    char* table = (char*)malloc((size_t)table_size);
    if (!table) return -1;
    if (pread_full(fd, table, (size_t)table_size, (off_t)eh.e_phoff) != 0) {
        free(table);
        return -1;
    }
    int result = EXEC_IS_STATIC;
    for (uint16_t i = 0; i < eh.e_phnum; ++i) {
        Elf64_Phdr ph;
        memcpy(&ph, table + (size_t)i * eh.e_phentsize, sizeof(ph));
        if (ph.p_type != PT_INTERP) continue;
        if (ph.p_filesz == 0 || ph.p_filesz >= capacity) {
            free(table);
            errno = ENOEXEC;
            return -1;
        }
        if (pread_full(fd, interp, (size_t)ph.p_filesz, (off_t)ph.p_offset) != 0) {
            free(table);
            return -1;
        }
        interp[ph.p_filesz] = '\0';
        result = EXEC_IS_DYNAMIC;
        break;
    }
    free(table);
    return result;
}

static int exec_read_shebang(int fd, char* interp, size_t interp_capacity, char* optional,
                             size_t optional_capacity) {
    char buffer[256];
    interp[0] = '\0';
    optional[0] = '\0';
    ssize_t n = pread(fd, buffer, sizeof(buffer) - 1, 0);
    if (n < 0) {
        if (errno == ESPIPE || errno == EINVAL) return 0;
        return -1;
    }
    if (n < 2 || buffer[0] != '#' || buffer[1] != '!') return 0;
    buffer[n] = '\0';
    size_t end = 0;
    while (end < (size_t)n && buffer[end] != '\n' && buffer[end] != '\0') ++end;
    size_t i = 2;
    while (i < end && (buffer[i] == ' ' || buffer[i] == '\t')) ++i;
    size_t start = i;
    while (i < end && buffer[i] != ' ' && buffer[i] != '\t') ++i;
    if (start == i) return 0;
    size_t interp_len = i - start;
    if (interp_len >= interp_capacity) {
        errno = ENAMETOOLONG;
        return -1;
    }
    memcpy(interp, buffer + start, interp_len);
    interp[interp_len] = '\0';

    while (i < end && (buffer[i] == ' ' || buffer[i] == '\t')) ++i;
    size_t arg_start = i;
    while (i < end) ++i;
    while (i > arg_start && (buffer[i - 1] == ' ' || buffer[i - 1] == '\t')) --i;
    size_t arg_len = i - arg_start;
    if (arg_len >= optional_capacity) {
        errno = ENAMETOOLONG;
        return -1;
    }
    if (arg_len > 0) memcpy(optional, buffer + arg_start, arg_len);
    optional[arg_len] = '\0';
    return 1;
}

static const char* base_name(const char* path) {
    const char* slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static int loader_supports_argv0(const char* interpreter) {
    const char* name = base_name(interpreter);
    return strncmp(name, "ld-linux", 8) == 0 || strncmp(name, "ld-musl", 7) == 0;
}

static size_t argv_count(char* const argv[]) {
    size_t count = 0;
    if (!argv) return 0;
    while (argv[count] != NULL) ++count;
    return count;
}

static char** build_loader_argv(const char* interpreter, char* const argv[],
                                const char* target_argument) {
    size_t argc = argv_count(argv);
    int use_argv0 = loader_supports_argv0(interpreter) && argc > 0 && argv[0] != NULL;
    size_t count = 1 + (use_argv0 ? 2u : 0u) + 1 + (argc > 1 ? argc - 1 : 0);
    char** result = (char**)calloc(count + 1, sizeof(char*));
    if (!result) return NULL;
    size_t i = 0;
    result[i++] = (char*)interpreter;
    if (use_argv0) {
        result[i++] = (char*)"--argv0";
        result[i++] = argv[0];
    }
    result[i++] = (char*)target_argument;
    for (size_t j = 1; j < argc; ++j) result[i++] = argv[j];
    result[i] = NULL;
    return result;
}

static char** build_script_argv(const char* interpreter, const char* optional,
                                const char* script_argument, char* const argv[]) {
    size_t argc = argv_count(argv);
    size_t count = 2 + (optional[0] ? 1u : 0u) + (argc > 1 ? argc - 1 : 0);
    char** result = (char**)calloc(count + 1, sizeof(char*));
    if (!result) return NULL;
    size_t i = 0;
    result[i++] = (char*)interpreter;
    if (optional[0]) result[i++] = (char*)optional;
    result[i++] = (char*)script_argument;
    for (size_t j = 1; j < argc; ++j) result[i++] = argv[j];
    result[i] = NULL;
    return result;
}

/*
 * Try to start a guest interpreter explicitly.  On success this function does
 * not return.  Returns 0 if no guest interpreter is available and the caller
 * should let the kernel handle fd, or -1 on a fatal setup error (errno set).
 */
static int exec_with_guest_interpreter(int target_fd, const char* interpreter,
                                       char* const argv[], char* const envp[]) {
    int interp_fd = openat(AT_FDCWD, interpreter, O_RDONLY | O_CLOEXEC);
    if (interp_fd < 0) {
        if (errno == ENOENT || errno == ENOTDIR) return 0;
        return -1;
    }
    if (access(interpreter, X_OK) != 0) {
        int saved = errno;
        close(interp_fd);
        errno = saved;
        return -1;
    }

    if (fcntl(target_fd, F_SETFD, 0) != 0) {
        int saved = errno;
        close(interp_fd);
        errno = saved;
        return -1;
    }

    /*
     * The dynamic linker derives $ORIGIN (DT_RPATH/DT_RUNPATH like
     * "$ORIGIN/../lib", as java uses) from the path it is given for the
     * program.  "/@sroot/fd/N" would make $ORIGIN "/@sroot/fd" and break it,
     * so ask the supervisor (via /proc/self/fd/N, translated back to a guest
     * path) for the program's real path and pass that instead.
     */
    char target_argument[PATH_MAX];
    char fdlink[64];
    snprintf(fdlink, sizeof(fdlink), "/proc/self/fd/%d", target_fd);
    ssize_t link_len = readlink(fdlink, target_argument, sizeof(target_argument) - 1);
    if (link_len > 0) {
        target_argument[link_len] = '\0';
    } else {
        snprintf(target_argument, sizeof(target_argument), "/@sroot/fd/%d", target_fd);
    }
    char** loader_argv = build_loader_argv(interpreter, argv, target_argument);
    if (!loader_argv) {
        close(interp_fd);
        errno = ENOMEM;
        return -1;
    }

    raw_execveat(interp_fd, "", loader_argv, envp, AT_EMPTY_PATH);
    int saved = errno;
    free(loader_argv);
    close(interp_fd);
    if (saved == ENOENT || saved == ENOTDIR) {
        /*
         * The guest interpreter itself may need an interpreter that is absent
         * on the host.  Let the original target fall back to the kernel path.
         */
        return 0;
    }
    errno = saved;
    return -1;
}

static int exec_elf_fd(int fd, char* const argv[], char* const envp[], const char* access_path) {
    char interp[PATH_MAX];
    int kind = exec_read_elf_interp(fd, interp, sizeof(interp));
    if (kind < 0) return -1;
    if (kind != EXEC_IS_DYNAMIC) {
        /*
         * A program started via the explicit guest loader may re-exec
         * /proc/self/exe, which is then the loader itself (ld-musl/ld-linux,
         * a static ELF).  It passes the real program in argv[0] (direct
         * loader invocation convention expects the loader in argv[0] plus
         * the program as argv[1], which is not what a PLT-less re-exec
         * gives us).  Treat argv[0] as the program to run and go through the
         * normal path: execve(argv[0], argv, envp).
         */
        if (kind == EXEC_IS_STATIC && access_path != NULL && argv[0] != NULL &&
            argv[0][0] != '\0' && strcmp(argv[0], access_path) != 0) {
            const char* bn = base_name(access_path);
            if (strncmp(bn, "ld-musl", 7) == 0 || strncmp(bn, "ld-linux", 8) == 0) {
                if (strchr(argv[0], '/') != NULL) return execve(argv[0], argv, envp);
                return execvpe(argv[0], argv, envp);
            }
        }
        return raw_execveat(fd, "", argv, envp, AT_EMPTY_PATH);
    }
    if (access_path != NULL && access(access_path, X_OK) != 0) {
        return raw_execveat(fd, "", argv, envp, AT_EMPTY_PATH);
    }
    int guest = exec_with_guest_interpreter(fd, interp, argv, envp);
    if (guest < 0) return -1;
    return raw_execveat(fd, "", argv, envp, AT_EMPTY_PATH);
}

static int exec_script_fd(int fd, const char* interpreter, const char* optional,
                          const char* script_path, char* const argv[], char* const envp[]) {
    int interp_fd = openat(AT_FDCWD, interpreter, O_RDONLY | O_CLOEXEC);
    if (interp_fd < 0) {
        if (errno == ENOENT || errno == ENOTDIR) {
            /* Let the kernel try the host-visible shebang interpreter. */
            return raw_execveat(fd, "", argv, envp, AT_EMPTY_PATH);
        }
        return -1;
    }
    if (access(interpreter, X_OK) != 0) {
        int saved = errno;
        close(interp_fd);
        errno = saved;
        return -1;
    }

    /* The interpreter opens the script through seccomp.  Passing the original
     * virtual path also gives shells the correct $0. */
    char** interp_argv = build_script_argv(interpreter, optional, script_path, argv);
    if (!interp_argv) {
        close(interp_fd);
        errno = ENOMEM;
        return -1;
    }

    exec_elf_fd(interp_fd, interp_argv, envp, interpreter);
    int saved = errno;
    free(interp_argv);
    close(interp_fd);
    if (saved == ENOENT || saved == ENOTDIR) {
        return raw_execveat(fd, "", argv, envp, AT_EMPTY_PATH);
    }
    errno = saved;
    return -1;
}

/*
 * Some programs (apk's script_environment is the classic case) exec a helper
 * with a reconstructed environment that does not contain LD_PRELOAD.  The
 * new image would then run without this shim, and sroot's supervisor replies
 * ENOSYS to a guest-path execve (it cannot rewrite syscall arguments).
 * Put our preload entry back in front of whatever environment the caller
 * passes, unless it is already there.
 */
static const char* sroot_preload_value(void) {
    static char* cached = NULL;
    if (cached == NULL) {
        const char* value = getenv("LD_PRELOAD");
        if (value != NULL && value[0] != '\0') cached = strdup(value);
        if (cached == NULL) cached = strdup("/@sroot/shim");
    }
    return cached;
}

static char** sroot_env_add_preload(char* const envp[]) {
    const char* preload = sroot_preload_value();
    if (preload == NULL) return (char**)envp;
    size_t count = 0;
    if (envp != NULL) {
        while (envp[count] != NULL) ++count;
    }
    for (size_t i = 0; i < count; ++i) {
        if (strncmp(envp[i], "LD_PRELOAD=", 11) == 0) {
            if (strstr(envp[i] + 11, preload) != NULL) return (char**)envp;
            break;
        }
    }
    char** out = (char**)calloc(count + 2, sizeof(char*));
    if (out == NULL) return (char**)envp;
    int replaced = 0;
    for (size_t i = 0; i < count; ++i) {
        if (strncmp(envp[i], "LD_PRELOAD=", 11) == 0) {
            size_t need = 11 + strlen(preload) + 1 + strlen(envp[i] + 11) + 1;
            char* merged = (char*)malloc(need);
            if (merged == NULL) { free(out); return (char**)envp; }
            snprintf(merged, need, "LD_PRELOAD=%s:%s", preload, envp[i] + 11);
            out[i] = merged;
            replaced = 1;
        } else {
            out[i] = envp[i];
        }
    }
    if (!replaced) {
        size_t need = 11 + strlen(preload) + 1;
        char* entry = (char*)malloc(need);
        if (entry == NULL) { free(out); return (char**)envp; }
        snprintf(entry, need, "LD_PRELOAD=%s", preload);
        out[count++] = entry;
    }
    out[count] = NULL;
    return out;
}

int execve(const char* pathname, char* const argv[], char* const envp[]) {
    envp = (char* const*)sroot_env_add_preload((char* const*)envp);
    int fd = openat(AT_FDCWD, pathname, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;

    /*
     * The direct PT_INTERP path below must not turn a non-executable file into
     * an executable one.  The raw execveat fallback would enforce this too, but
     * we intentionally prefer the guest interpreter.
     */
    if (access(pathname, X_OK) != 0) {
        int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }

    char interpreter[PATH_MAX];
    char optional[PATH_MAX];
    int script = exec_read_shebang(fd, interpreter, sizeof(interpreter), optional,
                                   sizeof(optional));
    int result;
    if (script < 0) {
        int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }
    if (script == 1) {
        result = exec_script_fd(fd, interpreter, optional, pathname, argv, envp);
    } else {
        result = exec_elf_fd(fd, argv, envp, pathname);
    }
    int saved = errno;
    close(fd);
    errno = saved;
    return result;
}

int execv(const char* pathname, char* const argv[]) {
    return execve(pathname, argv, environ);
}


static const char* path_from_env(char* const envp[]) {
    if (!envp) return NULL;
    for (size_t i = 0; envp[i] != NULL; ++i) {
        if (strncmp(envp[i], "PATH=", 5) == 0) return envp[i] + 5;
    }
    return NULL;
}

static int exec_search(const char* file, char* const argv[], char* const envp[]) {
    if (!file || file[0] == '\0') {
        errno = ENOENT;
        return -1;
    }
    if (strchr(file, '/') != NULL) return execve(file, argv, envp);

    const char* path = path_from_env(envp);
    if (path == NULL) path = "/bin:/usr/bin";
    int saved_errno = ENOENT;
    const char* start = path;
    for (;;) {
        const char* colon = strchr(start, ':');
        size_t dir_length = colon ? (size_t)(colon - start) : strlen(start);
        size_t file_length = strlen(file);
        char* candidate = (char*)malloc(dir_length + file_length + 2);
        if (!candidate) return -1;
        if (dir_length == 0) {
            memcpy(candidate, "./", 2);
            memcpy(candidate + 2, file, file_length + 1);
        } else {
            memcpy(candidate, start, dir_length);
            candidate[dir_length] = '/';
            memcpy(candidate + dir_length + 1, file, file_length + 1);
        }
        execve(candidate, argv, envp);
        int call_errno = errno;
        free(candidate);
        if (call_errno != ENOENT && call_errno != ENOTDIR && call_errno != EACCES) {
            errno = call_errno;
            return -1;
        }
        if (call_errno == EACCES) saved_errno = EACCES;
        if (!colon) break;
        start = colon + 1;
    }
    errno = saved_errno;
    return -1;
}

int execvp(const char* file, char* const argv[]) {
    return exec_search(file, argv, environ);
}

int execvpe(const char* file, char* const argv[], char* const envp[]) {
    return exec_search(file, argv, envp);
}

static char** build_execl_argv(const char* first, va_list source) {
    if (first == NULL) {
        char** argv = (char**)calloc(1, sizeof(char*));
        return argv;
    }
    va_list counter;
    va_copy(counter, source);
    size_t count = 1;
    while (va_arg(counter, const char*) != NULL) ++count;
    va_end(counter);

    char** argv = (char**)calloc(count + 1, sizeof(char*));
    if (!argv) return NULL;
    argv[0] = (char*)first;
    for (size_t i = 1; i < count; ++i) argv[i] = (char*)va_arg(source, const char*);
    argv[count] = NULL;
    return argv;
}

static char** build_execle_argv(const char* first, va_list source, char*** envp_out) {
    *envp_out = NULL;
    char** argv;
    if (first == NULL) {
        /* execle(path, NULL, envp): the next vararg is the environment. */
        *envp_out = va_arg(source, char**);
        argv = (char**)calloc(1, sizeof(char*));
        return argv;
    }

    va_list counter;
    va_copy(counter, source);
    size_t count = 1;
    while (va_arg(counter, const char*) != NULL) ++count;
    *envp_out = va_arg(counter, char**);
    va_end(counter);

    argv = (char**)calloc(count + 1, sizeof(char*));
    if (!argv) return NULL;
    argv[0] = (char*)first;
    for (size_t i = 1; i < count; ++i) argv[i] = (char*)va_arg(source, const char*);
    argv[count] = NULL;
    return argv;
}

int execl(const char* pathname, const char* arg, ...) {
    va_list ap;
    va_start(ap, arg);
    char** argv = build_execl_argv(arg, ap);
    va_end(ap);
    if (!argv) return -1;
    int result = execve(pathname, argv, environ);
    int saved = errno;
    free(argv);
    errno = saved;
    return result;
}

int execlp(const char* file, const char* arg, ...) {
    va_list ap;
    va_start(ap, arg);
    char** argv = build_execl_argv(arg, ap);
    va_end(ap);
    if (!argv) return -1;
    int result = execvp(file, argv);
    int saved = errno;
    free(argv);
    errno = saved;
    return result;
}

int execle(const char* pathname, const char* arg, ...) {
    va_list ap;
    va_start(ap, arg);
    char** envp = NULL;
    char** argv = build_execle_argv(arg, ap, &envp);
    va_end(ap);
    if (!argv || !envp) return -1;
    int result = execve(pathname, argv, envp);
    int saved = errno;
    free(argv);
    errno = saved;
    return result;
}


int fexecve(int fd, char* const argv[], char* const envp[]) {
    envp = (char* const*)sroot_env_add_preload((char* const*)envp);
    return raw_execveat(fd, "", argv, envp, AT_EMPTY_PATH);
}

int chdir(const char* path) {
    int fd = openat(AT_FDCWD, path, O_PATH | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return -1;
    int result = fchdir(fd);
    int saved = errno;
    close(fd);
    errno = saved;
    return result;
}

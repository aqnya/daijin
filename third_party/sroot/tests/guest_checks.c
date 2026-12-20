// SPDX-License-Identifier: MIT
// This program is copied into a temporary fake root and executed through sroot.
// It exercises the syscalls the supervisor emulates. It must not depend on any
// host path; it is normally built statically.
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <fcntl.h>
#include <linux/openat2.h>
#include <linux/stat.h>
#include <sched.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <sys/types.h>
#include <unistd.h>

#ifndef SYS_openat2
#define SYS_openat2 437
#endif
#ifndef SYS_faccessat2
#define SYS_faccessat2 439
#endif
#ifndef SYS_statx
#define SYS_statx 291
#endif
#ifndef SYS_newfstatat
#if defined(__aarch64__)
#define SYS_newfstatat 79
#else
#define SYS_newfstatat 262
#endif
#endif

static int failures;
static int passes;
extern char **environ;

static void check(const char *name, bool condition, const char *detail) {
    if (condition) {
        ++passes;
        printf("PASS %s\n", name);
    } else {
        ++failures;
        printf("FAIL %s%s%s\n", name, detail ? ": " : "", detail ? detail : "");
    }
}

static void check_errno(const char *name, long result, int expected) {
    char detail[128];
    snprintf(detail, sizeof(detail), "result=%ld errno=%d expected=%d", result, errno, expected);
    check(name, result == -1 && errno == expected, detail);
}

static int open_read(const char *path) {
    return (int)syscall(SYS_openat, AT_FDCWD, path, O_RDONLY | O_CLOEXEC, 0);
}

static ssize_t read_text(const char *path, char *buffer, size_t capacity) {
    int fd = open_read(path);
    if (fd < 0) return -1;
    ssize_t total = 0;
    while ((size_t)total < capacity - 1) {
        ssize_t n = read(fd, buffer + total, capacity - 1 - (size_t)total);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return -1;
        }
        if (n == 0) break;
        total += n;
    }
    close(fd);
    buffer[total] = '\0';
    return total;
}

static void check_text(const char *name, const char *path, const char *expected) {
    char buffer[256];
    errno = 0;
    ssize_t n = read_text(path, buffer, sizeof(buffer));
    char detail[512];
    snprintf(detail, sizeof(detail), "path=%s n=%zd errno=%d got='%s' expected='%s'", path, n,
             errno, n >= 0 ? buffer : "<read-error>", expected);
    check(name, n >= 0 && strcmp(buffer, expected) == 0, detail);
}

static void check_open_fails(const char *name, const char *path, int flags, int expected_errno) {
    errno = 0;
    int fd = (int)syscall(SYS_openat, AT_FDCWD, path, flags | O_CLOEXEC, 0);
    if (fd >= 0) {
        close(fd);
        check(name, false, "open unexpectedly succeeded");
        return;
    }
    check_errno(name, -1, expected_errno);
}

static int chdir_via_fd(const char *path) {
    int fd = (int)syscall(SYS_openat, AT_FDCWD, path, O_RDONLY | O_DIRECTORY | O_CLOEXEC, 0);
    if (fd < 0) return -1;
    int result = fchdir(fd);
    int saved = errno;
    close(fd);
    errno = saved;
    return result;
}

static void test_open_and_symlinks(void) {
    check_text("absolute path", "/etc/hostname", "fake-root\n");
    check_text("dotdot clamped at virtual root", "/../../etc/hostname", "fake-root\n");
    check_text("dotdot inside root", "/dir/../dir/file", "inside\n");
    check_text("absolute symlink in guest namespace", "/link-abs", "inside\n");
    check_text("relative symlink in guest namespace", "/link-rel", "inside\n");
    check_text("symlink with escape attempt", "/escape", "fake-root\n");
    check_text("symlink to directory used as component", "/link-dir/file", "inside\n");

    check_open_fails("missing path is ENOENT", "/no-such-file", O_RDONLY, ENOENT);
    check_open_fails("file used as directory", "/etc/hostname/.", O_RDONLY, ENOTDIR);

    char buffer[64];
    memset(buffer, 0xcc, sizeof(buffer));
    ssize_t n = (ssize_t)syscall(SYS_readlinkat, AT_FDCWD, "/link-abs", buffer, sizeof(buffer));
    check("readlinkat length", n == 9, n == 9 ? NULL : "expected 9 bytes");
    check("readlinkat content", n == 9 && memcmp(buffer, "/dir/file", 9) == 0, "wrong content");

    memset(buffer, 0xcc, sizeof(buffer));
    errno = 0;
    n = (ssize_t)syscall(SYS_readlinkat, AT_FDCWD, "/link-abs", buffer, 4);
    check("readlinkat truncation", n == 4 && memcmp(buffer, "/dir", 4) == 0,
          "expected four truncated bytes");

    int dir_fd = open_read("/dir");
    check("open directory for dirfd", dir_fd >= 0, "failed");
    if (dir_fd >= 0) {
        int file_fd = (int)syscall(SYS_openat, dir_fd, "file", O_RDONLY | O_CLOEXEC, 0);
        check("relative openat via dirfd", file_fd >= 0, "failed");
        if (file_fd >= 0) close(file_fd);
        close(dir_fd);
    }
}

static void test_stat(void) {
    struct stat st;
    memset(&st, 0, sizeof(st));
    errno = 0;
    long result = syscall(SYS_newfstatat, AT_FDCWD, "/link-abs", &st, AT_SYMLINK_NOFOLLOW);
    check("newfstatat nofollow", result == 0 && S_ISLNK(st.st_mode),
          "expected a symlink without following");

    memset(&st, 0, sizeof(st));
    errno = 0;
    result = syscall(SYS_newfstatat, AT_FDCWD, "/link-abs", &st, 0);
    check("newfstatat follow", result == 0 && S_ISREG(st.st_mode) && st.st_size == 7,
          "expected the 7-byte regular target");

    memset(&st, 0, sizeof(st));
    result = syscall(SYS_newfstatat, AT_FDCWD, "/link-dir/", &st, AT_SYMLINK_NOFOLLOW);
    check("newfstatat trailing slash follows", result == 0 && S_ISDIR(st.st_mode),
          "expected directory semantics");

    memset(&st, 0, sizeof(st));
    result = syscall(SYS_newfstatat, AT_FDCWD, "/missing", &st, 0);
    check_errno("newfstatat missing", result, ENOENT);
}

static void test_cwd(void) {
    char buffer[256];
    char small[4];
    memset(buffer, 0, sizeof(buffer));
    errno = 0;
    long n = syscall(SYS_getcwd, buffer, sizeof(buffer));
    check("initial getcwd", n == 2 && strcmp(buffer, "/") == 0,
          "expected '/' and return length 2");

    if (chdir_via_fd("/dir") == 0) {
        memset(buffer, 0, sizeof(buffer));
        n = syscall(SYS_getcwd, buffer, sizeof(buffer));
        check("getcwd after fchdir", n == 5 && strcmp(buffer, "/dir") == 0,
              "expected '/dir' and return length 5");

        char file_buffer[32];
        ssize_t r = read_text("file", file_buffer, sizeof(file_buffer));
        check("relative path via AT_FDCWD", r >= 0 && strcmp(file_buffer, "inside\n") == 0,
              "wrong file through current directory");

        errno = 0;
        n = syscall(SYS_getcwd, small, sizeof(small));
        check_errno("getcwd ERANGE", n, ERANGE);
        if (chdir_via_fd("/") != 0) {
            check("return to guest root", false, "fchdir failed");
        }
    } else {
        check("chdir through /dir", false, "openat/fchdir failed");
    }
}

static void test_openat2(void) {
    struct open_how how;
    memset(&how, 0, sizeof(how));
    how.flags = O_RDONLY | O_CLOEXEC;
    errno = 0;
    long fd = syscall(SYS_openat2, AT_FDCWD, "/dir/file", &how, sizeof(how));
    check("openat2 basic", fd >= 0, "failed");
    if (fd >= 0) close((int)fd);

    memset(&how, 0, sizeof(how));
    how.flags = O_RDONLY | O_CLOEXEC;
    how.resolve = RESOLVE_NO_SYMLINKS;
    errno = 0;
    fd = syscall(SYS_openat2, AT_FDCWD, "/link-rel", &how, sizeof(how));
    check_errno("openat2 RESOLVE_NO_SYMLINKS", fd, ELOOP);

    int dir_fd = open_read("/dir");
    if (dir_fd < 0) {
        check("open dir for openat2", false, "failed");
        return;
    }

    memset(&how, 0, sizeof(how));
    how.flags = O_RDONLY | O_CLOEXEC;
    how.resolve = RESOLVE_BENEATH;
    errno = 0;
    fd = syscall(SYS_openat2, dir_fd, "../etc/hostname", &how, sizeof(how));
    check_errno("openat2 RESOLVE_BENEATH escape", fd, EXDEV);

    memset(&how, 0, sizeof(how));
    how.flags = O_RDONLY | O_CLOEXEC;
    how.resolve = RESOLVE_IN_ROOT;
    fd = syscall(SYS_openat2, dir_fd, "/file", &how, sizeof(how));
    check("openat2 RESOLVE_IN_ROOT absolute path", fd >= 0, "failed");
    if (fd >= 0) close((int)fd);

    memset(&how, 0, sizeof(how));
    how.flags = O_RDONLY | O_CLOEXEC;
    how.resolve = RESOLVE_NO_SYMLINKS;
    fd = syscall(SYS_openat2, AT_FDCWD, "/dir/file", &how, sizeof(how));
    check("openat2 RESOLVE_NO_SYMLINKS ordinary path", fd >= 0, "failed");
    if (fd >= 0) close((int)fd);

    close(dir_fd);
}

static void test_metadata(void) {
    errno = 0;
    long result = syscall(SYS_faccessat, AT_FDCWD, "/etc/hostname", R_OK, 0);
    check("faccessat readable", result == 0, "failed");

    errno = 0;
    result = syscall(SYS_faccessat2, AT_FDCWD, "/no-such-file", R_OK, 0);
    check_errno("faccessat2 missing", result, ENOENT);

    struct statx stx;
    memset(&stx, 0, sizeof(stx));
    errno = 0;
    long sx = syscall(SYS_statx, AT_FDCWD, "/dir/file", 0, STATX_SIZE, &stx);
    check("statx", sx == 0 && stx.stx_size == 7, "expected 7-byte file");

    struct statfs fs;
    memset(&fs, 0, sizeof(fs));
    errno = 0;
    int sr = statfs("/", &fs);
    check("statfs", sr == 0 && fs.f_blocks > 0, "expected a populated filesystem");

    int fd = (int)syscall(SYS_openat, AT_FDCWD, "/dir", O_PATH | O_DIRECTORY | O_CLOEXEC, 0);
    check("openat O_PATH", fd >= 0, "O_PATH injection failed");
    if (fd >= 0) {
        struct stat st;
        check("fstat on injected O_PATH", fstat(fd, &st) == 0 && S_ISDIR(st.st_mode), "failed");
        close(fd);
    }
}

static void test_mutations(void) {
    int fd = (int)syscall(SYS_openat, AT_FDCWD, "/tmp/newfile",
                          O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600);
    check("openat O_CREAT|O_EXCL", fd >= 0, "failed");
    if (fd >= 0) {
        check("write to created file", write(fd, "new\n", 4) == 4, "write failed");
        errno = 0;
        long owned = syscall(SYS_fchown, fd, 0, 0);
        check("fchown under fake root", owned == 0, "failed");
        close(fd);
        check_text("read created file", "/tmp/newfile", "new\n");
    } else {
        errno = 0;
        syscall(SYS_openat, AT_FDCWD, "/tmp/newfile", O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC,
                0600);
        check_errno("O_EXCL on existing file", -1, EEXIST);
    }

    mode_t old_umask = umask(0077);
    int umask_fd = (int)syscall(SYS_openat, AT_FDCWD, "/tmp/umaskfile",
                                O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0666);
    umask(old_umask);
    check("openat with tracee umask", umask_fd >= 0, "failed");
    if (umask_fd >= 0) {
        close(umask_fd);
        struct stat st;
        errno = 0;
        long result = syscall(SYS_newfstatat, AT_FDCWD, "/tmp/umaskfile", &st, 0);
        check("created file mode follows tracee umask",
              result == 0 && (st.st_mode & 0777) == 0600, "expected mode 0600");
    }

    errno = 0;
    long result = syscall(SYS_mkdirat, AT_FDCWD, "/tmp/newdir", 0755);
    check("mkdirat", result == 0, "failed");
    if (result == 0) {
        errno = 0;
        result = syscall(SYS_symlinkat, "target", AT_FDCWD, "/tmp/newdir/link");
        check("symlinkat", result == 0, "failed");

        char target[32] = {0};
        ssize_t n = (ssize_t)syscall(SYS_readlinkat, AT_FDCWD, "/tmp/newdir/link", target,
                                     sizeof(target));
        check("readlinkat on created symlink", n == 6 && strcmp(target, "target") == 0,
              "wrong symlink target");

        errno = 0;
        result = syscall(SYS_renameat, AT_FDCWD, "/tmp/newdir/link", AT_FDCWD,
                         "/tmp/newdir/link2");
        check("renameat", result == 0, "failed");
        errno = 0;
        result = syscall(SYS_unlinkat, AT_FDCWD, "/tmp/newdir/link2", 0);
        check("unlinkat", result == 0, "failed");
        errno = 0;
        result = syscall(SYS_unlinkat, AT_FDCWD, "/tmp/newdir", AT_REMOVEDIR);
        check("unlinkat AT_REMOVEDIR", result == 0, "failed");
    }

    errno = 0;
    result = syscall(SYS_unlinkat, AT_FDCWD, "/tmp/newfile", 0);
    check("cleanup newfile", result == 0, "failed");
    errno = 0;
    result = syscall(SYS_unlinkat, AT_FDCWD, "/tmp/umaskfile", 0);
    check("cleanup umaskfile", result == 0, "failed");
}

/* The supervisor clears SIGSYS from every rt_sigprocmask request, because a
 * blocked SIGSYS cannot be delivered: Android traps some syscalls with
 * SECCOMP_RET_TRAP and a blocked SIGSYS would kill the thread before the shim
 * handler could answer (fake-chroot-ng virtualizes rt_sigprocmask likewise). */
static void test_sigsys_never_blocked(void) {
    sigset_t all, cur;
    sigfillset(&all);
    errno = 0;
    if (sigprocmask(SIG_BLOCK, &all, NULL) != 0) {
        check("sigprocmask(SIG_BLOCK, all)", false, "failed");
        return;
    }
    sigemptyset(&cur);
    sigprocmask(SIG_BLOCK, NULL, &cur);
    check("SIGSYS is not blocked after SIG_BLOCK(all)", !sigismember(&cur, SIGSYS),
          "SIGSYS was left blocked");
    check("other signals are blocked as requested", sigismember(&cur, SIGTERM),
          "SIGTERM should stay blocked");
    sigprocmask(SIG_SETMASK, &all, NULL); /* the set's SIGSYS bit was cleared too */
    sigemptyset(&cur);
    sigprocmask(SIG_BLOCK, NULL, &cur);
    check("SIGSYS still unblocked after SIG_SETMASK", !sigismember(&cur, SIGSYS),
          "SIGSYS was left blocked");
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, NULL);
}

static int dir_contains(const char *path, const char *want) {
    DIR *d = opendir(path);
    if (!d) return 0;
    struct dirent *e;
    int found = 0;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, want)) { found = 1; break; }
    }
    closedir(d);
    return found;
}

/* Auto special directories: /dev whitelist and /proc (no --bind needed). */
static void test_special_dirs(void) {
    struct stat st;
    errno = 0;
    check("stat /dev/null (auto dev)", stat("/dev/null", &st) == 0 && S_ISCHR(st.st_mode),
          "expected the auto /dev whitelist to provide /dev/null");

    int fd = open("/dev/null", O_WRONLY | O_CLOEXEC);
    check("open /dev/null", fd >= 0, "failed");
    if (fd >= 0) {
        check("write /dev/null", write(fd, "x", 1) == 1, "write failed");
        close(fd);
    }

    fd = open("/dev/zero", O_RDONLY | O_CLOEXEC);
    char buf[8];
    memset(buf, 0xff, sizeof buf);
    ssize_t n = fd >= 0 ? read(fd, buf, sizeof buf) : -1;
    if (fd >= 0) close(fd);
    check("read /dev/zero", n == 8 && buf[0] == 0 && buf[7] == 0, "expected zero bytes");

    check("opendir /dev has null (getdents64)", dir_contains("/dev", "null"), "missing");
    check("opendir /dev has urandom", dir_contains("/dev", "urandom"), "missing");
    check("opendir /dev has fd alias", dir_contains("/dev", "fd"), "missing");

    char linkbuf[64];
    memset(linkbuf, 0, sizeof linkbuf);
    ssize_t lr = readlink("/dev/stdin", linkbuf, sizeof linkbuf - 1);
    check("readlink /dev/stdin", lr > 0, "expected a procfs fd link");

    check("opendir /proc has self (auto proc)", dir_contains("/proc", "self"), "missing");
    char own[32];
    snprintf(own, sizeof own, "%d", (int)getpid());
    check("opendir /proc has own pid", dir_contains("/proc", own), "missing");

    fd = open("/proc/self/status", O_RDONLY | O_CLOEXEC);
    check("open /proc/self/status (auto proc)", fd >= 0, "failed");
    if (fd >= 0) close(fd);
}

/* apk names an O_TMPFILE via linkat("/proc/self/fd/N", ..., AT_SYMLINK_FOLLOW).
 * The supervisor translates the procfs path but must pass AT_SYMLINK_FOLLOW
 * to the host linkat (otherwise it links the procfs symlink inode: EXDEV). */
/* ---- getdents64 from a non-leader thread ----------------------------------
 * pidfd_open(2) rejects a non thread-group-leader tid with EINVAL.  The
 * supervisor used to fall back to an O_PATH descriptor for such a thread,
 * and getdents64 on an O_PATH fd is EBADF (java's javac hit this while
 * scanning a directory from a worker thread).  Exercise the same path with a
 * raw CLONE_THREAD thread so the test stays free of a pthread dependency. */
static int threaded_getdents_result;
static int threaded_getdents_fn(void *arg) {
    (void)arg;
    int *out = &threaded_getdents_result;
    int dfd = open("/etc", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd < 0) { *out = -1; return 0; }
    char buf[4096];
    long n = syscall(SYS_getdents64, dfd, buf, sizeof buf);
    close(dfd);
    /* The directory must be non-empty, so a successful listing is > 0. */
    *out = n > 0 ? 1 : -1;
    return 0;
}

static void test_getdents_from_thread(void) {
    const size_t stack_size = 256 * 1024;
    char *stack = malloc(stack_size);
    if (!stack) { check("getdents64 from worker thread", false, "oom"); return; }
    int flags = CLONE_VM | CLONE_THREAD | CLONE_SIGHAND | CLONE_FS | CLONE_FILES;
    int tid = clone(threaded_getdents_fn, stack + stack_size, flags, NULL);
    if (tid < 0) {
        free(stack);
        check("getdents64 from worker thread", false, "clone failed");
        return;
    }
    /* Wait until the thread publishes its result (it then exits). */
    for (int i = 0; i < 2000 && threaded_getdents_result == 0; ++i)
        usleep(1000);
    check("getdents64 from worker thread", threaded_getdents_result == 1, "expected a listing");
    free(stack);
}

static void test_linkat_proc_fd(void) {
    int fd = open("/tmp/linkat_src", O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, 0600);
    if (fd < 0) {
        check("linkat proc fd: create", false, "open failed");
        return;
    }
    write(fd, "x", 1);
    char p[64];
    snprintf(p, sizeof p, "/proc/self/fd/%d", fd);
    errno = 0;
    long r = syscall(SYS_linkat, AT_FDCWD, p, AT_FDCWD, "/tmp/linkat_dst", AT_SYMLINK_FOLLOW);
    struct stat a, b;
    fstat(fd, &a);
    int s = stat("/tmp/linkat_dst", &b);
    check("linkat /proc/self/fd/N + AT_SYMLINK_FOLLOW", r == 0 && s == 0 && a.st_ino == b.st_ino,
          "expected success and same inode");
    close(fd);
    unlink("/tmp/linkat_dst");
    unlink("/tmp/linkat_src");
}

/* apk uses openat(O_TMPFILE) then linkat("/proc/self/fd/N", ..., AT_SYMLINK_FOLLOW)
 * to name the file.  Android may deny both the follow form and AT_EMPTY_PATH;
 * the supervisor then copies the inode content to the destination name. */
static void test_linkat_otmpfile(void) {
    int fd = open("/tmp", O_TMPFILE | O_RDWR | O_CLOEXEC, 0644);
    if (fd < 0) return;  /* O_TMPFILE unsupported: skip */
    write(fd, "hello", 5);
    char p[64];
    snprintf(p, sizeof p, "/proc/self/fd/%d", fd);
    errno = 0;
    long r = syscall(SYS_linkat, AT_FDCWD, p, AT_FDCWD, "/tmp/otmp_dst", AT_SYMLINK_FOLLOW);
    check("linkat O_TMPFILE /proc/self/fd + AT_SYMLINK_FOLLOW", r == 0, "expected success");
    if (r == 0) {
        char buf[16];
        int f2 = open("/tmp/otmp_dst", O_RDONLY | O_CLOEXEC);
        ssize_t n = f2 >= 0 ? read(f2, buf, sizeof buf) : -1;
        if (f2 >= 0) close(f2);
        check("O_TMPFILE link content", n == 5 && memcmp(buf, "hello", 5) == 0, "content differs");
        unlink("/tmp/otmp_dst");
    }
    close(fd);
}

static void test_raw_state_changes_are_blocked(void) {



    errno = 0;
    long result = syscall(SYS_chdir, "/dir");
    check_errno("raw chdir is blocked (needs shim)", result, ENOSYS);

    char *arguments[] = {(char *)"/definitely-missing", NULL};
    errno = 0;
    result = syscall(SYS_execve, "/definitely-missing", arguments, environ);
    check_errno("raw execve is blocked (needs shim)", result, ENOSYS);
}

/* "fake" mode: run under --fake-id=4242:4242 and print credential observations */
static void test_fake_id_mode(void) {
    printf("fake: uid=%d euid=%d gid=%d egid=%d\n", getuid(), geteuid(), getgid(), getegid());
    printf("fake: env USER=%s LOGNAME=%s HOME=%s SHELL=%s\n",
           getenv("USER") ?: "-", getenv("LOGNAME") ?: "-", getenv("HOME") ?: "-",
           getenv("SHELL") ?: "-");
    gid_t gl[8];
    int nr = getgroups(8, gl);
    printf("fake: groups=%d", nr);
    for (int i = 0; i < nr && i < 8; i++) printf(" %d", (int)gl[i]);
    printf("\n");
    struct stat st;
    if (stat("/etc/hostname", &st) == 0)
        printf("fake: stat=%d:%d\n", (int)st.st_uid, (int)st.st_gid);
    int r = setuid(1234);
    printf("fake: setuid1234=%d uid=%d euid=%d\n", r, getuid(), geteuid());
    errno = 0;
    r = setuid(0);
    printf("fake: regain=%d errno=%d\n", r, errno);
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "fake") == 0) {
        test_fake_id_mode();
        return 0;
    }

    test_open_and_symlinks();
    test_stat();
    test_cwd();
    test_openat2();
    test_metadata();
    test_mutations();
    test_sigsys_never_blocked();
    test_special_dirs();
    test_getdents_from_thread();
    test_linkat_proc_fd();
    test_linkat_otmpfile();
    test_raw_state_changes_are_blocked();
    printf("guest checks: %d passed, %d failed\n", passes, failures);
    return failures == 0 ? 0 : 1;
}

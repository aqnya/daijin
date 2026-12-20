// SPDX-License-Identifier: MIT
/*
 * Test-only libc execve interposer.  It behaves like Termux's termux-exec in
 * the one way that matters here: before forwarding execve it probes the path
 * with access(2).  If sroot calls libc execve for its initial child (instead of
 * a raw syscall), the supervisor sees the already-translated host path from
 * access(2), translates it a second time as a guest path, and the exec fails.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dlfcn.h>
#include <errno.h>
#include <unistd.h>

typedef int (*execve_fn)(const char*, char* const[], char* const[]);

int execve(const char* path, char* const argv[], char* const envp[]) {
    if (access(path, X_OK) != 0) return -1;
    static execve_fn next = 0;
    if (next == 0) next = (execve_fn)dlsym(RTLD_NEXT, "execve");
    if (next == 0) {
        errno = ENOSYS;
        return -1;
    }
    return next(path, argv, envp);
}

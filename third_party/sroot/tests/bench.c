// SPDX-License-Identifier: MIT
// syscall/path workload benchmark used to compare sroot and proot.
// Prints one line: "<mode> <n> <elapsed_seconds> <checksum>"
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static long do_stat(const char *path, int n) {
    struct stat st;
    long ok = 0;
    for (int i = 0; i < n; i++)
        if (stat(path, &st) == 0) ok++;
    return ok;
}

static long do_open(const char *path, int n) {
    char buf[64];
    long ok = 0;
    for (int i = 0; i < n; i++) {
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        if (read(fd, buf, sizeof buf) > 0) ok++;
        close(fd);
    }
    return ok;
}

static long do_access(const char *path, int n) {
    long ok = 0;
    for (int i = 0; i < n; i++)
        if (access(path, R_OK) == 0) ok++;
    return ok;
}

static long do_getpid(int n) {
    long s = 0;
    for (int i = 0; i < n; i++) s += (long)getpid();
    return s;
}

static long do_cpu(int n) {
    volatile double x = 1.0;
    for (int i = 0; i < n; i++) x = x * 1.0000001 + 0.5;
    return (long)x;
}

static long do_walk(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return 0;
    long count = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        count++;
        char path[4096];
        if (snprintf(path, sizeof path, "%s/%s", dir, e->d_name) >= (int)sizeof path) continue;
        struct stat st;
        if (lstat(path, &st) == 0 && S_ISDIR(st.st_mode)) count += do_walk(path);
    }
    closedir(d);
    return count;
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: bench MODE N [PATH [ROUNDS]]\n");
        return 2;
    }
    const char *mode = argv[1];
    int n = atoi(argv[2]);
    const char *path = argc > 3 ? argv[3] : "etc/alpine-release";
    int rounds = argc > 4 ? atoi(argv[4]) : 1;
    if (rounds < 1) rounds = 1;

    for (int round = 0; round < rounds; round++) {
        double t0 = now_sec();
        long checksum = 0;
        if (!strcmp(mode, "stat")) checksum = do_stat(path, n);
        else if (!strcmp(mode, "open")) checksum = do_open(path, n);
        else if (!strcmp(mode, "access")) checksum = do_access(path, n);
        else if (!strcmp(mode, "getpid")) checksum = do_getpid(n);
        else if (!strcmp(mode, "cpu")) checksum = do_cpu(n);
        else if (!strcmp(mode, "walk")) { long c = 0; for (int i = 0; i < n; i++) c += do_walk(path); checksum = c; }
        else { fprintf(stderr, "unknown mode %s\n", mode); return 2; }
        double t1 = now_sec();
        printf("%s %d %.6f %ld\n", mode, n, t1 - t0, checksum);
    }
    return 0;
}

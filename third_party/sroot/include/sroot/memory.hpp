// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "sroot/common.hpp"

namespace sroot {

// Reads and writes the memory of one tracee. It uses process_vm_readv(2) /
// process_vm_writev(2), with /proc/<tid>/mem as a fallback. No ptrace(2) call is
// ever made. The access checks performed by the kernel for these interfaces are
// the same ancestry/permission checks used for a debugger.
class TraceeMemory {
public:
    explicit TraceeMemory(pid_t tid) : tid_(tid) {}

    bool read(uint64_t address, void* buffer, size_t length, int* err) const;
    bool write(uint64_t address, const void* buffer, size_t length, int* err) const;

    // Reads a NUL-terminated path, at most max bytes including the terminator.
    // Returns ENAMETOOLONG when no terminator is found within max bytes.
    bool read_cstring(uint64_t address, std::string* out, size_t max, int* err) const;

private:
    bool read_vm(uint64_t address, void* buffer, size_t length, int* err) const;
    bool write_vm(uint64_t address, const void* buffer, size_t length, int* err) const;
    bool ensure_mem_fd(bool writable) const;
    bool read_proc_mem(uint64_t address, void* buffer, size_t length, int* err) const;
    bool write_proc_mem(uint64_t address, const void* buffer, size_t length, int* err) const;

    pid_t tid_;
    mutable UniqueFd mem_fd_;
    mutable bool mem_fd_writable_ = false;
    mutable int mem_fd_error_ = 0;
};

// Duplicates a file descriptor held by a tracee. Uses pidfd_getfd(2) when
// available and falls back to opening /proc/<tid>/fd/<fd> with O_PATH.
int dup_tracee_fd(pid_t tid, int fd);

}  // namespace sroot

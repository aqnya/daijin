// SPDX-License-Identifier: MIT
#include "sroot/memory.hpp"

#include <fcntl.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace sroot {

bool TraceeMemory::read_vm(uint64_t address, void* buffer, size_t length, int* err) const {
    if (length == 0) return true;
    if (address == 0 || address > UINT64_MAX - length) {
        if (err) *err = EFAULT;
        return false;
    }
    struct iovec local {
        buffer, length
    };
    struct iovec remote {
        reinterpret_cast<void*>(static_cast<uintptr_t>(address)), length
    };
    ssize_t n = ::process_vm_readv(tid_, &local, 1, &remote, 1, 0);
    if (n == static_cast<ssize_t>(length)) return true;
    if (err) *err = (n < 0) ? errno : EFAULT;
    return false;
}

bool TraceeMemory::write_vm(uint64_t address, const void* buffer, size_t length, int* err) const {
    if (length == 0) return true;
    if (address == 0 || address > UINT64_MAX - length) {
        if (err) *err = EFAULT;
        return false;
    }
    struct iovec local {
        const_cast<void*>(buffer), length
    };
    struct iovec remote {
        reinterpret_cast<void*>(static_cast<uintptr_t>(address)), length
    };
    ssize_t n = ::process_vm_writev(tid_, &local, 1, &remote, 1, 0);
    if (n == static_cast<ssize_t>(length)) return true;
    if (err) *err = (n < 0) ? errno : EFAULT;
    return false;
}

bool TraceeMemory::ensure_mem_fd(bool writable) const {
    if (mem_fd_.valid()) {
        if (!writable || mem_fd_writable_) return true;
        mem_fd_.reset();
    }
    if (mem_fd_error_ != 0 && mem_fd_error_ != EBUSY) return false;
    UniqueFd fd(::open(proc_path(tid_, "/mem").c_str(), O_RDWR | O_CLOEXEC));
    if (!fd.valid()) {
        mem_fd_error_ = errno;
        return false;
    }
    mem_fd_ = std::move(fd);
    mem_fd_writable_ = true;
    mem_fd_error_ = 0;
    return true;
}

bool TraceeMemory::read_proc_mem(uint64_t address, void* buffer, size_t length, int* err) const {
    if (!ensure_mem_fd(false)) {
        if (err) *err = mem_fd_error_ ? mem_fd_error_ : EPERM;
        return false;
    }
    size_t done = 0;
    while (done < length) {
        ssize_t n = ::pread(mem_fd_.get(), static_cast<char*>(buffer) + done, length - done,
                            static_cast<off_t>(address + done));
        if (n < 0) {
            if (errno == EINTR) continue;
            if (err) *err = errno;
            return false;
        }
        if (n == 0) {
            if (err) *err = EIO;
            return false;
        }
        done += static_cast<size_t>(n);
    }
    return true;
}

bool TraceeMemory::write_proc_mem(uint64_t address, const void* buffer, size_t length,
                                  int* err) const {
    if (!ensure_mem_fd(true)) {
        if (err) *err = mem_fd_error_ ? mem_fd_error_ : EPERM;
        return false;
    }
    size_t done = 0;
    while (done < length) {
        ssize_t n = ::pwrite(mem_fd_.get(), static_cast<const char*>(buffer) + done,
                             length - done, static_cast<off_t>(address + done));
        if (n < 0) {
            if (errno == EINTR) continue;
            if (err) *err = errno;
            return false;
        }
        if (n == 0) {
            if (err) *err = EIO;
            return false;
        }
        done += static_cast<size_t>(n);
    }
    return true;
}

bool TraceeMemory::read(uint64_t address, void* buffer, size_t length, int* err) const {
    int vm_err = 0;
    if (read_vm(address, buffer, length, &vm_err)) return true;
    int proc_err = 0;
    if (read_proc_mem(address, buffer, length, &proc_err)) return true;
    if (err) *err = vm_err ? vm_err : proc_err;
    return false;
}

bool TraceeMemory::write(uint64_t address, const void* buffer, size_t length, int* err) const {
    int vm_err = 0;
    if (write_vm(address, buffer, length, &vm_err)) return true;
    int proc_err = 0;
    if (write_proc_mem(address, buffer, length, &proc_err)) return true;
    if (err) *err = vm_err ? vm_err : proc_err;
    return false;
}

bool TraceeMemory::read_cstring(uint64_t address, std::string* out, size_t max, int* err) const {
    out->clear();
    if (address == 0) {
        if (err) *err = EFAULT;
        return false;
    }
    size_t remaining = max;
    uint64_t current = address;
    std::vector<char> chunk;
    while (remaining > 0) {
        size_t page_offset = static_cast<size_t>(current & 4095);
        size_t wanted = std::min(remaining, 4096 - page_offset);
        chunk.resize(wanted);
        int read_err = 0;
        if (!read(current, chunk.data(), wanted, &read_err)) {
            if (err) *err = read_err ? read_err : EFAULT;
            return false;
        }
        for (size_t i = 0; i < wanted; ++i) {
            if (chunk[i] == '\0') {
                out->append(chunk.data(), i);
                return true;
            }
        }
        out->append(chunk.data(), wanted);
        current += wanted;
        remaining -= wanted;
    }
    if (err) *err = ENAMETOOLONG;
    return false;
}

namespace {

// pidfd_open(2) only accepts a thread-group leader; for a worker thread it
// fails with EINVAL.  The fd table is shared by the whole process, so a pidfd
// for the group leader gives access to the same descriptors.  Returns tid
// itself when the Tgid cannot be read.
pid_t thread_group_leader(pid_t tid) {
    std::string path = proc_path(tid, "/status");
    UniqueFd status_fd(::open(path.c_str(), O_RDONLY | O_CLOEXEC));
    if (!status_fd.valid()) return tid;
    char buffer[4096];
    ssize_t n;
    size_t used = 0;
    while (used + 1 < sizeof buffer &&
           (n = ::read(status_fd.get(), buffer + used, sizeof buffer - 1 - used)) > 0) {
        used += static_cast<size_t>(n);
    }
    buffer[used] = '\0';
    const char* tgid = std::strstr(buffer, "\nTgid:");
    if (tgid == nullptr) return tid;
    tgid += 6;
    while (*tgid == ' ' || *tgid == '\t') ++tgid;
    char* end = nullptr;
    long value = std::strtol(tgid, &end, 10);
    if (end == tgid || value <= 0) return tid;
    return static_cast<pid_t>(value);
}

}  // namespace

int dup_tracee_fd(pid_t tid, int fd) {
    if (fd < 0) return -EBADF;
#if defined(SYS_pidfd_open) && defined(SYS_pidfd_getfd)
    int pidfd = static_cast<int>(::syscall(SYS_pidfd_open, tid, 0));
    if (pidfd < 0 && errno == EINVAL) {
        // tid is a non-leader thread: retry with its thread-group leader.
        pidfd = static_cast<int>(::syscall(SYS_pidfd_open, thread_group_leader(tid), 0));
    }
    if (pidfd >= 0) {
        int duplicate = static_cast<int>(::syscall(SYS_pidfd_getfd, pidfd, fd, 0));
        int saved_errno = errno;
        ::close(pidfd);
        if (duplicate >= 0) return duplicate;
        errno = saved_errno;
    }
#endif
    UniqueFd path_fd(::open(proc_path(tid, "/fd/" + std::to_string(fd)).c_str(),
                            O_PATH | O_CLOEXEC));
    if (path_fd.valid()) return path_fd.release();
    return -errno;
}

}  // namespace sroot

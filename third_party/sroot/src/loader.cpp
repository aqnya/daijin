// SPDX-License-Identifier: MIT
#include "sroot/loader.hpp"

#include <elf.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <vector>

namespace sroot {
namespace {

uint32_t read_u32(const std::vector<uint8_t> &data, size_t offset) {
    uint32_t value = 0;
    std::memcpy(&value, data.data() + offset, sizeof(value));
    return value;
}

void write_u32(std::vector<uint8_t> &data, size_t offset, uint32_t value) {
    std::memcpy(data.data() + offset, &value, sizeof(value));
}

#if defined(__aarch64__)
bool patch_aarch64(std::vector<uint8_t> &data, size_t begin, size_t end,
                   const std::vector<int> &syscall_nrs, bool *patched) {
    // AArch64: mov x8/w8, #nr followed within a few instructions by svc #0.
    // Replace the svc with "mov x0, #-ENOSYS" so the syscall is never issued
    // (Android's default seccomp action traps even unknown syscall numbers).
    constexpr uint32_t kMovnX0Enosys = 0x928004A0U;  // mov x0, #-38
    constexpr uint32_t kSvc0 = 0xD4000001U;
    for (size_t offset = begin; offset + 4 <= end; offset += 4) {
        uint32_t insn = read_u32(data, offset);
        bool match = false;
        for (int nr : syscall_nrs) {
            if (nr < 0 || nr > 0xFFFF) continue;
            uint32_t imm = static_cast<uint32_t>(nr) << 5;
            uint32_t mov_x8 = 0xD2800000U | imm | 8U;
            uint32_t mov_w8 = 0x52800000U | imm | 8U;
            if (insn == mov_x8 || insn == mov_w8) {
                match = true;
                break;
            }
        }
        if (!match) continue;
        size_t limit = offset + 16 * 4;
        if (limit > end) limit = end;
        for (size_t scan = offset + 4; scan + 4 <= limit; scan += 4) {
            if (read_u32(data, scan) == kSvc0) {
                write_u32(data, scan, kMovnX0Enosys);
                *patched = true;
                break;
            }
        }
    }
    return true;
}
#endif

#if defined(__x86_64__)
bool patch_x86_64(std::vector<uint8_t> &data, size_t begin, size_t end,
                  const std::vector<int> &syscall_nrs, bool *patched) {
    // x86_64: mov eax, nr (b8 imm32) followed by syscall (0f 05).
    // Replace the mov with "push -38; pop rax; nop; nop" and nop out syscall.
    const uint8_t push_neg38[] = {0x6A, 0xDA, 0x58, 0x90, 0x90};
    for (size_t offset = begin; offset + 5 <= end; ++offset) {
        if (data[offset] != 0xB8) continue;
        uint32_t nr = 0;
        std::memcpy(&nr, data.data() + offset + 1, sizeof(nr));
        bool match = false;
        for (int expected : syscall_nrs) {
            if (expected >= 0 && nr == static_cast<uint32_t>(expected)) {
                match = true;
                break;
            }
        }
        if (!match) continue;
        size_t limit = offset + 5 + 16;
        if (limit > end) limit = end;
        for (size_t scan = offset + 5; scan + 2 <= limit; ++scan) {
            if (data[scan] == 0x0F && data[scan + 1] == 0x05) {
                std::memcpy(data.data() + offset, push_neg38,
                            sizeof(push_neg38));
                data[scan] = 0x90;
                data[scan + 1] = 0x90;
                *patched = true;
                break;
            }
        }
    }
    return true;
}
#endif

bool patch_elf_loader(std::vector<uint8_t> &data,
                      const std::vector<int> &syscall_nrs, bool *patched) {
    if (data.size() < sizeof(Elf64_Ehdr)) return false;
    Elf64_Ehdr ehdr {};
    std::memcpy(&ehdr, data.data(), sizeof(ehdr));
    if (std::memcmp(ehdr.e_ident, ELFMAG, SELFMAG) != 0 ||
        ehdr.e_ident[EI_CLASS] != ELFCLASS64 ||
        ehdr.e_ident[EI_DATA] != ELFDATA2LSB) {
        return false;
    }
#if defined(__aarch64__)
    if (ehdr.e_machine != EM_AARCH64) return false;
#elif defined(__x86_64__)
    if (ehdr.e_machine != EM_X86_64) return false;
#else
    return false;
#endif
    if (ehdr.e_phentsize < sizeof(Elf64_Phdr) || ehdr.e_phnum > 1024) {
        return false;
    }
    for (uint16_t i = 0; i < ehdr.e_phnum; ++i) {
        size_t ph_off = static_cast<size_t>(ehdr.e_phoff) +
                        static_cast<size_t>(i) * ehdr.e_phentsize;
        if (ph_off + sizeof(Elf64_Phdr) > data.size()) return false;
        Elf64_Phdr phdr {};
        std::memcpy(&phdr, data.data() + ph_off, sizeof(phdr));
        if (phdr.p_type != PT_LOAD || (phdr.p_flags & PF_X) == 0) continue;
        if (phdr.p_offset > data.size() ||
            phdr.p_filesz > data.size() - phdr.p_offset) {
            return false;
        }
        size_t begin = static_cast<size_t>(phdr.p_offset);
        size_t end = begin + static_cast<size_t>(phdr.p_filesz);
#if defined(__aarch64__)
        begin = (begin + 3) & ~size_t {3};
        end &= ~size_t {3};
        patch_aarch64(data, begin, end, syscall_nrs, patched);
#elif defined(__x86_64__)
        patch_x86_64(data, begin, end, syscall_nrs, patched);
#endif
    }
    return true;
}

bool write_patched_file(const std::vector<uint8_t> &data,
                        const std::string &original_path,
                        std::string *patched_path, std::string *error) {
    std::vector<std::string> candidate_dirs;
    const char *tmpdir = std::getenv("TMPDIR");
    if (tmpdir != nullptr && *tmpdir != '\0') candidate_dirs.emplace_back(tmpdir);
    candidate_dirs.emplace_back("/tmp");
    size_t slash = original_path.find_last_of('/');
    if (slash != std::string::npos) {
        candidate_dirs.push_back(slash == 0 ? "/" : original_path.substr(0, slash));
    }
    std::vector<char> path;
    int fd = -1;
    for (const std::string &dir : candidate_dirs) {
        std::string pattern = (dir == "/" ? "/" : dir + "/") + ".sroot-ld-XXXXXX";
        path.assign(pattern.begin(), pattern.end());
        path.push_back('\0');
        fd = ::mkstemp(path.data());
        if (fd >= 0) break;
    }
    if (fd < 0) {
        if (error) *error = "mkstemp failed";
        return false;
    }
    size_t done = 0;
    while (done < data.size()) {
        ssize_t n = ::write(fd, data.data() + done, data.size() - done);
        if (n < 0) {
            if (errno == EINTR) continue;
            ::close(fd);
            ::unlink(path.data());
            if (error) *error = "failed to write patched loader";
            return false;
        }
        done += static_cast<size_t>(n);
    }
    ::fchmod(fd, 0755);
    ::close(fd);
    if (patched_path) *patched_path = path.data();
    return true;
}

bool valid_elf_header(const std::vector<uint8_t> &data, Elf64_Ehdr *ehdr) {
    if (data.size() < sizeof(Elf64_Ehdr)) return false;
    std::memcpy(ehdr, data.data(), sizeof(*ehdr));
    if (std::memcmp(ehdr->e_ident, ELFMAG, SELFMAG) != 0 ||
        ehdr->e_ident[EI_CLASS] != ELFCLASS64 ||
        ehdr->e_ident[EI_DATA] != ELFDATA2LSB) {
        return false;
    }
#if defined(__aarch64__)
    if (ehdr->e_machine != EM_AARCH64) return false;
#elif defined(__x86_64__)
    if (ehdr->e_machine != EM_X86_64) return false;
#else
    return false;
#endif
    return ehdr->e_phentsize >= sizeof(Elf64_Phdr) && ehdr->e_phnum <= 1024;
}

}  // namespace

bool host_traps_syscall(int syscall_nr) {
    static int cached_nrs[8] = {};
    static bool cached_results[8] = {};
    static int cached_count = 0;
    for (int i = 0; i < cached_count; ++i) {
        if (cached_nrs[i] == syscall_nr) return cached_results[i];
    }

    bool trapped = false;
    pid_t child = ::fork();
    if (child == 0) {
        sigset_t set;
        sigemptyset(&set);
        sigaddset(&set, SIGSYS);
        ::sigprocmask(SIG_UNBLOCK, &set, nullptr);
        ::signal(SIGSYS, SIG_DFL);
        (void)::syscall(syscall_nr, nullptr, 0, 0, 0);
        _exit(0);
    }
    if (child > 0) {
        int status = 0;
        while (::waitpid(child, &status, 0) < 0 && errno == EINTR) {
        }
        trapped = WIFSIGNALED(status) && WTERMSIG(status) == SIGSYS;
    }
    if (cached_count < 8) {
        cached_nrs[cached_count] = syscall_nr;
        cached_results[cached_count] = trapped;
        ++cached_count;
    }
    return trapped;
}

bool create_patched_loader(const std::string &loader_path,
                           const std::vector<int> &syscall_nrs,
                           std::string *patched_path, bool *patched_any,
                           std::string *error) {
    if (patched_path) patched_path->clear();
    if (patched_any) *patched_any = false;
    std::ifstream input(loader_path, std::ios::binary);
    if (!input) {
        if (error) *error = "cannot read glibc loader: " + loader_path;
        return false;
    }
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(input)),
                              std::istreambuf_iterator<char>());
    if (data.empty()) {
        if (error) *error = "empty glibc loader: " + loader_path;
        return false;
    }
    bool patched = false;
    if (!patch_elf_loader(data, syscall_nrs, &patched)) {
        if (error) *error = "unsupported glibc loader ELF: " + loader_path;
        return false;
    }
    if (!patched) {
        if (patched_any) *patched_any = false;
        if (error) *error = "no early glibc syscall site found";
        return false;
    }
    if (!write_patched_file(data, loader_path, patched_path, error)) return false;
    if (patched_any) *patched_any = true;
    return true;
}

bool create_patched_static_executable(const std::string &executable_path,
                                      const std::vector<int> &syscall_nrs,
                                      std::string *patched_path,
                                      std::string *error) {
    if (patched_path) patched_path->clear();
    std::ifstream input(executable_path, std::ios::binary);
    if (!input) {
        if (error) *error = "cannot read executable: " + executable_path;
        return false;
    }
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(input)),
                              std::istreambuf_iterator<char>());
    Elf64_Ehdr ehdr {};
    if (!valid_elf_header(data, &ehdr)) {
        if (error) *error = "not a supported ELF executable: " + executable_path;
        return false;
    }
    if (ehdr.e_type != ET_EXEC && ehdr.e_type != ET_DYN) {
        if (error) *error = "not an ELF executable: " + executable_path;
        return false;
    }
    if (ehdr.e_entry == 0) {
        if (error) *error = "ELF file has no entry point: " + executable_path;
        return false;
    }
    for (uint16_t i = 0; i < ehdr.e_phnum; ++i) {
        size_t ph_off = static_cast<size_t>(ehdr.e_phoff) +
                        static_cast<size_t>(i) * ehdr.e_phentsize;
        if (ph_off + sizeof(Elf64_Phdr) > data.size()) {
            if (error) *error = "truncated ELF program headers: " + executable_path;
            return false;
        }
        Elf64_Phdr phdr {};
        std::memcpy(&phdr, data.data() + ph_off, sizeof(phdr));
        if (phdr.p_type == PT_INTERP) {
            if (error) *error = "executable is dynamically linked: " + executable_path;
            return false;
        }
    }
    bool patched = false;
    if (!patch_elf_loader(data, syscall_nrs, &patched)) {
        if (error) *error = "unsupported ELF executable: " + executable_path;
        return false;
    }
    if (!patched) {
        if (error) *error = "no trapped syscall site found";
        return false;
    }
    return write_patched_file(data, executable_path, patched_path, error);
}

}  // namespace sroot

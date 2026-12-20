// SPDX-License-Identifier: MIT
#pragma once

#include <string>
#include <vector>

#include "sroot/path.hpp"

namespace sroot {

enum class LibcKind {
    Unknown,
    Bionic,
    Glibc,
    Musl,
};

// The libc that the running sroot executable itself was built against.
LibcKind host_libc_kind();
const char* libc_kind_name(LibcKind kind);
// Classifies a dynamic loader path such as /lib/ld-musl-aarch64.so.1.
LibcKind classify_loader(const std::string& loader_path);

struct ExecPlan {
    std::string host_executable;
    std::vector<std::string> argv;
    std::vector<int> inherited_fds;
    // True when the program that will actually run is a static ELF executable
    // (no PT_INTERP), including static-PIE binaries.
    bool static_elf = false;
    // Best-effort ABI of the guest program that will actually run. Unknown for
    // static executables. Used only to decide whether the host-built shim can
    // plausibly be preloaded into the guest.
    LibcKind libc = LibcKind::Unknown;
};

// Resolves the initial guest command and plans an exec that does not require
// the kernel to look up a guest PT_INTERP from the host root.
class ExecPlanner {
public:
    ExecPlanner(const PathResolver& paths, std::string cwd, std::string env_path);

    // command is argv[0] as typed by the user. On success *virtual_path is a
    // canonical absolute path in the virtual namespace.
    bool find_command(const std::string& command, std::string* virtual_path, int* err) const;

    bool plan(const std::string& virtual_path, const std::vector<std::string>& argv,
              ExecPlan* out, int* err) const;

private:
    bool plan_exec(const std::string& virtual_path, const std::vector<std::string>& argv,
                   int depth, const std::vector<int>& inherited, ExecPlan* out, int* err) const;

    const PathResolver& paths_;
    std::string cwd_;
    std::string env_path_;
};

bool read_elf_interpreter(int fd, std::string* interpreter, bool* is_elf, int* err);
bool read_shebang(int fd, std::string* interpreter, std::string* optional_arg, bool* is_script,
                  int* err);

}  // namespace sroot

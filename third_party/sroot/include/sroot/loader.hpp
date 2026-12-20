// SPDX-License-Identifier: MIT
#pragma once

#include <string>
#include <vector>

namespace sroot {

// Returns true when a direct syscall with the given number is killed by the
// host's seccomp policy with SIGSYS (as Android's app filter does).
bool host_traps_syscall(int syscall_nr);

// Creates a patched copy of a glibc dynamic loader that skips the given
// early-startup syscalls (set_robust_list/rseq) before shim constructors run.
// On success *patched_path is the host path of the copied loader and
// *patched_any reports whether an instruction was changed.
bool create_patched_loader(const std::string &loader_path,
                           const std::vector<int> &syscall_nrs,
                           std::string *patched_path, bool *patched_any,
                           std::string *error);

} // namespace sroot

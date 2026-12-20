// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <vector>

namespace sroot {

// Syscall numbers covered by the user-notification filter.
std::vector<int> filtered_syscall_numbers();

// Installs a seccomp-bpf filter on the calling thread/process using
// SECCOMP_RET_USER_NOTIF. Requires PR_SET_NO_NEW_PRIVS to have been set.
// Returns the listener fd, or -1 with *err set.
int install_user_notif_filter(int* err);

// SCM_RIGHTS helpers used once at startup to hand the listener to the
// supervisor.
int send_fd_with_payload(int sock, int fd, const void* payload, size_t length);
int recv_fd_with_payload(int sock, void* payload, size_t length, int* fd);

}  // namespace sroot

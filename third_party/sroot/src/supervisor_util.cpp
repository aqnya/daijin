// SPDX-License-Identifier: MIT
// Shared small helpers used by the supervisor modules.
#include "supervisor_internal.hpp"

namespace sroot {

// ---- dirent64 helpers for the synthesized special directories -------------

size_t dirent64_reclen(size_t name_len) {
    return (kDirent64NameOffset + name_len + 1 + 7) & ~static_cast<size_t>(7);
}

bool name_is_number(const std::string& name) {
    if (name.empty()) return false;
    for (char c : name) {
        if (c < '0' || c > '9') return false;
    }
    return true;
}

// Reads the PPid of /proc/<pid>/stat (format: pid (comm) state ppid ...).
// comm can contain spaces and parentheses, so the real fields start after the
// last ')'.
pid_t read_proc_tgid(pid_t tid) {
    std::string text;
    int err = 0;
    if (!read_file_prefix(proc_path(tid, "/status"), 8192, &text, &err)) return tid;
    size_t pos = text.find("Tgid:");
    if (pos == std::string::npos) return tid;
    pos += 5;
    while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t')) pos++;
    char* end = nullptr;
    long value = std::strtol(text.c_str() + pos, &end, 10);
    if (end == text.c_str() + pos || value <= 0) return tid;
    return static_cast<pid_t>(value);
}

pid_t read_proc_ppid(pid_t pid) {
    std::string text;
    int err = 0;
    if (!read_file_prefix(proc_path(pid, "/stat"), 4096, &text, &err)) return -1;
    size_t rp = text.rfind(')');
    if (rp == std::string::npos) return -1;
    char state = 0;
    int ppid = -1;
    if (std::sscanf(text.c_str() + rp + 1, " %c %d", &state, &ppid) < 2) return -1;
    return static_cast<pid_t>(ppid);
}

// The set of pids that belong to this sroot invocation: the initial child and
// all its descendants (the supervisor is a subreaper, so its children list is
// the guest tree plus orphans). /proc listings are filtered to this set.
std::set<pid_t> guest_pid_set(pid_t initial_child) {
    std::set<pid_t> guest;
    guest.insert(initial_child);
    std::map<pid_t, pid_t> parents;
    DIR* d = ::opendir("/proc");
    if (d != nullptr) {
        while (struct dirent* e = ::readdir(d)) {
            if (!name_is_number(e->d_name)) continue;
            pid_t pid = static_cast<pid_t>(std::atoi(e->d_name));
            pid_t ppid = read_proc_ppid(pid);
            if (ppid > 0) parents[pid] = ppid;
        }
        ::closedir(d);
    }
    for (int round = 0; round < 64; ++round) {
        bool changed = false;
        for (const auto& kv : parents) {
            if (guest.count(kv.first)) continue;
            if (guest.count(kv.second)) {
                guest.insert(kv.first);
                changed = true;
            }
        }
        if (!changed) break;
    }
    return guest;
}

bool is_create_flags(uint64_t flags) {
    if (flags & O_CREAT) return true;
#ifdef O_TMPFILE
    if ((flags & O_TMPFILE) == O_TMPFILE) return true;
#endif
    return false;
}

}  // namespace sroot

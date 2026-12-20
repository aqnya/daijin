// SPDX-License-Identifier: MIT
// Supervisor getdents64 handler for synthesized special directories
#include "supervisor_internal.hpp"

namespace sroot {

void Supervisor::handle_getdents64(const Request& request) {
    const int fd = static_cast<int>(request.args[0]);
    const uint64_t buffer_addr = request.args[1];
    const size_t count = static_cast<size_t>(request.args[2]);
    if (count == 0) {
        reply_error(request, EINVAL);
        return;
    }

    const pid_t tid = static_cast<pid_t>(request.tid);
    std::string fd_link;
    int lerr = 0;
    if (!readlink_path(proc_path(tid, "/fd/" + std::to_string(fd)), &fd_link, &lerr)) {
        reply_error(request, lerr == ENOENT ? EBADF : lerr);
        return;
    }
    std::string virtual_path;
    const bool have_virtual = paths_.host_to_virtual(fd_link, &virtual_path);
    const bool dev_dir = have_virtual && virtual_path == "/dev" && paths_.dev_special_active();
    const bool proc_dir = have_virtual && virtual_path == "/proc";

    int dup = dup_tracee_fd(tid, fd);
    if (dup < 0) {
        reply_error(request, -dup);
        return;
    }
    UniqueFd guard(dup);

    if (dev_dir) {
        // Synthesize the /dev listing: ".", "..", then the whitelist entries.
        // The real directory in the rootfs has no entries for these (they are
        // path-resolution overlays), so getdents64 must splice them in.
        off_t cursor = ::lseek(dup, 0, SEEK_CUR);
        if (cursor < 0) cursor = 0;
        std::vector<std::string> names;
        names.emplace_back(".");
        names.emplace_back("..");
        for (const std::string& e : paths_.dev_dir_entries()) names.push_back(e);

        std::vector<char> out;
        size_t added = 0;
        for (size_t i = static_cast<size_t>(cursor); i < names.size(); ++i) {
            const std::string& name = names[i];
            size_t reclen = dirent64_reclen(name.size());
            if (out.size() + reclen > count) break;
            out.resize(out.size() + reclen, 0);
            size_t at = out.size() - reclen;
            uint64_t ino = (i == 0 ? 1 : (i == 1 ? 2 : 100 + i));
            std::memcpy(out.data() + at, &ino, 8);
            int64_t doff = static_cast<int64_t>(i) + 1;
            std::memcpy(out.data() + at + 8, &doff, 8);
            uint16_t rl16 = static_cast<uint16_t>(reclen);
            std::memcpy(out.data() + at + 16, &rl16, 2);
            uint8_t type = kDtChr;
            if (i < 2) type = kDtDir;
            else {
                std::string dummy;
                if (paths_.dev_alias(name, &dummy)) type = kDtLnk;
                else if (name == "pts" || name == "shm") type = kDtDir;
            }
            out[at + 18] = type;
            std::memcpy(out.data() + at + 19, name.data(), name.size());
            out[at + 19 + name.size()] = '\0';
            ++added;
        }
        if (added == 0) {
            if (static_cast<size_t>(cursor) >= names.size()) {
                reply_value(request, 0);
            } else {
                reply_error(request, EINVAL);  // buffer too small for one entry
            }
            return;
        }
        TraceeMemory memory(tid);
        int werr = 0;
        if (!memory.write(buffer_addr, out.data(), out.size(), &werr)) {
            reply_error(request, EFAULT);
            return;
        }
        ::lseek(dup, static_cast<off_t>(cursor + static_cast<off_t>(added)), SEEK_SET);
        reply_value(request, static_cast<uint64_t>(out.size()));
        return;
    }

    std::vector<char> data(count);
    ssize_t n = static_cast<ssize_t>(::syscall(SYS_getdents64, dup, data.data(), count));
    if (n < 0) {
        reply_error(request, errno);
        return;
    }

    if (proc_dir && n > 0) {
        // Hide host processes: keep only pids in our guest tree.
        const std::set<pid_t> keep = guest_pid_set(initial_child_);
        std::vector<char> out;
        for (;;) {
            size_t off = 0;
            out.clear();
            while (off + kDirent64NameOffset <= static_cast<size_t>(n)) {
                uint16_t rl = 0;
                std::memcpy(&rl, data.data() + off + 16, 2);
                if (rl < kDirent64NameOffset) break;
                const char* name = data.data() + off + kDirent64NameOffset;
                size_t maxlen = rl - kDirent64NameOffset;
                std::string sname(name, strnlen(name, maxlen));
                bool keep_entry = true;
                if (name_is_number(sname)) {
                    keep_entry = keep.count(static_cast<pid_t>(std::atoi(sname.c_str()))) > 0;
                }
                if (keep_entry) out.insert(out.end(), data.begin() + static_cast<long>(off),
                                          data.begin() + static_cast<long>(off) + rl);
                off += rl;
            }
            if (!out.empty() || n == 0) break;
            n = static_cast<ssize_t>(::syscall(SYS_getdents64, dup, data.data(), count));
            if (n <= 0) break;
        }
        if (out.size() <= count) data.assign(out.begin(), out.end());
        n = static_cast<ssize_t>(out.size());
    }

    if (n > 0) {
        TraceeMemory memory(tid);
        int werr = 0;
        if (!memory.write(buffer_addr, data.data(), static_cast<size_t>(n), &werr)) {
            reply_error(request, EFAULT);
            return;
        }
    }
    reply_value(request, static_cast<uint64_t>(n));
}


}  // namespace sroot

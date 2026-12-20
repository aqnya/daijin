// SPDX-License-Identifier: MIT
// Supervisor credential (fake uid/gid) and signal-mask emulation
#include "supervisor_internal.hpp"

namespace sroot {

void Supervisor::handle_rt_sigprocmask(const Request& request) {
    const int how = static_cast<int>(request.args[0]);
    const uint64_t set_address = request.args[1];
    const uint64_t sigsetsize = request.args[3];

    // A 64-bit process's kernel sigset is one 64-bit word (64 signals).
    if (sigsetsize != sizeof(uint64_t)) {
        reply_error(request, EINVAL);
        return;
    }
    if (how != 0 && how != 1 && how != 2) {  // SIG_BLOCK, SIG_UNBLOCK, SIG_SETMASK
        reply_error(request, EINVAL);
        return;
    }

    if (set_address != 0 && how != 1) {  // SIG_UNBLOCK cannot add a block
        TraceeMemory memory(static_cast<pid_t>(request.tid));
        uint64_t mask = 0;
        int err = 0;
        if (!memory.read(set_address, &mask, sizeof(mask), &err)) {
            reply_error(request, err ? err : EFAULT);
            return;
        }
        const uint64_t sigsys_bit = 1ULL << (SIGSYS - 1);
        const uint64_t cleared = mask & ~sigsys_bit;
        if (cleared != mask) {
            if (!memory.write(set_address, &cleared, sizeof(cleared), &err)) {
                reply_error(request, err ? err : EFAULT);
                return;
            }
        }
    }
    reply_continue(request);
}

// ---- fake user identity (--fake-id): synthetic per-process credentials ------
//
// Credential syscalls are answered from a small per-process state machine
// (uid/gid/euid/... + supplementary groups) that follows POSIX privilege
// rules: an euid of 0 (fake root) may change ids freely; a non-root fake id
// may only switch to its other saved ids.  Mutation persists for the process
// (keyed by tgid) and children inherit a copy.  This mirrors the "fake user
// identity" of fake-chroot-ng (M7), without its extra stat-owner/capget
// faking beyond the stat ownership remap below.

Supervisor::FakeCred& Supervisor::fake_cred_for(pid_t tid) {
    // Fast path for single-threaded processes: the tid is its own tgid.
    auto direct = fake_creds_.find(tid);
    if (direct != fake_creds_.end()) return direct->second;

    pid_t tgid;
    auto alias = tid_to_tgid_.find(tid);
    if (alias != tid_to_tgid_.end()) {
        tgid = alias->second;
    } else {
        tgid = read_proc_tgid(tid);
        tid_to_tgid_.emplace(tid, tgid);
    }
    auto it = fake_creds_.find(tgid);
    if (it != fake_creds_.end()) return it->second;

    FakeCred c;
    if (fake_id_) {
        c.ruid = c.euid = c.suid = c.fsuid = fake_uid_;
        c.rgid = c.egid = c.sgid = c.fsgid = fake_gid_;
        c.groups.push_back(fake_gid_);
    } else {
        c.ruid = c.euid = c.suid = c.fsuid = real_uid_;
        c.rgid = c.egid = c.sgid = c.fsgid = real_gid_;
        int count = ::getgroups(0, nullptr);
        if (count > 0) {
            c.groups.resize(static_cast<size_t>(count));
            int got = ::getgroups(count, reinterpret_cast<gid_t*>(c.groups.data()));
            if (got < 0) c.groups.clear();
            else c.groups.resize(static_cast<size_t>(got));
        }
    }
    pid_t ppid = read_proc_ppid(tid);
    if (ppid > 0) {
        auto pit = fake_creds_.find(ppid);
        if (pit != fake_creds_.end()) c = pit->second;  // inherit parent's state
    }
    auto inserted = fake_creds_.emplace(tgid, std::move(c));
    return inserted.first->second;
}

void Supervisor::remap_stat_ids(struct stat* st) const {
    if (!fake_id_) return;
    // Files owned by the real invoking uid appear owned by the fake id.
    if (st->st_uid == real_uid_) st->st_uid = fake_uid_;
    if (st->st_gid == real_gid_) st->st_gid = fake_gid_;
}

void Supervisor::remap_statx_ids(struct statx* stx) const {
    if (!fake_id_) return;
    if (stx->stx_uid == real_uid_) stx->stx_uid = fake_uid_;
    if (stx->stx_gid == real_gid_) stx->stx_gid = fake_gid_;
}

void Supervisor::handle_fake_cred(const Request& request) {
    constexpr uint64_t kCredRpcMagic = 0x53524F4352454431ULL;
    if (request.nr == SYS_getuid && request.args[0] == kCredRpcMagic &&
        request.args[1] != 0) {
        Request inner = request;
        inner.nr = static_cast<int>(request.args[1]);
        inner.args[0] = request.args[2];
        inner.args[1] = request.args[3];
        inner.args[2] = request.args[4];
        inner.args[3] = request.args[5];
        inner.args[4] = 0;
        inner.args[5] = 0;
        handle_fake_cred(inner);
        return;
    }
    FakeCred& c = fake_cred_for(static_cast<pid_t>(request.tid));
    TraceeMemory memory(static_cast<pid_t>(request.tid));

    auto put_u32 = [&](uint64_t addr, uint32_t value) -> bool {
        if (addr == 0) return true;
        int e = 0;
        return memory.write(addr, &value, sizeof value, &e);
    };
    auto is_root = [&]() { return c.euid == 0; };

    switch (request.nr) {
        case SYS_getuid: reply_value(request, c.ruid); return;
        case SYS_geteuid: reply_value(request, c.euid); return;
        case SYS_getgid: reply_value(request, c.rgid); return;
        case SYS_getegid: reply_value(request, c.egid); return;

        case SYS_getresuid: {
            if (!put_u32(request.args[0], c.ruid) || !put_u32(request.args[1], c.euid) ||
                !put_u32(request.args[2], c.suid)) {
                reply_error(request, EFAULT);
                return;
            }
            reply_value(request, 0);
            return;
        }
        case SYS_getresgid: {
            if (!put_u32(request.args[0], c.rgid) || !put_u32(request.args[1], c.egid) ||
                !put_u32(request.args[2], c.sgid)) {
                reply_error(request, EFAULT);
                return;
            }
            reply_value(request, 0);
            return;
        }
        case SYS_getgroups: {
            int size = static_cast<int>(request.args[0]);
            uint32_t count = static_cast<uint32_t>(c.groups.size());
            if (size == 0) {
                reply_value(request, count);
                return;
            }
            if (static_cast<uint32_t>(size) < count) {
                reply_error(request, EINVAL);
                return;
            }
            if (count > 0) {
                int e = 0;
                if (!memory.write(request.args[1], c.groups.data(), count * sizeof(uint32_t), &e)) {
                    reply_error(request, EFAULT);
                    return;
                }
            }
            reply_value(request, count);
            return;
        }
        case SYS_setuid: {
            uint32_t uid = static_cast<uint32_t>(request.args[0]);
            if (is_root()) {
                c.ruid = c.euid = c.suid = c.fsuid = uid;
                reply_value(request, 0);
            } else if (uid == c.ruid || uid == c.suid) {
                c.euid = uid;
                c.fsuid = uid;
                reply_value(request, 0);
            } else {
                reply_error(request, EPERM);
            }
            return;
        }
        case SYS_setgid: {
            uint32_t gid = static_cast<uint32_t>(request.args[0]);
            if (is_root()) {
                c.rgid = c.egid = c.sgid = c.fsgid = gid;
                reply_value(request, 0);
            } else if (gid == c.rgid || gid == c.sgid) {
                c.egid = gid;
                c.fsgid = gid;
                reply_value(request, 0);
            } else {
                reply_error(request, EPERM);
            }
            return;
        }
#ifdef SYS_seteuid
        case SYS_seteuid: {
            uint32_t uid = static_cast<uint32_t>(request.args[0]);
            if (is_root() || uid == c.ruid || uid == c.suid) {
                c.euid = uid;
                c.fsuid = uid;
                reply_value(request, 0);
            } else {
                reply_error(request, EPERM);
            }
            return;
        }
        case SYS_setegid: {
            uint32_t gid = static_cast<uint32_t>(request.args[0]);
            if (is_root() || gid == c.rgid || gid == c.sgid) {
                c.egid = gid;
                c.fsgid = gid;
                reply_value(request, 0);
            } else {
                reply_error(request, EPERM);
            }
            return;
        }
#endif
        case SYS_setreuid:
        case SYS_setregid: {
            bool is_uid = request.nr == SYS_setreuid;
            uint32_t a = static_cast<uint32_t>(request.args[0]);
            uint32_t b = static_cast<uint32_t>(request.args[1]);
            uint32_t ru = is_uid ? c.ruid : c.rgid;
            uint32_t eu = is_uid ? c.euid : c.egid;
            uint32_t su = is_uid ? c.suid : c.sgid;
            bool ok = is_root() || ((a == ~0u || a == ru || a == eu) && (b == ~0u || b == ru || b == eu || b == su));
            if (!ok) {
                reply_error(request, EPERM);
                return;
            }
            if (a != ~0u) (is_uid ? c.ruid : c.rgid) = a;
            if (b != ~0u) (is_uid ? c.euid : c.egid) = b;
            (is_uid ? c.fsuid : c.fsgid) = (is_uid ? c.euid : c.egid);
            reply_value(request, 0);
            return;
        }
        case SYS_setresuid:
        case SYS_setresgid: {
            bool is_uid = request.nr == SYS_setresuid;
            uint32_t a = static_cast<uint32_t>(request.args[0]);
            uint32_t b = static_cast<uint32_t>(request.args[1]);
            uint32_t d = static_cast<uint32_t>(request.args[2]);
            uint32_t ru = is_uid ? c.ruid : c.rgid;
            uint32_t eu = is_uid ? c.euid : c.egid;
            uint32_t su = is_uid ? c.suid : c.sgid;
            auto allowed = [&](uint32_t v) { return v == ~0u || v == ru || v == eu || v == su; };
            if (!is_root() && (!allowed(a) || !allowed(b) || !allowed(d))) {
                reply_error(request, EPERM);
                return;
            }
            if (a != ~0u) (is_uid ? c.ruid : c.rgid) = a;
            if (b != ~0u) (is_uid ? c.euid : c.egid) = b;
            if (d != ~0u) (is_uid ? c.suid : c.sgid) = d;
            (is_uid ? c.fsuid : c.fsgid) = (is_uid ? c.euid : c.egid);
            reply_value(request, 0);
            return;
        }
        case SYS_setfsuid: {
            uint32_t uid = static_cast<uint32_t>(request.args[0]);
            uint32_t old = c.fsuid;
            if (is_root() || uid == c.ruid || uid == c.euid || uid == c.suid || uid == c.fsuid) {
                c.fsuid = uid;
            }
            reply_value(request, old);
            return;
        }
        case SYS_setfsgid: {
            uint32_t gid = static_cast<uint32_t>(request.args[0]);
            uint32_t old = c.fsgid;
            if (is_root() || gid == c.rgid || gid == c.egid || gid == c.sgid || gid == c.fsgid) {
                c.fsgid = gid;
            }
            reply_value(request, old);
            return;
        }
        case SYS_setgroups: {
            if (!is_root()) {
                reply_error(request, EPERM);
                return;
            }
            int size = static_cast<int>(request.args[0]);
            if (size < 0 || size > 65536) {
                reply_error(request, EINVAL);
                return;
            }
            std::vector<uint32_t> g(static_cast<size_t>(size));
            if (size > 0) {
                int e = 0;
                if (!memory.read(request.args[1], g.data(), g.size() * sizeof(uint32_t), &e)) {
                    reply_error(request, EFAULT);
                    return;
                }
            }
            c.groups = std::move(g);
            reply_value(request, 0);
            return;
        }
        default:
            reply_error(request, ENOSYS);
            return;
    }
}


}  // namespace sroot

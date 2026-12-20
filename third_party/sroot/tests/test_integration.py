#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Integration tests for sroot.

The dynamic-binary portion needs a glibc host (the test copies /bin/sh and its
shared libraries into a temporary rootfs).  The static-syscall portion runs on
any supported Linux host and is the primary test of the seccomp translator.
"""

from __future__ import annotations

import argparse
import os
import pwd
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


class TestFailure(Exception):
    pass


def run(command: list[str], *, timeout: int = 30, check: bool = True, env: dict | None = None) -> subprocess.CompletedProcess:
    completed = subprocess.run(
        command,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=timeout,
        cwd="/tmp",
        env=env,
    )
    if check and completed.returncode != 0:
        raise TestFailure(
            "command failed (%d): %s\n--- stdout ---\n%s\n--- stderr ---\n%s"
            % (completed.returncode, " ".join(command), completed.stdout, completed.stderr)
        )
    return completed


def create_static_root(root: Path, guest_checks: Path) -> None:
    (root / "etc").mkdir(parents=True)
    (root / "dir").mkdir()
    (root / "tmp").mkdir()
    (root / "dev").mkdir()
    os.chmod(root / "tmp", 0o1777)
    (root / "etc" / "hostname").write_text("fake-root\n")
    (root / "dir" / "file").write_text("inside\n")
    os.symlink("/dir/file", root / "link-abs")
    os.symlink("dir/file", root / "link-rel")
    os.symlink("/../../etc/hostname", root / "escape")
    os.symlink("dir", root / "link-dir")
    shutil.copy2(guest_checks, root / "checks")
    os.chmod(root / "checks", 0o755)


def check_static(root: Path, sroot: Path, extra_args: list[str] | None = None) -> str:
    completed = run([str(sroot), "-r", str(root), "--no-shim", *(extra_args or []), "/checks"])
    if "guest checks: 66 passed, 0 failed" not in completed.stdout:
        raise TestFailure(
            "static guest checks did not report full success\n--- stdout ---\n%s\n--- stderr ---\n%s"
            % (completed.stdout, completed.stderr)
        )
    return completed.stdout


def host_libraries(binaries: list[Path]) -> set[str]:
    libraries: set[str] = set()
    for binary in binaries:
        completed = subprocess.run(
            ["ldd", str(binary)],
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
        )
        if completed.returncode != 0:
            continue
        for line in completed.stdout.splitlines():
            parts = line.split()
            if len(parts) >= 3 and parts[1] == "=>" and parts[2].startswith("/"):
                libraries.add(parts[2])
            elif parts and parts[0].startswith("/") and "(0x" in line:
                libraries.add(parts[0])
    return libraries


def create_dynamic_root(root: Path) -> bool:
    names = ["sh", "cat", "pwd", "echo", "ls"]
    binaries: list[Path] = []
    for name in names:
        found = shutil.which(name)
        if not found:
            return False
        binaries.append(Path(found))
    if shutil.which("ldd") is None:
        return False

    (root / "bin").mkdir(parents=True)
    (root / "etc").mkdir()
    (root / "dir").mkdir()
    (root / "tmp").mkdir()
    (root / "mnt").mkdir()
    os.chmod(root / "tmp", 0o1777)
    (root / "etc" / "hostname").write_text("fake-dynamic\n")
    (root / "dir" / "file").write_text("inside-dynamic\n")

    for name, binary in zip(names, binaries):
        destination = root / "bin" / name
        shutil.copy2(Path(os.path.realpath(binary)), destination)
        os.chmod(destination, 0o755)

    libraries = host_libraries(binaries)
    if not libraries:
        return False
    for library in sorted(libraries):
        destination = root / library.lstrip("/")
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(Path(os.path.realpath(library)), destination)

    script = root / "script.sh"
    script.write_text("#!/bin/sh\necho SCRIPT:$0:$1\ncat /etc/hostname\n")
    os.chmod(script, 0o755)
    return True


def check_dynamic(root: Path, sroot: Path, shim: Path, exec_interposer: Path) -> None:
    completed = run(
        [
            str(sroot),
            "--shim",
            str(shim),
            "-r",
            str(root),
            "/bin/sh",
            "-c",
            "cd /dir && echo PWD=$(pwd -P) && cat /etc/hostname && cat file",
        ]
    )
    expected = "PWD=/dir\nfake-dynamic\ninside-dynamic\n"
    if completed.stdout != expected:
        raise TestFailure(
            "dynamic shell test mismatch\n--- stdout ---\n%s--- stderr ---\n%s\n--- expected ---\n%s"
            % (completed.stdout, completed.stderr, expected)
        )

    completed = run(
        [
            str(sroot),
            "--shim",
            str(shim),
            "-r",
            str(root),
            "/bin/sh",
            "-c",
            "./script.sh hello",
        ]
    )
    expected = "SCRIPT:./script.sh:hello\nfake-dynamic\n"
    if completed.stdout != expected:
        raise TestFailure(
            "script test mismatch\n--- stdout ---\n%s--- stderr ---\n%s\n--- expected ---\n%s"
            % (completed.stdout, completed.stderr, expected)
        )

    shared = root.parent / "shared"
    shared.mkdir()
    (shared / "shared.txt").write_text("shared-content\n")
    completed = run(
        [
            str(sroot),
            "--shim",
            str(shim),
            "-r",
            str(root),
            "--bind",
            f"{shared}:/mnt/shared",
            "/bin/sh",
            "-c",
            "cd /mnt/shared && pwd -P && cat shared.txt",
        ]
    )
    expected = "/mnt/shared\nshared-content\n"
    if completed.stdout != expected:
        raise TestFailure(
            "bind test mismatch\n--- stdout ---\n%s--- stderr ---\n%s--- expected ---\n%s"
            % (completed.stdout, completed.stderr, expected)
        )

    # Exercise PATH lookup for the initial command and the shim's execvp.
    completed = run([str(sroot), "--shim", str(shim), "-r", str(root), "cat", "/etc/hostname"])
    if completed.stdout != "fake-dynamic\n":
        raise TestFailure("PATH lookup for initial command failed: %r" % completed.stdout)

    # A program may exec with an environment that lacks LD_PRELOAD (apk's
    # script_environment is built from scratch: only PATH/APK_*).  The shim
    # must put its preload entry back or the new image runs without the shim
    # and a guest-path execve is answered ENOSYS by the supervisor.
    completed = run(
        [
            str(sroot),
            "--shim",
            str(shim),
            "-r",
            str(root),
            "/bin/sh",
            "-c",
            "unset LD_PRELOAD; cat /etc/hostname",
        ]
    )
    if completed.stdout != "fake-dynamic\n" or completed.stderr:
        raise TestFailure(
            "LD_PRELOAD re-injection test failed\n--- stdout ---\n%s--- stderr ---\n%s"
            % (completed.stdout, completed.stderr)
        )

    # Regression test for Termux-style host LD_PRELOAD exec wrappers.  The
    # initial child must use a raw exec syscall, not libc's interposable execve.
    environment = os.environ.copy()
    environment["LD_PRELOAD"] = str(exec_interposer)
    completed = run(
        [
            str(sroot),
            "--shim",
            str(shim),
            "-r",
            str(root),
            "/bin/sh",
            "-c",
            "echo exec-interposer-ok",
        ],
        env=environment,
    )
    if completed.stdout != "exec-interposer-ok\n" or completed.stderr:
        raise TestFailure(
            "host exec interposer regression test failed\n--- stdout ---\n%s--- stderr ---\n%s"
            % (completed.stdout, completed.stderr)
        )

    # procfs bind: the supervisor substitutes the tracee's IDs for self so the
    # host kernel can resolve /proc/self/exe and /proc/self/fd/N.
    completed = run(
        [
            str(sroot),
            "--shim",
            str(shim),
            "-r",
            str(root),
            "--bind",
            "/proc:/proc",
            "/bin/sh",
            "-c",
            "cat /proc/self/status >/tmp/status.copy && "
            "cat /proc/self/exe >/tmp/exe.copy && "
            "exec 3</etc/hostname && cat /proc/self/fd/3 && exec 3<&- && echo proc-ok",
        ]
    )
    if completed.stdout != "fake-dynamic\nproc-ok\n":
        raise TestFailure(
            "procfs bind test mismatch\n--- stdout ---\n%s--- stderr ---\n%s"
            % (completed.stdout, completed.stderr)
        )



def check_fake_id(root: Path, sroot: Path) -> None:
    """--fake-id: credential syscalls return the synthetic uid/gid; a
    non-root fake id cannot switch away, a fake root can drop and cannot
    regain; stat ownership is remapped to the fake id.  It is on by default
    (0:0) and sets USER/LOGNAME/HOME/SHELL from the guest passwd."""
    cases = [
        (None, [
            "fake: uid=0 euid=0 gid=0 egid=0",
            "fake: groups=1 0",
            "fake: stat=0:0",
            "fake: setuid1234=0 uid=1234 euid=1234",
            "fake: regain=-1 errno=1",
            "fake: env USER=root LOGNAME=root HOME=/root SHELL=/bin/sh",
        ]),
        ("--fake-id=4242:4242", [
            "fake: uid=4242 euid=4242 gid=4242 egid=4242",
            "fake: groups=1 4242",
            "fake: stat=4242:4242",
            "fake: setuid1234=-1 uid=4242 euid=4242",
            "fake: regain=-1 errno=1",
        ]),
        ("--fake-id=0:0", [
            "fake: uid=0 euid=0 gid=0 egid=0",
            "fake: groups=1 0",
            "fake: stat=0:0",
            "fake: setuid1234=0 uid=1234 euid=1234",
            "fake: regain=-1 errno=1",
        ]),
    ]
    for flag, expects in cases:
        argv = [str(sroot)] + ([flag] if flag else []) + ["-r", str(root), "--no-shim",
                                                            "/checks", "fake"]
        completed = run(argv)
        for line in expects:
            if line not in completed.stdout:
                raise TestFailure(
                    "fake-id check failed (%s): missing %r\n--- stdout ---\n%s\n--- stderr ---\n%s"
                    % (flag, line, completed.stdout, completed.stderr)
                )
    # --no-fake-id: back to the real uid/gid
    real = "fake: uid=%d euid=%d gid=%d egid=%d" % (os.getuid(), os.getuid(), os.getgid(),
                                                      os.getgid())
    completed = run([str(sroot), "--no-fake-id", "-r", str(root), "--no-shim", "/checks", "fake"])
    if real not in completed.stdout:
        raise TestFailure(
            "--no-fake-id should report the real ids: expected %r\n--- stdout ---\n%s"
            % (real, completed.stdout)
        )


def check_nonroot(stage: Path, sroot: Path, guest_checks: Path, root: Path, shim: Path) -> None:
    if os.geteuid() != 0:
        return
    setpriv = shutil.which("setpriv")
    if setpriv is None:
        return
    try:
        nobody = pwd.getpwnam("nobody")
    except KeyError:
        return

    binaries = stage / "bin"
    binaries.mkdir()
    staged_sroot = binaries / "sroot"
    staged_shim = binaries / "libsroot_shim.so"
    staged_checks = stage / "checks"
    shutil.copy2(sroot, staged_sroot)
    shutil.copy2(shim, staged_shim)
    shutil.copy2(guest_checks, staged_checks)
    for path in (staged_sroot, staged_shim, staged_checks):
        os.chmod(path, 0o755)

    static_copy = stage / "nonroot-root"
    shutil.copytree(root, static_copy, symlinks=True)
    os.chmod(stage, 0o755)
    for path in [static_copy] + list(static_copy.rglob("*")):
        if path.is_dir():
            os.chmod(path, 0o755)
        elif path.is_file():
            os.chmod(path, 0o755 if path.stat().st_mode & 0o111 else 0o644)
    os.chmod(static_copy / "tmp", 0o1777)

    prefix = [
        setpriv,
        f"--reuid={nobody.pw_uid}",
        f"--regid={nobody.pw_gid}",
        "--clear-groups",
    ]
    completed = run(prefix + [str(staged_sroot), "-r", str(static_copy), "--no-shim", "/checks"])
    if "guest checks: 66 passed, 0 failed" not in completed.stdout:
        raise TestFailure(
            "non-root static checks failed\n--- stdout ---\n%s\n--- stderr ---\n%s"
            % (completed.stdout, completed.stderr)
        )


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--sroot", required=True, type=Path)
    parser.add_argument("--shim", required=True, type=Path)
    parser.add_argument("--guest-checks", required=True, type=Path)
    parser.add_argument("--exec-interposer", required=True, type=Path)
    args = parser.parse_args()

    temp = Path(tempfile.mkdtemp(prefix="sroot-test-"))
    os.chmod(temp, 0o755)
    try:
        static_root = temp / "static-root"
        create_static_root(static_root, args.guest_checks)
        check_static(static_root, args.sroot)
        print("ok: static syscall translation")
        check_fake_id(static_root, args.sroot)
        print("ok: fake uid/gid (--fake-id)")

        dynamic_root = temp / "dynamic-root"
        dynamic_root.mkdir()
        if create_dynamic_root(dynamic_root):
            check_dynamic(dynamic_root, args.sroot, args.shim, args.exec_interposer)
            print("ok: dynamic shell, shebang scripts, PATH lookup and bind")
        else:
            print("skip: dynamic rootfs (no glibc /bin/sh or ldd)")

        check_nonroot(temp, args.sroot, args.guest_checks, static_root, args.shim)
        print("ok: non-root execution (when setpriv is available)")
    finally:
        shutil.rmtree(temp, ignore_errors=True)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except TestFailure as failure:
        print("FAIL:", failure, file=sys.stderr)
        sys.exit(1)

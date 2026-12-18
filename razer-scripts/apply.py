#!/usr/bin/env python3
"""Razer kernel patcher for Redmi 10C (fog/rain/wind, SM6225, Linux 4.19.325).

Turns a rystx-default snapshot into the razer tree:
  1. removes the old KernelSU(-Next) + SUSFS v1.5.5 integration
  2. installs BakaSU (https://github.com/Baka-SU/BakaSU) with Manual Hooks
  3. rebrands rystX -> razer and adjusts the fog defconfig

Usage: apply.py <kernel-tree> [bakasu-ref]
Every edit asserts that its anchor exists, so a drifting tree fails loudly.
"""
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(sys.argv[1]).resolve()
BAKASU_REF = sys.argv[2] if len(sys.argv) > 2 else "main"
BAKASU_URL = "https://github.com/Baka-SU/BakaSU"
DEFCONFIG = ROOT / "arch/arm64/configs/vendor/fog-perf_defconfig"


def log(msg):
    print(f"[razer] {msg}", flush=True)


def read(rel):
    return (ROOT / rel).read_text(encoding="utf-8", errors="surrogateescape")


def write(rel, text):
    (ROOT / rel).write_text(text, encoding="utf-8", errors="surrogateescape")


def must_sub(rel, pattern, repl, count=1, flags=0):
    text = read(rel)
    new, n = re.subn(pattern, repl, text, flags=flags)
    if n != count:
        sys.exit(f"[razer] ERROR {rel}: pattern matched {n}x, expected {count}x:\n  {pattern[:120]}")
    write(rel, new)


# --------------------------------------------------------------------------
# 1. remove old KernelSU
# --------------------------------------------------------------------------
OLD_BLOCK = re.compile(
    r"^[ \t]*#ifdef CONFIG_KSU[ \t]*\n"
    r"(?:(?![ \t]*#[ \t]*(?:if|ifdef|ifndef|endif|else|elif)\b).*\n)*?"
    r"[ \t]*#endif[^\n]*\n(?:[ \t]*\n)?",
    re.M,
)


def strip_old_ksu():
    touched = []
    for dirpath, dirnames, filenames in os.walk(ROOT):
        rel_dir = Path(dirpath).relative_to(ROOT)
        if rel_dir.parts[:1] in (("KernelSU",), (".git",), ("Documentation",)):
            dirnames[:] = []
            continue
        for fn in filenames:
            if not fn.endswith((".c", ".h")):
                continue
            p = Path(dirpath) / fn
            data = p.read_bytes()
            if b"CONFIG_KSU\n" not in data and b"CONFIG_KSU\r\n" not in data:
                continue
            text = data.decode("utf-8", errors="surrogateescape")
            new, n = OLD_BLOCK.subn("", text)
            if n:
                p.write_text(new, encoding="utf-8", errors="surrogateescape")
                touched.append((str(p.relative_to(ROOT)), n))
    for rel, n in touched:
        log(f"stripped {n} old KSU block(s): {rel}")


def remove_old_ksu():
    ksu = ROOT / "KernelSU"
    if ksu.exists():
        shutil.rmtree(ksu)
        log("removed old KernelSU/")
    strip_old_ksu()
    hdr = ROOT / "include/linux/ksu.h"
    if hdr.exists():
        hdr.unlink()
        log("removed include/linux/ksu.h")
    # leftovers must be dealt with explicitly
    out = subprocess.run(
        ["grep", "-rnE", r"get_ksu_state|ksu_handle_|ksu_execveat_hook|ksu_vfs_read_hook|ksu_input_hook|linux/ksu\.h",
         "--include=*.c", "--include=*.h", "--exclude-dir=KernelSU", "--exclude-dir=.git", str(ROOT)],
        capture_output=True, text=True,
    ).stdout.strip()
    if out:
        log("leftover references to the old KernelSU (must be empty):\n" + out)
        sys.exit(1)


# --------------------------------------------------------------------------
# 2. BakaSU
# --------------------------------------------------------------------------
def install_bakasu():
    ksu = ROOT / "KernelSU"
    subprocess.run(["git", "clone", "--depth", "1", "-b", BAKASU_REF, BAKASU_URL, str(ksu)], check=True)
    commit = subprocess.run(["git", "-C", str(ksu), "rev-parse", "--short", "HEAD"],
                            capture_output=True, text=True, check=True).stdout.strip()
    shutil.rmtree(ksu / ".git")
    (ROOT / "KernelSU/.razer-bakasu-commit").write_text(commit + "\n")
    log(f"BakaSU {BAKASU_REF} @ {commit} installed in KernelSU/")

    link = ROOT / "drivers/kernelsu"
    if link.is_symlink() or link.exists():
        link.unlink()
    os.symlink("../KernelSU/kernel", link)
    mk = read("drivers/Makefile")
    if "CONFIG_KSU) += kernelsu/" not in mk:
        write("drivers/Makefile", mk.rstrip("\n") + "\nobj-$(CONFIG_KSU) += kernelsu/\n")
    kc = read("drivers/Kconfig")
    if 'source "drivers/kernelsu/Kconfig"' not in kc:
        kc = re.sub(r"\nendmenu\s*$", '\nsource "drivers/kernelsu/Kconfig"\nendmenu\n', kc.rstrip("\n") + "\n")
        write("drivers/Kconfig", kc)
    assert 'source "drivers/kernelsu/Kconfig"' in read("drivers/Kconfig")
    return commit


# --------------------------------------------------------------------------
# 3. manual hooks (https://bakasu.org/guide/manual-integrate.html), 4.19 variant
# --------------------------------------------------------------------------
def hook_faccessat():
    f = "fs/open.c"
    must_sub(f, r"(SYSCALL_DEFINE3\(faccessat, int, dfd, const char __user \*, filename, int, mode\)\n\{\n)",
             "#ifdef CONFIG_KSU_MANUAL_HOOK\n"
             "__attribute__((hot))\n"
             "extern int ksu_handle_faccessat(int *dfd, const char __user **filename_user,\n"
             "\t\t\t\tint *mode, int *flags);\n"
             "#endif\n\n"
             r"\1"
             "#ifdef CONFIG_KSU_MANUAL_HOOK\n"
             "\tksu_handle_faccessat(&dfd, &filename, &mode, NULL);\n"
             "#endif\n")


def hook_stat():
    f = "fs/stat.c"
    externs = (
        "#ifdef CONFIG_KSU_MANUAL_HOOK\n"
        "__attribute__((hot))\n"
        "extern int ksu_handle_stat(int *dfd, const char __user **filename_user,\n"
        "\t\t\t\tint *flags);\n\n"
        "extern void ksu_handle_newfstat_ret(unsigned int *fd, struct stat __user **statbuf_ptr);\n"
        "#if defined(__ARCH_WANT_STAT64) || defined(__ARCH_WANT_COMPAT_STAT64)\n"
        "extern void ksu_handle_fstat64_ret(unsigned long *fd, struct stat64 __user **statbuf_ptr);\n"
        "#endif\n"
        "#endif\n\n"
    )
    must_sub(f, r"(#if !defined\(__ARCH_WANT_STAT64\) \|\| defined\(__ARCH_WANT_SYS_NEWFSTATAT\)\n"
                r"SYSCALL_DEFINE4\(newfstatat)", externs.replace("\\", "\\\\") + r"\1")
    # newfstatat + fstatat64 only (NOT the COMPAT_SYSCALL_DEFINE4 variant)
    for name in ("newfstatat", "fstatat64"):
        must_sub(f, r"(\nSYSCALL_DEFINE4\(" + name + r",[^{]*\{\n\tstruct kstat stat;\n\tint error;\n\n+)"
                    r"(\terror = vfs_fstatat\(dfd, filename, &stat, flag\);)",
                 r"\1#ifdef CONFIG_KSU_MANUAL_HOOK\n\tksu_handle_stat(&dfd, &filename, &flag);\n#endif\n\n\2")
    must_sub(f, r"(SYSCALL_DEFINE2\(newfstat, unsigned int, fd, struct stat __user \*, statbuf\)\n\{\n"
                r"[^}]*?error = cp_new_stat\(&stat, statbuf\);\n)",
             r"\1\n#ifdef CONFIG_KSU_MANUAL_HOOK\n\tksu_handle_newfstat_ret(&fd, &statbuf);\n#endif\n", flags=re.S)
    must_sub(f, r"(SYSCALL_DEFINE2\(fstat64, unsigned long, fd, struct stat64 __user \*, statbuf\)\n\{\n"
                r"[^}]*?error = cp_new_stat64\(&stat, statbuf\);\n)",
             r"\1\n#ifdef CONFIG_KSU_MANUAL_HOOK\n\tksu_handle_fstat64_ret(&fd, &statbuf);\n#endif\n", flags=re.S)


def hook_execve():
    f = "fs/exec.c"
    # pre hook in the wrapper, post hook right before putname() in __do_execve_file
    must_sub(f, r"static int do_execveat_common\(int fd, struct filename \*filename,\n"
                r"\t\t\t      struct user_arg_ptr argv,\n"
                r"\t\t\t      struct user_arg_ptr envp,\n"
                r"\t\t\t      int flags\)\n\{\n"
                r"\treturn __do_execve_file\(fd, filename, argv, envp, flags, NULL\);\n\}\n",
             "#ifdef CONFIG_KSU_MANUAL_HOOK\n"
             "__attribute__((hot))\n"
             "extern int ksu_handle_execveat(int *fd, struct filename **filename_ptr,\n"
             "\t\t\t\tvoid *argv, void *envp, int *flags);\n"
             "__attribute__((hot))\n"
             "extern int ksu_handle_post_execveat(int *fd, struct filename **filename_ptr,\n"
             "\t\t\t\tvoid *argv, void *envp, int *flags, int *retval);\n"
             "#endif\n\n"
             "static int do_execveat_common(int fd, struct filename *filename,\n"
             "\t\t\t      struct user_arg_ptr argv,\n"
             "\t\t\t      struct user_arg_ptr envp,\n"
             "\t\t\t      int flags)\n{\n"
             "#ifdef CONFIG_KSU_MANUAL_HOOK\n"
             "\tksu_handle_execveat(&fd, &filename, &argv, &envp, &flags);\n"
             "#endif\n"
             "\treturn __do_execve_file(fd, filename, argv, envp, flags, NULL);\n}\n")
    must_sub(f, r"(\nout_ret:\n)(\tif \(filename\)\n\t\tputname\(filename\);\n\treturn retval;\n\})",
             r"\1#ifdef CONFIG_KSU_MANUAL_HOOK\n"
             r"\tksu_handle_post_execveat(&fd, &filename, &argv, &envp, &flags, &retval);\n"
             r"#endif\n\2")
    # the extern block above must be visible to __do_execve_file -> move it up
    text = read(f)
    block = re.search(r"#ifdef CONFIG_KSU_MANUAL_HOOK\n__attribute__\(\(hot\)\)\nextern int ksu_handle_execveat.*?#endif\n\n", text, re.S)
    assert block, "execve extern block lost"
    text = text.replace(block.group(0), "", 1)
    anchor = re.search(r"^static int __do_execve_file\(", text, re.M)
    assert anchor, "__do_execve_file anchor not found"
    text = text[:anchor.start()] + block.group(0) + text[anchor.start():]
    write(f, text)


def hook_reboot():
    f = "kernel/reboot.c"
    must_sub(f, r"(SYSCALL_DEFINE4\(reboot, int, magic1, int, magic2, unsigned int, cmd,\n\t\tvoid __user \*, arg\)\n"
                r"\{\n\tstruct pid_namespace \*pid_ns = task_active_pid_ns\(current\);\n\tchar buffer\[256\];\n\tint ret = 0;\n)",
             r"\1\n#ifdef CONFIG_KSU_MANUAL_HOOK\n\tksu_handle_sys_reboot(magic1, magic2, cmd, &arg);\n#endif\n")
    must_sub(f, r"(SYSCALL_DEFINE4\(reboot,)",
             "#ifdef CONFIG_KSU_MANUAL_HOOK\n"
             "extern int ksu_handle_sys_reboot(int magic1, int magic2, unsigned int cmd, void __user **arg);\n"
             "#endif\n\n" r"\1")


# --------------------------------------------------------------------------
# 4. defconfig + branding
# --------------------------------------------------------------------------
def patch_defconfig():
    lines = DEFCONFIG.read_text().splitlines()
    keep = [l for l in lines
            if not re.match(r"#? ?CONFIG_KSU", l)
            and not re.match(r"# SusFS", l)
            and not re.match(r"CONFIG_LOCALVERSION=", l)
            and not re.match(r"#? ?CONFIG_KALLSYMS(_ALL)?[= ]", l)]
    keep += [
        "",
        "# razer: BakaSU (manual hooks, no kprobes)",
        'CONFIG_LOCALVERSION="-razer"',
        "CONFIG_KALLSYMS=y",
        "CONFIG_KALLSYMS_ALL=y",
        "CONFIG_KSU=y",
        "CONFIG_KSU_MANUAL_HOOK=y",
        "CONFIG_KSU_MANUAL_HOOK_AUTO_SETUID_HOOK=y",
        "CONFIG_KSU_MANUAL_HOOK_AUTO_INITRC_HOOK=y",
        "CONFIG_KSU_MANUAL_HOOK_AUTO_INPUT_HOOK=y",
        "CONFIG_KSU_MULTI_MANAGER_SUPPORT=y",
        "# CONFIG_KSU_DEBUG is not set",
        "# CONFIG_KSU_SUSFS is not set",
        "",
    ]
    DEFCONFIG.write_text("\n".join(keep))
    log(f"patched {DEFCONFIG.relative_to(ROOT)}")


def rebrand():
    for rel in ("arch/arm64/configs/fog-stock_defconfig",):
        p = ROOT / rel
        if p.exists():
            t = p.read_text()
            p.write_text(t.replace('CONFIG_LOCALVERSION="-perf"', 'CONFIG_LOCALVERSION="-razer"'))
    for p in (ROOT / "arch/arm64/configs").rglob("*defconfig"):
        t = p.read_text(errors="surrogateescape")
        if "rystX" in t or "rystx" in t:
            p.write_text(t.replace("-rystX", "-razer").replace("rystX", "razer").replace("rystx", "razer"),
                         errors="surrogateescape")
            log(f"rebranded {p.relative_to(ROOT)}")


def main():
    if not (ROOT / "Makefile").exists():
        sys.exit(f"{ROOT} is not a kernel tree")
    log(f"tree: {ROOT}")
    remove_old_ksu()
    install_bakasu()
    hook_faccessat()
    hook_stat()
    hook_execve()
    hook_reboot()
    patch_defconfig()
    rebrand()
    log("done")


if __name__ == "__main__":
    main()

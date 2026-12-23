#!/usr/bin/env python3
"""Apply BakaSU + SUSFS v2.4.0 + kallsyms prefix hide to a rystx-re-* variant tree.

Preserves EVERY non-KSU/non-SUSFS option and commit (Oplus, MYUI smaps/thermal,
BORE-Lite, PSR-LMK, LZ4KDR, PSI, MEMCG, ZRAM_WRITEBACK, EROFS, UNICODE,
FAKE_UNAME_5_10, Boeffla WL blocker, Danda fixes, etc.).

Usage:
  setup_variant.py <kernel-tree> <localversion>
"""
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(sys.argv[1]).resolve()
LOCALVER = sys.argv[2]
FOG_CFG = ROOT / "arch/arm64/configs/vendor/xiaomi/fog.config"
KSU_CFG = ROOT / "arch/arm64/configs/vendor/ksu.config"

OLD_KSU_BLOCK = re.compile(
    r"^[ \t]*#ifdef CONFIG_KSU[ \t]*\n"
    r"(?:(?![ \t]*#[ \t]*(?:if|ifdef|ifndef|endif|else|elif)\b).*\n)*?"
    r"[ \t]*#endif[^\n]*\n(?:[ \t]*\n)?",
    re.M,
)


def log(msg):
    print(f"[razer-variant] {msg}", flush=True)


def read(rel):
    return (ROOT / rel).read_text(encoding="utf-8", errors="surrogateescape")


def write(rel, text):
    (ROOT / rel).write_text(text, encoding="utf-8", errors="surrogateescape")


def must_sub(rel, pattern, repl, count=1, flags=0):
    text = read(rel)
    new, n = re.subn(pattern, repl, text, flags=flags)
    if n != count:
        sys.exit(
            f"[razer-variant] ERROR {rel}: pattern matched {n}x, expected {count}x:\n"
            f"  {pattern[:160]}"
        )
    write(rel, new)


def ensure_include(rel, header, guarded=True):
    text = read(rel)
    inc = f"#include {header}"
    if inc in text:
        return
    m = list(re.finditer(r"^#include <linux/[^>]+>\s*$", text[:4096], re.M))
    if not m:
        sys.exit(f"[razer-variant] ERROR {rel}: no <linux/...> include anchor found")
    pos = m[-1].end()
    ins = f"\n#ifdef CONFIG_KSU_SUSFS\n{inc}\n#endif" if guarded else f"\n{inc}"
    write(rel, text[:pos] + ins + text[pos:])


def strip_old_ksu():
    touched = []
    for dirpath, dirnames, filenames in os.walk(ROOT):
        rel_dir = Path(dirpath).relative_to(ROOT)
        if rel_dir.parts[:1] in (("KernelSU",), ("KernelSU-Next",), (".git",), ("Documentation",)):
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
            new, n = OLD_KSU_BLOCK.subn("", text)
            if n:
                p.write_text(new, encoding="utf-8", errors="surrogateescape")
                touched.append((str(p.relative_to(ROOT)), n))
    for rel, n in touched:
        log(f"stripped {n} old CONFIG_KSU block(s): {rel}")

    for leftover in ("include/linux/ksu.h", "fs/sus_su.c", "include/linux/sus_su.h"):
        p = ROOT / leftover
        if p.exists():
            p.unlink()
            log(f"removed leftover {leftover}")

    out = subprocess.run(
        [
            "grep", "-rnE",
            r"get_ksu_state|ksu_execveat_hook|ksu_vfs_read_hook|ksu_input_hook|"
            r"ksu_init_rc_hook|ksu_handle_devpts|linux/ksu\.h|sus_su\.h|CONFIG_KSU_MANUAL_HOOK",
            "--include=*.c", "--include=*.h",
            "--exclude-dir=KernelSU", "--exclude-dir=.git", "--exclude-dir=Documentation",
            str(ROOT),
        ],
        capture_output=True, text=True,
    ).stdout.strip()
    if out:
        sys.exit(f"[razer-variant] ERROR leftover old KSU/SUSFS references:\n{out}")
    log("verified 0 leftover old KSU/manual-hook/sus_su references")


def wire_bakasu_drivers():
    link = ROOT / "drivers/kernelsu"
    if link.is_symlink() or link.exists():
        link.unlink()
    os.symlink("../KernelSU/kernel", link)
    mk = read("drivers/Makefile")
    if "CONFIG_KSU) += kernelsu/" not in mk:
        write("drivers/Makefile", mk.rstrip("\n") + "\nobj-$(CONFIG_KSU) += kernelsu/\n")
    kc = read("drivers/Kconfig")
    if 'source "drivers/kernelsu/Kconfig"' not in kc:
        kc = re.sub(
            r"\nendmenu\s*$",
            '\nsource "drivers/kernelsu/Kconfig"\nendmenu\n',
            kc.rstrip("\n") + "\n",
        )
        write("drivers/Kconfig", kc)
    assert 'source "drivers/kernelsu/Kconfig"' in read("drivers/Kconfig")
    log("wired drivers/kernelsu -> ../KernelSU/kernel")


def hook_input():
    f = "drivers/input/input.c"
    ensure_include(f, "<linux/jump_label.h>")
    must_sub(
        f,
        r"(static void input_handle_event\(struct input_dev \*dev,\n"
        r"\t\t\t       unsigned int type, unsigned int code, int value\)\n\{\n"
        r"\tint disposition = input_get_disposition\(dev, type, code, &value\);\n)",
        "#ifdef CONFIG_KSU_SUSFS\n"
        "extern struct static_key_true ksu_is_input_hook_enabled;\n"
        "extern __attribute__((cold)) int ksu_handle_input_handle_event(\n"
        "\t\t\tunsigned int *type, unsigned int *code, int *value);\n"
        "#endif\n\n"
        r"\1\n"
        "#ifdef CONFIG_KSU_SUSFS\n"
        "\tif (static_branch_unlikely(&ksu_is_input_hook_enabled))\n"
        "\t\tksu_handle_input_handle_event(&type, &code, &value);\n"
        "#endif\n",
    )
    log(f"hooked {f}")


def hook_exec():
    f = "fs/exec.c"
    ensure_include(f, "<linux/jump_label.h>")
    ensure_include(f, "<linux/susfs_def.h>")
    must_sub(
        f,
        r"(static int __do_execve_file\(int fd, struct filename \*filename,\n"
        r"\t\t\t    struct user_arg_ptr argv,\n"
        r"\t\t\t    struct user_arg_ptr envp,\n"
        r"\t\t\t    int flags, struct file \*file\)\n\{\n"
        r"\tchar \*pathbuf = NULL;\n"
        r"\tstruct linux_binprm bprm;\n"
        r"\tstruct files_struct \*displaced;\n"
        r"\tint retval;\n)",
        "#ifdef CONFIG_KSU_SUSFS\n"
        "extern struct static_key_true ksu_su_compat_enabled;\n"
        "extern struct static_key_true susfs_is_sdcard_android_data_not_decrypted;\n"
        "extern int ksu_handle_execveat(int *fd, struct filename **filename_ptr, void *argv,\n"
        "\t\t\tvoid *envp, int *flags);\n"
        "extern int ksu_handle_execveat_sucompat(int *fd, struct filename **filename_ptr, void *argv,\n"
        "\t\t\t\tvoid *envp, int *flags);\n"
        "extern int ksu_handle_post_execveat_sucompat(int *fd, struct filename **filename_ptr, void *argv,\n"
        "\t\t\t\tvoid *envp, int *flags, int *retval);\n"
        "#endif // #ifdef CONFIG_KSU_SUSFS\n\n"
        r"\1"
        "#ifdef CONFIG_KSU_SUSFS\n"
        "\tbool is_su_session = false;\n"
        "#endif // #ifdef CONFIG_KSU_SUSFS\n",
    )
    must_sub(
        f,
        r"(\tif \(IS_ERR\(filename\)\)\n\t\treturn PTR_ERR\(filename\);\n)",
        r"\1\n"
        "#ifdef CONFIG_KSU_SUSFS\n"
        "\tif (unlikely(!filename) || likely(susfs_is_current_proc_no_su()))\n"
        "\t\tgoto orig_flow;\n\n"
        "\tif (static_branch_likely(&ksu_su_compat_enabled)) {\n"
        "\t\tif (static_branch_unlikely(&susfs_is_sdcard_android_data_not_decrypted))\n"
        "\t\t\tis_su_session = !ksu_handle_execveat(&fd, &filename, &argv, &envp, &flags);\n"
        "\t\telse\n"
        "\t\t\tis_su_session = !ksu_handle_execveat_sucompat(&fd, &filename, &argv, &envp, &flags);\n"
        "\t}\n"
        "orig_flow:\n"
        "#endif // #ifdef CONFIG_KSU_SUSFS\n",
    )
    must_sub(
        f,
        r"(\tretval = exec_binprm\(&bprm\);\n)(\tif \(retval < 0\))",
        r"\1#ifdef CONFIG_KSU_SUSFS\n"
        "\tif (unlikely(is_su_session))\n"
        "\t\t(void)ksu_handle_post_execveat_sucompat(&fd, &filename, &argv, &envp, &flags, &retval);\n"
        "#endif // #ifdef CONFIG_KSU_SUSFS\n"
        r"\2",
    )
    log(f"hooked {f} (preinit skipped for 4.19 safety)")


def export_filename_lookup():
    f = "fs/namei.c"
    text = read(f)
    if re.search(r"^static int filename_lookup\(", text, re.M):
        must_sub(
            f,
            r"^static int filename_lookup\(int dfd, struct filename \*name, unsigned flags,",
            "int filename_lookup(int dfd, struct filename *name, unsigned flags,",
            flags=re.M,
        )
        log(f"exported filename_lookup in {f}")
    elif re.search(r"^int filename_lookup\(", text, re.M):
        log(f"filename_lookup already non-static in {f}")
    else:
        sys.exit(f"[razer-variant] ERROR {f}: filename_lookup definition not found")


def hook_open():
    f = "fs/open.c"
    ensure_include(f, "<linux/jump_label.h>")
    ensure_include(f, "<linux/susfs_def.h>")
    must_sub(
        f,
        r"(long do_faccessat\(int dfd, const char __user \*filename, int mode\)\n\{)",
        "#ifdef CONFIG_KSU_SUSFS\n"
        "extern struct static_key_true ksu_su_compat_enabled;\n"
        "extern bool __ksu_is_allow_uid_for_current(uid_t uid);\n"
        "extern int ksu_handle_faccessat(int *dfd, struct filename **filename, int *mode, int *__unused_flags);\n"
        "extern int filename_lookup(int dfd, struct filename *name, unsigned flags,\n"
        "\t\t\t   struct path *path, struct path *root);\n"
        "#endif // #ifdef CONFIG_KSU_SUSFS\n\n"
        r"\1",
    )
    must_sub(
        f,
        r"(long do_faccessat\(int dfd, const char __user \*filename, int mode\)\n\{\n"
        r".*?\tunsigned int lookup_flags = LOOKUP_FOLLOW;\n)",
        r"\1#ifdef CONFIG_KSU_SUSFS\n\tstruct filename *fname = NULL;\n#endif // #ifdef CONFIG_KSU_SUSFS\n",
        flags=re.S,
    )
    must_sub(
        f,
        r"(retry:\n)(\tres = user_path_at\(dfd, filename, lookup_flags, &path\);\n)",
        r"\1#ifdef CONFIG_KSU_SUSFS\n"
        "\tfname = getname_flags(filename, lookup_flags, NULL);\n\n"
        "\tif (likely(susfs_is_current_proc_no_su()))\n"
        "\t\tgoto orig_flow;\n\n"
        "\tif (static_branch_likely(&ksu_su_compat_enabled)) {\n"
        "\t\tif (unlikely(__ksu_is_allow_uid_for_current(current_uid().val)))\n"
        "\t\t\tksu_handle_faccessat(&dfd, &fname, &mode, NULL);\n"
        "\t}\n\n"
        "orig_flow:\n"
        "\tres = filename_lookup(dfd, fname, lookup_flags, &path, NULL);\n"
        "\t/* filename_lookup() consumes fname */\n"
        "#else\n"
        r"\2"
        "#endif // #ifdef CONFIG_KSU_SUSFS\n",
    )
    log(f"hooked {f}")


def hook_read_write():
    f = "fs/read_write.c"
    ensure_include(f, "<linux/jump_label.h>")
    must_sub(
        f,
        r"(SYSCALL_DEFINE3\(read, unsigned int, fd, char __user \*, buf, size_t, count\)\n\{\n)",
        "#ifdef CONFIG_KSU_SUSFS\n"
        "extern struct static_key_true ksu_is_init_rc_hook_enabled;\n"
        "extern __attribute__((cold)) int ksu_handle_sys_read(unsigned int fd,\n"
        "\t\t\t\tchar __user **buf_ptr, size_t *count_ptr);\n"
        "#endif // #ifdef CONFIG_KSU_SUSFS\n\n"
        r"\1"
        "#ifdef CONFIG_KSU_SUSFS\n"
        "\tif (static_branch_unlikely(&ksu_is_init_rc_hook_enabled))\n"
        "\t\tksu_handle_sys_read(fd, NULL, NULL);\n"
        "#endif // #ifdef CONFIG_KSU_SUSFS\n\n",
    )
    log(f"hooked {f}")


def hook_stat():
    f = "fs/stat.c"
    ensure_include(f, "<linux/jump_label.h>")
    ensure_include(f, "<linux/susfs_def.h>")
    must_sub(
        f,
        r"(int vfs_statx_fd\(unsigned int fd, struct kstat \*stat,\n)",
        "#ifdef CONFIG_KSU_SUSFS\n"
        "extern struct static_key_true ksu_is_init_rc_hook_enabled;\n"
        "extern void ksu_handle_vfs_fstat(int fd, loff_t *kstat_size_ptr);\n"
        "extern struct static_key_true ksu_su_compat_enabled;\n"
        "extern bool __ksu_is_allow_uid_for_current(uid_t uid);\n"
        "extern int ksu_handle_stat(int *dfd, struct filename **filename, int *flags);\n"
        "extern int filename_lookup(int dfd, struct filename *name, unsigned flags,\n"
        "\t\t\t   struct path *path, struct path *root);\n"
        "#endif // #ifdef CONFIG_KSU_SUSFS\n\n"
        r"\1",
    )
    must_sub(
        f,
        r"(\terror = vfs_getattr\(&f\.file->f_path, stat,\n"
        r"\t\t\t\t    request_mask, query_flags\);\n"
        r"\t\tfdput\(f\);\n)",
        r"\1#ifdef CONFIG_KSU_SUSFS\n"
        "\t\tif (!error && static_branch_unlikely(&ksu_is_init_rc_hook_enabled))\n"
        "\t\t\tksu_handle_vfs_fstat(fd, &stat->size);\n"
        "#endif // #ifdef CONFIG_KSU_SUSFS\n",
    )
    must_sub(
        f,
        r"(int vfs_statx\(int dfd, const char __user \*filename, int flags,\n"
        r"\t      struct kstat \*stat, u32 request_mask\)\n\{\n"
        r"\tstruct path path;\n"
        r"\tint error = -EINVAL;\n"
        r"\tunsigned int lookup_flags = LOOKUP_FOLLOW \| LOOKUP_AUTOMOUNT;\n)",
        r"\1#ifdef CONFIG_KSU_SUSFS\n\tstruct filename *fname = NULL;\n#endif // #ifdef CONFIG_KSU_SUSFS\n",
    )
    must_sub(
        f,
        r"(retry:\n)(\terror = user_path_at\(dfd, filename, lookup_flags, &path\);\n)",
        r"\1#ifdef CONFIG_KSU_SUSFS\n"
        "\tfname = getname_flags(filename, lookup_flags, NULL);\n\n"
        "\tif (likely(susfs_is_current_proc_no_su()))\n"
        "\t\tgoto orig_flow;\n\n"
        "\tif (static_branch_likely(&ksu_su_compat_enabled)) {\n"
        "\t\tif (unlikely(__ksu_is_allow_uid_for_current(current_uid().val)))\n"
        "\t\t\tksu_handle_stat(&dfd, &fname, &flags);\n"
        "\t}\n\n"
        "orig_flow:\n"
        "\terror = filename_lookup(dfd, fname, lookup_flags, &path, NULL);\n"
        "\t/* filename_lookup() consumes fname */\n"
        "#else\n"
        r"\2"
        "#endif // #ifdef CONFIG_KSU_SUSFS\n",
    )
    log(f"hooked {f}")


def hook_reboot():
    f = "kernel/reboot.c"
    must_sub(
        f,
        r"(SYSCALL_DEFINE4\(reboot, int, magic1, int, magic2, unsigned int, cmd,\n"
        r"\t\tvoid __user \*, arg\)\n\{\n"
        r"\tstruct pid_namespace \*pid_ns = task_active_pid_ns\(current\);\n"
        r"\tchar buffer\[256\];\n\tint ret = 0;\n)",
        r"\1\n"
        "#ifdef CONFIG_KSU_SUSFS\n"
        "\tret = ksu_handle_sys_reboot(magic1, magic2, cmd, &arg);\n"
        "\tif (ret)\n"
        "\t\tgoto orig_flow;\n"
        "\treturn ret;\n"
        "orig_flow:\n"
        "#endif // #ifdef CONFIG_KSU_SUSFS\n",
    )
    must_sub(
        f,
        r"(SYSCALL_DEFINE4\(reboot,)",
        "#ifdef CONFIG_KSU_SUSFS\n"
        "extern int ksu_handle_sys_reboot(int magic1, int magic2, unsigned int cmd, void __user **arg);\n"
        "#endif // #ifdef CONFIG_KSU_SUSFS\n\n"
        r"\1",
    )
    log(f"hooked {f}")


def hook_sys():
    f = "kernel/sys.c"
    ensure_include(f, "<linux/jump_label.h>", guarded=False)
    must_sub(
        f,
        r"(long __sys_setresuid\(uid_t ruid, uid_t euid, uid_t suid\)\n\{\n"
        r"\tstruct user_namespace \*ns = current_user_ns\(\);\n"
        r"\tconst struct cred \*old;\n"
        r"\tstruct cred \*new;\n"
        r"\tint retval;\n"
        r"\tkuid_t kruid, keuid, ksuid;\n)",
        r"\1\n"
        "#ifdef CONFIG_KSU_SUSFS\n"
        "\t(void)ksu_handle_setresuid(ruid, euid, suid);\n"
        "#endif // #ifdef CONFIG_KSU_SUSFS\n",
    )
    must_sub(
        f,
        r"(long __sys_setresuid\()",
        "#ifdef CONFIG_KSU_SUSFS\n"
        "extern int ksu_handle_setresuid(uid_t ruid, uid_t euid, uid_t suid);\n"
        "#endif // #ifdef CONFIG_KSU_SUSFS\n\n"
        r"\1",
    )
    log(f"hooked {f}")


def ensure_jump_label_in_cmdline():
    f = "fs/proc/cmdline.c"
    if "static_key_false" in read(f):
        ensure_include(f, "<linux/jump_label.h>", guarded=False)
        log(f"ensured <linux/jump_label.h> in {f}")


def fix_namespace_vfs_create_mount():
    f = "fs/namespace.c"
    if "susfs_alloc_non_unshare_ksu_vfsmnt(fc->source" in read(f):
        log(f"{f} vfs_create_mount SUS_MOUNT hook already present")
        return
    must_sub(
        f,
        r"(struct vfsmount \*vfs_create_mount\(struct fs_context \*fc\)\n"
        r"\{.*?\n)(\tmnt = alloc_vfsmnt\(fc->source \?: \"none\"\);\n)"
        r"(\tif \(!mnt\)\n\t\treturn ERR_PTR\(-ENOMEM\);\n)",
        r"\1"
        "#ifdef CONFIG_KSU_SUSFS_SUS_MOUNT\n"
        "\tif (static_branch_unlikely(&susfs_is_sdcard_android_data_not_decrypted)) {\n"
        "\t\tif (susfs_is_current_ksu_domain()) {\n"
        "\t\t\tmnt = susfs_alloc_non_unshare_ksu_vfsmnt(fc->source ?: \"none\");\n"
        "\t\t\tgoto bypass_orig_flow;\n"
        "\t\t}\n"
        "\t}\n"
        "#endif // #ifdef CONFIG_KSU_SUSFS_SUS_MOUNT\n\n"
        r"\2\n"
        "#ifdef CONFIG_KSU_SUSFS_SUS_MOUNT\n"
        "bypass_orig_flow:\n"
        "#endif // #ifdef CONFIG_KSU_SUSFS_SUS_MOUNT\n"
        r"\3",
        flags=re.S,
    )
    rej = ROOT / "fs/namespace.c.rej"
    if rej.exists():
        rej.unlink()
    log(f"applied vfs_create_mount SUS_MOUNT hook in {f}")


def fix_task_mmu_pagemap():
    f = "fs/proc/task_mmu.c"
    if "goto bypass_orig_flow;\n#endif // #ifdef CONFIG_KSU_SUSFS_SUS_MAP\n\t\tret = walk_page_range(" in read(f):
        log(f"{f} pagemap_read SUS_MAP hook already present")
        return
    must_sub(
        f,
        r"(\t\tret = (?:down_read_killable\(&mm->mmap_sem\)|mmap_read_lock_killable\(mm\));\n"
        r"\t\tif \(ret\)\n"
        r"\t\t\tgoto out_free;\n)"
        r"(\t\tret = walk_page_range\(mm, start_vaddr, end, &pagemap_ops, &pm\);\n)"
        r"(\t\t(?:up_read\(&mm->mmap_sem\)|mmap_read_unlock\(mm\));\n)",
        r"\1"
        "#ifdef CONFIG_KSU_SUSFS_SUS_MAP\n"
        "\t\tvma = find_vma(mm, start_vaddr);\n"
        "\t\tif (vma && vma->vm_file && SUSFS_IS_INODE_SUS_MAP(file_inode(vma->vm_file)))\n"
        "\t\t\tgoto bypass_orig_flow;\n"
        "#endif // #ifdef CONFIG_KSU_SUSFS_SUS_MAP\n"
        r"\2"
        "#ifdef CONFIG_KSU_SUSFS_SUS_MAP\n"
        "bypass_orig_flow:\n"
        "#endif // #ifdef CONFIG_KSU_SUSFS_SUS_MAP\n"
        r"\3",
    )
    rej = ROOT / "fs/proc/task_mmu.c.rej"
    if rej.exists():
        rej.unlink()
    log(f"applied pagemap_read SUS_MAP hook in {f}")


def patch_kallsyms_prefix_hide():
    f = "scripts/kallsyms.c"
    text = read(f)
    if '"__kcfi_typeid_susfs_"' in text:
        log(f"{f} prefix hide already present")
        return
    must_sub(
        f,
        r"(\tif \(ksu_susfs_symbol_hide\) \{\n"
        r"\t\tconst char \* const \*p;\n\n)",
        r"\1"
        '\t\tif (!strncmp(sym_name, "ksu_", 4) ||\n'
        '\t\t    !strncmp(sym_name, "susfs_", 6) ||\n'
        '\t\t    !strncmp(sym_name, "__kcfi_typeid_ksu_", 18) ||\n'
        '\t\t    !strncmp(sym_name, "__kcfi_typeid_susfs_", 20) ||\n'
        '\t\t    !strncmp(sym_name, "__initcall__kmod_kernelsu", 25))\n'
        "\t\t\treturn 0;\n\n",
    )
    log(f"patched prefix hide in {f}")


def patch_configs():
    # 1. Update ONLY CONFIG_LOCALVERSION in vendor/xiaomi/fog.config (leave every other line untouched!)
    ftxt = FOG_CFG.read_text(encoding="utf-8", errors="surrogateescape")
    if re.search(r'^CONFIG_LOCALVERSION=', ftxt, re.M):
        ftxt = re.sub(r'^CONFIG_LOCALVERSION="[^"]*"', f'CONFIG_LOCALVERSION="{LOCALVER}"', ftxt, count=1, flags=re.M)
    else:
        ftxt = ftxt.rstrip("\n") + f'\nCONFIG_LOCALVERSION="{LOCALVER}"\n'
    FOG_CFG.write_text(ftxt, encoding="utf-8", errors="surrogateescape")
    log(f'set CONFIG_LOCALVERSION="{LOCALVER}" in {FOG_CFG.relative_to(ROOT)}')

    # 2. Rewrite vendor/ksu.config while preserving OVERLAY_FS* and KPROBES=n lines from upstream
    klines = KSU_CFG.read_text(encoding="utf-8", errors="surrogateescape").splitlines()
    keep = [
        l for l in klines
        if re.match(r"^\s*#?\s*CONFIG_(OVERLAY_FS|KPROBES|HAVE_KPROBES|KPROBE_EVENT)", l)
        or re.match(r"^\s*#\s*OverlayFS", l)
        or re.match(r"^\s*#\s*Manual hooks", l)
    ]
    out = [
        "# razer: BakaSU + SUSFS v2.4.0 (all non-KSU configs kept untouched from upstream variant)",
        "CONFIG_KALLSYMS=y",
        "CONFIG_KALLSYMS_ALL=y",
        "CONFIG_KSU=y",
        'CONFIG_KSU_FULL_NAME_FORMAT="%TAG_NAME%-%COMMIT_SHA%@%REPO_NAME%"',
        "CONFIG_KSU_MULTI_MANAGER_SUPPORT=y",
        "# CONFIG_KSU_DEBUG is not set",
        "# CONFIG_KSU_MANUAL_HOOK is not set",
        "# CONFIG_KSU_TRACEPOINT_HOOK is not set",
        "CONFIG_KSU_SUSFS=y",
        "CONFIG_KSU_SUSFS_SUS_PATH=y",
        "CONFIG_KSU_SUSFS_SUS_MOUNT=y",
        "CONFIG_KSU_SUSFS_SUS_KSTAT=y",
        "CONFIG_KSU_SUSFS_SPOOF_UNAME=y",
        "CONFIG_KSU_SUSFS_ENABLE_LOG=y",
        "CONFIG_KSU_SUSFS_HIDE_KSU_SUSFS_SYMBOLS=y",
        "CONFIG_KSU_SUSFS_SPOOF_CMDLINE_OR_BOOTCONFIG=y",
        "CONFIG_KSU_SUSFS_OPEN_REDIRECT=y",
        "CONFIG_KSU_SUSFS_SUS_MAP=y",
        "CONFIG_KSU_SUSFS_PRIORITY_UID_FILTER=y",
        "",
    ] + keep + [""]
    # Ensure OverlayFS is enabled for KernelSU modules even if upstream ksu.config didn't list it
    if not any(l.startswith("CONFIG_OVERLAY_FS=y") for l in out):
        out.append("CONFIG_OVERLAY_FS=y")
    KSU_CFG.write_text("\n".join(out), encoding="utf-8", errors="surrogateescape")
    log(f"updated {KSU_CFG.relative_to(ROOT)}")


def main():
    if not (ROOT / "Makefile").exists():
        sys.exit(f"{ROOT} is not a kernel tree")
    if not (ROOT / "fs/susfs.c").exists():
        sys.exit("fs/susfs.c missing — apply susfs_patch_to_4.19.patch first")
    strip_old_ksu()
    wire_bakasu_drivers()
    hook_input()
    hook_exec()
    export_filename_lookup()
    hook_open()
    hook_read_write()
    hook_stat()
    hook_reboot()
    hook_sys()
    ensure_jump_label_in_cmdline()
    fix_namespace_vfs_create_mount()
    fix_task_mmu_pagemap()
    patch_kallsyms_prefix_hide()
    patch_configs()
    log("ALL variant BakaSU + SUSFS v2.4.0 + kallsyms hooks applied cleanly!")


if __name__ == "__main__":
    main()

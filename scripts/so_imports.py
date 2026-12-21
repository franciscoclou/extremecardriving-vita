#!/usr/bin/env python3
"""What the Unity libraries import, and which of those we still lack.

    python3 -I scripts/so_imports.py              missing imports, grouped
    python3 -I scripts/so_imports.py --all        every import, with status
    python3 -I scripts/so_imports.py --lib unity  only libunity.so

An import counts as provided when an earlier library in the load order
(libmono, libmain, libunity) exports it, or when its name appears as a
string literal ("name") or table macro (F/D/W/E/N(name)) in a .c file under src/android/.
Reads apk/lib/armeabi-v7a with pyelftools-free parsing (readelf would do,
but this keeps it to the standard library).
"""

import os
import re
import struct
import sys
from collections import defaultdict

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LIBDIR = os.path.join(ROOT, "apk", "lib", "armeabi-v7a")
ORDER = ["libmono.so", "libmain.so", "libunity.so"]


def dynsyms(path):
    """(imports, exports) of an ELF32 little-endian shared object."""
    data = open(path, "rb").read()
    shoff, = struct.unpack_from("<I", data, 0x20)
    shentsize, shnum = struct.unpack_from("<HH", data, 0x2E)
    sections = [struct.unpack_from("<IIIIIIIIII", data, shoff + i * shentsize)
                for i in range(shnum)]
    imports, exports = set(), set()
    for sh in sections:
        if sh[1] != 11:          # SHT_DYNSYM
            continue
        strtab = sections[sh[6]]
        for off in range(sh[4], sh[4] + sh[5], 16):
            name_off, value, size, info, other, shndx = struct.unpack_from("<IIIBBH", data, off)
            end = data.index(b"\0", strtab[4] + name_off)
            name = data[strtab[4] + name_off:end].decode()
            if not name:
                continue
            (imports if shndx == 0 else exports).add(name)
    return imports, exports


def provided_by_us():
    names = set()
    src = os.path.join(ROOT, "src", "android")
    for root, _, files in os.walk(src):
        for f in files:
            if f.endswith(".c"):
                text = open(os.path.join(root, f), encoding="utf-8", errors="replace").read()
                names.update(re.findall(r'"([A-Za-z_][A-Za-z0-9_]*)"', text))
                names.update(re.findall(r'\b(?:F|D|W|E|N)\(([A-Za-z_][A-Za-z0-9_]*)\)', text))
    return names


def group(name):
    if name.startswith(("gl", "egl")):
        return "GLES/EGL"
    if name.startswith(("A", "_Z") ) and re.match(r"(_Z\d+)?A[A-Z][a-z]+", name):
        return "Android NDK (libandroid)"
    if name.startswith("__android_log"):
        return "liblog"
    if name.startswith("pthread") or name.startswith("sem_"):
        return "pthread/sem"
    if name.startswith(("_Unwind", "__aeabi", "__gnu", "__cxa")):
        return "ARM EABI / unwinder"
    if name.startswith("_Z"):
        return "C++ (mangled)"
    if name.startswith("mono_"):
        return "mono"
    return "libc/libm/libdl/libz"


def main(argv):
    show_all = "--all" in argv
    only = None
    if "--lib" in argv:
        only = "lib" + argv[argv.index("--lib") + 1].replace("lib", "").replace(".so", "") + ".so"
    ours = provided_by_us()
    exported = set()
    total_missing = 0
    for lib in ORDER:
        imports, exports = dynsyms(os.path.join(LIBDIR, lib))
        if only and lib != only:
            exported |= exports
            continue
        missing = defaultdict(list)
        n_ok = 0
        for name in sorted(imports):
            ok = name in exported or name in ours
            n_ok += ok
            if show_all or not ok:
                missing[group(name)].append(("  " if ok else "- ") + name)
        exported |= exports
        n_missing = len(imports) - n_ok
        total_missing += n_missing
        print(f"== {lib}: {len(imports)} imports, {n_ok} provided, {n_missing} missing")
        for g in sorted(missing):
            print(f"  [{g}] {len(missing[g])}")
            for line in missing[g]:
                print("    " + line)
    print(f"total missing: {total_missing}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))

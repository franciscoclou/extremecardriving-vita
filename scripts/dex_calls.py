#!/usr/bin/env python3
"""Who calls what in a classes.dex, without a decompiler.

    python3 -I scripts/dex_calls.py apk/classes.dex com/unity3d/player/UnityPlayer
    python3 -I scripts/dex_calls.py apk/classes.dex com/unity3d/player/UnityPlayer nativeRender
    python3 -I scripts/dex_calls.py apk/classes.dex --callers nativeFile

For every method of the classes whose descriptor contains the given
substring, prints its signature and, in bytecode order, every method it
invokes and every string constant it loads. --callers lists the methods
that invoke a method of that name. Enough to recover call order (for
example the UnityPlayer lifecycle that drives libunity's natives) when
jadx is not available.
"""

import struct
import sys


def uleb(d, p):
    r = s = 0
    while True:
        b = d[p]
        p += 1
        r |= (b & 0x7F) << s
        if b < 0x80:
            return r, p
        s += 7


class Dex:
    def __init__(self, path):
        d = self.d = open(path, "rb").read()
        h = struct.unpack_from("<8I", d, 0x38)
        (self.n_str, str_off, self.n_type, type_off, n_proto, proto_off, n_field, field_off) = h
        n_meth, meth_off, n_cls, cls_off = struct.unpack_from("<4I", d, 0x58)
        self.strs = []
        for i in range(self.n_str):
            off, = struct.unpack_from("<I", d, str_off + 4 * i)
            _, p = uleb(d, off)
            e = d.index(b"\0", p)
            self.strs.append(d[p:e].decode("utf-8", "replace"))
        self.types = [self.strs[struct.unpack_from("<I", d, type_off + 4 * i)[0]] for i in range(self.n_type)]
        self.protos = []
        for i in range(n_proto):
            shorty, ret, params = struct.unpack_from("<3I", d, proto_off + 12 * i)
            args = []
            if params:
                n, = struct.unpack_from("<I", d, params)
                args = [self.types[struct.unpack_from("<H", d, params + 4 + 2 * j)[0]] for j in range(n)]
            self.protos.append("(" + "".join(args) + ")" + self.types[ret])
        self.meths = []
        for i in range(n_meth):
            c, pr, nm = struct.unpack_from("<HHI", d, meth_off + 8 * i)
            self.meths.append((self.types[c], self.strs[nm], self.protos[pr]))
        self.classes = []
        for i in range(n_cls):
            f = struct.unpack_from("<8I", d, cls_off + 32 * i)
            self.classes.append((self.types[f[0]], f[6]))

    def methods_of(self, data_off):
        """(method_idx, code_off) for every direct and virtual method."""
        d = self.d
        if not data_off:
            return []
        p = data_off
        sf, p = uleb(d, p)
        inf, p = uleb(d, p)
        dm, p = uleb(d, p)
        vm, p = uleb(d, p)
        for _ in range(sf + inf):
            _, p = uleb(d, p)
            _, p = uleb(d, p)
        out = []
        for count in (dm, vm):
            idx = 0
            for _ in range(count):
                diff, p = uleb(d, p)
                idx += diff
                _, p = uleb(d, p)
                code, p = uleb(d, p)
                out.append((idx, code))
        return out

    # Dalvik instruction sizes in 16-bit units, by format.
    SIZES = {}

    def insns(self, code_off):
        d = self.d
        n_insns, = struct.unpack_from("<I", d, code_off + 12)
        base = code_off + 16
        i = 0
        while i < n_insns:
            op = d[base + 2 * i]
            # payload pseudo-instructions
            if op == 0x00:
                ident = struct.unpack_from("<H", d, base + 2 * i)[0]
                if ident == 0x0100:
                    size, = struct.unpack_from("<H", d, base + 2 * i + 2)
                    i += size * 2 + 4
                    continue
                if ident == 0x0200:
                    size, = struct.unpack_from("<H", d, base + 2 * i + 2)
                    i += size * 4 + 2
                    continue
                if ident == 0x0300:
                    w, = struct.unpack_from("<H", d, base + 2 * i + 2)
                    n, = struct.unpack_from("<I", d, base + 2 * i + 4)
                    i += (n * w + 1) // 2 + 4
                    continue
            yield op, base + 2 * i
            i += op_size(op)


def op_size(op):
    if op in (0x00, 0x01, 0x04, 0x07, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10, 0x11,
              0x12, 0x1d, 0x1e, 0x21, 0x27, 0x28) or 0x7b <= op <= 0x8f or 0xb0 <= op <= 0xcf:
        return 1
    if op in (0x02, 0x05, 0x08, 0x13, 0x15, 0x16, 0x19, 0x1a, 0x1c, 0x1f, 0x20, 0x22, 0x23,
              0x29) or 0x2d <= op <= 0x3d or 0x44 <= op <= 0x6d or 0x90 <= op <= 0xaf or 0xd0 <= op <= 0xe2:
        return 2
    if op in (0x03, 0x06, 0x09, 0x14, 0x17, 0x1b, 0x24, 0x25, 0x26, 0x2a, 0x2b, 0x2c) or \
            0x6e <= op <= 0x72 or 0x74 <= op <= 0x78:
        return 3
    if op == 0x18:
        return 5
    return 1


def describe(dex, code_off):
    d = dex.d
    for op, at in dex.insns(code_off):
        if 0x6e <= op <= 0x72 or 0x74 <= op <= 0x78:
            mi, = struct.unpack_from("<H", d, at + 2)
            c, n, proto = dex.meths[mi]
            yield "call  %s.%s%s" % (c[1:-1].split("/")[-1], n, proto)
        elif op == 0x1a:
            si, = struct.unpack_from("<H", d, at + 2)
            yield "str   %r" % dex.strs[si][:80]
        elif op == 0x1b:
            si, = struct.unpack_from("<I", d, at + 2)
            yield "str   %r" % dex.strs[si][:80]


def main(argv):
    if len(argv) < 3:
        print(__doc__.strip())
        return 2
    dex = Dex(argv[1])
    if argv[2] == "--callers":
        want = argv[3]
        for cname, data in dex.classes:
            for mi, code in dex.methods_of(data):
                if not code:
                    continue
                for line in describe(dex, code):
                    if line.startswith("call") and ("." + want + "(") in line:
                        c, n, p = dex.meths[mi]
                        print("%s.%s%s" % (c[1:-1], n, p))
                        break
        return 0
    cls_sub = argv[2]
    meth = argv[3] if len(argv) > 3 else None
    for cname, data in dex.classes:
        if cls_sub not in cname:
            continue
        for mi, code in dex.methods_of(data):
            c, n, p = dex.meths[mi]
            if meth and n != meth:
                continue
            print("%s.%s%s%s" % (c[1:-1], n, p, "  [native/abstract]" if not code else ""))
            if code:
                for line in describe(dex, code):
                    print("    " + line)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))

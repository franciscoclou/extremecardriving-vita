#!/usr/bin/env python3
"""Make the PS Vita game data for the Extreme Car Driving Simulator port.

    python3 make_game_data.py <apk file or unzipped apk dir> <out dir>

Takes the player's own Android APK of Extreme Car Driving Simulator 4.17.6
(com.aim.racing, versionCode 20070, armeabi-v7a) and writes what the Vita
port loads from ux0:data/ecds/:

    lib/libmono.so lib/libmain.so lib/libunity.so
    game.obb       the APK's assets/ tree as an uncompressed zip: Unity
                   reads its data only through its APK/OBB zip layer
    assets/bin/Data/Managed/...  the C# assemblies, loose, for Mono

The libraries are checked against the SHA-256 of the 4.17.6 build: the
loader's patches are written for exactly those bytes, so any other build
is refused. Nothing of the game ships with the port.
"""

import hashlib
import os
import shutil
import sys
import zipfile

EXPECTED = {
    "lib/armeabi-v7a/libmono.so":
        "e5bcfc774d3f0db2d6b10741973ef37349f7fdf1cd366510d8ba93be75988edb",
    "lib/armeabi-v7a/libmain.so":
        "fe070c56a80bb8365069fe1674a629ed32249821a006ff7e136ce1dd7440321e",
    "lib/armeabi-v7a/libunity.so":
        "24707020e7025f81f21283784fc8412e8984f81cf50d34d3d628071c2930205f",
    "assets/bin/Data/Managed/Assembly-CSharp.dll":
        "949fe6d7dcfcf13c2206dadb6fed8b33762c8f2e440c3584283b028ddb900d5e",
}


class Source:
    """An APK as a zip file or as an unzipped directory."""

    def __init__(self, path):
        self.dir = path if os.path.isdir(path) else None
        self.zip = None if self.dir else zipfile.ZipFile(path)

    def names(self):
        if self.zip:
            return [n for n in self.zip.namelist() if not n.endswith("/")]
        out = []
        for root, _, files in os.walk(self.dir):
            for f in files:
                full = os.path.join(root, f)
                out.append(os.path.relpath(full, self.dir).replace(os.sep, "/"))
        return out

    def open(self, name):
        if self.zip:
            return self.zip.open(name)
        return open(os.path.join(self.dir, name), "rb")


def sha256(src, name):
    h = hashlib.sha256()
    with src.open(name) as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def write_obb(src, names, path):
    """A zip of every assets/ entry, STORED, with each entry's data aligned
    to 16 bytes (the way zipalign pads the extra field), so Unity can read
    entries in place instead of inflating them into memory."""
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    tmp = path + ".tmp"
    with zipfile.ZipFile(tmp, "w", zipfile.ZIP_STORED, allowZip64=False) as z:
        for name in names:
            info = zipfile.ZipInfo(name, date_time=(2018, 9, 27, 0, 0, 0))
            info.compress_type = zipfile.ZIP_STORED
            info.create_system = 0
            header_end = z.fp.tell() + 30 + len(name.encode())
            pad = (-(header_end + 4)) % 16
            # 0xd935 is zipalign's padding id; 4 bytes of id+size, then pad
            info.extra = (0xD935).to_bytes(2, "little") + pad.to_bytes(2, "little") + b"\0" * pad
            with src.open(name) as f:
                z.writestr(info, f.read())
    os.replace(tmp, path)


def copy(src, name, dst):
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    with src.open(name) as f, open(dst, "wb") as out:
        shutil.copyfileobj(f, out, 1 << 20)


def main(argv):
    if len(argv) != 3:
        print(__doc__.strip())
        return 2
    if not os.path.exists(argv[1]):
        print(f"error: {argv[1]} does not exist.")
        return 1
    src = Source(argv[1])
    out = argv[2]
    names = set(src.names())

    for name, want in EXPECTED.items():
        if name not in names:
            print(f"error: {name} is not in {argv[1]}. Is this the armeabi-v7a APK?")
            return 1
        got = sha256(src, name)
        if got != want:
            print(f"error: {name} does not match version 4.17.6 (sha256 {got}).")
            print("This port only runs com.aim.racing 4.17.6 (versionCode 20070, armeabi-v7a).")
            return 1
    print("APK verified: Extreme Car Driving Simulator 4.17.6")

    count = 0
    for name in sorted(names):
        if name in EXPECTED and name.startswith("lib/"):
            dst = os.path.join(out, "lib", os.path.basename(name))
        elif name.startswith("assets/bin/Data/Managed/"):
            dst = os.path.join(out, *name.split("/"))
        else:
            continue
        copy(src, name, dst)
        count += 1
    assets = sorted(n for n in names if n.startswith("assets/"))
    write_obb(src, assets, os.path.join(out, "game.obb"))
    os.makedirs(os.path.join(out, "files"), exist_ok=True)
    print(f"wrote {count} files and game.obb ({len(assets)} entries) to {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))

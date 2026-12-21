#!/usr/bin/env python3
"""Collect the Stamp firmware into flash/stamp-s3 and write ota.json.

    release_stamp.py BUILD_1WIRE BUILD_2WIRE

Raise esp32/build_number.txt first, then build both variants (see
docs/esp32-stamp.md). Once flash/stamp-s3 is pushed, the calculator's "Stamp
update" (or tools/bridge_usb.py update) finds the new build.
"""
import hashlib
import json
import os
import shutil
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "flash", "stamp-s3")
SLOT = 0x1E0000


def main():
    build = open(os.path.join(ROOT, "esp32", "build_number.txt")).read().strip()
    info = {"project": "claude_esp32", "build": int(build)}
    os.makedirs(OUT, exist_ok=True)
    for d, variant, name in ((sys.argv[1], "s3-1wire", "claude_esp32_1wire.bin"),
                             (sys.argv[2], "s3-2wire", "claude_esp32_2wire.bin")):
        img = open(os.path.join(d, "claude_esp32.bin"), "rb").read()
        # The app description: magic, ..., version[32] at +16, name[32] at +48
        a = 32
        assert struct.unpack_from("<I", img, a)[0] == 0xABCD5432, "not an app image"
        ver = img[a + 16:a + 48].split(b"\0")[0].decode()
        proj = img[a + 48:a + 80].split(b"\0")[0].decode()
        assert (ver, proj) == (build, "claude_esp32"), f"{d} is build {ver} of {proj}, not {build}"
        assert variant.encode() in img, f"{d} is not the {variant} variant"
        assert b"CONFIG_BRIDGE_QEMU=y" not in open(os.path.join(d, "sdkconfig"), "rb").read(), "a test build"
        assert len(img) <= SLOT, "too big for an app slot"
        open(os.path.join(OUT, name), "wb").write(img)
        info[variant] = {"file": name, "size": len(img), "sha256": hashlib.sha256(img).hexdigest()}
    d = sys.argv[1]
    for src, dst in (("bootloader/bootloader.bin", "bootloader.bin"),
                     ("partition_table/partition-table.bin", "partition-table.bin"),
                     ("ota_data_initial.bin", "ota_data_initial.bin")):
        assert open(os.path.join(d, src), "rb").read()[:0x4000]
        shutil.copyfile(os.path.join(d, src), os.path.join(OUT, dst))
    json.dump(info, open(os.path.join(OUT, "ota.json"), "w"), indent=2)
    names = sorted(f for f in os.listdir(OUT) if f.endswith(".bin") or f == "ota.json")
    with open(os.path.join(OUT, "SHA256SUMS"), "w") as s:
        for f in names:
            s.write(hashlib.sha256(open(os.path.join(OUT, f), "rb").read()).hexdigest() + "  " + f + "\n")
    print(f"build {build}:", ", ".join(names))


if __name__ == "__main__":
    main()

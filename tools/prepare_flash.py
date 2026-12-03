#!/usr/bin/env python3
"""prepare_flash.py — Split an Epsilon 25 DFU into internal + external DFU files.

Usage:
    python3 prepare_flash.py <epsilon-full.dfu> <output-dir>

Produces:
    <output-dir>/epsilon25_internal.dfu  (bootloader+kernel, for ST ROM DFU 0483:df11)
    <output-dir>/epsilon25_external.dfu  (userland slots+data, for NumWorks DFU 0483:a291)
"""

import argparse
import binascii
import os
import struct
import sys


def parse_dfuse_elements(data):
    assert data[:5] == b"DfuSe", "Not a DfuSe file"
    pos = 11 + 274  # skip prefix + target prefix
    elements = {}
    while pos + 8 < len(data) - 16:
        addr, sz = struct.unpack_from("<II", data, pos)
        if sz > len(data) - pos - 8 or sz > 0x800000:
            break
        elements[addr] = data[pos + 8 : pos + 8 + sz]
        pos += 8 + sz
    return elements


def build_dfuse(elems, vid, pid):
    target_data = b""
    for addr, d in elems:
        target_data += struct.pack("<II", addr, len(d)) + d

    target_name = b"ST...\x00" + b"\x00" * 249
    target_prefix = b"Target" + struct.pack("<BB", 0, 1) + target_name
    target_prefix += struct.pack("<II", len(target_data), len(elems))

    image = target_prefix + target_data
    prefix = b"DfuSe" + struct.pack("<B", 1)
    prefix += struct.pack("<I", len(prefix) + 4 + 1 + len(image) + 16)
    prefix += struct.pack("<B", 1)

    body = prefix + image
    suffix_no_crc = struct.pack("<HHHH", 0xFFFF, pid, vid, 0x011A) + b"UFD" + struct.pack("<B", 16)
    crc_val = binascii.crc32(body + suffix_no_crc) & 0xFFFFFFFF
    return body + suffix_no_crc + struct.pack("<I", crc_val)


def main():
    parser = argparse.ArgumentParser(description="Split Epsilon DFU into internal + external")
    parser.add_argument("dfu", help="Epsilon full DFU file (e.g. n0120-25-2-0-316-43f67db.dfu)")
    parser.add_argument("outdir", help="Output directory for split DFU files")
    args = parser.parse_args()

    with open(args.dfu, "rb") as f:
        data = f.read()

    elements = parse_dfuse_elements(data)
    print(f"Parsed {len(elements)} elements from {args.dfu}:")
    for addr in sorted(elements.keys()):
        print(f"  0x{addr:08X}: {len(elements[addr]):>8} bytes")

    os.makedirs(args.outdir, exist_ok=True)

    # Internal flash (bootloader+kernel) → ST ROM DFU
    if 0x08000000 not in elements:
        print("ERROR: No element at 0x08000000 (internal flash)", file=sys.stderr)
        sys.exit(1)
    internal_dfu = build_dfuse([(0x08000000, elements[0x08000000])], 0x0483, 0xDF11)
    internal_path = os.path.join(args.outdir, "epsilon25_internal.dfu")
    with open(internal_path, "wb") as f:
        f.write(internal_dfu)
    print(f"\n  {internal_path} ({len(internal_dfu)} bytes)")
    print(f"  → Flash via ST ROM DFU (0483:df11)")

    # External flash (slot A, slot B, data A, data B) → NumWorks bootloader DFU
    ext_elems = []
    for addr in [0x90000000, 0x903F0000, 0x90400000, 0x907F0000]:
        if addr in elements:
            ext_elems.append((addr, elements[addr]))
    external_dfu = build_dfuse(ext_elems, 0x0483, 0xA291)
    external_path = os.path.join(args.outdir, "epsilon25_external.dfu")
    with open(external_path, "wb") as f:
        f.write(external_dfu)
    print(f"  {external_path} ({len(external_dfu)} bytes)")
    print(f"  → Flash via NumWorks bootloader DFU (0483:a291)")


if __name__ == "__main__":
    main()

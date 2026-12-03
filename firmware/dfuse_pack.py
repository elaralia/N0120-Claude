#!/usr/bin/env python3
"""dfuse_pack.py — Pack raw binary image(s) into a DfuSe (.dfu) file.

Usage:
    dfuse_pack.py -b <addr>:<file> [-b ...] -d <vid>:<pid> <output.dfu>

This writes a standards-compliant DfuSe v1.1 file that dfu-util can flash.
"""

import argparse
import struct
import sys


def crc32(data: bytes) -> int:
    """CRC-32 as used by the DFU suffix (same as zlib/binascii)."""
    import binascii
    return binascii.crc32(data) & 0xFFFFFFFF


def build_dfu(elements: list[tuple[int, bytes]], vid: int, pid: int) -> bytes:
    """Build a complete DfuSe file.

    elements: list of (address, data) tuples.
    vid, pid:  USB Vendor/Product ID for the DFU suffix.
    """
    # ---- DfuSe Image Element(s) ----
    target_data = b""
    for addr, data in elements:
        # Element header: dwElementAddress (4), dwElementSize (4)
        target_data += struct.pack("<II", addr, len(data))
        target_data += data

    # ---- Target Prefix ----
    # szSignature "Target" (6), bAlternateSetting (1), bTargetNamed (1),
    # szTargetName (255), dwTargetSize (4), dwNbElements (4)
    target_name = b"ST...\x00" + b"\x00" * 249  # 255 bytes total
    target_prefix = b"Target"
    target_prefix += struct.pack("<BB", 0, 1)
    target_prefix += target_name
    target_prefix += struct.pack("<II", len(target_data), len(elements))

    # ---- DfuSe Prefix ----
    # szSignature "DfuSe" (5), bVersion (1), DFUImageSize (4), bTargets (1)
    image = target_prefix + target_data
    prefix = b"DfuSe"
    prefix += struct.pack("<B", 1)  # version
    prefix += struct.pack("<I", len(prefix) + 4 + 1 + len(image) + 16)  # total file - CRC
    prefix += struct.pack("<B", 1)  # one target

    body = prefix + image

    # ---- DFU Suffix (16 bytes) ----
    # bcdDevice (2), idProduct (2), idVendor (2), bcdDFU (2),
    # ucDfuSignature "UFD" (3), bLength (1), dwCRC (4)
    suffix_no_crc = struct.pack("<HHHH", 0xFFFF, pid, vid, 0x011A)
    suffix_no_crc += b"UFD"
    suffix_no_crc += struct.pack("<B", 16)

    crc_input = body + suffix_no_crc
    crc_val = crc32(crc_input)
    suffix = suffix_no_crc + struct.pack("<I", crc_val)

    return body + suffix


def parse_hex(s: str) -> int:
    return int(s, 0)


def main():
    parser = argparse.ArgumentParser(description="Pack binaries into a DfuSe .dfu file")
    parser.add_argument("-b", "--binary", action="append", required=True,
                        metavar="ADDR:FILE",
                        help="address:file pair (hex address, e.g. 0x90000000:fw.bin)")
    parser.add_argument("-d", "--device", required=True,
                        metavar="VID:PID",
                        help="USB VID:PID in hex (e.g. 0x0483:0xa291)")
    parser.add_argument("output", help="output .dfu file")
    args = parser.parse_args()

    vid_s, pid_s = args.device.split(":")
    vid = parse_hex(vid_s)
    pid = parse_hex(pid_s)

    elements = []
    for spec in args.binary:
        addr_s, path = spec.split(":", 1)
        addr = parse_hex(addr_s)
        with open(path, "rb") as f:
            data = f.read()
        elements.append((addr, data))
        print(f"  element: 0x{addr:08X}, {len(data)} bytes from {path}", file=sys.stderr)

    dfu = build_dfu(elements, vid, pid)
    with open(args.output, "wb") as f:
        f.write(dfu)
    print(f"  wrote {args.output} ({len(dfu)} bytes, VID=0x{vid:04X} PID=0x{pid:04X})",
          file=sys.stderr)


if __name__ == "__main__":
    main()

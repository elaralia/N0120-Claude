#!/usr/bin/env python3
"""Talk to the Stamp bridge from a computer, as if it were the calculator.

Plug the Stamp's USB-C into the computer (never while its BAT lead is on the
calculator's battery) and run, for example:

    bridge_usb.py hello                     firmware build, features, Wi-Fi
    bridge_usb.py log 10                    show the bridge's log for 10 s
    bridge_usb.py photo out.jpg             take a photo and save the original
    bridge_usb.py photos DIR                copy every saved photo
    bridge_usb.py get https://xkcd.com/info.0.json --json title num
    bridge_usb.py cfg idle_s [VALUE]        read or change a setting
    bridge_usb.py update [URL]              update over Wi-Fi from ota.json
    bridge_usb.py wifi NAME                 save a network (asks for its password)
    bridge_usb.py networks                  the saved ones
    bridge_usb.py forget NAME
    bridge_usb.py certs                     certificates added to the built-in ones
    bridge_usb.py cert-add FILE ...         trust these too (PEM or DER)
    bridge_usb.py cert-delete NUMBER|all
    bridge_usb.py previous                  go back to the firmware before
    bridge_usb.py download                  USB download mode, for esptool

Needs pyserial. The port is found by its USB id; --port overrides it
(host:port connects over TCP instead, for the emulator tests).
"""
import argparse
import os
import socket
import struct
import sys
import time

CONSOLE_BAUD = 2000000
SOF = 0xA5
MAX = 512
OTA_URL = ("https://raw.githubusercontent.com/elaralia/N0120-Claude/"
           "claude/nice-tesla-4q9eqt/flash/stamp-s3/ota.json")


def _types():
    """Message numbers straight from shared/claude_link.h, so they can't drift."""
    import re
    here = os.path.dirname(os.path.abspath(__file__))
    src = open(os.path.join(here, "..", "shared", "claude_link.h"), encoding="utf-8").read()
    t = {m[0]: int(m[1], 16) for m in re.findall(r"\bCLT_(\w+)\s*=\s*(0x[0-9A-Fa-f]+)", src)}
    sof = re.search(r"CLAUDE_LINK_SOF\s+\(?\(?(?:uint8_t\))?(0x[0-9A-Fa-f]+)", src)
    return t, int(sof[1], 16)


T, SOF = _types()
NAMES = {v: k for k, v in T.items()}


def crc16(data):
    c = 0xFFFF
    for b in data:
        c ^= b << 8
        for _ in range(8):
            c = ((c << 1) ^ 0x1021) & 0xFFFF if c & 0x8000 else (c << 1) & 0xFFFF
    return c


class BridgeError(Exception):
    def __init__(self, code, detail, msg):
        super().__init__(f"{msg} (code {code}, {detail})")
        self.code, self.detail, self.msg = code, detail, msg


def find_port():
    from serial.tools import list_ports
    for p in list_ports.comports():
        if p.vid == 0x303A and p.pid == 0x4011:
            return p.device
    sys.exit("No Stamp found on USB. (303a:1001 in lsusb is its download mode.)")


class Bridge:
    def __init__(self, port=None, verbose=True):
        self.verbose = verbose
        self.buf = b""
        self.sock = self.ser = None
        port = port or find_port()
        if ":" in port and not port.startswith("/"):
            h, p = port.rsplit(":", 1)
            self.sock = socket.create_connection((h, int(p)))
            self.sock.settimeout(0.02)
        else:
            import serial
            self.ser = serial.Serial(port, CONSOLE_BAUD, timeout=0.02)
            time.sleep(0.2)

    def close(self):
        (self.sock or self.ser).close()

    def send(self, name, payload=b""):
        body = bytes([T[name]]) + struct.pack("<H", len(payload)) + payload
        frame = bytes([SOF]) + body + struct.pack("<H", crc16(body))
        self.sock.sendall(frame) if self.sock else self.ser.write(frame)

    def _read(self):
        try:
            d = self.sock.recv(4096) if self.sock else self.ser.read(4096)
        except (socket.timeout, TimeoutError):
            return
        self.buf += d

    def frames(self, quiet):
        """Yield (name, payload) until `quiet` seconds pass without a frame."""
        end = time.time() + quiet
        while time.time() < end:
            i = self.buf.find(bytes([SOF]))
            if i < 0:
                self.buf = b""
            elif i:
                self.buf = self.buf[i:]
            if len(self.buf) >= 4:
                n = struct.unpack_from("<H", self.buf, 2)[0]
                if n > MAX:
                    self.buf = self.buf[1:]
                    continue
                if len(self.buf) >= n + 6:
                    f, crc = self.buf[1:4 + n], struct.unpack_from("<H", self.buf, 4 + n)[0]
                    if crc16(f) != crc:
                        self.buf = self.buf[1:]
                        continue
                    self.buf = self.buf[n + 6:]
                    end = time.time() + quiet
                    name = NAMES.get(f[0], hex(f[0]))
                    if name == "LOG" and self.verbose:
                        print("  |", f[3:].decode("utf-8", "replace"), file=sys.stderr)
                    yield name, f[3:]
                    continue
            self._read()

    def call(self, name, payload=b"", quiet=20, end=("RESULT",), on=None):
        """Send, collect frames until one of `end`; raise on ERR."""
        self.send(name, payload)
        got = []
        for n, p in self.frames(quiet):
            if n == "ERR":
                code, _, detail = struct.unpack_from("<BBH", p)
                raise BridgeError(code, detail, p[4:].split(b"\0")[0].decode("utf-8", "replace"))
            if on:
                on(n, p)
            got.append((n, p))
            if n in end:
                return got
        raise TimeoutError(f"no answer to {name}")

    # ---- the calls ----
    def hello(self, quiet=2):
        p = self.call("HELLO", struct.pack("<BBH", 2, 0, MAX), quiet, end=("HELLO",))[-1][1]
        r = dict(version=p[0], features=0, build=0, variant="")
        if len(p) >= 28:
            r["features"], r["build"] = struct.unpack_from("<II", p, 4)
            r["variant"] = p[12:28].split(b"\0")[0].decode()
        return r

    def wifi(self):
        p = self.call("WIFI_STATUS", end=("WIFI_STATE",), quiet=3)[-1][1]
        return p

    def web(self, url, method="GET", headers="", body=b"", sink=1, flags=0, timeout=60,
            max_reply=0, on=None, skip=()):
        url, headers = url.encode(), headers.encode()
        self.call("WEB_OPEN", struct.pack("<8sBBHHHII", method.encode(), sink, flags, timeout,
                                          len(url), len(headers), len(body), max_reply), 5)
        block = url + headers + body
        step = (MAX - 4) & ~3
        for off in range(0, len(block), step):
            if off // step not in skip:           # tests drop pieces on purpose
                self.send("WEB_PUT", struct.pack("<I", off) + block[off:off + step])
        for _ in range(10):
            got = self.call("WEB_SEND", quiet=45, end=("RESULT", "WEB_NEED"), on=on)
            if got[-1][0] != "WEB_NEED":
                break
            need = struct.unpack("<I", got[-1][1])[0]
            for off in range(need, len(block), step):
                self.send("WEB_PUT", struct.pack("<I", off) + block[off:off + step])
        total, status, stop = struct.unpack("<IHH", got[-1][1][:8])
        r = dict(total=total, status=status, stop=stop, type="", w=0, h=0, length=None,
                 body=self.join(got), text=b"".join(p for n, p in got if n == "STREAM"))
        for n, p in got:
            if n == "WEB_HEAD":
                r["type"] = p[12:].split(b"\0")[0].decode()
                r["length"] = struct.unpack_from("<I", p, 8)[0]
        return r

    @staticmethod
    def join(got):
        out = bytearray()
        for n, p in got:
            if n == "WEB_BODY":
                off = struct.unpack_from("<I", p)[0]
                out[off:off + len(p) - 4] = p[4:]
        return bytes(out)

    def read(self, offset=0, length=0):
        got = self.call("WEB_READ", struct.pack("<II", offset, length))
        return b"".join(p[4:] for n, p in got if n == "WEB_BODY")

    def json(self, *paths):
        got = self.call("WEB_JSON", "\n".join(paths).encode())
        return [s.decode("utf-8", "replace") for s in self.join(got).split(b"\x1f")]

    def file(self, photo_id):
        """The original JPEG; pieces the link lost are asked for again."""
        data, total = bytearray(), None
        while total is None or len(data) < total:
            before = len(data)
            for n, p in self.call("FILE_READ", struct.pack("<III", photo_id, before, 0)):
                if n == "WEB_BODY" and struct.unpack_from("<I", p)[0] == len(data):
                    data += p[4:]
                if n == "RESULT":
                    total = struct.unpack_from("<I", p)[0]
            if len(data) == before and total:
                raise TimeoutError("the photo did not come through")
        return bytes(data)

    def photo_ids(self):
        ids = []
        while True:
            p = self.call("GAL_LIST", struct.pack("<HH", len(ids), 64), end=("GAL_INFO",))[-1][1]
            # ClaudeLinkGalInfo: count, first, n, ... then the ids
            count, _, n = struct.unpack_from("<HHH", p)
            head = 16
            ids += struct.unpack_from(f"<{n}I", p, head)
            if n == 0 or len(ids) >= count:
                return ids

    def cfg(self, key, value=None):
        if value is not None:
            self.call("CFG_SET", struct.pack("<15sBi", key.encode(), 0, value), 5)
        p = self.call("CFG_GET", struct.pack("<15sBi", key.encode(), 0, 0), 5, end=("CFG_SET",))[-1][1]
        _, default, v = struct.unpack("<15sBi", p)
        return v, bool(default)

    def wifi_save(self, ssid, password):
        self.call("WIFI_SAVE", struct.pack("<33s64s", ssid.encode(), password.encode()), 5)

    def networks(self):
        return self.join(self.call("WIFI_SAVED", quiet=5)).decode("utf-8", "replace").splitlines()

    def wifi_forget(self, ssid):
        self.call("WIFI_FORGET", ssid.encode(), 5)

    def cert_add(self, data):
        """Add the certificates of a PEM or DER file; returns how many are kept."""
        for off in range(0, len(data), 500):
            got = self.call("CERT_PUT", struct.pack("<HH", off, len(data)) + data[off:off + 500], 5)
        return struct.unpack_from("<I", got[-1][1])[0]

    def certs(self):
        text = self.join(self.call("CERT_LIST", quiet=5)).decode("utf-8", "replace")
        return [tuple(line.split("\t")) for line in text.splitlines()]

    def cert_delete(self, index=0xFF):
        self.call("CERT_DELETE", bytes([index]), 5)

    def ota_check(self, url):
        p = self.call("OTA_CHECK", url.encode(), 40, end=("OTA_INFO",))[-1][1]
        return struct.unpack("<IIII", p)      # running, available, size, done

    def ota_start(self, progress=None):
        def on(n, p):
            if n == "OTA_INFO" and progress:
                _, _, size, done = struct.unpack("<IIII", p)
                progress(done, size)
        self.call("OTA_START", quiet=60, on=on)

    def restart(self, how=0):
        self.call("RESTART", bytes([how]), 5)


def wait_back(port, seconds=60):
    end = time.time() + seconds
    while time.time() < end:
        time.sleep(1)
        try:
            b = Bridge(port)
            return b, b.hello(3)
        except (OSError, SystemExit, TimeoutError):
            continue
    sys.exit("The Stamp did not come back.")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port")
    ap.add_argument("command")
    ap.add_argument("args", nargs="*")
    ap.add_argument("--json", nargs="+", metavar="PATH")
    ap.add_argument("--force", action="store_true", help="update: install even the same build")
    a = ap.parse_args()
    b = Bridge(a.port)
    if a.command == "hello":
        print(b.hello())
        p = b.wifi()
        print("Wi-Fi phase", p[0])
    elif a.command == "log":
        b.hello()
        for _ in b.frames(float(a.args[0]) if a.args else 5):
            pass
    elif a.command == "photo":
        b.call("CAM_CAPTURE", bytes(8), 40)
        d = b.file(0)
        open(a.args[0], "wb").write(d)
        print(f"{a.args[0]}: {len(d)} bytes")
        b.call("CAM_DISCARD", quiet=5)
    elif a.command == "photos":
        os.makedirs(a.args[0], exist_ok=True)
        for i in b.photo_ids():
            f = os.path.join(a.args[0], f"photo-{i:05d}.jpg")
            if not os.path.exists(f):
                open(f, "wb").write(b.file(i))
                print(f)
    elif a.command == "get":
        r = b.web(a.args[0])
        print(r["status"], r["type"], r["total"], "bytes", file=sys.stderr)
        if a.json:
            for k, v in zip(a.json, b.json(*a.json)):
                print(f"{k}: {v}")
        else:
            sys.stdout.buffer.write(b.read())
    elif a.command == "cfg":
        v, default = b.cfg(a.args[0], int(a.args[1]) if len(a.args) > 1 else None)
        print(f"{a.args[0]} = {v}{' (default)' if default else ''}")
    elif a.command == "update":
        running, available, size, _ = b.ota_check(a.args[0] if a.args else OTA_URL)
        print(f"running build {running}, available {available} ({size // 1024} KB)")
        if available <= running and not a.force:
            return
        b.ota_start(lambda d, s: print(f"\r{100 * d // s}%", end="", flush=True))
        print("\ninstalled; restarting")
        b.close()
        b, h = wait_back(a.port)
        print("now running build", h["build"])
    elif a.command == "wifi":
        import getpass
        b.wifi_save(a.args[0], getpass.getpass("Password (empty for an open network): "))
    elif a.command == "networks":
        print("\n".join(b.networks()) or "none")
    elif a.command == "forget":
        b.wifi_forget(a.args[0])
    elif a.command == "cert-add":
        for f in a.args:
            print(f, "added;", b.cert_add(open(f, "rb").read()), "kept")
    elif a.command == "certs":
        for i, (name, until) in enumerate(b.certs()):
            print(f"{i}: {name}, valid until {until}")
    elif a.command == "cert-delete":
        b.cert_delete(0xFF if a.args[0] == "all" else int(a.args[0]))
    elif a.command == "previous":
        b.restart(1)
        b.close()
        b, h = wait_back(a.port)
        print("now running build", h["build"])
    elif a.command == "download":
        b.restart(2)
        print("In download mode: esptool can flash it now.")
    else:
        ap.error("unknown command")


if __name__ == "__main__":
    try:
        main()
    except (BridgeError, TimeoutError) as e:
        sys.exit(str(e))

#!/usr/bin/env python3
"""End-to-end tests of the Stamp firmware in QEMU: link, web requests, updates
over Wi-Fi, rollback and crash handling. See docs/esp32-stamp.md.

    qemu_test.py QEMU BUILD_A BUILD_B CERT_DIR [group ...]

BUILD_A and BUILD_B are build folders of the BRIDGE_QEMU variant with
different build numbers; CERT_DIR holds srv.pem and srv.key, signed by the CA
the build trusts. Runs a DNS server (port 53) and an HTTPS server (443) on
127.0.0.1, so it needs root. The certs group makes a second, unknown CA
with openssl; its server is private.test.
"""
import hashlib
import http.server
import json
import os
import shutil
import socket
import ssl
import struct
import subprocess
import sys
import tempfile
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from bridge_usb import Bridge, BridgeError   # noqa: E402

BIG = bytes((i * 7 + (i >> 8)) & 0xFF for i in range(150000))
seen = []           # (host, method, path, headers, body)
ota = {}            # path -> bytes


def sse(events):
    return b"".join(b"event: %s\ndata: %s\n\n" % (e["type"].encode(), json.dumps(e).encode()) for e in events)


class H(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    timeout = 20

    def setup(self):
        self.request.settimeout(self.timeout)
        self.request.do_handshake()      # here, not in accept(): it may stall
        super().setup()

    def log_message(self, *a):
        pass

    def reply(self, code, body, ctype="text/plain", extra=(), length=None):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body) if length is None else length))
        for k, v in extra:
            self.send_header(k, v)
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(body)

    def handle_any(self):
        n = int(self.headers.get("Content-Length") or 0)
        body = self.rfile.read(n)
        host = self.headers.get("Host")
        p = self.path.split("?")[0]
        if p in ota:
            return self.reply(200, ota[p], "application/octet-stream")
        if host != "ota.test" or p != "/big":      # shared with the speed test
            seen.append((host, self.command, self.path, dict(self.headers), body))
        if p == "/until-close":
            self.close_connection = True
            self.wfile.write(b"HTTP/1.1 200 OK\r\nConnection: close\r\n\r\nno length")
            return
        if p == "/page":
            return self.reply(200, b"<html><style>hidden</style><h1>Heading</h1><script>if (a<b) script()</script>"
                              b"<p>a &lt; b &amp; c</p></html>", "text/html; charset=utf-8")
        if p == "/nothing":
            self.send_response(204)
            self.end_headers()
            return
        if p == "/json":
            return self.reply(200, json.dumps({"title": "h\u00e9llo", "n": 5, "items": [{"a": 1}, {"a": "two"}]}).encode(), "application/json")
        if p == "/big":
            return self.reply(200, BIG, "application/octet-stream")
        if p == "/redir":
            return self.reply(302, b"", extra=[("Location", "https://other.test/landed")])
        if p == "/down":
            return self.reply(302, b"", extra=[("Location", "http://other.test/plain")])
        if p == "/loop":
            return self.reply(302, b"", extra=[("Location", "/loop")])
        if p == "/slow":
            time.sleep(7)
            return self.reply(200, b"late")
        if p == "/cut":
            self.reply(200, b"half", length=100)
            self.close_connection = True
            return
        if p == "/chunked":
            self.send_response(200)
            self.send_header("Transfer-Encoding", "chunked")
            self.end_headers()
            for i in range(5):
                self.wfile.write(b"5\r\npart%d\r\n" % i)
            self.wfile.write(b"0\r\n\r\n")
            return
        if p == "/v1/messages":
            q = json.loads(body)
            if q["model"] == "bad":
                return self.reply(400, json.dumps({"type": "error", "error": {"type": "invalid_request_error", "message": "model: no such model"}}).encode(), "application/json")
            stop = {"cut": "max_tokens", "no": "refusal"}.get(q["model"], "end_turn")
            ev = [{"type": "message_start", "message": {}},
                  {"type": "content_block_start", "index": 0, "content_block": {"type": "thinking", "thinking": ""}},
                  {"type": "content_block_delta", "index": 0, "delta": {"type": "thinking_delta", "thinking": "SECRET"}},
                  {"type": "content_block_delta", "index": 1, "delta": {"type": "text_delta", "text": "Hello \u221a2 "}},
                  {"type": "content_block_delta", "index": 1, "delta": {"type": "text_delta", "text": "world"}},
                  {"type": "message_delta", "delta": {"stop_reason": stop}}, {"type": "message_stop"}]
            return self.reply(200, sse(ev), "text/event-stream")
        if p in ("/echo", "/landed"):
            return self.reply(200, self.command.encode() + b" " + body)
        self.reply(404, b"nope")

    do_GET = do_POST = do_PUT = do_PATCH = do_DELETE = do_HEAD = handle_any


def dns_server():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind(("127.0.0.1", 53))
    while True:
        q, a = s.recvfrom(512)
        end = q.index(b"\0", 12) + 5
        s.sendto(q[:2] + b"\x81\x80\0\1\0\1\0\0\0\0" + q[12:end] +
                 b"\xc0\x0c\0\1\0\1\0\0\0\x3c\0\4\x0a\0\2\2", a)


class Board:
    """One emulated Stamp; its 8 MB flash file outlives restarts of QEMU."""
    def __init__(self, qemu, build, name):
        self.qemu, self.dir = qemu, tempfile.mkdtemp(prefix="stamp-" + name + "-")
        self.flash = self.dir + "/flash.bin"
        self.serial = self.dir + "/serial.log"
        s = socket.socket()
        s.bind(("127.0.0.1", 0))
        self.port = s.getsockname()[1]
        s.close()
        img = bytearray(b"\xff" * 0x800000)
        for off, f in ((0, "bootloader/bootloader.bin"), (0x8000, "partition_table/partition-table.bin"),
                       (0x10000, "claude_esp32.bin"), (0x1F0000, "ota_data_initial.bin")):
            d = open(os.path.join(build, f), "rb").read()
            img[off:off + len(d)] = d
        open(self.flash, "wb").write(img)
        self.proc = self.b = None
        self.segv = 0

    def start(self):
        self.proc = subprocess.Popen(
            [self.qemu, "-M", "esp32s3", "-m", "8M", "-nographic", "-monitor", "none",
             "-drive", f"file={self.flash},if=mtd,format=raw",
             "-global", "driver=timer.esp32s3.timg,property=wdt_disable,value=true",
             "-global", "driver=ssi_psram,property=is_octal,value=true",
             "-nic", "user,model=open_eth",
             "-serial", "file:" + self.serial + ".new",
             "-serial", f"tcp:127.0.0.1:{self.port},server=on,wait=off"],
            stdin=subprocess.DEVNULL, stdout=open(self.dir + "/qemu.log", "ab"), stderr=subprocess.STDOUT)
        for _ in range(100):
            time.sleep(0.1)
            try:
                self.b = Bridge(f"127.0.0.1:{self.port}", verbose=False)
                return self
            except ConnectionRefusedError:
                pass
        raise TimeoutError("QEMU did not start")

    def stop(self):
        if self.proc:
            self.b.close()
            self.proc.kill()
            self.proc.wait()
            self.proc = None
            open(self.serial, "ab").write(open(self.serial + ".new", "rb").read())

    def log(self):
        t = b""
        for f in (self.serial, self.serial + ".new"):
            if os.path.exists(f):
                t += open(f, "rb").read()
        return t.decode("utf-8", "replace")

    def wait_log(self, text, seconds=60, count=1):
        end = time.time() + seconds
        while time.time() < end:
            if self.log().count(text) >= count:
                return True
            time.sleep(0.2)
        return False

    def up(self, seconds=25, net=True):
        """Talk to it until it answers, and is online."""
        end = time.time() + seconds
        while time.time() < end:
            try:
                h = self.b.hello(1)
                if not net or self.b.wifi()[0] == ONLINE:
                    return h
            except TimeoutError:
                pass
            except OSError as e:
                time.sleep(0.2)
                if self.proc.poll() != -11 or self.segv >= 4:
                    raise OSError(f"{e}; QEMU exit code {self.proc.poll()}")
                self.segv += 1            # QEMU itself fell over: power cycle
                print("      (QEMU crashed; started again)")
                self.stop()
                self.start()
            time.sleep(0.3)
        raise TimeoutError("the board did not come up:\n" + self.log()[-3000:])


ONLINE = None
fails = 0


def check(ok, what, got=None):
    global fails
    g = threading.current_thread().name
    print(("ok    " if ok else "FAIL  ") + f"{g:9}" + what + ("" if ok else f"   got {got!r}"), flush=True)
    fails += not ok


def err(f, *a, **k):
    try:
        return ("no error", f(*a, **k))
    except BridgeError as e:
        return (e.msg, e.code, e.detail)


def t_web(q, a, b):
    x = Board(q, a, "web").start()
    h = x.up()
    b_ = x.b
    check(h["build"] > 0 and h["features"] & 63 == 63 and h["variant"] == "s3-2wire", "hello", h)
    r = b_.web("https://ota.test/json", headers="X-Test: yes\r\n")
    check(r["status"] == 200 and r["type"].startswith("application/json"), "GET held", r)
    check(seen[-1][3].get("X-Test") == "yes", "own header sent", seen[-1])
    check(b_.json("title", "n", "items.#", "items[1].a", "none") == ["h\u00e9llo", "5", "2", "two", ""], "JSON paths")
    r = b_.web("https://ota.test/big")
    check(r["total"] == len(BIG) and b_.read() == BIG, "150 KB held and read back")
    check(b_.read(1000, 77) == BIG[1000:1077], "read a part")
    r = b_.web("https://ota.test/big", sink=0)
    check(r["body"] == BIG, "150 KB streamed", len(r["body"]))
    r = b_.web("https://ota.test/chunked", sink=0)
    check(r["body"] == b"part0part1part2part3part4", "chunked", r)
    r = b_.web("https://ota.test/echo", "POST", body=b"x" * 3000, skip=(2,))
    check(r["status"] == 200 and b_.read() == b"POST " + b"x" * 3000, "POST with a lost piece")
    r = b_.web("https://ota.test/echo", "HEAD")
    check(r["status"] == 200 and r["total"] == 0, "HEAD", r)
    r = b_.web("https://ota.test/until-close")
    check(b_.read() == b"no length", "reply that just ends")
    check(b_.web("https://ota.test/nothing")["status"] == 204, "204 without a body")
    r = b_.web("https://ota.test/redir", headers="Authorization: token\r\nX-Keep: 1\r\n")
    check(seen[-1][0] == "other.test" and "Authorization" not in seen[-1][3] and seen[-1][3].get("X-Keep") == "1",
          "redirect, credentials left behind", seen[-1])
    check(b_.web("https://ota.test/redir", flags=8)["status"] == 302, "redirect not followed when asked")
    e = err(b_.web, "https://ota.test/down")
    check(e[0] == "could not reach the server", "https never steps down to http", e)
    check(b_.web("https://ota.test/loop")["status"] == 302, "redirect loop ends")
    r = b_.web("https://ota.test/slow")
    check(b_.read() == b"late", "slow server")
    e = err(b_.web, "https://ota.test/slow", timeout=2)
    check(e[0] == "timed out", "timeout", e)
    e = err(b_.web, "https://ota.test/cut")
    check(e[0] == "could not reach the server", "cut-off reply noticed", e)
    e = err(b_.web, "https://ota.test/big", max_reply=1000)
    check(e[0] == "the reply is too large", "size limit", e)
    check(b_.web("https://ota.test/missing")["status"] == 404, "404 passed on")
    e = err(b_.web, "https://nothing.invalid.test/x")
    check(e[0] == "could not reach the server", "untrusted certificate refused", e)
    # The Claude API
    msg = lambda m: json.dumps({"model": m, "stream": True}).encode()
    api = "https://api.anthropic.com/v1/messages"
    e = err(b_.web, api, "POST", body=msg("ok"), sink=2, flags=1)
    check(e[0] == "no api key set", "no key yet", e)
    b_.call("API_KEY_SET", b"sk-test-123", 5, end=("OK", "RESULT"))
    e = err(b_.web, "https://ota.test/echo", "POST", body=b"{}", flags=1)
    check("only goes to" in e[0], "key refused for other servers", e)
    check(not any("sk-test-123" in str(s) for s in seen), "key not sent there")
    r = b_.web(api, "POST", "content-type: application/json\r\nanthropic-version: 2023-06-01\r\n", msg("ok"), 2, 1)
    check(r["text"].decode() == "Hello \u221a2 world" and r["stop"] == 0, "Claude text only", r)
    check(seen[-1][3].get("x-api-key", seen[-1][3].get("X-Api-Key")) == "sk-test-123" and seen[-1][4] == msg("ok"), "key and body sent", seen[-1])
    check(b_.web(api, "POST", body=msg("cut"), sink=2, flags=1)["stop"] == 2, "stop: too long")
    check(b_.web(api, "POST", body=msg("no"), sink=2, flags=1)["stop"] == 4, "stop: refused")
    e = err(b_.web, api, "POST", body=msg("bad"), sink=2, flags=1)
    check(e[0] == "model: no such model" and e[2] == 400, "API error text", e)
    e = err(b_.web, api, "POST", body=msg("ok"), sink=2, flags=3)
    check("photo" in e[0], "photo asked for but none held", e)
    r = b_.web(api, "POST", body=msg("ok"), sink=2, flags=1)
    check(r["text"].decode() == "Hello \u221a2 world", "still works after the errors")
    # Settings, and that they outlive a restart
    check(b_.cfg("pace_ms") == (12, True), "default setting", b_.cfg("pace_ms"))
    b_.cfg("pace_ms", 3)
    check(err(b_.cfg, "pace_ms", 99999)[0].startswith("no such"), "bad value refused")
    b_.restart()
    x.wait_log("ready", 30, 2)
    x.up()
    check(b_.cfg("pace_ms") == (3, False), "setting kept", b_.cfg("pace_ms"))
    check(b_.web(api, "POST", body=msg("ok"), sink=2, flags=1)["stop"] == 0, "key kept")
    x.stop()


def private_ca(d):
    """Two CAs of our own, and a server certificate for private.test."""
    def ssl_(*a):
        subprocess.run(["openssl", *a], check=True, capture_output=True, cwd=d)
    for n in ("one", "two"):
        ssl_("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "3000", "-subj", f"/O=Test/CN=Private CA {n}",
             "-keyout", n + ".key", "-out", n + ".pem")
    ssl_("req", "-newkey", "rsa:2048", "-nodes", "-subj", "/CN=private.test", "-keyout", "p.key", "-out", "p.csr")
    open(d + "/ext", "w").write("subjectAltName=DNS:private.test")
    ssl_("x509", "-req", "-in", "p.csr", "-CA", "one.pem", "-CAkey", "one.key", "-CAcreateserial", "-days", "3000",
         "-extfile", "ext", "-out", "p.pem")
    ssl_("x509", "-in", "one.pem", "-outform", "DER", "-out", "one.der")


def allow_private(d):
    """Serve private.test (and wrong.test) with that certificate."""
    ctx2 = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx2.load_cert_chain(d + "/p.pem", d + "/p.key")

    def sni(sock, name, _):
        if name in ("private.test", "wrong.test"):
            sock.context = ctx2
    CTX.sni_callback = sni


def t_certs(q, a, b):
    d = PRIVATE
    one, two = (open(f"{d}/{n}.pem", "rb").read() for n in ("one", "two"))
    der = open(d + "/one.der", "rb").read()
    no = "could not reach the server"

    x = Board(q, a, "certs").start()
    check(x.up()["features"] & 64, "hello")
    b_ = x.b
    get = lambda host="private.test": err(b_.web, f"https://{host}/json")[0]
    check(b_.certs() == [], "none at first")
    check(get() == no, "private server refused")
    check(b_.cert_add(two) == 1 and get() == no, "another CA does not help")
    check(b_.cert_add(b"# school\n" + one) == 2, "PEM added")
    check([c[0] for c in b_.certs()] == ["Private CA two", "Private CA one"], "listed", b_.certs())
    check(get() == "no error", "private server accepted", get())
    check(get("wrong.test") == no, "its name is still checked")
    check(get("ota.test") == "no error", "public server still accepted")
    ota["/fw/private.json"] = manifest(b, 99)
    check(err(b_.ota_check, "https://private.test/fw/private.json")[0] != "no error", "not trusted for updates")
    check(b_.cert_add(one) == 2 and b_.cert_add(der) == 2, "the same one again is not kept twice")
    check("not a certificate" in err(b_.cert_add, b"hello" * 300)[0], "nonsense refused")
    check(err(b_.cert_add, one[:700])[0] != "no error", "half a certificate refused")
    b_.restart()
    x.wait_log("ready", 30, 2)
    x.up()
    check(get() == "no error" and len(b_.certs()) == 2, "kept after a restart")
    b_.cert_delete(1)
    check(get() == no and len(b_.certs()) == 1, "refused once deleted")
    check(b_.cert_add(der) == 2 and get() == "no error", "DER added")
    b_.cert_delete()
    check(get() == no and b_.certs() == [], "all deleted")
    check(err(b_.cert_delete, 3)[0] == "no such certificate", "deleting a missing one")
    more = b""
    for i in range(9):
        subprocess.run(["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256", "-nodes",
                        "-days", "99", "-subj", f"/CN=Many {i}", "-keyout", d + "/k", "-out", d + "/c"], check=True, capture_output=True)
        more += open(d + "/c", "rb").read()
    check("no room" in err(b_.cert_add, more)[0] and b_.certs() == [], "nine at once refused, none half kept", b_.certs())
    b_.cfg("setup_id", -5)
    check(b_.cfg("setup_id") == (-5, False), "setup id")
    for n in ("A", "B", "C", "D", "E", "C"):
        b_.wifi_save(n, "password" + n)
    check(b_.networks() == ["C", "E", "D", "B"], "four networks kept, the last one first", b_.networks())
    b_.wifi_forget("E")
    check(b_.networks() == ["C", "D", "B"], "one forgotten", b_.networks())
    check(err(b_.wifi_forget, "E")[0] == "that network is not saved", "not saved")
    b_.send("WIFI_FORGET")
    check(b_.networks() == [], "all forgotten")
    x.stop()


class App:
    """The real Claude app built for this computer (tools/app_host), driven by
    key events; `screen` holds the text it has drawn, by position."""
    KEYS = dict(left=0, up=1, down=2, right=3, ok=4, back=5, backspace=17, exe=52)

    def __init__(self, exe, port):
        self.p = subprocess.Popen([exe], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1,
                                  env=dict(os.environ, LINK=f"127.0.0.1:{port}"), errors="replace")
        self.screen, self.history = {}, ""
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        for line in self.p.stdout:
            line = line.rstrip("\n")
            if line == "clear":
                self.screen = {}
                continue
            x, y, t = line.split(" ", 2)
            self.screen = {**self.screen, (int(y), int(x)): t}
            self.history += t + "\n"

    def text(self):
        return "\n".join(t for _, t in sorted(self.screen.items()))

    def wait(self, text, seconds=30):
        end = time.time() + seconds
        while time.time() < end:
            if text in self.text():
                time.sleep(0.15)            # let it finish drawing
                return self.text()
            if self.p.poll() is not None:
                raise OSError(f"the app ended ({self.p.returncode}) waiting for {text!r}")
            time.sleep(0.03)
        raise TimeoutError(f"{text!r} not shown; the screen has:\n{self.text()}")

    def key(self, *names):
        for n in names:
            self.p.stdin.write(f"{self.KEYS.get(n, n)}\n")
        self.p.stdin.flush()

    def pick(self, title, item):
        self.wait(title)
        self.wait(item)
        rows = [t for (y, _), t in sorted(self.screen.items())][1:]       # after the title
        self.key(*["down"] * next(i for i, t in enumerate(rows) if item in t), "ok")

    def type(self, text):
        import re
        ev = {c: 126 + i + (c > "q") + (c > "v") for i, c in enumerate("abcdefghijklmnopqrstuvwxyz")}
        ev.update(zip("0123456789", (48, 42, 43, 44, 36, 37, 38, 30, 31, 32)))
        ev.update({" ": 154, "+": 45, "-": 46, "/": 40, ".": 49, "?": 156, ":": 122})
        assert re.fullmatch(r"[a-z0-9 +\-/.?:]*", text)
        self.key(*(ev[c] for c in text), "exe")


def t_app(q, a, b):
    """The Claude app itself, with a setup file, against the bridge."""
    here = os.path.dirname(os.path.abspath(__file__))
    d = PRIVATE
    open(d + "/stamp-setup.txt", "w").write(
        "# test\nwifi: Home\npassword:  spaces \"q\" \u00e9 \nwifi: Phone\napi key: sk-test-app\ncertificate: one.der\n"
        + open(d + "/two.pem").read() + open(d + "/one.pem").read())
    subprocess.run([sys.executable, here + "/../numworks-app/tools/stamp_setup.py", d + "/stamp-setup.txt",
                    d + "/stamp_setup.h"], check=True, capture_output=True)
    import glob
    eadk = sorted(glob.glob(os.path.expanduser("~/.npm/_npx/*/node_modules/nwlink/dist/eadk")))[-1]
    src = here + "/../numworks-app/src/"
    exe = d + "/app"
    subprocess.run(["gcc", "-std=gnu11", "-g", "-w", "-fsanitize=address,undefined", "-DPLATFORM_DEVICE=1", "-DCAMERA=1",
                    "-DUI_DEFAULT_SCALE=1", '-DDEFAULT_UPDATE_URL="https://ota.test/app/ota.json"', "-I" + d, "-I" + eadk,
                    "-I" + here + "/../shared", "-I" + src, here + "/app_host/host.c",
                    *(src + f + ".c" for f in ("main", "ui", "link", "net", "claude_msg", "setup")), "-o", exe], check=True)
    ota["/app/ota.json"] = manifest(b, build_no(b))
    ota["/app/claude.bin"] = open(b + "/claude_esp32.bin", "rb").read()

    x = Board(q, a, "app").start()
    x.up()
    x.b.close()
    app = App(exe, x.port)
    menu = "Claude on NumWorks"
    app.wait("Settings stored", 40)
    app.pick(menu, "Ask Claude")
    app.wait("Solve")
    app.type("what is 2+2?")
    s = app.wait("[done]")
    check("Hello \u221a2 world" in s, "answer shown", s)
    host, method, path, headers, body = [r for r in seen if r[2] == "/v1/messages" and b"2+2?" in r[4]][-1]
    h, m = {k.lower(): v for k, v in headers.items()}, json.loads(body)
    check(m["model"] == "claude-sonnet-5-6" and m["output_config"] == {"effort": "medium"} and m["stream"] is True and
          m["fallbacks"] == "default" and "numbered steps" in m["system"] and
          m["messages"][0]["content"] == [{"type": "text", "text": "what is 2+2?"}], "request body", m)
    check(h["x-api-key"] == "sk-test-app" and "fallback" in h["anthropic-beta"] and
          h["anthropic-version"] == "2023-06-01", "request headers", h)
    app.key("back")
    app.pick(menu, "Mode:")
    app.pick("Mode", "Online CAS")
    app.wait("Online CAS")
    app.key("ok")
    app.pick(menu, "Ask Claude")
    app.wait("Online CAS")
    app.key(*["backspace"] * 20)
    app.type("factor 91")
    app.wait("[done]")
    m = json.loads([r for r in seen if r[2] == "/v1/messages" and b"factor 91" in r[4]][-1][4])
    check(m["tools"][0]["type"] == "code_execution_20260521" and m["output_config"]["effort"] == "high" and
          "\u00b0" not in m["system"], "online CAS request", m)
    app.key("back")
    app.pick(menu, "Choose model")
    app.pick("Choose model", "custom")
    app.wait("Model id")
    app.type("bad")
    app.pick(menu, "Ask Claude")
    app.wait("Online CAS")
    app.key("exe")
    app.wait("model: no such model")
    tries = [json.loads(r[4]) for r in seen if r[2] == "/v1/messages" and b'"bad"' in r[4] and b"factor 91" in r[4]]
    check(len(tries) == 2 and "output_config" not in tries[1], "refused request tried once more, plainer", tries)
    app.key("back")
    app.pick(menu, "Take photo")
    check("800x600" in app.wait("use photo", 40), "photo taken, with its preview")
    app.key("back")
    app.wait(menu)
    check(True, "still talking after a photo and speed change")

    def web(url):
        app.pick(menu, "Open web address")
        app.wait("Web address")
        app.key(*["backspace"] * 60)
        app.type(url)
    web("https://private.test/json")
    check('"title"' in app.wait('"title"'), "page from the private server")
    app.key("back")
    web("https://ota.test/page")
    s = app.wait("Heading")
    check("a < b & c" in s and "script" not in s and "hidden" not in s, "HTML as text", s)
    app.key("back")
    web("https://ota.test/slow")
    app.wait("Loading")
    time.sleep(1)
    app.key("down 5")
    app.wait("cancelled", 6)
    app.key("up 5", "back")
    check(True, "a slow page cancelled with Back")
    app.pick(menu, "Wi-Fi setup")
    app.pick("Wi-Fi", "Certificates")
    s = app.wait("Private CA two")
    check("Private CA one" in s, "certificates listed", s)
    app.key("back")
    app.pick(menu, "Wi-Fi setup")
    app.pick("Wi-Fi", "Saved networks")
    app.pick("Saved networks", "Phone")
    app.pick("Phone", "Remove")
    app.wait("Removed")
    app.wait("Saved networks")
    check("Phone" not in app.text() and "Home" in app.text(), "network removed", app.text())
    app.key("back")
    app.pick(menu, "Stamp firmware")
    app.pick("Stamp build", "Check for an update")
    app.wait("is available")
    app.key("exe")
    s = app.wait("Now running build", 60)
    check(f"build {build_no(b)}." in s, "updated from the app", s)
    app.pick(menu, "Quit")
    app.p.wait(10)
    check(app.p.returncode == 0, "quit", app.p.returncode)

    again = App(exe, x.port)
    again.wait(menu, 40)
    check("Settings stored" not in again.history, "settings sent only once", again.history[-500:])
    again.pick(menu, "Quit")
    again.p.wait(10)
    x.b = Bridge(f"127.0.0.1:{x.port}", verbose=False)
    x.up()
    check(x.b.networks() == ["Home"] and len(x.b.certs()) == 2 and x.b.cfg("setup_id")[0] not in (0, 1), "kept", x.b.networks())
    x.stop()


def manifest(build_dir, number, sha=None, size=None):
    img = open(build_dir + "/claude_esp32.bin", "rb").read()
    ota["/fw/claude.bin"] = img
    e = {"file": "claude.bin", "size": size or len(img), "sha256": sha or hashlib.sha256(img).hexdigest()}
    return json.dumps({"project": "claude_esp32", "build": number, "s3-2wire": e, "s3-1wire": e}).encode()


def installed(x, url="https://ota.test/fw/ota.json"):
    x.b.ota_check(url)
    steps = []
    x.b.ota_start(lambda d, s: steps.append(d))
    return steps


def t_ota(q, a, b):
    nb = build_no(b)
    ota["/fw/ota.json"] = manifest(b, nb)
    ota["/bad/ota.json"] = manifest(b, nb, sha="00" * 32)
    ota["/bad/claude.bin"] = ota["/fw/claude.bin"]
    ota["/other/ota.json"] = b'{"project":"something","build":99}'
    x = Board(q, a, "ota").start()
    na = x.up()["build"]
    check(na == build_no(a) != nb, "starts on build A", na)
    e = err(x.b.ota_start)
    check("check for" in e[0], "start without check refused", e)
    e = err(x.b.ota_check, "https://ota.test/other/ota.json")
    check("not an update" in e[0], "foreign manifest refused", e)
    e = err(x.b.restart, 1)
    check("no previous" in e[0], "no previous firmware yet", e)
    e = err(installed, x, "https://ota.test/bad/ota.json")
    check("damaged" in e[0], "damaged image refused", e)
    e = err(x.b.restart, 1)
    check("no previous" in e[0], "a damaged image can't be started by hand", e)
    n = x.b.ota_check("https://ota.test/fw/ota.json")
    check(n[:2] == (na, nb), "update offered", n)
    steps = []
    x.b.ota_start(lambda d, s: steps.append(d))
    check(steps[-1] == n[2] and len(steps) > 10, "progress shown", steps[-3:])
    check(x.wait_log("on trial", 60), "restarted on trial")
    h = x.up()
    check(h["build"] == nb and x.wait_log("confirmed", 5), "build B confirmed by the first frame", h)
    x.stop()
    x.start()
    check(x.up()["build"] == nb, "build B kept after a power cut")
    x.b.restart(1)
    time.sleep(2)
    check(x.up()["build"] == na, "previous firmware by request")
    x.b.restart(1)
    time.sleep(2)
    check(x.up()["build"] == nb, "and back again")
    x.stop()


def t_rollback(q, a, b):
    """Nothing heard, a power cut, or a crash on trial: back to A."""
    nb = build_no(b)
    ota["/fw/ota.json"] = manifest(b, nb)
    x = Board(q, a, "roll").start()
    na = x.up()["build"]
    installed(x)
    check(x.wait_log("on trial", 60), "on trial")
    check(x.wait_log("no word from the calculator", 60), "silence noticed")
    x.wait_log("ready", 30, 3)
    check(x.up()["build"] == na, "silence: back on A")
    installed(x)
    check(x.wait_log("on trial", 60, 2), "on trial again")
    x.stop()
    x.start()
    check(x.up()["build"] == na, "power cut on trial: back on A")
    x.stop()


def t_crash(q, a, b):
    nb = build_no(b)
    ota["/fw/ota.json"] = manifest(b, nb)
    x = Board(q, a, "crash").start()
    na = x.up()["build"]
    installed(x)
    x.wait_log("on trial", 60)
    check(x.up()["build"] == nb, "on B")
    ready = x.log().count("; waiting for calculator")
    for i in range(1, 7):
        try:
            x.b.call("RESTART", b"\xee", 1)
        except TimeoutError:
            pass
        if not x.wait_log("; waiting for calculator", 40, ready + i):
            check(False, f"restart after crash {i}", x.log()[-800:])
            break
        h = x.up()
        log = x.log()
        if i == 1:
            check("last crash: " in log, "crash report logged", log[-1500:])
        if i in (2, 3):
            check(("keeps crashing" in log) == (i == 3), f"safe mode after crash {i}: {i == 3}")
        if i < 6:
            check(h["build"] == nb, f"still B after crash {i}", h)
    check(h["build"] == na, "previous firmware after 6 crashes", h)
    x.stop()


def t_speed(q, a, b):
    """QEMU ignores the real baud rate; this checks the falling back."""
    x = Board(q, a, "speed").start()
    x.up()
    x.b.call("LINK_SPEED", struct.pack("<IHH", 460800, 1, 0), 5)
    r = x.b.web("https://ota.test/big")
    t = time.time()
    ok = x.b.read() == BIG
    check(ok, "150 KB at the fast setting")
    print(f"      ({time.time() - t:.1f} s)")
    time.sleep(4)
    check(x.up()["build"] > 0, "answers after falling back")
    x.stop()


def live(b, w, h):
    """One frame of the live view: its JPEG."""
    img = {}

    def on(n, p):
        if n == "GAL_IMG_INFO":
            img["len"], img["out"] = struct.unpack_from("<I", p, 12)[0], struct.unpack_from("<HH", p, 8)
            img["data"] = bytearray(img["len"])
        elif n == "GAL_IMG_DATA":
            o = struct.unpack_from("<I", p)[0]
            img["data"][o:o + len(p) - 4] = p[4:]
    b.call("CAM_LIVE", struct.pack("<HHB3x", w, h, 0), 9, on=on)
    return img


def t_live(q, a, b):
    """The live view, with the emulator's moving test picture as the camera."""
    x = Board(q, a, "live").start()
    h = x.up()
    check(h["features"] & 0x80, "live view offered", h)
    t, frames = time.time(), [live(x.b, 320, 240) for _ in range(8)]
    print(f"      (8 frames in {time.time() - t:.1f} s)")
    check(all(f["data"][:2] == b"\xff\xd8" and f["data"][-2:] == b"\xff\xd9" for f in frames), "whole JPEGs")
    check(len({bytes(f["data"]) for f in frames}) > 4, "the picture moves")
    s = live(x.b, 160, 120)
    check(s["out"] == (160, 120) and s["len"] < frames[0]["len"], "small frames", s["out"])
    off = x.log().count("live view off")
    x.b.call("PING", b"", 3, end=("PONG",))
    check(x.log().count("live view off") == off, "a ping keeps it on")
    before = x.b.photo_ids()
    check(x.wait_log("live view off", 3, off + 1), "another request ends it")
    live(x.b, 320, 240)
    check(x.wait_log("live view off", 8, off + 2), "it ends when nobody asks")
    err(x.b.call, "CAM_LIVE", struct.pack("<HHB3x", 999, 999, 0), 5)

    seen_types = []
    x.b.call("CAM_CAPTURE", bytes([1, 1, 0, 0]), 20, on=lambda n, p: seen_types.append(n))
    ids = x.b.photo_ids()
    check(len(ids) == len(before) + 1 and ids[:1] != before[:1], "a photo is saved", ids)
    check("CAM_PREVIEW_DATA" not in seen_types, "without a preview")
    check(x.b.file(ids[0])[:2] == b"\xff\xd8", "and can be read back")
    err(x.b.file, 0)                                  # nothing held for Claude
    seen_types.clear()
    x.b.call("CAM_CAPTURE", bytes([1, 0, 0, 0]), 20, on=lambda n, p: seen_types.append(n))
    check("CAM_PREVIEW_DATA" in seen_types, "the Claude app's photo has one")
    time.sleep(2)
    live(x.b, 320, 240)
    check(x.b.file(0)[:2] == b"\xff\xd8", "and stays held through a live view")
    x.stop()


def t_photos(q, a, b):
    """The Photos app itself: live view, take a photo, look at it, go back."""
    here = os.path.dirname(os.path.abspath(__file__))
    import glob
    eadk = sorted(glob.glob(os.path.expanduser("~/.npm/_npx/*/node_modules/nwlink/dist/eadk")))[-1]
    src = here + "/../numworks-app/src/"
    exe = PRIVATE + "/photos"
    subprocess.run(["gcc", "-std=gnu11", "-g", "-w", "-fsanitize=address,undefined", "-DPLATFORM_DEVICE=1",
                    "-DUI_DEFAULT_SCALE=1", "-I" + eadk, "-I" + here + "/../shared", "-I" + src,
                    "-I" + here + "/../photos-app/src/tjpgd", here + "/app_host/host.c", here + "/../photos-app/src/main.c",
                    here + "/../photos-app/src/tjpgd/tjpgd.c", src + "ui.c", src + "link.c", "-o", exe], check=True)
    x = Board(q, a, "photos").start()
    x.up()
    x.b.close()
    app = App(exe, x.port)
    app.wait("Photos (0)", 40)
    app.key("ok")                                     # the only tile: the camera
    s = app.wait("fps", 40)
    check("OK photo" in s, "live picture", s)
    n = s.split(" fps")[0].split()[-1]
    print(f"      ({n} frames a second in the emulator)")
    app.key("down 4")                                 # a press too short for an event
    time.sleep(0.25)
    app.key("up 4")
    s = app.wait("Saved", 40)
    check("OK next" in s, "photo taken and shown", s)
    app.key("ok")
    app.wait("fps", 40)
    time.sleep(6)                                     # the hint goes, the picture stays
    app.key("back")
    app.wait("Photos (1)", 20)
    check(True, "back in the gallery")
    app.key("back")
    app.p.wait(20)
    check(app.p.returncode == 0, "ends cleanly", app.p.returncode)
    check(x.wait_log("live view off", 10), "camera off")
    x.stop()


def build_no(d):
    return int(open(d + "/build_number").read())


def main():
    global ONLINE, CTX, PRIVATE
    q, a, b, certs = sys.argv[1:5]
    import re
    src = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "shared", "claude_link.h"), encoding="utf-8").read()
    names = re.search(r"typedef enum \{([^}]*CLW_CONNECTED[^}]*)\}", src)[1]
    names = re.findall(r"^\s*(CLW_\w+)", names, re.M)
    ONLINE = names.index("CLW_CONNECTED")
    threading.Thread(target=dns_server, daemon=True).start()
    ctx = CTX = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(certs + "/srv.pem", certs + "/srv.key")
    http.server.ThreadingHTTPServer.handle_error = lambda *a: None
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 443), H)
    srv.socket = ctx.wrap_socket(srv.socket, server_side=True, do_handshake_on_connect=False)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    PRIVATE = tempfile.mkdtemp(prefix="stamp-ca-")
    private_ca(PRIVATE)
    allow_private(PRIVATE)
    groups = sys.argv[5:] or ["web", "certs", "app", "ota", "rollback", "crash", "speed", "live", "photos"]

    def run(g):
        try:
            globals()["t_" + g](q, a, b)
        except Exception as e:
            check(False, f"{type(e).__name__}", str(e)[-2500:])
    # Each group has its own emulated board: run them side by side.
    ts = [threading.Thread(target=run, args=(g,), name=g) for g in groups]
    for t in ts:
        t.start()
    for t in ts:
        t.join()
    print("ALL PASS" if not fails else f"{fails} FAILURES")
    os._exit(1 if fails else 0)


if __name__ == "__main__":
    main()

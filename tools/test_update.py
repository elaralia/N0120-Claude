#!/usr/bin/env python3
"""Tests of update.py with a pretend calculator: a folder that looks like
/sys/bus/usb/devices and a dfu-util that changes it. Run without arguments."""
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
STORAGE = struct.pack("<I", 0xEE0BDDBA) + b"my graphs".ljust(0xA800, b"\0") + struct.pack("<I", 0xEE0BDDBA)
EMPTY = struct.pack("<I", 0xEE0BDDBA) + bytes(0xA800) + struct.pack("<I", 0xEE0BDDBA)

FAKE_DFU = r'''#!/usr/bin/env python3
import json, os, struct, sys
d = os.environ["CALC"]; c = json.load(open(d + "/calc.json")); a = sys.argv[1:]
opt = lambda k: a[a.index(k) + 1] if k in a else None
s = (opt("-s") or "").split(":"); leave = "leave" in s
def mode(m):
    p = os.environ["UPDATE_SYSFS"] + "/1-1"
    names = {"epsilon": ("NumWorks Calculator", "@Flash/0x90000000/x"), "dfu": ("LibreCalc Calculator", "@Flash/0x90000000/x"),
             "recovery": ("LibreCalc Calculator", "@Flash/0x08000000/x")}
    os.makedirs(p + "/1-1:1.0", exist_ok=True); c["mode"] = m
    for f, t in (("idVendor", "0483"), ("idProduct", "a291"), ("product", names[m][0] if m in names else ""), ("1-1:1.0/interface", names[m][1] if m in names else "")):
        open(p + "/" + f, "w").write(t + "\n")
    if m not in names: os.remove(p + "/idVendor")          # the menu: not on USB
def header(new): return b"\xfe\xed\xc0\xde25.2.0\0\0" + struct.pack("<9I", *(c["new"] if new else c["old"]), 0xdec0edfe)
c["log"].append(" ".join(a))
if a[0] == "set": mode(a[1]); json.dump(c, open(d + "/calc.json", "w")); sys.exit()
if c["mode"] not in ("epsilon", "dfu", "recovery"): sys.exit("No DFU capable USB device available")
if "-U" in a:
    assert c["mode"] == "epsilon", "reading back in " + c["mode"]
    at, n = int(s[0], 16), int(s[-1])
    if at == 0x90420000 and "force" not in s: sys.exit("dfu-util: Page at 0x90420000 is not readable")
    data = header(c["epsilon"] == "new")[:n].ljust(n, b"\0") if at == 0x90420000 else open(d + "/storage", "rb").read()[:n]
    assert not os.path.exists(opt("-U")); open(opt("-U"), "wb").write(data)
    if leave: mode("gone")                                  # until it is replugged
else:
    f = opt("-D"); data = open(f, "rb").read()
    if s[0] and int(s[0], 16) == 0x24036FE0:
        assert c["epsilon"] == "new" and c["mode"] == "epsilon" and leave and opt("-a") == "1"
        w = struct.unpack("<4I", data); assert w[0] ^ w[3] == w[1] ^ w[2] == 0xFFFFFFFF
        open(d + "/storage", "wb").write(open(d + "/empty", "rb").read())
        mode("menu" if c["bootloader"] == "old" else {1: "dfu", 2: "recovery"}[w[1]])
    elif s[0]:
        assert opt("-a") == "1"; open(d + "/storage", "wb").write(data)
    else:
        assert data[:5] == b"DfuSe"; internal = "bootloader" in f
        assert c["mode"] == ("recovery" if internal else "dfu"), f + " in " + c["mode"]
        if c.pop("fail", 0):
            json.dump(c, open(d + "/calc.json", "w")); print("Download done.\nError during download"); sys.exit(74)
        was = c["bootloader"]
        if internal: c["bootloader"] = "new"
        else: c["epsilon"] = "new"
        print("Download done.\nDownload done.\nDone parsing DfuSe file")
        if leave and was == "new": mode("menu" if internal else "epsilon")
json.dump(c, open(d + "/calc.json", "w"))
'''


class Bench:
    def __init__(self, bootloader, epsilon):
        self.d = tempfile.mkdtemp(prefix="update-")
        r = self.repo = self.d + "/repo"
        shutil.copytree(ROOT, r, ignore=shutil.ignore_patterns(".git", "output", "stamp-s3", "esp32", "pico", ".calculator*"))
        for a in ("numworks-app", "photos-app", "xkcd-app"):
            os.makedirs(f"{r}/{a}/output")
            open(f"{r}/{a}/output/app.nwa", "w").write(a)
        os.makedirs(self.d + "/bin")
        os.makedirs(self.d + "/sys")
        for name, body in (("dfu-util", FAKE_DFU), ("make", "#!/bin/sh\n"),
                           ("npx", f"#!/bin/sh\necho \"$@\" >> {self.d}/npx\ndfu-util set gone\n")):
            open(f"{self.d}/bin/{name}", "w").write(body)
            os.chmod(f"{self.d}/bin/{name}", 0o755)
        sys.path.insert(0, HERE)
        import update
        h = update.new_header()
        new = [h[k] for k in ("storage", "storage_size", "apps_flash", "apps_flash_end", "apps_ram", "apps_ram_end")] + [0, 0]
        old = [0x24009088, 0xA800, 0x90610000, 0x907F0000, 0x240149E4, 0x24037000, 0, 0]
        json.dump(dict(mode="", bootloader=bootloader, epsilon=epsilon, new=new, old=old, log=[]), open(self.d + "/calc.json", "w"))
        open(self.d + "/storage", "wb").write(STORAGE)
        open(self.d + "/empty", "wb").write(EMPTY)
        self.env = dict(os.environ, CALC=self.d, UPDATE_SYSFS=self.d + "/sys", PATH=self.d + "/bin:" + os.environ["PATH"],
                        UPDATE_TEST_SPEED="0.05")
        self.set("epsilon")

    def set(self, mode):
        subprocess.run([self.d + "/bin/dfu-util", "set", mode], env=self.env, check=True)

    def calc(self):
        for _ in range(50):
            try:
                return json.load(open(self.d + "/calc.json"))
            except ValueError:
                time.sleep(0.01)

    def run(self, *args, person=(), stdin=""):
        """person: (text to wait for, mode the calculator then goes to)."""
        if self.calc()["mode"] == "gone":
            self.set("epsilon")                            # plugged in for this update
        p = subprocess.Popen([self.repo + "/update", "--no-pull", *args], env=self.env, stdin=subprocess.PIPE,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        p.stdin.write(stdin)
        p.stdin.close()
        out, person = "", list(person)
        for line in p.stdout:
            out += line
            if person and person[0][0] in line:
                mode = person.pop(0)[1]
                threading.Timer(0.2, self.set, (mode,)).start()
        p.wait(60)
        return p.returncode, out

    def installed(self):
        try:
            return open(self.d + "/npx").read().count("install-nwa")
        except OSError:
            return 0


fails = 0


def check(ok, what, *got):
    global fails
    fails += not ok
    print(("ok    " if ok else "FAIL  ") + what, *(got if not ok else ()))


def main():
    x = Bench("new", "new")
    code, out = x.run()
    check(code == 0 and "On the calculator" not in out, "new bootloader: nothing to press", out)
    check(x.calc()["epsilon"] == "new" and x.installed() == 1, "Epsilon and the apps installed")
    check(open(x.d + "/storage", "rb").read() == STORAGE and "are back" in out, "graphs, lists and scripts kept", out)
    code, out = x.run()
    check(code == 0 and out.count("up to date") >= 3 and x.installed() == 1, "a second time: nothing to do", out)
    open(x.repo + "/photos-app/output/app.nwa", "a").write("changed")
    n = len([l for l in x.calc()["log"] if "epsilon-userland" in l])
    code, out = x.run()
    check(x.installed() == 2 and len([l for l in x.calc()["log"] if "epsilon-userland" in l]) == n, "only the apps when only they changed", out)
    code, out = x.run("--force", "--check")
    check("needs installing" in out and x.installed() == 2, "--check changes nothing", out)
    s = json.load(open(x.repo + "/.calculator.json"))
    s["epsilon"] = "older"
    json.dump(s, open(x.repo + "/.calculator.json", "w"))
    code, out = x.run()
    check(code == 0 and x.installed() == 2 and "On the calculator" not in out, "a new Epsilon leaves the apps alone", out)

    x = Bench("old", "old")
    code, out = x.run(person=[("choose DFU", "dfu"), ("Wait for the home screen", "epsilon")])
    check(code == 0 and x.calc()["epsilon"] == "new" and x.installed() == 1, "old bootloader: says what to press", out)
    check(open(x.d + "/storage", "rb").read() == STORAGE, "and keeps the data")

    x = Bench("old", "new")
    code, out = x.run(person=[("choose DFU", "dfu"), ("Wait for the home screen", "epsilon")])
    check(code == 0 and "Settings >" not in out and x.installed() == 1, "new Epsilon, old bootloader: only the menu", out)

    x = Bench("new", "new")
    c = x.calc(); c["fail"] = 1; json.dump(c, open(x.d + "/calc.json", "w"))
    code, out = x.run()
    check(code != 0 and "try again" in out and x.installed() == 0, "a failed install stops", out)
    code, out = x.run()
    check(code == 0 and x.installed() == 1, "and works the second time", out)

    x = Bench("new", "new")
    open(x.d + "/storage", "wb").write(bytes(0xA800))
    code, out = x.run(stdin="no\n")
    check(code != 0 and "nothing was changed" in out and x.calc()["mode"] == "epsilon", "asks before losing data", out)
    code, out = x.run(stdin="yes\n")
    check(code == 0 and x.installed() == 1, "and goes on after a yes", out)

    x = Bench("old", "old")
    code, out = x.run("--bootloader", stdin="yes\n", person=[("until the LED", "recovery"), ("When the menu shows", "epsilon"),
                                                            ("choose DFU", "dfu")])
    c = x.calc()
    check(code == 0 and c["bootloader"] == c["epsilon"] == "new" and "power cut" in out, "bootloader, the first time", out)
    s = json.load(open(x.repo + "/.calculator.json"))
    code, out = x.run("--bootloader", stdin="yes\n", person=[("When the menu shows", "epsilon")])
    check(code == 0 and "Hold 6" not in out and "power cut" not in out, "and later without holding 6", out)
    code, out = x.run("--bootloader", stdin="no\n")
    check(code != 0 and "left as it is" in out, "not without a yes", out)
    d = open(x.repo + "/flash/epsilon/epsilon-userland-B.dfu", "r+b"); d.seek(5000); d.write(b"XX"); d.close()
    code, out = x.run()
    check(code != 0 and "damaged" in out, "a damaged file is refused", out)
    print("ALL PASS" if not fails else f"{fails} FAILURES")
    sys.exit(1 if fails else 0)


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""Bring the calculator up to date: plug it in and run `./update`.

Gets the newest version from GitHub, installs Epsilon in slot B if it changed,
and the apps if they did. With the bootloader from flash/librecalc-1.0 of
December 2026 or later nothing has to be pressed on the calculator; with an
older one it says what to press and waits. Graphs, lists and scripts are kept.

    ./update                what is needed
    ./update --check        only say what is needed
    ./update --force        everything again
    ./update --bootloader   the bootloader too (rarely needed; see below)

What was installed last is remembered in .calculator.json, next to this
repository's README. Needs Linux, dfu-util, Node.js and arm-none-eabi-gcc.
"""
import argparse
import glob
import hashlib
import json
import os
import struct
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EPSILON = "flash/epsilon/epsilon-userland-B.dfu"
APPS = ("photos-app", "xkcd-app", "numworks-app")
STATE = os.path.join(ROOT, ".calculator.json")
SYSFS = os.environ.get("UPDATE_SYSFS", "/sys/bus/usb/devices")
DFU_UTIL = os.environ.get("UPDATE_DFU_UTIL", "dfu-util")
SPEED = float(os.environ.get("UPDATE_TEST_SPEED", "1"))      # tests only

# Ion::Reset::k_requestAddress in Epsilon, request.rs in the bootloader
REQUEST_ADDRESS, REQUEST_MAGIC = 0x24036FE0, 0x4E305551
REQUEST_DFU, REQUEST_RECOVERY = 1, 2
USERLAND_B = 0x90420000
STORAGE_MAGIC = 0xEE0BDDBA


class Stop(Exception):
    """Something the person has to know; not a bug."""


def say(text):
    print(text, flush=True)


def run(*command, **options):
    return subprocess.run(command, cwd=ROOT, **options)


def sha(*paths):
    h = hashlib.sha256()
    for p in paths:
        with open(os.path.join(ROOT, p), "rb") as f:
            h.update(f.read())
    return h.hexdigest()


# ---- the calculator on USB ----

def read(path):
    try:
        with open(path, errors="replace") as f:
            return f.read().strip()
    except OSError:
        return ""


def mode():
    """'epsilon', 'dfu' (LibreCalc's, for slot B), 'recovery' (for the
    bootloader), 'rom', 'librecalc' or None when it isn't there."""
    for d in glob.glob(SYSFS + "/*"):
        if read(d + "/idVendor") != "0483":
            continue
        if read(d + "/idProduct") == "df11":
            return "rom"
        if read(d + "/idProduct") != "a291":
            continue
        if "NumWorks" in read(d + "/product"):
            return "epsilon"
        interface = " ".join(read(i) for i in glob.glob(d + "/*:*/interface"))
        if not interface:
            return None                       # still being set up
        return "recovery" if "0x08000000" in interface else "dfu" if "0x90000000" in interface else "librecalc"
    return None


def wait_for(wanted, seconds):
    end = time.monotonic() + seconds * SPEED
    while time.monotonic() < end:
        if mode() == wanted:
            time.sleep(0.7 * SPEED)           # permissions are set a moment later
            if mode() == wanted:
                return True
        time.sleep(0.2 * SPEED)
    return False


def ask_for(wanted, steps, minutes=10):
    """Say what to press, and go on by itself once it is done."""
    if mode() == wanted:
        return
    say("\nOn the calculator:")
    for i, s in enumerate(steps, 1):
        say(f"  {i}. {s}")
    say("I'll go on by myself when it's ready (Ctrl+C stops).")
    if not wait_for(wanted, minutes * 60):
        raise Stop("the calculator didn't show up. Is the cable a data cable, plugged straight into the computer?")


def dfu(*arguments, quiet=True):
    r = run(DFU_UTIL, "-d", "0483:a291", *arguments, text=True, stdout=subprocess.PIPE if quiet else None,
            stderr=subprocess.STDOUT if quiet else None)
    return r.returncode, r.stdout or ""


def upload(address, size, alt, leave=False):
    """Read from the calculator, or None. Epsilon leaves the start of its own
    slot out of the areas it lists, so dfu-util needs `force` to read it."""
    with tempfile.TemporaryDirectory() as d:
        path = d + "/data"
        dfu("-a", str(alt), "-s", f"{address:#x}:{'leave:' if leave else ''}force:{size}", "-U", path)
        data = open(path, "rb").read() if os.path.exists(path) else b""
    return data if len(data) == size else None


def download(address, data, alt, leave=False):
    with tempfile.TemporaryDirectory() as d:
        path = d + "/data"
        open(path, "wb").write(data)
        return dfu("-a", str(alt), "-s", f"{address:#x}" + (":leave" if leave else ""), "-D", path)


# ---- the firmware's header: where it keeps things ----

def header(data):
    if data is None or len(data) < 48 or data[:4] != b"\xfe\xed\xc0\xde":
        return None
    names = ("storage", "storage_size", "apps_flash", "apps_flash_end", "apps_ram", "apps_ram_end")
    return dict(zip(names, struct.unpack_from("<6I", data, 12)))


def dfuse_elements(path):
    d = open(os.path.join(ROOT, path), "rb").read()
    if d[:5] != b"DfuSe" or d[10] != 1:
        raise Stop(f"{path} is not a firmware file")
    at = 11 + 274
    for _ in range(struct.unpack_from("<I", d, 11 + 270)[0]):
        address, size = struct.unpack_from("<II", d, at)
        yield address, d[at + 8:at + 8 + size]
        at += 8 + size


def new_header():
    for address, data in dfuse_elements(EPSILON):
        if address == USERLAND_B:
            return header(data)
    raise Stop(f"{EPSILON} has no Epsilon for slot B")


def takes_requests(h):
    """Epsilon builds with fixed app addresses also understand requests."""
    return h is not None and h["apps_flash"] == 0x90680000


def send_request(request):
    words = struct.pack("<4I", REQUEST_MAGIC, request, request ^ 0xFFFFFFFF, REQUEST_MAGIC ^ 0xFFFFFFFF)
    download(REQUEST_ADDRESS, words, 1, leave=True)


# ---- graphs, lists and scripts ----

# The size in the header is what fits between two markers of 4 bytes.

def read_storage(h):
    return upload(h["storage"], h["storage_size"] + 8, 1)


def valid_storage(data):
    return (data is not None and len(data) > 8 and struct.unpack_from("<I", data)[0] == STORAGE_MAGIC
            and struct.unpack_from("<I", data, len(data) - 4)[0] == STORAGE_MAGIC)


def save_storage(h):
    data = read_storage(h) if h else None
    if not valid_storage(data):
        say("Your graphs, lists and scripts could not be read, so the restart would clear them.")
        if input("Type yes to go on anyway: ").strip().lower() != "yes":
            raise Stop("nothing was changed.")
        return None
    # Kept until it is back on the calculator, in case something goes wrong.
    with open(os.path.join(ROOT, ".calculator-storage.bin"), "wb") as f:
        f.write(data)
    return data


def restore_storage(data, h, more):
    """`more`: something else follows over USB. Closing the connection makes
    the calculator go back to its home screen, and off USB until replugged."""
    if data is None:
        return
    if len(data) == h["storage_size"] + 8 and valid_storage(read_storage(h)):
        download(h["storage"], data, 1)
        if read_storage(h) == data:
            if not more:
                upload(h["apps_flash"], 64, 0, leave=True)
            os.remove(os.path.join(ROOT, ".calculator-storage.bin"))
            say("Graphs, lists and scripts are back.")
            return
    say("Graphs, lists and scripts could not be put back; they are in .calculator-storage.bin.")


# ---- steps ----

def checksums(folder, name):
    for line in open(os.path.join(ROOT, folder, "SHA256SUMS")):
        digest, file = line.split()
        if file == name:
            if sha(folder + "/" + name) != digest:
                raise Stop(f"{folder}/{name} is damaged. Run `git checkout {folder}` and try again.")
            return
    raise Stop(f"{folder}/{name} has no checksum")


def update_repository(branch):
    r = run("git", "fetch", "-q", "origin", branch, text=True, capture_output=True)
    if r.returncode:
        say("Could not reach GitHub; going on with the version that is here.")
        return
    before = sha("tools/update.py")
    r = run("git", "merge", "-q", "--ff-only", "FETCH_HEAD", text=True, capture_output=True)
    if r.returncode:
        raise Stop("git could not update this folder:\n" + (r.stderr or r.stdout).strip())
    if sha("tools/update.py") != before:                    # go on with the new one
        os.execv(sys.executable, [sys.executable, os.path.abspath(__file__), "--no-pull", *sys.argv[1:]])


def build_apps(two_wire):
    for app in APPS:
        r = run("make", "-C", app, f"SINGLE_WIRE={0 if two_wire else 1}", "build", text=True,
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if r.returncode:
            raise Stop(f"building {app} failed:\n" + r.stdout[-1500:])


def flash_epsilon(state, more):
    checksums("flash/epsilon", os.path.basename(EPSILON))
    new = new_header()
    storage = None
    steps = ["Settings > Power options > Restart (or Update mode, if it's there)",
             "In the menu that opens, choose DFU and press OK"]
    if mode() == "epsilon":
        old = header(upload(USERLAND_B, 64, 0))
        storage = save_storage(old)
        if takes_requests(old):
            say("Restarting the calculator for the update...")
            send_request(REQUEST_DFU)
            # An older bootloader stops at its menu.
            if not wait_for("dfu", 10):
                steps = ["In the LibreCalc menu, choose DFU and press OK"]
    ask_for("dfu", steps)
    say("Installing Epsilon (under a minute; leave it plugged in)...")
    state.pop("epsilon", None)                              # until it is whole
    save_state(state)
    code, out = dfu("-a", "0", "-s", ":leave", "-D", EPSILON)
    if "Done parsing DfuSe file" not in out:                # printed after the last part
        raise Stop("installing Epsilon failed. The calculator is still in DFU mode, so just try again.\n" + out[-600:])
    state["epsilon"], state["layout"] = sha(EPSILON), new
    if state.get("apps_layout") != [new["apps_flash"], new["apps_ram"]]:
        state.pop("apps", None)
    save_state(state)
    wait_for("epsilon", 25)
    ask_for("epsilon", ["Press Back, if it still says DFU mode", "Choose Boot slot B and press OK",
                        "Wait for the home screen"])
    time.sleep(2 * SPEED)
    restore_storage(storage, new, more)


def install_apps(state, digest):
    ask_for("epsilon", ["Turn it on, and unplug the USB cable and plug it in again", "If the LibreCalc menu shows, choose Boot slot B"])
    installed = header(upload(USERLAND_B, 64, 0))
    say("Installing the apps...")
    r = run("npx", "--yes", "--", "nwlink@1.0.0", "install-nwa", *(f"{a}/output/app.nwa" for a in reversed(APPS)),
            text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if r.returncode:
        raise Stop("installing the apps failed:\n" + r.stdout[-600:])
    state["apps"] = digest
    if not installed and state.get("epsilon") == sha(EPSILON):
        installed = new_header()
    if installed:
        state["apps_layout"] = [installed["apps_flash"], installed["apps_ram"]]
    save_state(state)


def flash_bootloader(state, name, more):
    checksums("flash/librecalc-1.0", name)
    say("\nThe bootloader starts the calculator. If the power fails while it is being replaced, the\n"
        "calculator won't start again without opening it. Charge it for 30 minutes first.")
    if input("Type yes to go on: ").strip().lower() != "yes":
        raise Stop("the bootloader was left as it is.")
    storage = installed = None
    if mode() == "epsilon":
        installed = header(upload(USERLAND_B, 64, 0))
        storage = save_storage(installed)
        if state.get("bootloader") and takes_requests(installed):
            send_request(REQUEST_RECOVERY)
            wait_for("recovery", 20)
    ask_for("recovery", ["Settings > Power options > Restart, and confirm",
                         "Hold 6 straight away, until the LED turns blue. The screen stays black."])
    old = "bootloader" not in state
    say("Replacing the bootloader. DON'T unplug anything...")
    code, out = dfu("-a", "0", "-s", ":leave", "-D", f"flash/librecalc-1.0/{name}")
    if "Done parsing DfuSe file" not in out:
        raise Stop("replacing the bootloader failed. DON'T switch the calculator off or unplug its battery;\n"
                   "run the same command again.\n" + out[-600:])
    state["bootloader"] = sha(f"flash/librecalc-1.0/{name}")
    save_state(state)
    say("The bootloader is replaced.")
    if old:
        say("This once, the calculator needs its power cut: unplug USB, its battery and the Stamp's BAT lead\n"
            "for 10 seconds (or press the reset button). Later updates restart by themselves.")
    ask_for("epsilon", ["When the menu shows, choose Boot slot B"])
    time.sleep(2 * SPEED)
    restore_storage(storage, installed, more)


def load_state():
    try:
        return json.load(open(STATE))
    except (OSError, ValueError):
        return {}


def save_state(state):
    with open(STATE + ".new", "w") as f:
        json.dump(state, f, indent=1)
    os.replace(STATE + ".new", STATE)


def main():
    p = argparse.ArgumentParser(prog="update", description=__doc__.split("\n\n")[0])
    p.add_argument("--check", action="store_true", help="only say what is needed")
    p.add_argument("--force", action="store_true", help="install everything again")
    p.add_argument("--apps", action="store_true", help="install the apps again")
    p.add_argument("--bootloader", action="store_true", help="replace the bootloader as well")
    p.add_argument("--two-wire", action="store_true", help="for the two-wire link to the Stamp")
    p.add_argument("--no-pull", action="store_true", help="use the version that is here")
    p.add_argument("--branch", default="claude/nice-tesla-4q9eqt", help=argparse.SUPPRESS)
    a = p.parse_args()

    if not a.no_pull:
        update_repository(a.branch)
    state = load_state()
    if a.force:
        for k in ("epsilon", "apps"):
            state.pop(k, None)
    say("Building the apps...")
    build_apps(a.two_wire)
    digest = sha(*(f"{x}/output/app.nwa" for x in APPS))
    need_epsilon = state.get("epsilon") != sha(EPSILON)
    new = new_header()
    moved = state.get("apps_layout") != [new["apps_flash"], new["apps_ram"]]
    need_apps = a.apps or state.get("apps") != digest or moved
    say("Epsilon: " + ("needs installing" if need_epsilon else "up to date"))
    say("Apps:    " + ("need installing" if need_apps else "up to date"))
    if a.check:
        return
    if a.bootloader:
        flash_bootloader(state, "librecalc-bootloader.dfu" if a.two_wire else "librecalc-bootloader-1wire.dfu",
                         need_epsilon or need_apps)
    if need_epsilon:
        flash_epsilon(state, need_apps)
    if need_apps:
        install_apps(state, digest)
    say("\nThe calculator is up to date. (The Stamp updates over Wi-Fi: Claude app > Stamp firmware.)")


if __name__ == "__main__":
    try:
        main()
    except Stop as e:
        sys.exit(f"\nStopped: {e}")
    except KeyboardInterrupt:
        sys.exit("\nStopped. Run ./update again to go on; if it was installing, leave the calculator in DFU mode.")
    except FileNotFoundError as e:
        sys.exit(f"\nStopped: {e.filename} is missing. It is needed for updates.")

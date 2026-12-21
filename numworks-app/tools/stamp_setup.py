#!/usr/bin/env python3
"""stamp-setup.txt -> src/stamp_setup.h, for the Claude app (see setup.c).

Run by make. The format is described in stamp-setup.txt.example. Writes the
header only when it changes, and removes it when there is no setup file.
"""
import os
import re
import ssl
import sys

PEM = re.compile(r"^-----BEGIN CERTIFICATE-----.*?^-----END CERTIFICATE-----", re.S | re.M)


def fail(msg):
    sys.exit("stamp-setup.txt: " + msg)


def certs_in(data, name):
    """The DER certificates of a PEM or DER file."""
    text = data.decode("latin-1")
    if "-----BEGIN" in text:
        found = [ssl.PEM_cert_to_DER_cert(m) for m in PEM.findall(text)]
        if not found:
            fail(f"no certificate in {name}" + (" (it holds a private key!)" if "PRIVATE KEY" in text else ""))
        return found
    if data[:1] != b"\x30":
        fail(f"{name} is not a PEM or DER certificate")
    return [data]


def parse(path):
    text = open(path, encoding="utf-8-sig").read()
    nets, key = [], None
    ders = [ssl.PEM_cert_to_DER_cert(m) for m in PEM.findall(text)]
    for number, line in enumerate(PEM.sub(lambda m: "\n" * m[0].count("\n"), text).splitlines(), 1):
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        word, colon, value = line.partition(":")
        word = word.strip().lower()
        value = value[1:] if value.startswith(" ") else value     # spaces count in passwords
        if not colon or word not in ("wifi", "password", "api key", "certificate"):
            fail(f"line {number} is not 'wifi:', 'password:', 'api key:' or 'certificate:'")
        if word == "wifi":
            value = value.strip()
            if not 1 <= len(value.encode()) <= 32:
                fail(f"line {number}: a network name has 1 to 32 bytes")
            nets.append([value, ""])
        elif word == "password":
            if not nets:
                fail(f"line {number}: 'password:' comes after its 'wifi:' line")
            if value and not 8 <= len(value.encode()) <= 63:
                fail(f"line {number}: a Wi-Fi password has 8 to 63 characters (none for an open network)")
            nets[-1][1] = value
        elif word == "api key":
            key = value.strip()
        else:
            f = os.path.join(os.path.dirname(os.path.abspath(path)), os.path.expanduser(value.strip()))
            try:
                ders += certs_in(open(f, "rb").read(), value.strip())
            except OSError as e:
                fail(f"line {number}: {e.strerror}: {f}")
    ders = list(dict.fromkeys(ders))
    if any(d[:1] != b"\x30" for d in ders):
        fail("a pasted certificate is empty or damaged")
    if len(nets) > 4:
        fail("the Stamp keeps 4 networks at most")
    if len(ders) > 8 or sum(map(len, ders)) > 9000 or any(len(d) > 3000 for d in ders):
        fail("the Stamp keeps 8 certificates at most, 9000 bytes together (3000 each)")
    return nets, key, ders


def c_str(s):
    return '"' + "".join(chr(b) if 32 <= b < 127 and b not in b'"\\?' else f"\\{b:03o}" for b in s.encode()) + '"'


def header(nets, key, ders):
    out = ["/* Made from stamp-setup.txt by tools/stamp_setup.py. Private: do not commit. */", "#define HAVE_STAMP_SETUP 1"]
    if key:
        out.append(f"#define SETUP_API_KEY {c_str(key)}")
    out.append(f"#define SETUP_NETWORKS {len(nets)}")
    out.append("static const setup_network k_networks[] = {" +
               ", ".join(f"{{ {c_str(s)}, {c_str(p)} }}" for s, p in nets or [("", "")]) + "};")
    out.append(f"#define SETUP_CERTS {len(ders)}")
    for i, d in enumerate(ders):
        out.append(f"static const unsigned char k_der{i}[] = {{" + ",".join(map(str, d)) + "};")
    out.append("static const setup_cert k_certs[] = {" +
               (", ".join(f"{{ k_der{i}, sizeof(k_der{i}) }}" for i in range(len(ders))) or "{ 0, 0 }") + "};")
    return "\n".join(out) + "\n"


def main():
    src, dst = sys.argv[1:3]
    if not os.path.exists(src):
        if os.path.exists(dst):
            os.remove(dst)
        return
    nets, key, ders = parse(src)
    new = header(nets, key, ders)
    if not os.path.exists(dst) or open(dst).read() != new:
        open(dst, "w").write(new)
    print(f"SETUP   {len(nets)} network(s), {len(ders)} certificate(s){', API key' if key else ''}")


if __name__ == "__main__":
    main()

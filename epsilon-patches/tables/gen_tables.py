#!/usr/bin/env python3
"""physics/*.txt and maths/*.txt -> data.cpp for the Physics and Maths apps
(and, with --tests, the examples in them for tables_test.cpp). The format is in
FORMAT.md; a file's folder says which app it is for.

    gen_tables.py data.cpp [--tests tests.inc] [file.txt ...]
"""
import glob
import math
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
SMALL = set("⁰¹²³⁴⁵⁶⁷⁸⁹⁻")
FONT = set("²³¹⁰⁴⁵⁶⁷⁸⁹⁻°±·×÷ΓΔΣΩΦαβγδεζηθλμπρστφχω→≈≠≤≥√∞∑∫")
LIBRARIES = {"physics": "A-level physics", "maths": "Maths"}
FUNCTIONS = "sqrt sin cos tan asin acos atan ln log exp abs floor sum par mean halfrange count max min".split()
FUNCTIONS += "sinh cosh tanh asinh acosh atanh fact Φ invΦ ceil atan2 nCr binpdf bincdf poipdf poicdf".split()
FUNCTIONS += "tcdf invt chicdf invchi fcdf invf mod gcd powmod if".split()
CONSTANTS = "π c h e me mp mn ε0 μ0 G NA R k σ u g W mα I0".split()
errors = []


def width(text):
    return sum(0.6 if c in SMALL else 1 for c in text)


def c_str(s):
    return "nullptr" if s is None else '"' + s.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n") + '"'


class Units:
    """Groups of units: those of units.txt for every file, and each file's own."""
    def __init__(self):
        self.groups, self.names, self.files = [], {}, []

    def define(self, line, where):
        name, _, rest = line.partition(":")
        units = []
        for u in rest.split(","):
            label, _, factor = u.strip().rpartition("=")
            factor, _, offset = factor.partition("+")
            units.append((label.strip(), float(factor), float(offset or 0)))
        name, file = name.strip(), where.partition(":")[0]
        if (file, name) in self.names:
            errors.append(f"{where}: unit group '{name}' is defined twice")
            return
        for i, g in enumerate(self.groups):
            if g == (name, units):           # the same in another file
                self.names[file, name] = i
                self.files[i].add(file)
                return
        self.names[file, name] = len(self.groups)
        self.groups.append((name, units))
        self.files.append({file})

    def find(self, text, where):
        group, colon, unit = text.rpartition(":")
        for file in (where.partition(":")[0], "units.txt"):
            for i, (name, units) in enumerate(self.groups):
                if file not in self.files[i] or colon and name != group:
                    continue
                for j, u in enumerate(units):
                    if u[0] == unit:
                        return i, j
        errors.append(f"{where}: unknown unit '{text}'")
        return 0, 0


def number(text):
    """A value in an example: 0.35, 2/3, 5√3/2, 2π/3, sqrt(2)+1, e^2, ln(3)."""
    s = re.sub(r"√(\d+)", r"sqrt(\1)", text).replace("π", "pi").replace("^", "**")
    s = re.sub(r"(\d|\))(?=pi|sqrt)", r"\1*", s)
    if not re.fullmatch(r"(?:[\d.+\-*/() ]|e-?\d+|sqrt|pi|exp|ln|e)+", s):
        raise ValueError(text)
    return float(eval(s, {"__builtins__": {}}, {"sqrt": math.sqrt, "pi": math.pi, "e": math.e, "exp": math.exp, "ln": math.log}))


def parse(files):
    units, topics, topic, table = Units(), [], None, None
    for path in files:
        decimals = False
        library = os.path.basename(os.path.dirname(os.path.abspath(path)))
        maths = library == "maths"
        if library not in LIBRARIES and os.path.basename(path) != "units.txt":
            sys.exit(f"{path}: put it in a folder called physics or maths")
        for number, raw in enumerate(open(path, encoding="utf-8"), 1):
            where = f"{os.path.basename(path)}:{number}"
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            if line == "decimals":
                decimals = True
            elif line.startswith("unit "):
                units.define(line[5:], where)
            elif line.startswith("["):
                name = line.strip("[]").strip()
                topic = next((t for t in topics if t["name"] == name and t["library"] == library), None)
                if topic is None:
                    topic = {"name": name, "tables": [], "where": where, "library": library}
                    topics.append(topic)
                if width(name) > 26:
                    errors.append(f"{where}: topic name longer than 26 characters")
            elif line.startswith("{"):
                table = {"name": line.strip("{}").strip(), "q": [], "eq": [], "tests": [], "keys": [],
                         "problem": None, "where": where, "topic": topic["name"], "free": set(), "link": None, "library": library}
                if width(table["name"]) > 26:
                    errors.append(f"{where}: table name longer than 26 characters: {table['name']}")
                topic["tables"].append(table)
            elif line.startswith("="):
                table["eq"].append((line[1:].strip(), where))
            elif line.startswith(">"):
                table["tests"].append((line[1:].strip(), where))
            elif line.startswith("@"):
                table["link"], _, about = (x.strip() for x in line[1:].partition(";"))
                table["problem"] = about or None
                if width(about) > 28:
                    errors.append(f"{where}: description longer than 28 characters")
            elif line.startswith("~"):
                table["keys"].append(line[1:].strip())
            elif line.startswith("!"):
                table["problem"] = line[1:].strip()
                if width(table["problem"]) > 28:
                    errors.append(f"{where}: problem text longer than 28 characters")
            else:
                body, _, hint = line.partition(";")
                symbol, colon, rest = body.partition(" : ")
                parts = [p.strip() for p in rest.split(",")]
                if not colon or len(parts) < 2:
                    errors.append(f"{where}: can't read '{line}'")
                    continue
                q = {"symbol": symbol.strip(), "name": parts[0], "unit": units.find(parts[1], where),
                     "initial": None, "signed": maths, "optional": False, "whole": False, "decimal": decimals, "hint": hint.strip() or None}
                for p in parts[2:]:
                    if p == "±":
                        q["signed"] = True
                    elif p == "+" and maths:
                        q["signed"] = False
                    elif p == "#":
                        q["whole"] = True
                    elif p == "?":
                        q["optional"] = True
                    elif p == "*":
                        table["free"].add(q["symbol"])
                    else:
                        q["initial"] = p
                if width(q["symbol"] + " " + q["name"]) > 13:
                    errors.append(f"{where}: '{q['symbol']} {q['name']}' is wider than 13 characters")
                if q["hint"] and width(q["hint"]) > 28:
                    errors.append(f"{where}: hint longer than 28 characters: {q['hint']}")
                if not re.fullmatch(r"[^\W\d_][^\W_]*'?", q["symbol"]):
                    errors.append(f"{where}: '{q['symbol']}' is not a letter then letters or digits")
                if any(o["symbol"] == q["symbol"] for o in table["q"]):
                    errors.append(f"{where}: '{q['symbol']}' is there twice")
                for c in line:
                    if ord(c) > 126 and c not in FONT:
                        errors.append(f"{where}: the calculator has no character '{c}'")
                table["q"].append(q)
    return units, topics


def check(units, topics):
    seen = {}
    for name, us in units.groups:
        for u in us:
            if width(u[0]) > 7.2:
                errors.append(f"unit '{u[0]}' is wider than 7 characters")
    for t in topics:
        for b in t["tables"]:
            w, symbols = b["where"], [q["symbol"] for q in b["q"]]
            constants = ["π"] if b["library"] == "maths" else CONSTANTS
            if (b["library"], b["name"]) in seen:
                errors.append(f"{w}: a table called '{b['name']}' is also at {seen[b['library'], b['name']]}")
            seen[b["library"], b["name"]] = w
            if b["link"]:
                if b["q"] or b["eq"]:
                    errors.append(f"{w}: a link has no quantities or equations")
                continue
            if not 2 <= len(b["q"]) <= 14:
                errors.append(f"{w}: {len(b['q'])} quantities (2 to 14)")
            if not 1 <= len(b["eq"]) <= 24:
                errors.append(f"{w}: {len(b['eq'])} equations (1 to 24)")
            if not b["tests"]:
                errors.append(f"{w}: no example ('> given => expected')")
            used = set()
            for eq, at in b["eq"]:
                if eq.count("=") != 1:
                    errors.append(f"{at}: an equation has one '='")
                for word in re.findall(r"[^\W\d_][^\W_]*'?", re.sub(r"\d(\.\d+)?e-?\d+", "0", eq)):
                    if word in symbols:
                        used.add(word)
                    elif word not in FUNCTIONS and word not in constants:
                        errors.append(f"{at}: what is '{word}'?")
            for s in symbols:
                if s not in used:
                    errors.append(f"{w}: '{s}' is in no equation")


def tests_of(units, topics):
    out, index = [], 0
    for t in topics:
        for b in t["tables"]:
            symbols = [q["symbol"] for q in b["q"]]

            def values(text, at):
                vs = []
                for item in text.split():
                    s, _, v = item.partition("=")
                    if s not in symbols:
                        errors.append(f"{at}: '{s}' is not in the table")
                        continue
                    i = symbols.index(s)
                    g, u = b["q"][i]["unit"]
                    m = re.fullmatch(r"(-?[\d.]+(?:e-?\d+)?)(.*)", v)
                    unit = next((j for j, x in enumerate(units.groups[g][1]) if m and m[2] and x[0] == m[2]), None)
                    try:
                        value = float(m[1]) if unit is not None else number(v)
                    except (ValueError, SyntaxError, NameError, ZeroDivisionError):
                        errors.append(f"{at}: can't read '{item}'" +
                                      (f", or unit '{m[2]}' does not go with {s}" if m and m[2] else ""))
                        continue
                    _, factor, offset = units.groups[g][1][u if unit is None else unit]
                    vs.append(f"{{{i}, {(value + offset) * factor!r}}}")
                return vs
            for text, at in b["tests"]:
                given, arrow, expected = text.partition("=>")
                none = expected.strip() == "none"
                g, x = values(given, at), [] if none else values(expected, at)
                if not arrow or not x and not none:
                    errors.append(f"{at}: '> given => expected'")
                out.append(f'{{{index}, "{at}", {len(g)}, {{{", ".join(g)}}}, {len(x)}, {{{", ".join(x)}}}}},')
            index += 1
    return out


class Texts:
    """Texts one after the other in a single array; 0 is no text."""

    def __init__(self):
        self.where, self.size = {}, 1

    def at(self, text):
        if text is None:
            return 0
        if text not in self.where:
            self.where[text] = self.size
            self.size += len(text.encode()) + 1
        return self.where[text]

    def array(self, name):
        return f'const char {name}[] =\n    "\\0"\n' + "\n".join(f'    {c_str(t)} "\\0"' for t in self.where) + ";\n"


def main():
    args = sys.argv[1:]
    tests = None
    if "--tests" in args:
        i = args.index("--tests")
        tests = args[i + 1]
        del args[i:i + 2]
    files = args[1:] or [f for k in LIBRARIES for f in sorted(glob.glob(os.path.join(HERE, k, "*.txt")))]
    base = os.path.join(HERE, "units.txt")
    if base not in map(os.path.abspath, files):
        files.insert(0, base)
    units, topics = parse(files)
    check(units, topics)
    topics = [t for t in topics if t["tables"]]
    test_lines = tests_of(units, topics)
    if errors:
        sys.exit("\n".join(errors[:60]))
    o = ["// Made from epsilon-patches/tables by gen_tables.py; edit the files there.", '#include "engine.h"', "",
         "namespace Tables {", ""]
    for i, (name, us) in enumerate(units.groups):
        o.append(f"static constexpr Unit k_unit{i}[] = {{" +
                 ", ".join(f"{{{c_str(n)}, {f!r}, {x!r}}}" for n, f, x in us) + "};")
    o.append("const UnitGroup k_unitGroups[] = {" +
             ", ".join(f"{{k_unit{i}, {len(us)}}}" for i, (_, us) in enumerate(units.groups)) + "};\n")
    # The texts of the quantities, each once.
    words, hints, initials = Texts(), Texts(), [None]
    n = 0
    for ti, t in enumerate(topics):
        rows = []
        for b in t["tables"]:
            if b["link"]:
                rows.append(f"    {{{c_str(b['name'])}, {c_str(' '.join(b['keys']) or None)}, nullptr, "
                            f"{c_str(b['link'])}, {c_str(b['problem'])}, 0}},")
                n += 1
                continue
            o.append(f"static constexpr Quantity k_q{n}[] = {{")
            for q in b["q"]:
                flags = q["signed"] + 2 * q["optional"] + 4 * q["whole"] + 8 * q["decimal"]
                if q["initial"] not in initials:
                    initials.append(q["initial"])
                o.append(f"    {{{words.at(q['symbol'])}, {words.at(q['name'])}, {hints.at(q['hint'])}, "
                         f"{initials.index(q['initial'])}, {q['unit'][0]}, {q['unit'][1]}, {flags}}},")
            o.append("};")
            rows.append(f"    {{{c_str(b['name'])}, {c_str(' '.join(b['keys']) or None)}, k_q{n},\n     "
                        f"{c_str(chr(10).join(e for e, _ in b['eq']))},\n     {c_str(b['problem'])}, {len(b['q'])}}},")
            n += 1
        o += [f"static constexpr Table k_tables{ti}[] = {{", *rows, "};\n"]
    for library, title in LIBRARIES.items():
        mine = [f"    {{{c_str(t['name'])}, k_tables{ti}, {len(t['tables'])}}}," for ti, t in enumerate(topics)
                if t["library"] == library]
        if mine:
            o += [f"static constexpr Topic k_{library}Topics[] = {{", *mine, "};"]
        o.append(f"const Library k_{library} = {{{c_str(title)}, {f'k_{library}Topics' if mine else 'nullptr'}, "
                 f"{len(mine)}, {'true' if library == 'maths' else 'false'}}};\n")
    # What is allowed in an exam: the hypothesis tests alone.
    allowed = [row for t in topics for b in t["tables"] if b["link"] and b["link"].startswith("test ")
               for row in [f"    {{{c_str(b['name'])}, {c_str(' '.join(b['keys']) or None)}, nullptr, "
                           f"{c_str(b['link'])}, {c_str(b['problem'])}, 0}},"]]
    if allowed:
        o += ["static constexpr Table k_examTables[] = {", *allowed, "};",
              f'static constexpr Topic k_examTopics[] = {{{{"Hypothesis tests", k_examTables, {len(allowed)}}}}};']
    o.append(f'const Library k_mathsExam = {{"Maths (exam mode)", {"k_examTopics" if allowed else "nullptr"}, '
             f'{int(bool(allowed))}, false}};')
    if words.size > 65535 or len(initials) > 255:
        sys.exit("too many different texts for Quantity in engine.h")
    o += [words.array("k_words"), hints.array("k_hints"),
          "const char* const k_initials[] = {" + ", ".join(map(c_str, initials)) + "};"]
    o += ["", "}  // namespace Tables", ""]
    open(args[0], "w").write("\n".join(o))
    if tests:
        free = []
        for t in topics:
            for b in t["tables"]:
                free.append(str(sum(1 << i for i, q in enumerate(b["q"]) if q["symbol"] in b["free"])))
        open(tests, "w").write("static const Example k_examples[] = {\n" + "\n".join(test_lines) + "\n};\n" +
                               "static const unsigned k_free[] = {" + ", ".join(free) + "};\n")
    print(f"{len(topics)} topics, {n} tables, {len(test_lines)} examples")


if __name__ == "__main__":
    main()

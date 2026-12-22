#!/usr/bin/env python3
"""The parity list: everything Carryover shows, stores or announces, and where we stand on each (parity/carryover.tsv).

    python3 tools/parity.py check            fail if Carryover (at our pin) has an entry the list has not marked, or the list has one Carryover dropped
    python3 tools/parity.py update           add new entries as "new" and drop gone ones, keeping every mark and note
    python3 tools/parity.py show <status>    print the entries with that status

Three kinds of entry, read from the Carryover checkout at the commit tools/upstream-check.sh pins (UPSTREAM_REF overrides, UPSTREAM_DIR says where):
    text    a string a person sees (ui/, services/, internal/: the i18n.L / i18n.N calls)
    field   a value it stores in the shared cloud folder (the json names of the library's and the syncer's structs)
    change  a line of its CHANGELOG since 0.8.0: behaviour that no string or field shows
It cannot see behaviour that was never written down; the referee tests (tools/upstream-check.sh) are what compare behaviour.

Marks: done (we offer it; the wording may differ), missing (we should and do not), na (cannot apply on a console or handheld, or ruled out),
later (the owner put it off), unchecked (nobody has looked), new (appeared since the list was marked: a check fails on it).
"""
import os, re, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LEDGER = os.path.join(ROOT, "parity", "carryover.tsv")
DIR = os.environ.get("UPSTREAM_DIR", os.path.expanduser("~/.cache/carryover-upstream"))
STATUSES = ("done", "missing", "na", "later", "unchecked", "new")
FIRST_CHANGELOG = (0, 8, 0)


def pin():
    m = re.search(r'^PIN="([0-9a-f]+)"', open(os.path.join(ROOT, "tools", "upstream-check.sh")).read(), re.M)
    return m.group(1)


def git(*args):
    return subprocess.run(["git", "-C", DIR, *args], check=True, capture_output=True, text=True).stdout


def sources(ref, *tops):
    for path in git("ls-tree", "-r", "--name-only", ref, "--", *tops).splitlines():
        if path.endswith(".go") and not path.endswith("_test.go"):
            yield path, git("show", ref + ":" + path)


def clean(text):
    return " ".join(text.replace("\t", " ").split())


def extract(ref):
    """{(kind, key): where}, in the order Carryover's sources give them."""
    found = {}
    call = re.compile(r'i18n\.[LN](?:Msg)?\(\s*(?:ctx,\s*)?"((?:[^"\\]|\\.)*)"')
    for path, body in sources(ref, "ui", "services", "internal"):
        for text in call.findall(body):
            found.setdefault(("text", clean(text)), path)
    struct = re.compile(r"^type (\w+) struct \{\n(.*?)^\}", re.M | re.S)
    for path, body in sources(ref, "internal/library", "internal/cloudsync"):
        for name, inner in struct.findall(body):
            for tag in re.findall(r'`[^`]*json:"([^",]+)', inner):
                if tag != "-":
                    found.setdefault(("field", name + "." + tag), path)
    version, bullet = None, []

    def flush():
        if version and bullet:
            found.setdefault(("change", version + ": " + clean(" ".join(bullet))), "CHANGELOG.md")
        bullet.clear()

    for line in git("show", ref + ":CHANGELOG.md").splitlines():
        head = re.match(r"^## \[(\d+)\.(\d+)\.(\d+)\]", line)
        if line.startswith("## "):
            flush()
            version = None
            if head and tuple(map(int, head.groups())) >= FIRST_CHANGELOG:
                version = ".".join(head.groups())
        elif line.startswith("- "):
            flush()
            bullet.append(line[2:])
        elif line.startswith("  ") and bullet:
            bullet.append(line.strip())
        else:
            flush()
    flush()
    return found


def load():
    rows = {}
    if os.path.exists(LEDGER):
        for line in open(LEDGER, encoding="utf-8"):
            if line.startswith("#") or not line.strip():
                continue
            status, kind, key, where, note = (line.rstrip("\n").split("\t") + [""] * 5)[:5]
            rows[(kind, key)] = [status, where, note]
    return rows


def save(rows, order):
    os.makedirs(os.path.dirname(LEDGER), exist_ok=True)
    with open(LEDGER, "w", encoding="utf-8") as out:
        out.write("# Where we stand on everything Carryover shows, stores or announces. Made and checked by tools/parity.py; edit the first and last columns by hand.\n")
        out.write("# status\tkind\tentry\twhere in Carryover\tnote\n")
        for key in order:
            status, where, note = rows[key]
            out.write("\t".join((status, key[0], key[1], where, note)).rstrip("\t") + "\n")


def main(argv):
    command = argv[1] if len(argv) > 1 else "check"
    rows = load()
    if command == "show":
        want = argv[2] if len(argv) > 2 else "missing"
        for (kind, key), (status, where, note) in rows.items():
            if status == want:
                print(f"{kind}\t{key}\t{where}" + (f"\t{note}" if note else ""))
        return 0
    if command not in ("check", "update"):
        print(__doc__)
        return 2
    if not os.path.isdir(os.path.join(DIR, ".git")):
        print(f"no Carryover checkout at {DIR}: run  sh tools/upstream-check.sh  first")
        return 1
    ref = os.environ.get("UPSTREAM_REF") or pin()
    found = extract(ref)
    new = [k for k in found if k not in rows]
    gone = [k for k in rows if k not in found]
    if command == "update":
        for k in new:
            rows[k] = ["new", found[k], ""]
        for k in found:
            rows[k][1] = found[k]
        save(rows, list(found))
        print(f"{len(found)} entries: {len(new)} new, {len(gone)} dropped")
        return 0
    bad = [k for k, v in rows.items() if v[0] not in STATUSES]
    unmarked = new + [k for k, v in rows.items() if v[0] == "new" and k in found]
    for title, keys in (("not in the list yet", unmarked), ("in the list but no longer in Carryover", gone), ("with a mark that means nothing", bad)):
        if keys:
            print(f"{len(keys)} {title}:")
            for kind, key in keys[:40]:
                print(f"   {kind}  {key[:150]}")
    counts = {s: sum(1 for k, v in rows.items() if v[0] == s and k in found) for s in STATUSES}
    print(f"parity with {ref}: " + ", ".join(f"{n} {s}" for s, n in counts.items() if n))
    if unmarked or gone or bad:
        print("to take Carryover's list in: python3 tools/parity.py update, then mark what it added")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))

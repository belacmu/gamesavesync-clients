#!/usr/bin/env python3
"""Builds recipes/gamedb/games.tsv from Carryover's embedded save-location index (which is built from the Ludusavi manifest, MIT; see recipes/gamedb/LICENSE.txt).

    python3 tools/build-gamedb.py [path/to/index.json.gz [output.tsv]]

One game per line, sorted by name:   name <TAB> steam app id (or empty) <TAB> path templates separated by '|'
Only what a handheld or a Switch can use is kept: every game's name and Steam id (that is how a game on a console is recognised as the same game as its PC version),
and the save-path templates that apply on Linux or on every system. Paths for Windows only, macOS only or the Microsoft Store are left out (that is most of the size).
The templates are Ludusavi's: <home>, <xdgConfig>, <xdgData>, <base> (the game's install folder), <root> (the store's folder), <storeUserId>.
"""
import gzip, json, os, sys

SRC = sys.argv[1] if len(sys.argv) > 1 else os.path.expanduser("~/.cache/carryover-upstream/internal/saves/ludusavi/index.json.gz")
OUT = sys.argv[2] if len(sys.argv) > 2 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "recipes", "gamedb", "games.tsv")
LINUX, WINDOWS, MAC = 2, 1, 4

games = json.load(gzip.open(SRC))
rows, seen = [], set()
for g in games:
    name = " ".join(g["n"].replace("\t", " ").split())
    if not name or name.lower() in seen:
        continue
    seen.add(name.lower())
    paths = []
    for f in g.get("f", []):
        if f.get("m"):
            continue
        os_bits = f.get("o", 0)
        if os_bits == 0 or os_bits & LINUX:
            p = f["p"].replace("\t", " ").replace("|", "%7C")
            if p not in paths:
                paths.append(p)
    rows.append((name, g.get("s", ""), paths))
rows.sort(key=lambda r: r[0].lower())
with open(OUT, "w", encoding="utf-8") as out:
    out.write("# gss-gamedb 1: name<TAB>steam id<TAB>save path templates for Linux and every system, from the Ludusavi manifest (MIT) via Carryover's index\n")
    for name, steam, paths in rows:
        out.write(f"{name}\t{steam}\t{'|'.join(paths)}\n")
print(f"{len(rows)} games, {sum(1 for r in rows if r[1])} with a Steam id, {sum(1 for r in rows if r[2])} with a Linux or all-system path, {os.path.getsize(OUT)//1024} KiB")

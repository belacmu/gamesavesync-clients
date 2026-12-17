#!/usr/bin/env python3
"""savesync: sync one game's save folder through an rclone remote.

Transport, Drive auth and deletion are rclone's. This file decides which way to copy.

Layout on the remote, per game:
  <game>/latest.json                       pointer to the newest version
  <game>/versions/<device>__<stamp>/       the save files plus manifest.json, one folder per upload

Each device keeps its last N versions (--keep, default 5). The version latest.json points to is never pruned.
Whatever device made the newest version, every other device downloads it.

  savesync.py insaniquarium --remote "gamesavesync:SaveSync"
  savesync.py insaniquarium --remote ":local:/tmp/fakecloud" --dir ./saves --device test --keep 3
"""
import argparse, fnmatch, hashlib, json, os, re, shutil, socket, subprocess, sys, tempfile, time
from pathlib import Path

HERE = Path(__file__).resolve().parent
HOME = Path(os.environ.get("SAVESYNC_HOME", "~/.savesync")).expanduser()
DEFAULT_KEEP = 5


def load_json(path, default):
    try:
        return json.loads(Path(path).read_text())
    except FileNotFoundError:
        return default


def save_json(path, data):
    Path(path).parent.mkdir(parents=True, exist_ok=True)
    Path(path).write_text(json.dumps(data, indent=2, sort_keys=True))


def ask(prompt, default=None):
    try:
        answer = input(f"{prompt} " + (f"[{default}] " if default else "")).strip()
    except EOFError:  # no keyboard attached: treat as "skip", never guess
        print()
        return default
    return answer or default


def find_save_dir(recipe, override):
    """Mac side: use the remembered folder, else guess from the recipe and make the user confirm."""
    if override:
        return Path(override).expanduser()
    config = load_json(HOME / "config.json", {})
    remembered = config.get(recipe["id"])
    if remembered:
        return Path(remembered)
    guesses = [Path(p).expanduser() for p in recipe["saves"]["mac"]]
    guess = next((g for g in guesses if g.is_dir()), guesses[0])
    where = ask(f"Where are the {recipe['name']} saves? Press Enter to accept:", str(guess))
    where = Path(where).expanduser()
    if not where.is_dir():
        sys.exit(f"Not a folder: {where}")
    config[recipe["id"]] = str(where)
    save_json(HOME / "config.json", config)
    return where


def scan(folder, recipe):
    """Hash every save file the recipe includes. Returns {relative path: sha256}."""
    files = {}
    for path in sorted(Path(folder).rglob("*")):
        rel = path.relative_to(folder).as_posix()
        if not path.is_file():
            continue
        if not any(fnmatch.fnmatch(rel, pat) for pat in recipe["include"]):
            continue
        if any(fnmatch.fnmatch(rel, pat) for pat in recipe["exclude"]):
            continue
        files[rel] = hashlib.sha256(path.read_bytes()).hexdigest()
    return files


def fingerprint(files):
    """SHA-256 of 'name<TAB>sha256<NEWLINE>' lines in sorted order. Easy to reproduce in any language."""
    text = "".join(f"{name}\t{files[name]}\n" for name in sorted(files))
    return hashlib.sha256(text.encode()).hexdigest()


def stamp():
    return time.strftime("%Y%m%d-%H%M%S") + f"-{int(time.time() * 1000) % 1000:03d}"


def slug(device):
    return re.sub(r"[^A-Za-z0-9-]+", "-", device).strip("-") or "device"


def rclone(*args, check=True, stdin=None):
    return subprocess.run(["rclone", *args], capture_output=True, text=True, check=check, input=stdin)


def remote_latest(game_dir):
    result = rclone("cat", f"{game_dir}/latest.json", check=False)
    if result.returncode == 0:
        return json.loads(result.stdout)
    if "not found" in result.stderr.lower():
        return None
    sys.exit(f"rclone failed: {result.stderr.strip()}")


def list_versions(game_dir):
    """Version folder names, e.g. ['macbook__20261021-120000-123', ...]. Empty if none."""
    result = rclone("lsf", f"{game_dir}/versions", "--dirs-only", check=False)
    if result.returncode != 0:
        return []
    return sorted(line.strip("/") for line in result.stdout.splitlines() if "__" in line)


def get_protected(game_dir):
    """Versions kept out of pruning because they were the losing side of a conflict (or restored by hand)."""
    result = rclone("cat", f"{game_dir}/protected.json", check=False)
    return json.loads(result.stdout) if result.returncode == 0 else {}


def protect_version(game_dir, version, reason):
    protected = get_protected(game_dir)
    protected[version] = {"reason": reason, "time": time.time()}
    rclone("rcat", f"{game_dir}/protected.json", stdin=json.dumps(protected, indent=2))


def prune_versions(game_dir, device, keep, current):
    """Keep the newest `keep` versions made by this device. Never remove the current one or a protected one."""
    protected = get_protected(game_dir)
    mine = [v for v in list_versions(game_dir) if v.split("__")[0] == slug(device) and v not in protected]
    removed = []
    for version in (mine[:-keep] if keep > 0 else mine):
        if version == current:
            continue
        rclone("purge", f"{game_dir}/versions/{version}", check=False)  # Drive moves it to the trash
        removed.append(version)
    return removed


def upload(folder, files, recipe, game_dir, device, keep, move_pointer=True, protect_reason=None):
    """Write a new version folder, then (optionally) move the latest.json pointer and prune old versions.

    protect_reason set: the version is kept out of pruning (used for the losing side of a conflict)."""
    version = f"{slug(device)}__{stamp()}"
    info = {"version": version, "game": recipe["id"], "device": device, "time": time.time(),
            "files": files, "tree": fingerprint(files)}
    with tempfile.TemporaryDirectory() as stage:
        for rel in files:
            target = Path(stage) / rel
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(Path(folder) / rel, target)
        save_json(Path(stage) / "manifest.json", info)
        rclone("copy", stage, f"{game_dir}/versions/{version}")
    pointer = {"version": version, "device": device, "time": info["time"], "tree": info["tree"],
               "count": len(files)}
    if protect_reason:
        protect_version(game_dir, version, protect_reason)
    if not move_pointer:
        return pointer
    rclone("rcat", f"{game_dir}/latest.json", stdin=json.dumps(pointer, indent=2))
    removed = prune_versions(game_dir, device, keep, version)
    if removed:
        print(f"  pruned {len(removed)} old version(s) from {device}")
    return pointer


def prune_local_backups(backup_root, keep):
    root = Path(backup_root)
    folders = sorted(p for p in root.glob("*") if p.is_dir()) if root.is_dir() else []
    for old in (folders[:-keep] if keep > 0 else folders):
        shutil.rmtree(old)


def download(folder, pointer, recipe, game_dir, keep):
    """Fetch the version latest.json points to, verify it, back up the local folder, then replace its files."""
    version = pointer["version"]
    with tempfile.TemporaryDirectory() as stage:
        rclone("copy", f"{game_dir}/versions/{version}", stage)
        manifest = json.loads((Path(stage) / "manifest.json").read_text())
        for rel, digest in manifest["files"].items():
            if hashlib.sha256((Path(stage) / rel).read_bytes()).hexdigest() != digest:
                sys.exit(f"Downloaded {rel} does not match its manifest; local saves untouched.")
        backup_root = HOME / "backups" / recipe["id"]
        if Path(folder).is_dir() and any(Path(folder).iterdir()):
            shutil.copytree(folder, backup_root / stamp())
            print(f"  backed up local saves to {backup_root}")
            prune_local_backups(backup_root, keep)
        for old in scan(folder, recipe):
            (Path(folder) / old).unlink()
        for rel in manifest["files"]:
            target = Path(folder) / rel
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(Path(stage) / rel, target)


def describe(label, count, when, device=None):
    shown = time.strftime("%Y-%m-%d %H:%M", time.localtime(when)) if when else "unknown"
    return f"  {label}: {count} files, changed {shown}" + (f", from {device}" if device else "")


def version_info(game_dir, version):
    result = rclone("cat", f"{game_dir}/versions/{version}/manifest.json", check=False)
    return json.loads(result.stdout) if result.returncode == 0 else None


def show_versions(game_dir):
    latest = remote_latest(game_dir)
    protected = get_protected(game_dir)
    versions = list_versions(game_dir)
    if not versions:
        print("No versions on the remote.")
    for version in versions:
        info = version_info(game_dir, version) or {}
        when = time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(info["time"])) if info.get("time") else "unknown"
        marks = []
        if latest and latest["version"] == version:
            marks.append("ACTIVE")
        if version in protected:
            marks.append("kept: " + protected[version]["reason"])
        print(f"{version}  {when}  {len(info.get('files', {}))} files  {' | '.join(marks)}")


def restore_version(folder, recipe, game_dir, version, keep):
    """Emergency path: put an old version into this device's folder and make it the active save for every device."""
    info = version_info(game_dir, version)
    if info is None:
        sys.exit(f"No such version: {version}. Use --list to see them.")
    pointer = {"version": version, "device": info["device"], "time": info["time"], "tree": info["tree"],
               "count": len(info["files"]), "restored": True}
    download(folder, pointer, recipe, game_dir, keep)
    protect_version(game_dir, version, "restored by hand")
    rclone("rcat", f"{game_dir}/latest.json", stdin=json.dumps(pointer, indent=2))
    state_path = HOME / "state.json"
    state = load_json(state_path, {})
    state[f"{recipe['id']}:{folder}"] = info["tree"]
    save_json(state_path, state)
    print(f"Restored {version}. It is now the active save, and your previous local saves are backed up.")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("game")
    parser.add_argument("--remote", default=os.environ.get("SAVESYNC_REMOTE"), help='rclone path, e.g. "gamesavesync:SaveSync"')
    parser.add_argument("--dir", help="save folder, skips the guess-and-confirm step")
    parser.add_argument("--device", default=socket.gethostname())
    parser.add_argument("--keep", type=int, help=f"versions to keep per device (default: recipe value or {DEFAULT_KEEP})")
    parser.add_argument("--prefer", choices=["local", "remote"], help="answer the conflict prompt without asking")
    parser.add_argument("--list", action="store_true", help="show the versions on the remote and exit")
    parser.add_argument("--restore", metavar="VERSION", help="make an old version the active save everywhere and exit")
    args = parser.parse_args()
    if not args.remote:
        sys.exit("Need --remote or SAVESYNC_REMOTE")

    recipe = load_json(HERE / "recipes" / f"{args.game}.json", None)
    if recipe is None:
        sys.exit(f"No recipe for {args.game}")
    keep = args.keep if args.keep is not None else recipe.get("keep", DEFAULT_KEEP)
    game_dir = f"{args.remote}/{recipe['id']}"
    if args.list:
        return show_versions(game_dir)
    folder = find_save_dir(recipe, args.dir)
    if args.restore:
        return restore_version(folder, recipe, game_dir, args.restore, keep)

    local_files = scan(folder, recipe)
    local_tree = fingerprint(local_files) if local_files else None
    latest = remote_latest(game_dir)
    state_path = HOME / "state.json"
    state = load_json(state_path, {})
    key = f"{recipe['id']}:{folder}"
    base = state.get(key)

    def done(tree):
        state[key] = tree
        save_json(state_path, state)

    def push():
        done(upload(folder, local_files, recipe, game_dir, args.device, keep)["tree"])

    def pull():
        download(folder, latest, recipe, game_dir, keep)
        done(latest["tree"])

    if latest is None and local_tree is None:
        print("Nothing here and nothing in the cloud.")
    elif latest is None:
        print("Cloud is empty: uploading.")
        push()
    elif local_tree == latest["tree"]:
        print("Already in sync.")
        done(local_tree)
    elif local_tree is not None and base == latest["tree"]:
        print("Local saves changed: uploading.")
        push()
    elif local_tree is None or base == local_tree:
        print(f"Cloud has newer saves (from {latest['device']}): downloading.")
        pull()
    else:
        print("Both sides changed since the last sync. Which save do you keep?")
        newest = max((Path(folder) / r).stat().st_mtime for r in local_files)
        print(describe("local ", len(local_files), newest))
        print(describe("cloud ", latest.get("count", "?"), latest["time"], latest["device"]))
        print("Either way, the save you do not pick is kept on Drive and is not pruned until you remove it.")
        choice = args.prefer or ask("Make [l]ocal or [r]emote (cloud) the active save?", None)
        if choice and choice[0] == "l":
            protect_version(game_dir, latest["version"], f"lost a conflict to {args.device}")
            push()
            print(f"Local is active. The cloud save from {latest['device']} is preserved as {latest['version']}.")
        elif choice and choice[0] == "r":
            kept = upload(folder, local_files, recipe, game_dir, args.device, keep, move_pointer=False,
                          protect_reason=f"local save of {args.device} that lost a conflict")
            pull()
            print(f"Cloud is active. Your local save is preserved on Drive as {kept['version']} (and in local backups).")
        else:
            print("Skipped. Nothing changed.")


if __name__ == "__main__":
    main()

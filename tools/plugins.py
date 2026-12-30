#!/usr/bin/env python3
"""The catalogue of plugins that the program reads from the net (plugins/index.json).

    tools/plugins.py build    packs every folder of plugins/ into a ZIP and writes the list
    tools/plugins.py check    says what does not fit together; the exit code is 1 then

A plugin kept in this repository is a folder of plugins/ with its plugin.json. One kept elsewhere is an entry
of plugins/elsewhere.json, as it is to stand in the list: with the https address of its ZIP, its size and SHA-256.
"""
import hashlib
import io
import json
import pathlib
import re
import sys
import zipfile

ROOT = pathlib.Path(__file__).resolve().parent.parent / "plugins"
SHOWN = ["id", "name", "description", "version", "author", "license", "homepage", "works_on", "systems", "needs"]
NEEDED = ["id", "name", "description", "version", "author", "license"]


def files_of(folder):
    return sorted(path for path in folder.rglob("*") if path.is_file() and "__pycache__" not in path.parts and not path.name.startswith("."))


def contents(folder):
    return {"%s/%s" % (folder.name, path.relative_to(folder).as_posix()): path.read_bytes() for path in files_of(folder)}


def packed(folder):
    """The same bytes for the same files, whoever packs them."""
    out = io.BytesIO()
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as archive:
        for name, data in contents(folder).items():
            info = zipfile.ZipInfo(name, (2026, 1, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_DEFLATED
            info.create_system = 3
            info.external_attr = 0o644 << 16
            archive.writestr(info, data)
    return out.getvalue()


def folders():
    return sorted(path.parent for path in ROOT.glob("*/plugin.json"))


def problems_of(entry, where):
    found = ["%s: %s is missing" % (where, key) for key in NEEDED if not entry.get(key)]
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,63}", entry.get("id", "")) or ".." in entry.get("id", ""):
        found.append("%s: the id is not allowed" % where)
    if entry.get("works_on", "board") not in ("board", "schematic"):
        found.append("%s: works_on is board or schematic, or left out for both" % where)
    if any(system not in ("windows", "macos", "linux") for system in entry.get("systems", [])):
        found.append("%s: systems are windows, macos and linux" % where)
    return found


def entry_of(folder, manifest):
    archive = ROOT / ("%s-%s.zip" % (manifest["id"], manifest["version"]))
    data = archive.read_bytes()
    entry = {key: manifest[key] for key in SHOWN if key in manifest}
    entry.update(url=archive.name, size=len(data), sha256=hashlib.sha256(data).hexdigest())
    return entry


def the_list():
    entries = [entry_of(folder, json.loads((folder / "plugin.json").read_text(encoding="utf-8"))) for folder in folders()]
    entries += json.loads((ROOT / "elsewhere.json").read_text(encoding="utf-8"))["plugins"]
    return json.dumps({"format": 1, "plugins": sorted(entries, key=lambda entry: entry["id"])}, indent=1, ensure_ascii=False) + "\n"


def check():
    found, ids = [], []
    for folder in folders():
        manifest = json.loads((folder / "plugin.json").read_text(encoding="utf-8"))
        found += problems_of(manifest, folder.name)
        ids.append(manifest.get("id"))
        if manifest.get("id") != folder.name:
            found.append("%s: the folder is not called as the id" % folder.name)
            continue
        archive = ROOT / ("%s-%s.zip" % (manifest["id"], manifest["version"]))
        if not archive.exists():
            found.append("%s: %s is missing" % (folder.name, archive.name))
            continue
        with zipfile.ZipFile(archive) as opened:
            if {name: opened.read(name) for name in opened.namelist()} != contents(folder):
                found.append("%s: %s does not hold the files of the folder; a change needs a new version" % (folder.name, archive.name))
    for entry in json.loads((ROOT / "elsewhere.json").read_text(encoding="utf-8"))["plugins"]:
        where = "elsewhere.json, %s" % entry.get("id")
        found += problems_of(entry, where)
        ids.append(entry.get("id"))
        if not str(entry.get("url", "")).startswith("https://"):
            found.append("%s: the address must begin with https://" % where)
        if not re.fullmatch(r"[0-9a-f]{64}", str(entry.get("sha256", ""))) or not isinstance(entry.get("size"), int) or entry["size"] <= 0:
            found.append("%s: size and sha256 of the ZIP are needed" % where)
    found += ["%s is there twice" % one for one in sorted(set(filter(None, ids))) if ids.count(one) > 1]
    if not found and (ROOT / "index.json").read_text(encoding="utf-8") != the_list():
        found.append("index.json is not up to date: tools/plugins.py build")
    return found


def build():
    for folder in folders():
        manifest = json.loads((folder / "plugin.json").read_text(encoding="utf-8"))
        archive = ROOT / ("%s-%s.zip" % (manifest["id"], manifest["version"]))
        for old in ROOT.glob("*.zip"):
            if old != archive and re.fullmatch(re.escape(manifest["id"]) + r"-[^-]+\.zip", old.name):
                old.unlink()
        # Packed anew only when the files are others: another zlib would give other bytes for the same.
        if archive.exists():
            with zipfile.ZipFile(archive) as opened:
                if {name: opened.read(name) for name in opened.namelist()} == contents(folder):
                    continue
        archive.write_bytes(packed(folder))
    (ROOT / "index.json").write_text(the_list(), encoding="utf-8", newline="\n")


if __name__ == "__main__":
    if sys.argv[1:] == ["build"]:
        build()
    elif sys.argv[1:] != ["check"]:
        sys.exit(__doc__)
    wrong = check()
    for line in wrong:
        print(line)
    sys.exit(1 if wrong else 0)

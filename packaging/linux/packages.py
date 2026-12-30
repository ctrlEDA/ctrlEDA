#!/usr/bin/env python3
"""Makes ctrleda_<version>_amd64.deb and ctrleda-<version>-1.x86_64.rpm in packages-out.

    packaging/linux/packages.py [folder]

The folder (AppDir/usr by default) holds the program with Qt, Open CASCADE and its data, as appimage.sh leaves it.
It goes to /opt/ctrleda as it is, so that the packages do not depend on the versions of Qt and Open CASCADE of a
distribution; links in /usr/bin, the menu entry, the icon and the file type go where every program puts them.
What the program still wants from the system is read out of its files, not written down here.
Needs dpkg-deb, rpmbuild and readelf.
"""
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
OUT = ROOT / "packages-out"
HOME = "opt/ctrleda"
SUMMARY = "Design schematics and printed circuit boards"
ABOUT = ["ctrlEDA draws schematics with hierarchical sheets and simulation and lays out",
         "printed circuit boards by hand or with its autorouter. It writes Gerber, Excellon,",
         "BOM and placement files, shows the board in 3D, reads projects of KiCad, EAGLE,",
         "Altium and others, and lets AI agents work on a board through MCP."]
WEB = "https://github.com/ctrlEDA/ctrlEDA"


def run(*command, **more):
    return subprocess.run([str(word) for word in command], check=True, text=True, capture_output=True, **more).stdout


def version():
    found = re.search(r"^project\(ctrlEDA VERSION ([0-9.]+)", (ROOT / "CMakeLists.txt").read_text(encoding="utf-8"), re.M)
    return found.group(1)


def is_elf(path):
    with open(path, "rb") as file:
        return file.read(4) == b"\x7fELF"


def tree(source, stage):
    """The files as they will lie on the disk."""
    for name in ("bin/ctrlEDA", "bin/ctrleda-cli", "bin/libraries", "bin/licenses/LICENSE"):
        if not (source / name).exists():
            sys.exit("%s is not in %s" % (name, source))
    if (source / "bin/libraries/Enclosures").exists():
        sys.exit("libraries/Enclosures is a private repository and must not be packed")
    home = stage / HOME
    shutil.copytree(source, home, symlinks=True, ignore=lambda folder, names:
                    [name for name in names if pathlib.Path(folder) == source / "share" and name in ("applications", "icons")])
    (stage / "usr/bin").mkdir(parents=True)
    for name in ("ctrlEDA", "ctrleda-cli"):
        (stage / "usr/bin" / name).symlink_to("/%s/bin/%s" % (HOME, name))
    for file, place in ((ROOT / "packaging/linux/ctrleda.desktop", "usr/share/applications/ctrleda.desktop"),
                        (ROOT / "packaging/linux/ctrleda-mime.xml", "usr/share/mime/packages/ctrleda.xml"),
                        (ROOT / "packaging/ctrlEDA.png", "usr/share/icons/hicolor/256x256/apps/ctrleda.png"),
                        (ROOT / "packaging/ctrlEDA.svg", "usr/share/icons/hicolor/scalable/apps/ctrleda.svg")):
        (stage / place).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(file, stage / place)
    for path in [stage, *stage.rglob("*")]:
        if path.is_symlink():
            continue
        runs = path.is_dir() or bool(path.stat().st_mode & 0o100)
        path.chmod(0o755 if runs else 0o644)
    # A library that lies in the package only by a link to the machine it was made on would be missing.
    for path in stage.rglob("*"):
        if path.is_symlink() and not str(path).startswith(str(stage / "usr/bin")) and stage.resolve() not in path.resolve().parents:
            sys.exit("%s leads out of the package" % path.relative_to(stage))
    return [path for path in home.rglob("*") if path.is_file() and not path.is_symlink() and is_elf(path)]


def wanted(programs):
    """The libraries the files ask the system for, each with the newest version of the GNU families it needs."""
    own = {path.name for path in programs}
    asked, versions = set(), {}
    for path in programs:
        said = run("readelf", "-d", "-V", "-W", path, env={**os.environ, "LC_ALL": "C"})
        own.update(re.findall(r"\(SONAME\).*\[(.+?)\]", said))
        asked.update(re.findall(r"\(NEEDED\).*\[(.+?)\]", said))
        library = None
        for line in said.partition("Version needs section")[2].splitlines():
            file = re.search(r"File: (\S+)", line)
            library = file.group(1) if file else library
            name = re.search(r"Name: (GLIBC|GLIBCXX|CXXABI)_([0-9.]+)\s", line)
            if name and library:
                families = versions.setdefault(library, {})
                families[name.group(1)] = max(families.get(name.group(1), []), [int(piece) for piece in name.group(2).split(".")])
    found = {library: versions.get(library, {}) for library in asked - own if not library.startswith("ld-linux")}
    if "GLIBC" not in found.get("libc.so.6", {}):
        sys.exit("What the program needs could not be read out of its files")
    return found


def debian_needs(asked):
    """The packages of this machine (Debian or Ubuntu) that hold the libraries asked for."""
    needs = set()
    for library, families in sorted(asked.items()):
        path = pathlib.Path("/usr/lib/x86_64-linux-gnu") / library
        if not path.exists():
            sys.exit("%s is wanted, but is neither in the package nor on this machine" % library)
        names = {str(path), str(path).replace("/usr/lib/", "/lib/"), str(path.resolve())}
        owner = None
        for name in sorted(names):
            said = subprocess.run(["dpkg", "-S", name], text=True, capture_output=True)
            if said.returncode == 0 and not said.stdout.startswith("diversion"):
                owner = said.stdout.partition(":")[0]
                break
        if not owner:
            sys.exit("No package holds %s" % library)
        if owner == "libc6":
            needs.add("libc6 (>= %s)" % ".".join(map(str, max(part.get("GLIBC", [0]) for part in asked.values()))))
        elif owner == "libstdc++6" and "GLIBCXX" in families:
            mark = "GLIBCXX_%s@" % ".".join(map(str, families["GLIBCXX"]))
            symbols = pathlib.Path("/var/lib/dpkg/info/libstdc++6:amd64.symbols").read_text(encoding="utf-8")
            since = re.search(r"^ %s\S+ (\S+)" % re.escape(mark), symbols, re.M)
            needs.add("libstdc++6 (>= %s)" % since.group(1) if since else "libstdc++6")
        else:
            needs.add(owner)
    return sorted(needs)


def deb(stage, asked, number):
    needs = debian_needs(asked)
    size = sum(path.lstat().st_size for path in stage.rglob("*") if not path.is_dir()) // 1024
    control = stage / "DEBIAN"
    control.mkdir()
    (control / "control").write_text("\n".join([
        "Package: ctrleda", "Version: %s" % number, "Section: electronics", "Priority: optional", "Architecture: amd64",
        "Installed-Size: %d" % size, "Depends: %s" % ", ".join(needs), "Maintainer: Palo Krnáč <https://github.com/palo-krnac>",
        "Homepage: %s" % WEB, "Description: %s" % SUMMARY, *[" " + line for line in ABOUT]]) + "\n", encoding="utf-8")
    control.chmod(0o755)
    made = OUT / ("ctrleda_%s_amd64.deb" % number)
    run("dpkg-deb", "--root-owner-group", "-Zxz", "--build", stage, made)
    shutil.rmtree(control)
    return made


def rpm(stage, asked, number):
    # Named by library and not by package, for the names of packages differ from one distribution to the other.
    needs = []
    for library, families in sorted(asked.items()):
        needs.append("%s()(64bit)" % library)
        needs += ["%s(%s_%s)(64bit)" % (library, family, ".".join(map(str, version))) for family, version in sorted(families.items())]
    with tempfile.TemporaryDirectory() as folder:
        work = pathlib.Path(folder)
        spec = work / "ctrleda.spec"
        spec.write_text("\n".join([
            "%global debug_package %{nil}", "%global _build_id_links none", "%global __os_install_post %{nil}",
            "%define _binary_payload w6.xzdio",
            "Name: ctrleda", "Version: %s" % number, "Release: 1", "Summary: %s" % SUMMARY, "License: GPL-3.0-only", "URL: %s" % WEB,
            "AutoReqProv: no", *["Requires: %s" % need for need in needs],
            "%description", *ABOUT,
            "%install", "mkdir -p %{buildroot}", "cp -a '%s'/. %%{buildroot}/" % stage,
            # Fedora and openSUSE bring the caches of menus, icons and file types up to date by themselves.
            "%files", "%defattr(-,root,root,-)", "/%s" % HOME, "/usr/bin/ctrlEDA", "/usr/bin/ctrleda-cli",
            "/usr/share/applications/ctrleda.desktop", "/usr/share/mime/packages/ctrleda.xml",
            "/usr/share/icons/hicolor/256x256/apps/ctrleda.png", "/usr/share/icons/hicolor/scalable/apps/ctrleda.svg"]) + "\n", encoding="utf-8")
        run("rpmbuild", "-bb", "--target", "x86_64", "--define", "_topdir %s" % (work / "top"), spec)
        built = next((work / "top").rglob("*.rpm"))
        made = OUT / ("ctrleda-%s-1.x86_64.rpm" % number)
        shutil.move(built, made)
    return made


def main():
    source = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else ROOT / "AppDir/usr").resolve()
    number = version()
    shutil.rmtree(OUT, ignore_errors=True)
    OUT.mkdir()
    with tempfile.TemporaryDirectory(dir=OUT) as folder:
        stage = pathlib.Path(folder) / "stage"
        asked = wanted(tree(source, stage))
        for make in (deb, rpm):
            made = make(stage, asked, number)
            print("%s %.0f MB" % (made.relative_to(ROOT), made.stat().st_size / 1e6))


if __name__ == "__main__":
    try:
        main()
    except subprocess.CalledProcessError as error:
        sys.exit("%s\n%s%s" % (" ".join(error.cmd)[:300], error.stdout, error.stderr))

"""Packs what a release offers into build/release/. Build it first.

cli          the command line of this system, from `just engine`
studio       the page with its engine, from `pnpm --dir studio build`
checksums    SHA256SUMS for all archives that are there
notes TAG    the part of CHANGELOG.md for this version; fails if TAG is not the version of the project
"""

import gzip
import hashlib
import io
import os
import platform
import re
import sys
import tarfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD = Path(os.environ.get("QUARRY_BUILD", ROOT / "build"))
RELEASE = ROOT / "build" / "release"
WINDOWS = platform.system() == "Windows"

STUDIO_README = """Quarry Studio {version}

These are the files of a static page. Any web server can offer them, in a folder of any name:

    python -m http.server --bind 127.0.0.1

Then open http://127.0.0.1:8000. Browsers do not run the page from a file:// address, because the engine is
loaded by a worker. Nothing is sent to a server. licences.txt has the licences of what is in the page.
"""


def version() -> str:
    text = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    return re.search(r"project\(quarry VERSION (\S+)", text)[1]


def write_archive(name: str, files: dict[str, bytes], programs: tuple[str, ...] = (), as_zip: bool = True):
    """Everything is in one folder. The times are left out, so the same files make the same archive."""
    RELEASE.mkdir(parents=True, exist_ok=True)
    path = RELEASE / (name + (".zip" if as_zip else ".tar.gz"))
    if as_zip:
        with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
            for file, content in sorted(files.items()):
                entry = zipfile.ZipInfo(f"{name}/{file}")
                entry.compress_type = zipfile.ZIP_DEFLATED
                entry.external_attr = 0o644 << 16
                archive.writestr(entry, content)
    else:
        tar = io.BytesIO()
        with tarfile.open(fileobj=tar, mode="w") as archive:
            for file, content in sorted(files.items()):
                entry = tarfile.TarInfo(f"{name}/{file}")
                entry.size = len(content)
                entry.mode = 0o755 if file in programs else 0o644
                archive.addfile(entry, io.BytesIO(content))
        path.write_bytes(gzip.compress(tar.getvalue(), 9, mtime=0))
    print(f"{path.name}: {len(files)} files, {path.stat().st_size:,} bytes")


def pack_cli():
    system, program = ("windows", "quarry.exe") if WINDOWS else ("linux", "quarry")
    names = ["LICENSE", "THIRD-PARTY.md", "CHANGELOG.md"]
    files = {name: (ROOT / name).read_bytes() for name in names}
    files[program] = (BUILD / system / "cli" / program).read_bytes()
    write_archive(f"quarry-{version()}-{system}-x64", files, (program,), as_zip=WINDOWS)


def pack_studio():
    folder = ROOT / "studio" / "dist"
    files = {
        path.relative_to(folder).as_posix(): path.read_bytes() for path in folder.rglob("*") if path.is_file()
    }
    for needed in ("index.html", "licences.txt", "engine/quarry.wasm"):
        if needed not in files:
            sys.exit(f"studio/dist has no {needed}")
    files["LICENSE"] = (ROOT / "LICENSE").read_bytes()
    files["README.txt"] = STUDIO_README.format(version=version()).encode()
    write_archive(f"quarry-studio-{version()}", files)


def write_checksums():
    archives = sorted(path for path in RELEASE.iterdir() if path.suffix in (".zip", ".gz"))
    lines = [f"{hashlib.sha256(path.read_bytes()).hexdigest()}  {path.name}\n" for path in archives]
    (RELEASE / "SHA256SUMS").write_text("".join(lines), encoding="utf-8", newline="\n")
    print("".join(lines), end="")


def write_notes(tag: str):
    if tag != f"v{version()}":
        sys.exit(f"the tag {tag} does not fit version {version()} in CMakeLists.txt")
    text = (ROOT / "CHANGELOG.md").read_text(encoding="utf-8")
    found = re.search(rf"^## {re.escape(version())}\b.*?\n(.*?)(?=^## |\Z)", text, re.MULTILINE | re.DOTALL)
    if not found:
        sys.exit(f"CHANGELOG.md says nothing about {version()}")
    # A release is shown at another address than the files that its notes link to.
    files = f"https://github.com/{os.environ.get('GITHUB_REPOSITORY', 'owner/quarry')}/blob/{tag}/"
    notes = re.sub(r"\]\((?!https?:)", f"]({files}", found[1].strip())
    RELEASE.mkdir(parents=True, exist_ok=True)
    (RELEASE / "notes.md").write_text(notes + "\n", encoding="utf-8", newline="\n")


def main():
    match sys.argv[1:]:
        case ["cli"]:
            pack_cli()
        case ["studio"]:
            pack_studio()
        case ["checksums"]:
            write_checksums()
        case ["notes", tag]:
            write_notes(tag)
        case _:
            sys.exit(__doc__)


if __name__ == "__main__":
    main()

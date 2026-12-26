"""Finds the pinned tools, sets up the compilers and builds a preset.

setup [windows|linux|browser ...]   download what is missing into tools/
build PRESET                        configure, compile and test
"""

import hashlib
import json
import os
import platform
import shutil
import subprocess
import sys
import tarfile
import urllib.request
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TOOLS = ROOT / "tools"
WINDOWS = platform.system() == "Windows"
SYSTEM = "windows" if WINDOWS else "linux"

# name: (version, url, sha256), for each system
ARCHIVES = {
    "windows": {
        "cmake": (
            "4.5.2",
            "https://github.com/Kitware/CMake/releases/download/v4.5.2/cmake-4.5.2-windows-x86_64.zip",
            "146cb18047db605762c0ac1297fc52236d6d03ac0b866a40bbd680534d96d01d",
        ),
        "ninja": (
            "1.13.2",
            "https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-win.zip",
            "07fc8261b42b20e71d1720b39068c2e14ffcee6396b76fb7a795fb460b78dc65",
        ),
        "uv": (
            "0.14.0",
            "https://github.com/astral-sh/uv/releases/download/0.14.0/uv-x86_64-pc-windows-msvc.zip",
            "4599e5fcab7f4eb1c1524c2ead0a95f825971b5d32015cdc22477193b4b7e27f",
        ),
    },
    "linux": {
        "cmake": (
            "4.5.2",
            "https://github.com/Kitware/CMake/releases/download/v4.5.2/cmake-4.5.2-linux-x86_64.tar.gz",
            "0a00a79ae6bf9f829d9b88a9b1a770db7a5d6fc188cc18cdec698916ec9c257a",
        ),
        "ninja": (
            "1.13.2",
            "https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-linux.zip",
            "5749cbc4e668273514150a80e387a957f933c6ed3f5f11e03fb30955e2bbead6",
        ),
        "uv": (
            "0.14.0",
            "https://github.com/astral-sh/uv/releases/download/0.14.0/uv-x86_64-unknown-linux-gnu.tar.gz",
            "5ef099434875a9c9178db4c6d058b829f9b0619aaf9258ee38dec848acc216b9",
        ),
    },
}

# name: (tag, repository, commit)
REPOSITORIES = {
    "vcpkg": (
        "2026.10.16",
        "https://github.com/microsoft/vcpkg.git",
        "9eec002df1cd109f8f104cd966a763daf9751489",
    ),
    "emsdk": (
        "7.0.5",
        "https://github.com/emscripten-core/emsdk.git",
        "5ae2b4675db7bf3f066f9b2c74f6e45837e2c0dd",
    ),
}


def run(*command, env=None, cwd=ROOT):
    printable = " ".join(str(part) for part in command)
    print(f"> {printable}", flush=True)
    result = subprocess.run([str(part) for part in command], env=env, cwd=cwd)
    if result.returncode != 0:
        sys.exit(f"failed with {result.returncode}: {printable}")


def archive_folder(name):
    return TOOLS / f"{name}-{ARCHIVES[SYSTEM][name][0]}-{SYSTEM}"


def fetch_archive(name):
    folder = archive_folder(name)
    if folder.exists():
        return
    _, url, expected = ARCHIVES[SYSTEM][name]
    TOOLS.mkdir(exist_ok=True)
    file = TOOLS / f"{name}-{SYSTEM}.download"
    print(f"downloading {url}", flush=True)
    urllib.request.urlretrieve(url, file)
    found = hashlib.sha256(file.read_bytes()).hexdigest()
    if found != expected:
        sys.exit(f"{url} has the checksum {found}, expected {expected}")
    unpacked = TOOLS / f"{name}-{SYSTEM}.unpacked"
    shutil.rmtree(unpacked, ignore_errors=True)
    if url.endswith(".zip"):
        with zipfile.ZipFile(file) as archive:
            archive.extractall(unpacked)
    else:
        with tarfile.open(file) as archive:
            archive.extractall(unpacked, filter="data")
    if not WINDOWS:
        for program in unpacked.glob("ninja"):
            program.chmod(0o755)
    # Most archives have one folder with everything in it.
    entries = list(unpacked.iterdir())
    if len(entries) == 1 and entries[0].is_dir():
        entries[0].rename(folder)
        unpacked.rmdir()
    else:
        unpacked.rename(folder)
    file.unlink()


def fetch_repository(name):
    tag, url, commit = REPOSITORIES[name]
    folder = TOOLS / name
    if not folder.exists():
        run(
            "git",
            "-c",
            "advice.detachedHead=false",
            "clone",
            "--quiet",
            "--depth",
            "1",
            "--branch",
            tag,
            url,
            folder,
        )
    found = subprocess.run(
        ["git", "-C", folder, "rev-parse", "HEAD"], capture_output=True, text=True, check=True
    ).stdout.strip()
    if found != commit:
        sys.exit(f"{folder} is at {found}, expected {commit}. Remove the folder to fetch it again.")
    return folder


def setup(targets):
    for name in ARCHIVES[SYSTEM]:
        fetch_archive(name)
    vcpkg = fetch_repository("vcpkg")
    if not (vcpkg / ("vcpkg.exe" if WINDOWS else "vcpkg")).exists():
        script = "bootstrap-vcpkg.bat" if WINDOWS else "bootstrap-vcpkg.sh"
        run(vcpkg / script, "-disableMetrics", cwd=vcpkg)
    if "browser" in targets:
        emsdk = fetch_repository("emsdk")
        version = REPOSITORIES["emsdk"][0]
        if not (emsdk / ".emscripten").exists():
            run(sys.executable, "emsdk.py", "install", version, cwd=emsdk)
            run(sys.executable, "emsdk.py", "activate", version, cwd=emsdk)


def visual_studio(env):
    """The variables that a developer prompt of Visual Studio has."""
    program_files = os.environ.get("ProgramFiles(x86)", "C:/Program Files (x86)")
    finder = Path(program_files) / "Microsoft Visual Studio/Installer/vswhere.exe"
    found = subprocess.run(
        [finder, "-latest", "-version", "[17,18)", "-products", "*", "-format", "json", "-utf8",
         "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64"],
        capture_output=True, check=True,
    )  # fmt: skip
    installations = json.loads(found.stdout.decode("utf-8"))
    if not installations:
        sys.exit("Visual Studio 2022 with the C++ tools was not found")
    script = Path(installations[0]["installationPath"]) / "VC/Auxiliary/Build/vcvars64.bat"
    listing = subprocess.run(
        f'"{script}" -vcvars_ver=14.44 >nul && set', shell=True, capture_output=True, env=env, check=True
    )
    pairs = (line.split("=", 1) for line in listing.stdout.decode("oem").splitlines() if "=" in line)
    return dict(pairs)


def environment(preset):
    env = dict(os.environ)
    paths = [archive_folder("cmake") / "bin", archive_folder("ninja"), archive_folder("uv")]
    env["PATH"] = os.pathsep.join([*(str(path) for path in paths), env["PATH"]])
    env["VCPKG_ROOT"] = str(TOOLS / "vcpkg")
    env["VCPKG_DISABLE_METRICS"] = "1"
    if preset == "windows":
        env = visual_studio(env)
        env["VCPKG_ROOT"] = str(TOOLS / "vcpkg")
    elif preset == "browser":
        env["EMSDK"] = str(TOOLS / "emsdk")
        env["EM_CONFIG"] = str(TOOLS / "emsdk/.emscripten")
    return env


def build(preset):
    env = environment(preset)
    cmake = shutil.which("cmake", path=env["PATH"])
    ctest = shutil.which("ctest", path=env["PATH"])
    # QUARRY_BUILD moves the results, for example away from a slow shared folder.
    folder = Path(os.environ.get("QUARRY_BUILD", ROOT / "build")) / preset
    run(cmake, "--preset", preset, "-B", folder, env=env)
    run(cmake, "--build", folder, env=env)
    run(ctest, "--test-dir", folder, "--output-on-failure", "--no-tests=error", "-j", os.cpu_count(), env=env)


def main():
    match sys.argv[1:]:
        case ["setup", *targets]:
            setup(targets or [SYSTEM, "browser"])
        case ["build", preset]:
            build(preset)
        case ["run", *command]:
            env = environment(None)
            program = shutil.which(command[0], path=env["PATH"])
            sys.exit(subprocess.run([program or command[0], *command[1:]], env=env).returncode)
        case _:
            sys.exit(__doc__)


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""Create a complete source ZIP including submodule contents at pinned revisions."""
import argparse
import os
import re
import shutil
import subprocess
import zipfile
from pathlib import Path

EXCLUDED_DIRS = {".git", "build", "builds", "target", "node_modules", "__pycache__", ".cache", ".pytest_cache", "artifacts", "out", "dist"}
EXCLUDED_FILES = {"settings_ddnet.cfg", "settings_ddnet.cfg.bak", "autoexec.cfg", "crashlog.txt"}
KEY_SUFFIXES = {".jks", ".keystore", ".p12", ".pfx"}
SECRET_PATTERNS = [
    re.compile(rb"-----BEGIN (?:RSA |EC |OPENSSH |DSA )?PRIVATE KEY-----"),
    re.compile(rb"\b(?:gh[pousr]_[A-Za-z0-9_]{30,}|github_pat_[A-Za-z0-9_]{20,})\b"),
    re.compile(rb"\bAKIA[0-9A-Z]{16}\b"),
    re.compile(rb"\bxox[baprs]-[A-Za-z0-9-]{20,}\b"),
]


def selected(path, root):
    relative = path.relative_to(root)
    if any(part in EXCLUDED_DIRS for part in relative.parts):
        return False
    if path.name == ".git" or path.name in EXCLUDED_FILES or path.suffix.lower() in KEY_SUFFIXES:
        return False
    if path.suffix.lower() in {".log", ".dmp", ".pdb"}:
        return False
    return path.is_file() and not path.is_symlink()

def source_files(root):
    for current, directories, filenames in os.walk(root):
        directories[:] = [name for name in directories if name not in EXCLUDED_DIRS]
        current_path = Path(current)
        for filename in filenames:
            path = current_path / filename
            if path.suffix.lower() in KEY_SUFFIXES:
                raise SystemExit(f"signing key material is present in source checkout: {path.relative_to(root)}")
            if selected(path, root):
                yield path


def scan_file(path):
    with path.open("rb") as stream:
        overlap = b""
        while True:
            chunk = stream.read(1024 * 1024)
            if not chunk:
                return
            data = overlap + chunk
            for pattern in SECRET_PATTERNS:
                if pattern.search(data):
                    raise SystemExit(f"possible secret in source file: {path}")
            overlap = data[-256:]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo", required=True)
    parser.add_argument("--output", required=True)
    args = parser.parse_args()
    root = Path(args.repo).resolve()
    output = Path(args.output).resolve()
    output.parent.mkdir(parents=True, exist_ok=True)
    status = subprocess.run(["git", "-C", str(root), "submodule", "status", "--recursive"], capture_output=True, text=True, check=True).stdout
    unpinned = [line for line in status.splitlines() if line.startswith(("-", "+", "U"))]
    if unpinned:
        raise SystemExit("submodule checkout is not pinned/clean: " + " | ".join(unpinned))
    files = list(source_files(root))
    required = {
        "CMakeLists.txt", "scripts/android/cmake_android.sh",
        "src/engine/external/regex.cpp",
        "src/game/client/components/tclient/music_player/music_player.cpp",
    }
    if root.joinpath(".gitmodules").is_file():
        required.add(".gitmodules")
    included = {path.relative_to(root).as_posix() for path in files}
    missing = sorted(required - included)
    if missing:
        raise SystemExit("source archive is missing required inputs: " + ", ".join(missing))
    for path in files:
        scan_file(path)
    with zipfile.ZipFile(output, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6, allowZip64=True) as archive:
        for path in sorted(files):
            relative = path.relative_to(root).as_posix()
            info = zipfile.ZipInfo(relative)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = (0o100000 | (path.stat().st_mode & 0o777)) << 16
            with path.open("rb") as source, archive.open(info, "w") as destination:
                shutil.copyfileobj(source, destination, length=1024 * 1024)
        commit = subprocess.run(["git", "-C", str(root), "rev-parse", "HEAD"], capture_output=True, text=True, check=True).stdout.strip()
        archive.writestr("SOURCE-COMMIT.txt", commit + "\n")
        archive.writestr("SOURCE-SUBMODULES.txt", status)
    with zipfile.ZipFile(output) as archive:
        bad_member = archive.testzip()
        if bad_member:
            raise SystemExit(f"source ZIP integrity failed at {bad_member}")
        names = set(archive.namelist())
    if not required <= names or not {"SOURCE-COMMIT.txt", "SOURCE-SUBMODULES.txt"} <= names or len(names) < 1000:
        raise SystemExit(f"source ZIP appears incomplete: entries={len(names)}")
    print(f"source_archive={output} entries={len(names)}")


if __name__ == "__main__":
    main()

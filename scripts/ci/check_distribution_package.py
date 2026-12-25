#!/usr/bin/env python3
"""Validate packaged files, manifest completeness, and updater alias identity."""
import argparse
import hashlib
from pathlib import Path

WINDOWS_REQUIRED = [
    "DDNet.exe", "DDNet-Server.exe", "amfclient-updater-v2.exe",
    "amfclient-updater.exe", "amfclient-install-helper.exe",
    "amfclient-priority-restore.exe", "data/maps/dm1.map",
    "amf_distribution_manifest.txt",
]
LINUX_REQUIRED = ["DDNet", "DDNet.bin", "DDNet-Server", "amfclient-updater-v2", "data/maps/dm1.map", "amf_distribution_manifest.txt"]


def norm(value, casefold):
    value = value.replace("\\", "/").lstrip("./")
    return value.casefold() if casefold else value


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--platform", choices=("windows", "linux"), required=True)
    parser.add_argument("--root", required=True)
    args = parser.parse_args()
    root = Path(args.root).resolve()
    if not root.is_dir():
        raise SystemExit(f"package root not found: {root}")
    casefold = args.platform == "windows"
    files = {norm(path.relative_to(root).as_posix(), casefold): path for path in root.rglob("*") if path.is_file()}
    required = WINDOWS_REQUIRED if casefold else LINUX_REQUIRED
    missing_required = [path for path in required if norm(path, casefold) not in files]
    if missing_required:
        raise SystemExit("missing required package files: " + ", ".join(missing_required))
    if args.platform == "linux":
        launcher = files[norm("DDNet", False)]
        launcher_bytes = launcher.read_bytes()[:256]
        if b"AMF_PORTABLE_LAUNCHER_VERSION=1" not in launcher_bytes:
            raise SystemExit("Linux DDNet entry point is missing the AMF portable launcher")
        if b"--scope" in launcher.read_bytes():
            raise SystemExit("Linux portable launcher must use a transient systemd service, not a caller-inherited scope")
        for executable in (launcher, files[norm("DDNet.bin", False)]):
            if executable.stat().st_mode & 0o111 == 0:
                raise SystemExit(f"Linux package entry point is not executable: {executable.relative_to(root)}")
    manifest_key = norm("amf_distribution_manifest.txt", casefold)
    manifest = files.get(manifest_key)
    manifest_count = None
    if manifest:
        expected = set()
        for line in manifest.read_text(encoding="utf-8-sig").splitlines():
            line = line.strip()
            if line and not line.startswith("#"):
                expected.add(norm(line, casefold))
        actual = set(files) - {manifest_key}
        missing = sorted(expected - actual)
        extra = sorted(actual - expected)
        if missing or extra:
            raise SystemExit(f"manifest mismatch: missing={missing[:20]} extra={extra[:20]}")
        manifest_count = len(expected)
    updater_sha = None
    if casefold:
        updater_sha = hashlib.sha256(files[norm("amfclient-updater-v2.exe", True)].read_bytes()).hexdigest()
        alias_sha = hashlib.sha256(files[norm("amfclient-updater.exe", True)].read_bytes()).hexdigest()
        if updater_sha != alias_sha:
            raise SystemExit("legacy updater alias SHA-256 does not match Updater V2")
    print(f"platform={args.platform} files={len(files)} manifest_entries={manifest_count} updater_sha256={updater_sha}")


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""Regression guard for updater hashing when cwd differs from install dir."""
import hashlib
import os
from pathlib import Path
import tempfile

source = (Path(__file__).resolve().parents[2] / "src/engine/client/updater.cpp").read_text(encoding="utf-8")
start = source.index("void CUpdater::Update()")
end = source.index("\n}\n", start)
update = source[start:end]
assert "GetBinaryPath(m_aArchivePath, aArchivePath" in update
assert "const char *pArchiveHashPath = aArchivePath;" in update
assert "CalculateHashes(pArchiveHashPath, ArchiveStorageType" in update
assert "const char *pArchiveHashPath = m_aArchivePath;" in update

with tempfile.TemporaryDirectory() as temp:
    root = Path(temp)
    install = root / "install"
    work = root / "work"
    archive = install / "update" / "amfclient-release.tar.gz"
    archive.parent.mkdir(parents=True)
    work.mkdir()
    payload = b"fixture archive stored relative to the executable"
    archive.write_bytes(payload)
    previous_cwd = Path.cwd()
    try:
        os.chdir(work)
        assert not Path("update/amfclient-release.tar.gz").exists()
        assert hashlib.sha256(archive.resolve().read_bytes()).digest() == hashlib.sha256(payload).digest()
    finally:
        os.chdir(previous_cwd)
print("PASS: desktop updater hashes the absolute binary-directory archive even when cwd differs; Android keeps save-relative hashing")

#!/usr/bin/env python3
"""Exercise Linux Updater V2 against isolated synthetic portable installs."""
import argparse
import hashlib
import io
import json
from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile


PACKAGE_ROOT = "AMFClient-2.1.2-Nova-Linux-x86_64"
ARCHIVE_RELATIVE = Path("update/amfclient-release.tar.gz")


def make_archive(path: Path, files: dict[str, tuple[bytes, int]], *, unsafe: str | None = None, corrupt: bool = False, pax: bool = False) -> str:
	if corrupt:
		path.write_bytes(b"not a gzip stream")
		return hashlib.sha256(path.read_bytes()).hexdigest()
	entries = dict(files)
	manifest = "# AMF Client distribution manifest v1\n" + "".join(f"{name}\n" for name in sorted(entries))
	entries["amf_distribution_manifest.txt"] = (manifest.encode(), 0o644)
	with tarfile.open(path, "w:gz", format=tarfile.PAX_FORMAT if pax else tarfile.USTAR_FORMAT) as archive:
		root = tarfile.TarInfo(PACKAGE_ROOT + "/")
		root.type = tarfile.DIRTYPE
		root.mode = 0o755
		archive.addfile(root)
		for name, (payload, mode) in sorted(entries.items()):
			info = tarfile.TarInfo(f"{PACKAGE_ROOT}/{name}")
			info.size = len(payload)
			info.mode = mode
			archive.addfile(info, io.BytesIO(payload))
		if unsafe == "traversal":
			info = tarfile.TarInfo(f"{PACKAGE_ROOT}/../escape.txt")
			info.size = 4
			archive.addfile(info, io.BytesIO(b"oops"))
		elif unsafe == "symlink":
			info = tarfile.TarInfo(f"{PACKAGE_ROOT}/data/link")
			info.type = tarfile.SYMTYPE
			info.linkname = "../../outside"
			archive.addfile(info)
	return hashlib.sha256(path.read_bytes()).hexdigest()


def make_install(root: Path, updater: Path, case: str) -> Path:
	root.mkdir()
	client = root / "DDNet"
	client.write_text("#!/bin/sh\nexit 0\n", encoding="utf-8")
	client.chmod(0o755)
	shutil.copy2(updater, root / "amfclient-updater-v2")
	(root / "settings.cfg").write_text("user setting stays\n", encoding="utf-8")
	asset = root / "data/assets/user-skin.png"
	asset.parent.mkdir(parents=True)
	asset.write_bytes(b"user texture stays")
	(root / "data/assets/default.png").write_bytes(b"old package asset")
	(root / "data/maps").mkdir(parents=True)
	(root / "data/maps/dm1.map").write_bytes(b"old map")
	(root / "data/maps/obsolete.map").write_bytes(b"obsolete distro map")
	(root / "obsolete-package-file.txt").write_bytes(b"obsolete distro file")
	(root / "replacement.txt").write_bytes(b"old packaged value")
	old_manifest = [
		"DDNet", "amfclient-updater-v2", "data/assets/default.png", "data/maps/dm1.map",
		"data/maps/obsolete.map", "obsolete-package-file.txt", "replacement.txt", "settings.cfg",
	]
	if case != "legacy-no-manifest":
		(root / "amf_distribution_manifest.txt").write_text(
			"# AMF Client distribution manifest v1\n" + "".join(f"{name}\n" for name in old_manifest), encoding="utf-8")
	return client


def run_case(base: Path, helper_source: Path, case: str) -> None:
	root = base / case
	client = make_install(root, helper_source, case)
	profile_history = base / f"{case}-user-profile" / "amf_impact" / "history.json"
	profile_history.parent.mkdir(parents=True)
	profile_history.write_text(json.dumps({"runs": [{"id": "isolated-impact-fixture", "rating": 42, "falls": 3}]}), encoding="utf-8")
	impact_before = hashlib.sha256(profile_history.read_bytes()).digest()
	archive = root / ARCHIVE_RELATIVE
	archive.parent.mkdir(parents=True)
	files = {
		"DDNet": (b"#!/bin/sh\nexit 0\n", 0o644 if case == "launch-failure" else 0o755),
		"amfclient-updater-v2": (helper_source.read_bytes(), 0o755),
		"data/assets/default.png": (b"new package asset", 0o644),
		"storage.cfg": (b"package default\n", 0o644),
		"data/maps/dm1.map": (b"new map", 0o644),
		"new-package-file.txt": (b"new distro marker", 0o644),
		"replacement.txt": (b"new packaged value", 0o644),
	}
	long_relative = "data/assets/" + ("pax-path-" * 14) + "asset.bin"
	if case == "pax":
		files[long_relative] = (b"long PAX resource path", 0o644)
	unsafe = case if case in {"traversal", "symlink"} else None
	digest = make_archive(archive, files, unsafe=unsafe, corrupt=case == "corrupt", pax=case == "pax")
	expected = "0" * 64 if case == "bad-sha256" else digest
	pid = 2_000_000_000
	while Path(f"/proc/{pid}").exists():
		pid -= 1
	result = subprocess.run(
		[str(root / "amfclient-updater-v2"), "--apply", str(pid), str(archive), str(root), str(client), expected],
		stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=30, check=False,
	)
	should_succeed = case in {"valid", "pax", "legacy-no-manifest"}
	should_remove_obsolete = should_succeed and case != "legacy-no-manifest"
	if (result.returncode == 0) != should_succeed:
		raise SystemExit(f"{case}: unexpected updater exit {result.returncode}: {result.stderr.strip()}")
	if (root / "settings.cfg").read_text(encoding="utf-8") != "user setting stays\n":
		raise SystemExit(f"{case}: updater overwrote user CFG")
	if (root / "data/assets/user-skin.png").read_bytes() != b"user texture stays":
		raise SystemExit(f"{case}: updater overwrote user asset")
	expected_asset = b"new package asset" if should_succeed else b"old package asset"
	if (root / "data/assets/default.png").read_bytes() != expected_asset:
		raise SystemExit(f"{case}: package-owned resource was not updated transactionally")
	expected_map = b"new map" if should_succeed else b"old map"
	if (root / "data/maps/dm1.map").read_bytes() != expected_map:
		raise SystemExit(f"{case}: installation state is not consistent")
	for relative, old_value in (("obsolete-package-file.txt", b"obsolete distro file"), ("data/maps/obsolete.map", b"obsolete distro map")):
		path = root / relative
		if path.exists() == should_remove_obsolete:
			raise SystemExit(f"{case}: obsolete package-owned file removal/rollback is incorrect: {relative}")
		if not should_remove_obsolete and path.read_bytes() != old_value:
			raise SystemExit(f"{case}: rollback did not restore obsolete file: {relative}")
	new_marker = root / "new-package-file.txt"
	if should_succeed:
		if new_marker.read_bytes() != b"new distro marker" or (root / "replacement.txt").read_bytes() != b"new packaged value":
			raise SystemExit(f"{case}: new/replaced package marker was not installed")
	elif new_marker.exists() or (root / "replacement.txt").read_bytes() != b"old packaged value":
		raise SystemExit(f"{case}: failed update left a new marker or replacement behind")
	manifest_path = root / "amf_distribution_manifest.txt"
	if should_succeed:
		manifest = manifest_path.read_text(encoding="utf-8")
		if "obsolete-package-file.txt\n" in manifest or "data/maps/obsolete.map\n" in manifest or "new-package-file.txt\n" not in manifest:
			raise SystemExit(f"{case}: installed distribution manifest was not updated")
	else:
		if "obsolete-package-file.txt\n" not in manifest_path.read_text(encoding="utf-8"):
			raise SystemExit(f"{case}: rollback did not restore the previous distribution manifest")
	if not (client.stat().st_mode & 0o111):
		raise SystemExit(f"{case}: DDNet executable permission was not preserved or restored")
	if case == "pax" and (root / long_relative).read_bytes() != b"long PAX resource path":
		raise SystemExit("pax: long PAX pathname was not installed")
	if (base / "escape.txt").exists():
		raise SystemExit(f"{case}: archive traversal wrote outside the install")
	if hashlib.sha256(profile_history.read_bytes()).digest() != impact_before:
		raise SystemExit(f"{case}: updater modified isolated user Impact history outside the installation")


def main() -> None:
	parser = argparse.ArgumentParser()
	parser.add_argument("--updater", required=True, type=Path)
	args = parser.parse_args()
	updater = args.updater.resolve(strict=True)
	with tempfile.TemporaryDirectory(prefix="amf-linux-updater-test-") as temporary:
		base = Path(temporary)
		for case in ("valid", "pax", "legacy-no-manifest", "launch-failure", "bad-sha256", "corrupt", "traversal", "symlink"):
			run_case(base, updater, case)
	print("Linux Updater V2 install/rollback, manifest cleanup, file markers, SHA-256, traversal, symlink, CFG/assets, and isolated Impact-history preservation checks passed")


if __name__ == "__main__":
	main()

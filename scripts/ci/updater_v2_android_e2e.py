#!/usr/bin/env python3
"""Exercise Android Updater V2 through AMF UI and the system package installer."""
import argparse
import hashlib
import re
import subprocess
import time
import xml.etree.ElementTree as ET
from pathlib import Path


ADB = "adb"
PACKAGE = "org.amfclient.nova"
ACTIVITY = f"{PACKAGE}/{PACKAGE}.ClientActivity"


def run(*args: str, check: bool = True) -> str:
	result = subprocess.run([ADB, *args], check=check, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
	return result.stdout.strip()


def digest(path: Path) -> str:
	hasher = hashlib.sha256()
	with path.open("rb") as source:
		for chunk in iter(lambda: source.read(1024 * 1024), b""):
			hasher.update(chunk)
	return hasher.hexdigest()


def screenshot(evidence: Path, label: str) -> tuple[int, int]:
	remote = "/sdcard/amf-updater-v2-e2e.png"
	local = evidence / f"{label}.png"
	run("shell", "screencap", "-p", remote)
	run("pull", remote, str(local))
	data = local.read_bytes()
	if len(data) < 24 or data[:8] != b"\x89PNG\r\n\x1a\n":
		raise RuntimeError("Android screenshot is not a valid PNG")
	return int.from_bytes(data[16:20], "big"), int.from_bytes(data[20:24], "big")


def click_update_button(evidence: Path, label: str) -> None:
	width, height = screenshot(evidence, label)
	if width < 500 or height < 400:
		raise RuntimeError(f"Unexpected Android render size {width}x{height}")
	# Match CMenusStart's virtual layout: the button center is at
	# (screen.w - 135, 54) after the 10-unit outer menu margin. The UI uses
	# a 600-unit virtual height at 100% scale in the seeded profile.
	pixel_per_ui_unit = height / 600.0
	x = round(width - 135.0 * pixel_per_ui_unit)
	y = round(54.0 * pixel_per_ui_unit)
	run("shell", "input", "tap", str(x), str(y))
	time.sleep(1)


def count_lines(path: Path, marker: str) -> int:
	try:
		return sum(marker in line for line in path.read_text(encoding="utf-8").splitlines())
	except FileNotFoundError:
		return 0


def wait_count(path: Path, marker: str, minimum: int, timeout: int) -> None:
	deadline = time.monotonic() + timeout
	while time.monotonic() < deadline:
		if count_lines(path, marker) >= minimum:
			return
		time.sleep(0.25)
	raise RuntimeError(f"Timed out waiting for fixture request: {marker}")


def wait_asset(path: Path, fixture_log: Path, target_size: int, timeout: int, evidence: Path) -> bool:
	deadline = time.monotonic() + timeout
	progress_seen = False
	while time.monotonic() < deadline:
		try:
			size = path.stat().st_size
			if 0 < size < target_size and not progress_seen:
				progress_seen = True
				screenshot(evidence, "download-progress")
		except FileNotFoundError:
			pass
		if count_lines(fixture_log, "asset-complete mode=normal"):
			return progress_seen
		time.sleep(0.25)
	raise RuntimeError("Timed out waiting for Android update APK download")


def accessible_nodes() -> list[ET.Element]:
	remote = "/sdcard/amf-updater-window.xml"
	local = Path("amf-updater-window.xml")
	try:
		run("shell", "uiautomator", "dump", remote)
		run("pull", remote, str(local))
		return list(ET.parse(local).getroot().iter("node"))
	finally:
		local.unlink(missing_ok=True)


def tap_accessible_text(phrase: str) -> bool:
	needle = phrase.casefold()
	for node in accessible_nodes():
		if node.attrib.get("clickable") != "true" and node.attrib.get("checkable") != "true":
			continue
		label = " ".join((node.attrib.get("text", ""), node.attrib.get("content-desc", ""))).casefold()
		if needle not in label:
			continue
		match = re.fullmatch(r"\[(\d+),(\d+)\]\[(\d+),(\d+)\]", node.attrib.get("bounds", ""))
		if not match:
			continue
		x1, y1, x2, y2 = map(int, match.groups())
		run("shell", "input", "tap", str((x1 + x2) // 2), str((y1 + y2) // 2))
		return True
	return False


def wait_and_tap_installer(timeout: int, evidence: Path) -> None:
	deadline = time.monotonic() + timeout
	while time.monotonic() < deadline:
		nodes = accessible_nodes()
		labels = [" ".join((n.attrib.get("text", ""), n.attrib.get("content-desc", ""))).casefold() for n in nodes]
		if any("allow from this source" in label for label in labels):
			if tap_accessible_text("Allow from this source"):
				for _ in range(20):
					if "allow" in run("shell", "appops", "get", PACKAGE, "REQUEST_INSTALL_PACKAGES").casefold():
						break
					time.sleep(0.5)
				run("shell", "input", "keyevent", "4")
				time.sleep(2)
				continue
		for phrase in ("Install", "Update"):
			if any(phrase.casefold() in label for label in labels) and tap_accessible_text(phrase):
				screenshot(evidence, "installer-confirmation")
				return
		time.sleep(1)
	raise RuntimeError("Android system install permission/confirmation UI did not appear")


def wait_and_tap_open(timeout: int, evidence: Path) -> None:
	deadline = time.monotonic() + timeout
	while time.monotonic() < deadline:
		if tap_accessible_text("Open"):
			screenshot(evidence, "installer-complete")
			return
		time.sleep(1)
	raise RuntimeError("Android installer did not expose its Open action")


def remote_hash(path: str) -> str:
	return run("shell", "sha256sum", path).split()[0]


def main() -> None:
	parser = argparse.ArgumentParser()
	parser.add_argument("--base-apk", required=True, type=Path)
	parser.add_argument("--target-apk", required=True, type=Path)
	parser.add_argument("--evidence", required=True, type=Path)
	parser.add_argument("--fixture-mode-file", required=True, type=Path)
	args = parser.parse_args()
	args.evidence.mkdir(parents=True, exist_ok=True)
	args.fixture_mode_file.write_text("normal\n", encoding="ascii")
	fixture_log = args.fixture_mode_file.with_name("fixture-server.log")
	base_files = f"/sdcard/Android/data/{PACKAGE}/files"
	user_root = f"{base_files}/user"

	run("wait-for-device")
	run("install", str(args.base_apk))
	run("shell", "settings", "put", "secure", "immersive_mode_confirmations", "confirmed")
	run("root")
	run("wait-for-device")
	markers = {
		"settings_ddnet.cfg": 'cl_show_welcome 0\ncl_dummy 1\ncl_showhud 1\nbind x "+hook"\n# updater-v2-e2e marker\n',
		"settings_amfclient.cfg": "amf_client_info_agreement_revision 2\namf_show_client_info_on_start 0\namf_music_player 0\nui_scale 100\n# updater-v2-e2e marker\n",
		"amf_hud_layout.cfg": "# updater-v2-e2e HUD marker\n",
		"amf_impact/history.json": '{"schema_version":1,"runs":[]}\n',
		"amf_impact/history.json.bak": '{"schema_version":1,"runs":[]}\n',
	}
	run("shell", "mkdir", "-p", user_root)
	for name, content in markers.items():
		local = args.evidence / name
		local.parent.mkdir(parents=True, exist_ok=True)
		local.write_text(content, encoding="utf-8")
		remote = f"{user_root}/{name}"
		run("shell", "mkdir", "-p", str(Path(remote).parent).replace("\\", "/"))
		run("push", str(local), remote)
	asset_marker = f"{base_files}/data/assets/amf-updater-e2e-user-asset.marker"
	run("shell", "mkdir", "-p", f"{base_files}/data/assets")
	(args.evidence / "user-asset.marker").write_text("private user asset\n", encoding="utf-8")
	run("push", str(args.evidence / "user-asset.marker"), asset_marker)
	marker_hashes = {name: remote_hash(f"{user_root}/{name}") for name in markers}
	asset_hash = remote_hash(asset_marker)
	base_info = run("shell", "dumpsys", "package", PACKAGE)
	base_match = re.search(r"versionCode=(\d+)", base_info)
	if not base_match:
		raise RuntimeError("Could not read base Android versionCode")
	base_code = int(base_match.group(1))
	run("unroot")
	run("wait-for-device")
	run("logcat", "-c")
	version_marker = count_lines(fixture_log, "release-list mode=normal")
	run("shell", "am", "start", "-W", "-n", ACTIVITY)
	time.sleep(8)
	screenshot(args.evidence, "start-screen")
	try:
		wait_count(fixture_log, "release-list mode=normal", version_marker + 1, 45)
	except RuntimeError:
		click_update_button(args.evidence, "check-for-updates")
		wait_count(fixture_log, "release-list mode=normal", version_marker + 1, 45)
	time.sleep(3)
	click_update_button(args.evidence, "download-update")
	update_path = f"{user_root}/update/amfclient-release.apk"
	progress_seen = wait_asset(update_path, fixture_log, args.target_apk.stat().st_size, 240, args.evidence)
	if not progress_seen:
		raise RuntimeError("Android update download finished without observing intermediate progress")
	if remote_hash(update_path) != digest(args.target_apk):
		raise RuntimeError("Downloaded Android APK SHA-256 differs from the trusted test asset")
	screenshot(args.evidence, "download-ready")
	time.sleep(2)
	click_update_button(args.evidence, "apply-update")
	wait_and_tap_installer(150, args.evidence)
	wait_and_tap_open(150, args.evidence)
	time.sleep(8)
	run("shell", "am", "start", "-W", "-n", ACTIVITY)
	time.sleep(5)
	screenshot(args.evidence, "updated-client")
	package_info = run("shell", "dumpsys", "package", PACKAGE)
	match = re.search(r"versionCode=(\d+)", package_info)
	if not match or int(match.group(1)) <= base_code:
		raise RuntimeError("Installed Android versionCode did not advance")
	installed_path = run("shell", "pm", "path", PACKAGE).split(":", 1)[-1]
	run("root")
	run("wait-for-device")
	local_apk = args.evidence / "installed-updated.apk"
	run("pull", installed_path, str(local_apk))
	installed_sha = digest(local_apk)
	local_apk.unlink()
	if installed_sha != digest(args.target_apk):
		raise RuntimeError("Installed Android APK bytes differ from the downloaded update APK")
	for name, expected in marker_hashes.items():
		if remote_hash(f"{user_root}/{name}") != expected:
			raise RuntimeError(f"Private Android app-scoped data changed: {name}")
	if remote_hash(asset_marker) != asset_hash:
		raise RuntimeError("Private Android user asset changed during update")
	run("unroot")
	run("wait-for-device")
	pid = run("shell", "pidof", PACKAGE, check=False)
	if not pid:
		run("shell", "am", "start", "-W", "-n", ACTIVITY)
		pid = run("shell", "pidof", PACKAGE, check=False)
	if not pid:
		raise RuntimeError("Updated Android client did not remain running")
	request_marker = count_lines(fixture_log, "release-list mode=normal")
	click_update_button(args.evidence, "check-current-version")
	wait_count(fixture_log, "release-list mode=normal", request_marker + 1, 60)
	time.sleep(3)
	screenshot(args.evidence, "up-to-date")
	if count_lines(fixture_log, "asset-complete mode=normal") != 1:
		raise RuntimeError("Client attempted another asset download after update")
	logcat = run("logcat", "-d", "-v", "threadtime")
	(args.evidence / "logcat.txt").write_text(logcat, encoding="utf-8")
	if re.search(r"FATAL EXCEPTION|Fatal signal|SIGSEGV|ANR in org\.amfclient\.nova", logcat, re.I):
		raise RuntimeError("Android logcat contains a fatal or ANR marker")
	(args.evidence / "installed-version.txt").write_text(package_info[:5000], encoding="utf-8")
	(args.evidence / "result.txt").write_text(
		f"PASS: actual AMF UI check/download/apply flow; Android system installer confirmation and Open used; "
		f"package {PACKAGE}, versionCode {match.group(1)}, installed APK SHA-256 {installed_sha}; "
		"private app-scoped CFG/HUD/Impact marker hashes and user asset preserved; app process running; post-update check completed without another asset download.\n",
		encoding="utf-8")


if __name__ == "__main__":
	main()

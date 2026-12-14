#!/usr/bin/env python3
"""Exercise Android Updater V2 through AMF buttons and Android's installer UI."""
import argparse
import hashlib
import re
import subprocess
import tempfile
import time
from pathlib import Path
import xml.etree.ElementTree as ET

import pytesseract
from PIL import Image


ADB = "adb"


def run(*args: str, check: bool = True) -> str:
	result = subprocess.run([ADB, *args], check=check, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
	return result.stdout.strip()


def screen(evidence: Path, label: str) -> tuple[str, list[tuple[str, int, int, int, int]]]:
	remote = "/sdcard/amf-updater-e2e.png"
	run("shell", "screencap", "-p", remote)
	local = evidence / f"{label}.png"
	run("pull", remote, str(local))
	image = Image.open(local)
	data = pytesseract.image_to_data(image, output_type=pytesseract.Output.DICT, config="--psm 6")
	words = []
	for i, value in enumerate(data["text"]):
		value = value.strip()
		if value:
			words.append((value, data["left"][i], data["top"][i], data["width"][i], data["height"][i]))
	return " ".join(item[0] for item in words), words


def tap_text(words: list[tuple[str, int, int, int, int]], phrase: str) -> bool:
	needle = phrase.lower().split()
	normalized = [(item[0].lower().strip(".,:;%()[]"), *item[1:]) for item in words]
	for start in range(len(normalized)):
		group = normalized[start:start + len(needle)]
		if [item[0] for item in group] == needle:
			x = round(sum(item[1] + item[3] / 2 for item in group) / len(group))
			y = round(sum(item[2] + item[4] / 2 for item in group) / len(group))
			run("shell", "input", "tap", str(x), str(y))
			return True
	return False


def tap_accessible_text(phrase: str) -> bool:
	"""Prefer Android's real clickable accessibility node for system dialogs."""
	remote = "/sdcard/amf-updater-window.xml"
	local = Path(tempfile.gettempdir()) / "amf-updater-window.xml"
	try:
		run("shell", "uiautomator", "dump", remote)
		run("pull", remote, str(local))
		root = ET.parse(local).getroot()
		needle = phrase.casefold()
		for node in root.iter("node"):
			if node.attrib.get("clickable") != "true":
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
	finally:
		local.unlink(missing_ok=True)
	return False


def wait_text(evidence: Path, phrase: str, timeout: int, label: str, tap: bool = False) -> str:
	deadline = time.monotonic() + timeout
	iteration = 0
	last = ""
	while time.monotonic() < deadline:
		last, words = screen(evidence, f"{label}-{iteration:03d}")
		iteration += 1
		if phrase.lower() in last.lower():
			if not tap or tap_text(words, phrase):
				return last
		time.sleep(1)
	raise RuntimeError(f"Timed out waiting for Android UI text {phrase!r}; last OCR: {last[:500]}")


def wait_text_any(evidence: Path, phrases: tuple[str, ...], timeout: int, label: str) -> str:
	deadline = time.monotonic() + timeout
	iteration = 0
	last = ""
	while time.monotonic() < deadline:
		last, _ = screen(evidence, f"{label}-{iteration:03d}")
		iteration += 1
		if any(phrase.lower() in last.lower() for phrase in phrases):
			return last
		time.sleep(1)
	raise RuntimeError(f"Timed out waiting for Android UI text {phrases!r}; last OCR: {last[:500]}")


def wait_for_update_screen(evidence: Path, timeout: int) -> None:
	"""Dismiss first-run UI through its visible buttons, then wait for updater UI."""
	deadline = time.monotonic() + timeout
	iteration = 0
	last = ""
	while time.monotonic() < deadline:
		last, words = screen(evidence, f"start-screen-{iteration:03d}")
		iteration += 1
		if "Check for updates" in last:
			return
		for phrase in ("Ok", "Continue", "Close"):
			if phrase.lower() in last.lower() and tap_text(words, phrase):
				time.sleep(1)
				break
		else:
			markers = ("english", "deutsch", "español", "català", "dansk", "bosanski")
			if sum(marker in last.casefold() for marker in markers) >= 3:
				width, height = Image.open(evidence / f"start-screen-{iteration - 1:03d}.png").size
				run("shell", "input", "tap", str(round(width * 0.5)), str(round(height * 0.68)))
				time.sleep(1)
			else:
				time.sleep(1)
	raise RuntimeError(f"Timed out waiting for the AMF update screen; last OCR: {last[:500]}")


def wait_install_ui(evidence: Path, timeout: int) -> None:
	deadline = time.monotonic() + timeout
	iteration = 0
	last = ""
	while time.monotonic() < deadline:
		last, words = screen(evidence, f"installer-{iteration:03d}")
		iteration += 1
		if "allow from this source" in last.lower() and tap_text(words, "Allow from this source"):
			for _ in range(15):
				if "allow" in run("shell", "appops", "get", "org.amfclient.nova", "REQUEST_INSTALL_PACKAGES").lower():
					break
				time.sleep(1)
			run("shell", "input", "keyevent", "4")
			time.sleep(2)
			continue
		for phrase in ("Install", "Update"):
			if phrase.lower() in last.lower() and (tap_accessible_text(phrase) or tap_text(words, phrase)):
				return
		time.sleep(1)
	raise RuntimeError(f"Timed out waiting for Android's install permission or package installer; last OCR: {last[:500]}")


def main() -> None:
	parser = argparse.ArgumentParser()
	parser.add_argument("--base-apk", required=True, type=Path)
	parser.add_argument("--target-apk", required=True, type=Path)
	parser.add_argument("--evidence", required=True, type=Path)
	parser.add_argument("--fixture-mode-file", required=True, type=Path)
	args = parser.parse_args()
	args.evidence.mkdir(parents=True, exist_ok=True)
	args.fixture_mode_file.parent.mkdir(parents=True, exist_ok=True)
	mode_tmp = args.fixture_mode_file.with_suffix(args.fixture_mode_file.suffix + ".tmp")
	mode_tmp.write_text("bad-digest\n", encoding="ascii")
	mode_tmp.replace(args.fixture_mode_file)
	package = "org.amfclient.nova"
	activity = "org.amfclient.nova/org.amfclient.nova.ClientActivity"
	base_files = "/sdcard/Android/data/org.amfclient.nova/files"
	run("wait-for-device")
	run("install", str(args.base_apk))
	run("shell", "settings", "put", "secure", "immersive_mode_confirmations", "confirmed")
	run("shell", "am", "start", "-W", "-n", activity)
	time.sleep(35)
	for key in ("4", "4", "66", "67"):
		run("shell", "input", "keyevent", key)
		time.sleep(1)
	run("shell", "am", "force-stop", package)

	# The emulator is a disposable, rootable AOSP image. Seed the actual private
	# app-scoped storage used by SDL and verify these exact files after install.
	run("root")
	run("wait-for-device")
	run("shell", "mkdir", "-p", f"{base_files}/user")
	markers = {
		"settings.cfg": 'cl_dummy 1\ncl_showhud 1\nbind x "+hook"\n# updater-v2-e2e marker\n',
		"settings_amfclient.cfg": "amf_music_player 0\namf_ui_scale 85\n# updater-v2-e2e marker\n",
		"amf_hud_layout.cfg": "# updater-v2-e2e HUD marker\n",
		"amf_impact/history.json": '{"schema_version":1,"runs":[]}\n',
		"amf_impact/history.json.bak": '{"schema_version":1,"runs":[]}\n',
	}
	remote_dir = f"{base_files}/user"
	for name, content in markers.items():
		local = args.evidence / name
		local.parent.mkdir(parents=True, exist_ok=True)
		local.write_text(content, encoding="utf-8")
		remote = f"{remote_dir}/{name}"
		run("shell", "mkdir", "-p", str(Path(remote).parent).replace("\\", "/"))
		run("push", str(local), remote)
	asset_marker = f"{base_files}/data/assets/amf-updater-e2e-user-asset.marker"
	run("shell", "mkdir", "-p", f"{base_files}/data/assets")
	(args.evidence / "user-asset.marker").write_text("private user asset\n", encoding="utf-8")
	run("push", str(args.evidence / "user-asset.marker"), asset_marker)

	def remote_hash(path: str) -> str:
		return run("shell", "sha256sum", path).split()[0]

	marker_hashes = {name: remote_hash(f"{remote_dir}/{name}") for name in markers}
	asset_hash = remote_hash(asset_marker)
	# Restore the emulator shell user after seeding, so the application and
	# installer are exercised with ordinary app UID permissions.
	run("unroot")
	run("wait-for-device")
	run("shell", "am", "start", "-W", "-n", activity)
	run("logcat", "-c")

	wait_for_update_screen(args.evidence, 120)
	wait_text(args.evidence, "Check for updates", 30, "check-button", tap=True)
	wait_text(args.evidence, "is available", 60, "release-available")
	wait_text(args.evidence, "Download update", 30, "download-button", tap=True)
	wait_text(args.evidence, "Update failed", 90, "bad-digest-rejected")
	base_package_info = run("shell", "dumpsys", "package", package)
	base_code_match = re.search(r"versionCode=(\d+)", base_package_info)
	if not base_code_match or int(base_code_match.group(1)) != 20021:
		raise RuntimeError("Bad SHA-256 handling changed or removed the installed base Android package")
	mode_tmp.write_text("interrupted\n", encoding="ascii")
	mode_tmp.replace(args.fixture_mode_file)
	time.sleep(4.2)
	wait_text(args.evidence, "Check for updates", 30, "check-after-bad-digest", tap=True)
	wait_text(args.evidence, "is available", 60, "release-redetected")
	wait_text(args.evidence, "Download update", 30, "download-interrupted", tap=True)
	wait_text(args.evidence, "Update failed", 90, "interrupted-download-rejected")
	base_package_info = run("shell", "dumpsys", "package", package)
	base_code_match = re.search(r"versionCode=(\d+)", base_package_info)
	if not base_code_match or int(base_code_match.group(1)) != 20021:
		raise RuntimeError("Interrupted-download handling changed or removed the installed base Android package")
	mode_tmp.write_text("normal\n", encoding="ascii")
	mode_tmp.replace(args.fixture_mode_file)
	time.sleep(4.2)  # updater's normal user-triggered check cooldown
	wait_text(args.evidence, "Check for updates", 30, "check-after-download-failures", tap=True)
	wait_text(args.evidence, "is available", 60, "release-redetected-after-failures")
	wait_text(args.evidence, "Download update", 30, "download-button-valid", tap=True)
	wait_text(args.evidence, "Downloading update", 30, "download-progress")
	wait_text_any(args.evidence, ("Update is ready", "Update ready"), 360, "download-ready")
	wait_text(args.evidence, "Restart and update", 30, "apply-button", tap=True)

	# First-time Android package installation permission is explicitly granted
	# through Settings UI; the APK is still handed to the normal package installer.
	wait_install_ui(args.evidence, 120)
	wait_text(args.evidence, "Open", 120, "install-complete")
	if not tap_accessible_text("Open"):
		_, words = screen(args.evidence, "install-complete-button")
		if not tap_text(words, "Open"):
			raise RuntimeError("Android installer showed completion but no Open button could be activated")
	run("shell", "am", "start", "-W", "-n", activity)
	wait_text(args.evidence, "2.1.1", 120, "updated-client")

	run("root")
	run("wait-for-device")
	for name, expected in marker_hashes.items():
		if remote_hash(f"{remote_dir}/{name}") != expected:
			raise RuntimeError(f"Private Android user data changed during update: {name}")
	if remote_hash(asset_marker) != asset_hash:
		raise RuntimeError("Private Android user asset changed during update")
	run("unroot")
	run("wait-for-device")
	package_info = run("shell", "dumpsys", "package", package)
	match = re.search(r"versionCode=(\d+)", package_info)
	if not match:
		raise RuntimeError("Could not read installed Android versionCode")
	(args.evidence / "installed-version.txt").write_text(package_info[:5000], encoding="utf-8")
	if int(match.group(1)) <= 20021:
		raise RuntimeError(f"Installed versionCode did not advance: {match.group(1)}")
	run("root")
	run("wait-for-device")
	installed_apk = run("shell", "pm", "path", package).split(":", 1)[-1]
	local_installed_apk = args.evidence / "installed-base.apk"
	run("pull", installed_apk, str(local_installed_apk))
	installed_sha = hashlib.sha256(local_installed_apk.read_bytes()).hexdigest()
	target_sha = hashlib.sha256(args.target_apk.read_bytes()).hexdigest()
	if installed_sha != target_sha:
		raise RuntimeError("Installed APK bytes do not match the downloaded update APK")
	local_installed_apk.unlink()
	run("unroot")
	run("wait-for-device")
	wait_text(args.evidence, "Check for updates", 60, "check-current-version", tap=True)
	wait_text(args.evidence, "up to date", 60, "no-repeat-update")
	logcat = run("logcat", "-d", "-v", "threadtime")
	(args.evidence / "logcat.txt").write_text(logcat, encoding="utf-8")
	if re.search(r"FATAL EXCEPTION|Fatal signal|SIGSEGV|ANR in org\.amfclient\.nova", logcat, re.I):
		raise RuntimeError("Android logcat contains a fatal or ANR marker")
	(args.evidence / "result.txt").write_text(
		f"PASS: AMF UI rejected bad SHA-256 and interrupted download without changing base version; then downloaded and verified update; system install confirmation used; "
		f"package {package}; installed versionCode {match.group(1)}; installed APK SHA-256 {installed_sha}; "
		f"private CFG/HUD/Impact marker hashes and asset preserved.\n",
		encoding="utf-8")


if __name__ == "__main__":
	main()

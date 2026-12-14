#!/usr/bin/env python3
"""Drive the AMF update buttons in a disposable Windows/Linux CI desktop."""
import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time

import pyautogui
import pytesseract
from pytesseract import Output

if os.name == "nt" and not shutil.which("tesseract"):
	for candidate in (Path(os.environ.get("ProgramFiles", "C:/Program Files")) / "Tesseract-OCR/tesseract.exe",
		Path(os.environ.get("ProgramFiles(x86)", "C:/Program Files (x86)")) / "Tesseract-OCR/tesseract.exe"):
		if candidate.is_file():
			pytesseract.pytesseract.tesseract_cmd = str(candidate)
			break


def digest(path: Path) -> str:
	hash_value = hashlib.sha256()
	with path.open("rb") as stream:
		for chunk in iter(lambda: stream.read(1024 * 1024), b""):
			hash_value.update(chunk)
	return hash_value.hexdigest()


def read_screen(directory: Path, name: str) -> tuple[str, object]:
	image = pyautogui.screenshot()
	image.save(directory / f"{name}.png")
	data = pytesseract.image_to_data(image, output_type=Output.DICT, config="--psm 6")
	words = []
	for i, word in enumerate(data["text"]):
		word = word.strip()
		if word:
			words.append((word, data["left"][i], data["top"][i], data["width"][i], data["height"][i]))
	return " ".join(word[0] for word in words), words


def click_text(words: list, phrase: str) -> bool:
	needle = phrase.lower().split()
	normalized = [(word[0].lower().strip(".,:;%()[]"), *word[1:]) for word in words]
	for start in range(len(normalized)):
		if [word[0] for word in normalized[start:start + len(needle)]] == needle:
			group = normalized[start:start + len(needle)]
			x = round(sum(item[1] + item[3] / 2 for item in group) / len(group))
			y = round(sum(item[2] + item[4] / 2 for item in group) / len(group))
			pyautogui.click(x, y)
			return True
	return False


def click_first_run_language_ok(text: str) -> bool:
	"""Confirm the centered OK button when OCR misses its short label."""
	markers = ("english", "deutsch", "español", "català", "dansk", "bosanski")
	if sum(marker in text.casefold() for marker in markers) < 3:
		return False
	width, height = pyautogui.size()
	pyautogui.click(round(width * 0.5), round(height * 0.68))
	return True


def wait_for(directory: Path, phrase: str, timeout: int, stem: str) -> tuple[str, list]:
	deadline = time.monotonic() + timeout
	index = 0
	last_text = ""
	last_words = []
	while time.monotonic() < deadline:
		last_text, last_words = read_screen(directory, f"{stem}-{index:03d}")
		index += 1
		if phrase.lower() in last_text.lower():
			return last_text, last_words
		time.sleep(0.8)
	raise RuntimeError(f"Timed out waiting for UI text {phrase!r}; last OCR: {last_text[:500]}")


def wait_for_any(directory: Path, phrases: tuple[str, ...], timeout: int, stem: str) -> tuple[str, list]:
	deadline = time.monotonic() + timeout
	index = 0
	last_text = ""
	last_words = []
	while time.monotonic() < deadline:
		last_text, last_words = read_screen(directory, f"{stem}-{index:03d}")
		index += 1
		if any(phrase.lower() in last_text.lower() for phrase in phrases):
			return last_text, last_words
		time.sleep(0.8)
	raise RuntimeError(f"Timed out waiting for UI text {phrases!r}; last OCR: {last_text[:500]}")


def click_until(directory: Path, phrase: str, timeout: int, stem: str) -> None:
	deadline = time.monotonic() + timeout
	index = 0
	while time.monotonic() < deadline:
		text, words = read_screen(directory, f"{stem}-{index:03d}")
		index += 1
		if phrase.lower() in text.lower() and click_text(words, phrase):
			return
		time.sleep(0.8)
	raise RuntimeError(f"Timed out waiting to click {phrase!r}")


def main() -> None:
	parser = argparse.ArgumentParser()
	parser.add_argument("--client", required=True, type=Path)
	parser.add_argument("--install", required=True, type=Path)
	parser.add_argument("--evidence", required=True, type=Path)
	parser.add_argument("--user-data", required=True, type=Path)
	parser.add_argument("--fixture-mode-file", required=True, type=Path)
	parser.add_argument("--windows", action="store_true")
	args = parser.parse_args()
	args.client = args.client.resolve(strict=True)
	args.install = args.install.resolve(strict=True)
	args.evidence.mkdir(parents=True, exist_ok=True)
	args.user_data.mkdir(parents=True, exist_ok=True)
	args.fixture_mode_file.parent.mkdir(parents=True, exist_ok=True)
	mode_tmp = args.fixture_mode_file.with_suffix(args.fixture_mode_file.suffix + ".tmp")
	mode_tmp.write_text("bad-digest\n", encoding="ascii")
	mode_tmp.replace(args.fixture_mode_file)

	# These are the same profile files and extra assets the updater promises to preserve.
	markers = {
		"settings.cfg": b"cl_dummy 1\ncl_showhud 1\nbind x \"+hook\"\n# updater-e2e profile marker\n",
		"settings_amfclient.cfg": b"amf_music_player 0\namf_ui_scale 85\n# updater-e2e AMF marker\n",
		"amf_hud_layout.cfg": b"# updater-e2e HUD layout marker\n",
		"amf_impact/history.json": b'{"schema_version":1,"runs":[]}\n',
		"amf_impact/history.json.bak": b'{"schema_version":1,"runs":[]}\n',
	}
	for name, payload in markers.items():
		marker = args.user_data / name
		marker.parent.mkdir(parents=True, exist_ok=True)
		marker.write_bytes(payload)
	(args.install / "data/assets/amf-e2e-user-texture.marker").parent.mkdir(parents=True, exist_ok=True)
	(args.install / "data/assets/amf-e2e-user-texture.marker").write_bytes(b"user asset marker\n")
	client_hash_before = digest(args.client)
	updater = args.install / ("amfclient-updater-v2.exe" if os.name == "nt" else "amfclient-updater-v2")
	if not updater.is_file():
		raise RuntimeError(f"Updater V2 is missing from the base install: {updater}")
	updater_before = updater.stat()
	updater_hash_before = digest(updater)

	env = os.environ.copy()
	if os.name != "nt":
		env.setdefault("LC_ALL", "C.UTF-8")
	if args.windows:
		args.install = args.client.parent
	process = subprocess.Popen([str(args.client)], cwd=args.install, env=env)
	new_process = None
	(args.evidence / "process-before.txt").write_text(f"pid={process.pid}\nexe={args.client}\nsha256={client_hash_before}\n")

	try:
		# Windows can start its normal background check before this UI loop runs.
		# In that case the genuine Download button is already the next user action.
		deadline = time.monotonic() + 90
		available_already = False
		while time.monotonic() < deadline:
			text, words = read_screen(args.evidence, "startup")
			if "Download update" in text and "available" in text:
				available_already = True
				break
			if "Check for updates" in text:
				break
			# Fresh CI profiles can stop at DDNet's first-run language picker.
			# Confirm its visible button before looking for the updater controls.
			if click_text(words, "Ok") or click_first_run_language_ok(text) or click_text(words, "Continue") or click_text(words, "Close"):
				time.sleep(1)
			else:
				pyautogui.press("esc")
				time.sleep(1)
		else:
			raise RuntimeError("Update controls were not visible on the AMF start screen")

		if available_already:
			wait_for(args.evidence, "Download update", 30, "release-detected")
		else:
			click_until(args.evidence, "Check for updates", 30, "check-button")
			wait_for(args.evidence, "is available", 60, "release-detected")
		click_until(args.evidence, "Download update", 30, "download-button")
		wait_for(args.evidence, "Update failed", 90, "bad-digest-rejected")
		if process.poll() is not None or digest(args.client) != client_hash_before:
			raise RuntimeError("Bad SHA-256 handling closed or replaced the working base client")
		mode_tmp.write_text("interrupted\n", encoding="ascii")
		mode_tmp.replace(args.fixture_mode_file)
		time.sleep(4.2)
		click_until(args.evidence, "Check for updates", 30, "check-after-bad-digest")
		wait_for(args.evidence, "is available", 60, "release-redetected")
		click_until(args.evidence, "Download update", 30, "download-interrupted")
		wait_for(args.evidence, "Update failed", 90, "interrupted-download-rejected")
		if process.poll() is not None or digest(args.client) != client_hash_before:
			raise RuntimeError("Interrupted-download handling closed or replaced the working base client")
		mode_tmp.write_text("normal\n", encoding="ascii")
		mode_tmp.replace(args.fixture_mode_file)
		time.sleep(4.2)  # updater's normal user-triggered check cooldown
		click_until(args.evidence, "Check for updates", 30, "check-after-download-failures")
		wait_for(args.evidence, "is available", 60, "release-redetected-after-failures")
		click_until(args.evidence, "Download update", 30, "download-button")
		wait_for(args.evidence, "Downloading update", 30, "download-progress")
		wait_for_any(args.evidence, ("Update is ready", "Update ready"), 300, "download-ready")
		click_until(args.evidence, "Restart and update", 30, "apply-button")
		process_exit_deadline = time.monotonic() + 90
		while process.poll() is None and time.monotonic() < process_exit_deadline:
			time.sleep(0.05)
		if process.poll() is None:
			raise RuntimeError("The original AMF Client process did not close after confirming update")
		marker_hashes = {name: digest(args.user_data / name) for name in markers}

		deadline = time.monotonic() + 180
		while time.monotonic() < deadline:
			try:
				import psutil
				for candidate in psutil.process_iter(["pid", "exe"]):
					if candidate.info["exe"] and os.path.normcase(str(Path(candidate.info["exe"]).resolve())) == os.path.normcase(str(args.client)) and candidate.info["pid"] != process.pid:
						new_process = candidate
						break
			except (psutil.Error, OSError):
				pass
			if new_process:
				break
			time.sleep(1)
		if not new_process:
			raise RuntimeError("The Updater V2 did not restart the installed client")
		wait_for(args.evidence, "2.1.1", 90, "updated-client")
		updated_hash = digest(args.client)
		if updated_hash == client_hash_before:
			raise RuntimeError("The installed client executable hash did not change")
		updater_after = updater.stat()
		updater_hash_after = digest(updater)
		if updater_hash_after == updater_hash_before and updater_after.st_ino == updater_before.st_ino and updater_after.st_mtime_ns == updater_before.st_mtime_ns:
			raise RuntimeError("Updater V2 itself was not replaced during the update transaction")
		if not new_process.is_running() or new_process.status() == "zombie":
			raise RuntimeError("The restarted client process exited")

		for name, expected in marker_hashes.items():
			if digest(args.user_data / name) != expected:
				raise RuntimeError(f"Updater changed user data file {name}")
		if (args.install / "data/assets/amf-e2e-user-texture.marker").read_bytes() != b"user asset marker\n":
			raise RuntimeError("Updater changed the user asset marker")

		click_until(args.evidence, "Check for updates", 60, "check-after-update")
		wait_for(args.evidence, "up to date", 60, "no-repeat-update")
		(args.evidence / "result.txt").write_text(
			f"PASS: UI rejected a bad SHA-256 and an interrupted download while preserving the base client; then check/download/apply buttons; "
			f"client SHA changed {client_hash_before} -> {updated_hash}; updater identity changed "
			f"{updater_hash_before} -> {updater_hash_after}; 5 user profile markers and asset preserved; "
			f"same release no longer offered.\n")
	finally:
		if process.poll() is None:
			process.terminate()
			try:
				process.wait(timeout=10)
			except subprocess.TimeoutExpired:
				process.kill()
		if new_process:
			try:
				new_process.terminate()
			except Exception:
				pass


if __name__ == "__main__":
	try:
		main()
	except Exception as error:
		print(f"Updater V2 UI E2E failed: {error}", file=sys.stderr)
		raise

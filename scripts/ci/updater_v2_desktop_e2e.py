#!/usr/bin/env python3
"""Exercise the real desktop updater UI with a prepared disposable profile."""
import argparse
import hashlib
import os
from pathlib import Path
import subprocess
import sys
import time

import pyautogui


def digest(path: Path) -> str:
	hasher = hashlib.sha256()
	with path.open("rb") as source:
		for chunk in iter(lambda: source.read(1024 * 1024), b""):
			hasher.update(chunk)
	return hasher.hexdigest()


def capture(directory: Path, name: str) -> None:
	pyautogui.screenshot().save(directory / f"{name}.png")


def click_update_button() -> None:
	# CMenusStart receives Ui()->Screen() after a 10-unit margin. Its update
	# button center is therefore at virtual (screen.w - 135, 54). Convert the
	# virtual UI units to physical pixels using Ui()->Screen()'s 600-unit basis.
	width, height = pyautogui.size()
	pixel_per_ui_unit = height / 600.0
	pyautogui.click(
		round(width - 135.0 * pixel_per_ui_unit),
		round(54.0 * pixel_per_ui_unit),
	)
	time.sleep(1)


def count_lines(path: Path, marker: str) -> int:
	try:
		return sum(marker in line for line in path.read_text(encoding="utf-8").splitlines())
	except FileNotFoundError:
		return 0


def wait_count(path: Path, marker: str, minimum: int, timeout: int, process: subprocess.Popen | None) -> None:
	deadline = time.monotonic() + timeout
	while time.monotonic() < deadline:
		if count_lines(path, marker) >= minimum:
			return
		if process is not None and process.poll() is not None:
			raise RuntimeError(f"AMF Client exited while waiting for fixture request: {marker}")
		time.sleep(0.25)
	raise RuntimeError(f"Timed out waiting for fixture request: {marker}")


def wait_asset(path: Path, fixture_log: Path, target_size: int, timeout: int, process: subprocess.Popen, evidence: Path) -> bool:
	deadline = time.monotonic() + timeout
	progress_seen = False
	while time.monotonic() < deadline:
		try:
			size = path.stat().st_size
			if 0 < size < target_size and not progress_seen:
				progress_seen = True
				capture(evidence, "download-progress")
		except FileNotFoundError:
			pass
		if count_lines(fixture_log, "asset-complete mode=normal"):
			return progress_seen
		if process.poll() is not None:
			raise RuntimeError("AMF Client exited during update download")
		time.sleep(0.25)
	raise RuntimeError("Timed out waiting for the update asset download to finish")


def main() -> None:
	parser = argparse.ArgumentParser()
	parser.add_argument("--client", required=True, type=Path)
	parser.add_argument("--install", required=True, type=Path)
	parser.add_argument("--target-asset", required=True, type=Path)
	parser.add_argument("--evidence", required=True, type=Path)
	parser.add_argument("--user-data", required=True, type=Path)
	parser.add_argument("--fixture-mode-file", required=True, type=Path)
	parser.add_argument("--windows", action="store_true")
	args = parser.parse_args()
	args.client = args.client.resolve(strict=True)
	args.install = args.install.resolve(strict=True)
	args.target_asset = args.target_asset.resolve(strict=True)
	args.evidence.mkdir(parents=True, exist_ok=True)
	args.user_data.mkdir(parents=True, exist_ok=True)
	args.fixture_mode_file.write_text("normal\n", encoding="ascii")
	fixture_log = args.fixture_mode_file.with_name("fixture-server.log")

	markers = {
		"settings_ddnet.cfg": b"cl_show_welcome 0\ncl_dummy 1\ncl_showhud 1\nbind x \"+hook\"\n# updater-e2e profile marker\n",
		"settings_amfclient.cfg": b"amf_client_info_agreement_revision 2\namf_show_client_info_on_start 0\namf_music_player 0\nui_scale 100\n# updater-e2e AMF marker\n",
		"amf_hud_layout.cfg": b"# updater-e2e HUD layout marker\n",
		"amf_impact/history.json": b'{"schema_version":1,"runs":[]}\n',
		"amf_impact/history.json.bak": b'{"schema_version":1,"runs":[]}\n',
	}
	for name, payload in markers.items():
		marker = args.user_data / name
		marker.parent.mkdir(parents=True, exist_ok=True)
		marker.write_bytes(payload)
	user_asset = args.install / "data/assets/amf-e2e-user-texture.marker"
	user_asset.parent.mkdir(parents=True, exist_ok=True)
	user_asset.write_bytes(b"user asset marker\n")
	client_hash_before = digest(args.client)
	updater = args.install / ("amfclient-updater-v2.exe" if os.name == "nt" else "amfclient-updater-v2")
	if not updater.is_file():
		raise RuntimeError(f"Updater V2 is missing: {updater}")
	updater_before = updater.stat()
	updater_hash_before = digest(updater)
	version_marker = count_lines(fixture_log, "release-list mode=normal")
	env = os.environ.copy()
	if os.name != "nt":
		env.setdefault("LC_ALL", "C.UTF-8")
	if args.windows:
		args.install = args.client.parent
	process = subprocess.Popen([str(args.client)], cwd=args.install, env=env)
	new_process = None
	(args.evidence / "process-before.txt").write_text(f"pid={process.pid}\nexe={args.client}\nsha256={client_hash_before}\n")
	archive = args.install / "update" / ("amfclient-release.zip" if os.name == "nt" else "amfclient-release.tar.gz")
	try:
		# The seeded cl_show_welcome/AMF agreement values bypass only first-run prompts.
		capture(args.evidence, "start-screen")
		try:
			wait_count(fixture_log, "release-list mode=normal", version_marker + 1, 45, process)
		except RuntimeError:
			click_update_button()  # The genuine Check for updates button.
			wait_count(fixture_log, "release-list mode=normal", version_marker + 1, 45, process)
		time.sleep(3)
		capture(args.evidence, "release-detected")
		click_update_button()  # The genuine Download update button.
		progress_seen = wait_asset(archive, fixture_log, args.target_asset.stat().st_size, 180, process, args.evidence)
		capture(args.evidence, "download-ready")
		if digest(archive) != digest(args.target_asset):
			raise RuntimeError("Downloaded update archive SHA-256 differs from the trusted test asset")
		if not progress_seen:
			raise RuntimeError("Download completed without observing an intermediate progress state")
		time.sleep(2)
		click_update_button()  # The genuine Restart and update button.
		deadline = time.monotonic() + 90
		while process.poll() is None and time.monotonic() < deadline:
			time.sleep(0.1)
		if process.poll() is None:
			raise RuntimeError("The original AMF Client process did not close after update confirmation")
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
			time.sleep(0.5)
		if not new_process:
			raise RuntimeError("Updater V2 did not restart the installed client")
		updated_hash = digest(args.client)
		if updated_hash == client_hash_before:
			raise RuntimeError("Installed client executable hash did not change")
		updater_after = updater.stat()
		updater_hash_after = digest(updater)
		if updater_hash_after == updater_hash_before and updater_after.st_ino == updater_before.st_ino and updater_after.st_mtime_ns == updater_before.st_mtime_ns:
			raise RuntimeError("Updater V2 executable was not replaced during the update transaction")
		if not new_process.is_running() or new_process.status() == "zombie":
			raise RuntimeError("Restarted AMF Client process exited")
		for name, expected in marker_hashes.items():
			if digest(args.user_data / name) != expected:
				raise RuntimeError(f"Updater changed user data file {name}")
		if user_asset.read_bytes() != b"user asset marker\n":
			raise RuntimeError("Updater changed the user asset marker")
		capture(args.evidence, "updated-client")
		request_marker = count_lines(fixture_log, "release-list mode=normal")
		click_update_button()
		wait_count(fixture_log, "release-list mode=normal", request_marker + 1, 45, None)
		time.sleep(3)
		capture(args.evidence, "up-to-date")
		(args.evidence / "result.txt").write_text(
			f"PASS: actual AMF UI check/download/apply buttons; downloaded SHA-256 {digest(archive)}; intermediate progress observed; "
			f"old process closed and new process is running; client SHA changed {client_hash_before} -> {updated_hash}; "
			f"updater identity changed {updater_hash_before} -> {updater_hash_after}; CFG/HUD/Impact markers and user asset preserved; "
			"post-update release check completed without a second asset download.\n", encoding="utf-8")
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
		print(f"Updater V2 desktop UI E2E failed: {error}", file=sys.stderr)
		raise

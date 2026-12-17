#!/usr/bin/env python3
"""Prepare an isolated, user-driven Linux Updater V2 test kit."""
import argparse
from pathlib import Path
import shutil
import tarfile
import tempfile
import zipfile


REPLACED = "amf-updater-e2e-replaced.txt"
OBSOLETE = "amf-updater-e2e-obsolete.txt"
ADDED = "amf-updater-e2e-added.txt"


def check_tree(root: Path) -> None:
	links = [path.relative_to(root).as_posix() for path in root.rglob("*") if path.is_symlink()]
	if links:
		raise SystemExit("Updater V2 archive cannot contain links; found: " + ", ".join(links[:20]))


def refresh_manifest(root: Path) -> None:
	manifest = root / "amf_distribution_manifest.txt"
	files = sorted(path.relative_to(root).as_posix() for path in root.rglob("*") if path.is_file() and path != manifest)
	manifest.write_text("# AMF Client distribution manifest v1\n" + "".join(f"{name}\n" for name in files), encoding="utf-8")


def make_archive(root: Path, destination: Path) -> None:
	with tarfile.open(destination, "w:gz", format=tarfile.PAX_FORMAT) as archive:
		archive.dereference = True
		archive.add(root, arcname=root.name, recursive=True)


def write_manual_runner(path: Path) -> None:
	path.write_text(r'''#!/usr/bin/env bash
set -euo pipefail
KIT="$(cd -- "$(dirname -- "$0")" && pwd)"
TEST="$HOME/AMF-Updater-Manual-Test"
HOST_TAG="# AMF-UPDATER-E2E"
HOST_LINE="127.0.0.1 api.github.com github.com amf-client-presence.amfclient.workers.dev $HOST_TAG"
RULE=(OUTPUT -d 127.0.0.1/32 -p tcp --dport 443 -j REDIRECT --to-ports 8443)
CERT="$TEST/fixture-ca.crt"
KEY="$TEST/fixture-ca.key"
SERVER_PID=""
cleanup() {
  if [[ "$SERVER_PID" =~ ^[0-9]+$ ]]; then kill "$SERVER_PID" 2>/dev/null || true; fi
  sudo iptables -t nat -C "${RULE[@]}" 2>/dev/null && sudo iptables -t nat -D "${RULE[@]}" || true
  if grep -qF "$HOST_TAG" /etc/hosts; then sudo sed -i "\|$HOST_TAG$|d" /etc/hosts; fi
  rm -f "$CERT" "$KEY"
}
if [[ -e "$TEST" ]]; then
  echo "Refusing to overwrite existing test data at $TEST. Move or rename it yourself if you want a fresh run." >&2
  exit 2
fi
command -v openssl >/dev/null || { echo "openssl is unavailable; no system changes were made." >&2; exit 4; }
if grep -qF "$HOST_TAG" /etc/hosts; then
  echo "A previous AMF updater fixture hosts entry exists. Run the cleanup instructions before retrying." >&2
  exit 3
fi
if grep -E '(^|[[:space:]])(api.github.com|github.com|amf-client-presence.amfclient.workers.dev)([[:space:]]|$)' /etc/hosts >/dev/null; then
  echo "Existing custom entries for a fixture hostname were found in /etc/hosts. No system setting was changed." >&2
  exit 3
fi
sudo -v
command -v iptables >/dev/null || { echo "iptables is unavailable; no system changes were made." >&2; exit 4; }
if sudo iptables -t nat -C "${RULE[@]}" 2>/dev/null; then
  echo "The exact temporary routing rule already exists. No system setting was changed." >&2
  exit 5
fi
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
mkdir -p "$TEST/install" "$TEST/target"
tar -xzf "$KIT/base/AMFClient-2.1.0-Nova-Updater-Manual-Base.tar.gz" --strip-components=1 -C "$TEST/install"
tar -xzf "$KIT/target/AMFClient-2.1.1-Nova-Linux-x86_64.tar.gz" --strip-components=1 -C "$TEST/target"
PROFILE="$TEST/profile/.local/share/ddnet"
mkdir -p "$PROFILE" "$TEST/install/data/assets"
SOURCE_DATA_HOME="${XDG_DATA_HOME:-$HOME/.local/share}"
SOURCE_PROFILE="$SOURCE_DATA_HOME/ddnet"
if [[ -d "$SOURCE_PROFILE" && "$(realpath -m "$SOURCE_PROFILE")" != "$(realpath -m "$PROFILE")" ]]; then
  for name in settings_ddnet.cfg settings_amfclient.cfg amf_hud_layout.cfg; do
    [[ ! -f "$SOURCE_PROFILE/$name" ]] || cp -p -- "$SOURCE_PROFILE/$name" "$PROFILE/$name"
  done
  if [[ -d "$SOURCE_PROFILE/amf_impact" ]]; then cp -a -- "$SOURCE_PROFILE/amf_impact" "$PROFILE/"; fi
fi
if [[ ! -f "$PROFILE/settings_ddnet.cfg" ]]; then
  printf 'cl_show_welcome 0\ncl_dummy 1\ncl_showhud 1\nbind x "+hook"\n# isolated updater test profile\n' > "$PROFILE/settings_ddnet.cfg"
fi
if [[ ! -f "$PROFILE/settings_amfclient.cfg" ]]; then
  printf 'amf_client_info_agreement_revision 2\namf_show_client_info_on_start 0\namf_music_player 0\nui_scale 100\n# isolated updater test profile\n' > "$PROFILE/settings_amfclient.cfg"
fi
if [[ ! -f "$PROFILE/amf_hud_layout.cfg" ]]; then
  printf 'hud_layout_set 17 420.000 71.000 100 0 0 1711276032 1 0\n' > "$PROFILE/amf_hud_layout.cfg"
fi
python3 "$KIT/verify-linux-updater.py" snapshot-profile --profile "$PROFILE" --output "$TEST/profile-before.json"
printf 'user-created resource must survive\n' > "$TEST/install/data/assets/amf-updater-e2e-user.marker"
openssl req -x509 -newkey rsa:2048 -nodes -batch -keyout "$KEY" -out "$CERT" -days 14 \
  -subj '/CN=AMF updater isolated local test' \
  -addext 'basicConstraints=critical,CA:TRUE' \
  -addext 'keyUsage=critical,digitalSignature,keyEncipherment,keyCertSign' \
  -addext 'extendedKeyUsage=serverAuth' \
  -addext 'subjectAltName=DNS:api.github.com,DNS:github.com,DNS:amf-client-presence.amfclient.workers.dev' >/dev/null 2>&1
chmod 600 "$KEY"
printf '%s\n' "$HOST_LINE" | sudo tee -a /etc/hosts >/dev/null
sudo iptables -t nat -A "${RULE[@]}"
printf 'normal\n' > "$TEST/fixture-mode.txt"
python3 "$KIT/fixture/updater_v2_fixture_server.py" \
  --asset "$KIT/target/AMFClient-2.1.1-Nova-Linux-x86_64.tar.gz" \
  --name AMFClient-2.1.1-Nova-Linux-x86_64.tar.gz --version 2.1.1 \
  --cert "$CERT" --key "$KEY" \
  --mode-file "$TEST/fixture-mode.txt" --log "$TEST/fixture-server.log" --bind 127.0.0.1 --port 8443 --delay-ms 120 > "$TEST/fixture-process.log" 2>&1 &
SERVER_PID=$!
for _ in $(seq 1 40); do
  if curl --noproxy '*' --fail --silent --cacert "$CERT" 'https://api.github.com/repos/AlyaDDNet/AMF-Client/releases?per_page=10' >/dev/null; then break; fi
  sleep 0.25
done
curl --noproxy '*' --fail --silent --cacert "$CERT" 'https://api.github.com/repos/AlyaDDNet/AMF-Client/releases?per_page=10' >/dev/null
echo "Isolated HTTPS fixture is active. AMF will not contact public GitHub or Presence while this test is running."
echo "Starting the 2.1.0 test install. Use the in-client Check, Download, and Restart/Update buttons."
env -u HTTP_PROXY -u HTTPS_PROXY -u ALL_PROXY -u http_proxy -u https_proxy -u all_proxy \
  HOME="$TEST/profile" XDG_DATA_HOME="$TEST/profile/.local/share" \
  AMF_TEST_FIXTURE_CA="$CERT" LD_PRELOAD="$KIT/fixture/linux_fixture_ca.so" \
  CURL_CA_BUNDLE="$CERT" SSL_CERT_FILE="$CERT" \
  /usr/bin/env bash -c 'cd "$1" && exec "$2"' _ "$TEST/install" "$TEST/install/DDNet"
echo "The original client closed. Check that the updater reopened 2.1.1, verify it, then close the relaunched client."
read -r -p "Press Enter only after closing the relaunched client to verify files and clean up: " _
python3 "$KIT/verify-linux-updater.py" verify-update --test-root "$TEST" --before "$TEST/profile-before.json"
echo "Manual update fixture finished. Temporary host and firewall routing are now being removed."
''', encoding="utf-8")
	path.chmod(0o755)


def write_verifier(path: Path) -> None:
	path.write_text(r'''#!/usr/bin/env python3
import argparse
from collections import Counter
import hashlib
import json
from pathlib import Path
import re
import shlex

USER_DATA_CONFIGS = {"settings.cfg", "settings_ddnet.cfg", "settings_tclient.cfg", "settings_amfclient.cfg", "amf_hud_layout.cfg", "amf_asset_layout.cfg", "tclient_profiles.cfg", "tclient_chatbinds.cfg", "tclient_warlist.cfg", "autoexec.cfg", "autoexec_client.cfg", "storage.cfg"}
PROFILE_CONFIGS = ("settings_ddnet.cfg", "settings_amfclient.cfg", "amf_hud_layout.cfg")
NUMBER = re.compile(r"^[+-]?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?$")

def normalize_config_token(value):
    if NUMBER.fullmatch(value):
        from decimal import Decimal
        number = Decimal(value)
        return "0" if number == 0 else format(number.normalize(), "f")
    return value

def cfg_semantics(path):
    commands = Counter()
    for number, line in enumerate(path.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
        try:
            parts = shlex.split(line, comments=True, posix=True)
        except ValueError as error:
            raise SystemExit(f"Cannot parse config semantics in {path.name}:{number}: {error}")
        if parts:
            commands[tuple(normalize_config_token(part) for part in parts)] += 1
    return commands

def json_contains(original, current):
    if isinstance(original, dict):
        return isinstance(current, dict) and all(key in current and json_contains(value, current[key]) for key, value in original.items())
    if isinstance(original, list):
        return isinstance(current, list) and all(any(json_contains(item, candidate) for candidate in current) for item in original)
    return original == current

def profile_snapshot(profile):
    configs = {}
    for name in PROFILE_CONFIGS:
        path = profile / name
        if path.is_file():
            configs[name] = [list(command) for command, count in cfg_semantics(path).items() for _ in range(count)]
    impact_path = profile / "amf_impact/history.json"
    impact = None
    if impact_path.is_file():
        try:
            impact = json.loads(impact_path.read_text(encoding="utf-8"))
        except (ValueError, OSError) as error:
            raise SystemExit(f"Cannot read existing Impact history as JSON: {error}")
    return {"configs": configs, "impact_history": impact}

def entries(root):
    return [line.strip() for line in (root / "amf_distribution_manifest.txt").read_text(encoding="utf-8").splitlines() if line.strip() and not line.startswith("#")]

parser = argparse.ArgumentParser()
subparsers = parser.add_subparsers(dest="command", required=True)
snapshot = subparsers.add_parser("snapshot-profile")
snapshot.add_argument("--profile", required=True, type=Path)
snapshot.add_argument("--output", required=True, type=Path)
verify = subparsers.add_parser("verify-update")
verify.add_argument("--test-root", required=True, type=Path)
verify.add_argument("--before", required=True, type=Path)
args = parser.parse_args()

if args.command == "snapshot-profile":
    args.output.write_text(json.dumps(profile_snapshot(args.profile), ensure_ascii=False, sort_keys=True, indent=2) + "\n", encoding="utf-8")
    print("Captured semantic settings, binds, HUD layout and any pre-existing Impact history in the isolated test profile.")
    raise SystemExit(0)

install = args.test_root / "install"
target = args.test_root / "target"
profile = args.test_root / "profile/.local/share/ddnet"
manifest = entries(target)
checked = 0
for relative in manifest:
    if Path(relative).name in USER_DATA_CONFIGS and (install / relative).exists():
        continue
    installed, expected = install / relative, target / relative
    if not installed.is_file() or not expected.is_file() or hashlib.sha256(installed.read_bytes()).digest() != hashlib.sha256(expected.read_bytes()).digest():
        raise SystemExit(f"Target distribution SHA-256 mismatch or missing file: {relative}")
    checked += 1
if (install / "amf_distribution_manifest.txt").read_bytes() != (target / "amf_distribution_manifest.txt").read_bytes():
    raise SystemExit("Installed ownership manifest differs from the 2.1.1 target")
if (install / "amf-updater-e2e-added.txt").read_text() != "added by 2.1.1\n":
    raise SystemExit("New-file marker is missing")
if (install / "amf-updater-e2e-replaced.txt").read_text() != "replaced by 2.1.1\n":
    raise SystemExit("Replacement marker was not updated")
if (install / "amf-updater-e2e-obsolete.txt").exists():
    raise SystemExit("Obsolete distribution-owned marker was not removed")
if (install / "data/assets/amf-updater-e2e-user.marker").read_text() != "user-created resource must survive\n":
    raise SystemExit("Untracked user resource was not preserved")
client = install / "DDNet"
if b"2.1.1" not in client.read_bytes():
    raise SystemExit("Installed client executable does not contain the 2.1.1 version string")
if list(install.glob(".amf-update-transaction-*")) or list(install.rglob("*.amf-update-new-*")):
    raise SystemExit("An incomplete update transaction or staged replacement remains")
if (install / "update/amfclient-release.tar.gz").exists():
    raise SystemExit("The completed update archive remains in the installation")

before = json.loads(args.before.read_text(encoding="utf-8"))
after = profile_snapshot(profile)
for name, expected_commands in before["configs"].items():
    path = profile / name
    if not path.is_file():
        raise SystemExit(f"User config file was removed: {name}")
    missing = Counter(tuple(command) for command in expected_commands) - cfg_semantics(path)
    if missing:
        missing_keys = sorted({command[0] for command in missing if command})
        raise SystemExit(f"User config values, binds or HUD layout changed in {name}; affected setting names: {missing_keys[:10]}")
if before["impact_history"] is not None:
    current_impact = after["impact_history"]
    if current_impact is None or not json_contains(before["impact_history"], current_impact):
        raise SystemExit("Pre-existing Impact history records or values changed during update")
impact_status = "pre-existing Impact history preserved semantically" if before["impact_history"] is not None else "no pre-existing Impact history was present to compare"
result = f"PASS: {checked} installed package files match target SHA-256; version string 2.1.1; add/replace/delete markers correct; untracked user resource preserved; config values, binds and HUD commands preserved semantically; {impact_status}; ownership manifest updated; no partial transaction remains.\n"
(args.test_root / "manual-verification.txt").write_text(result, encoding="utf-8")
print(result, end="")
''', encoding="utf-8")
	path.chmod(0o755)


def main() -> None:
	parser = argparse.ArgumentParser()
	parser.add_argument("--base-root", required=True, type=Path)
	parser.add_argument("--target-root", required=True, type=Path)
	parser.add_argument("--fixture-server", required=True, type=Path)
	parser.add_argument("--output", required=True, type=Path)
	parser.add_argument("--fixture-ca-shim", required=True, type=Path)
	args = parser.parse_args()
	base_source, target_source = args.base_root.resolve(strict=True), args.target_root.resolve(strict=True)
	for root in (base_source, target_source):
		check_tree(root)
	if not (base_source / "amfclient-updater-v2").is_file() or not (target_source / "amfclient-updater-v2").is_file():
		raise SystemExit("Both packages must contain Linux Updater V2")
	args.output.mkdir(parents=True, exist_ok=True)
	with tempfile.TemporaryDirectory(prefix="amf-linux-updater-manual-") as temporary:
		work = Path(temporary)
		# CMake may give the disposable 2.1.1 test package the same directory
		# name as the 2.1.0 package. Keep their staging roots distinct.
		base = work / f"base-{base_source.name}"
		target = work / f"target-{target_source.name}"
		shutil.copytree(base_source, base)
		shutil.copytree(target_source, target)
		(base / REPLACED).write_text("original 2.1.0 distribution file\n", encoding="utf-8")
		(base / OBSOLETE).write_text("old distribution-owned file; expected to be removed\n", encoding="utf-8")
		refresh_manifest(base)
		(target / REPLACED).write_text("replaced by 2.1.1\n", encoding="utf-8")
		(target / ADDED).write_text("added by 2.1.1\n", encoding="utf-8")
		refresh_manifest(target)
		base_archive = work / "AMFClient-2.1.0-Nova-Updater-Manual-Base.tar.gz"
		target_archive = work / "AMFClient-2.1.1-Nova-Linux-x86_64.tar.gz"
		make_archive(base, base_archive)
		make_archive(target, target_archive)
		kit = args.output / "AMFClient-Linux-Updater-Manual-Test-Kit.zip"
		with zipfile.ZipFile(kit, "w", compression=zipfile.ZIP_STORED) as output:
			output.write(base_archive, "base/" + base_archive.name)
			output.write(target_archive, "target/" + target_archive.name)
			output.write(args.fixture_server.resolve(strict=True), "fixture/updater_v2_fixture_server.py")
			output.write(args.fixture_ca_shim.resolve(strict=True), "fixture/linux_fixture_ca.so")
			output.writestr("README.txt", """AMF Linux Updater V2 manual test (isolated, not a public release)\n\nThe kit uses a disposable local HTTPS fixture and never uploads or publishes an update. The test profile and installation are created under ~/AMF-Updater-Manual-Test, separate from your normal AMF data. Before launch, the script copies the existing DDNet settings, AMF settings, HUD layout and Impact history into that isolated profile. If a settings file is absent, it creates a small test-only config; it does not invent Impact history. The original profile is never modified.\n\n1. Extract this ZIP in Ubuntu.\n2. Open a Terminal in the extracted folder and run: bash run-manual-e2e.sh\n3. Enter your Ubuntu password only when sudo requests it. The script temporarily maps the three update hostnames to this VM and redirects their local HTTPS traffic to a loopback-only fixture. It generates a short-lived local certificate and scopes its trust to the AMF process, so TLS validation remains enabled and the system CA store is not changed. Presence endpoints are blocked locally.\n4. In the launched 2.1.0 client, use Check for updates, Download, then Restart/Update. Confirm the update in the client UI. Do not close the terminal while updating.\n5. Confirm the client reopens as 2.1.1, inspect settings/HUD/Impact and the file markers, then close the relaunched client and press Enter in the terminal. The script verifies installed SHA-256s and semantic preservation of config values, binds, HUD entries and any pre-existing Impact history, then removes the temporary host mapping and firewall rule.\n\nIf interrupted, run `sudo iptables -t nat -D OUTPUT -d 127.0.0.1/32 -p tcp --dport 443 -j REDIRECT --to-ports 8443` if that exact rule exists, and remove only the line ending `# AMF-UPDATER-E2E` from /etc/hosts.\n\nThe local fixture certificate and private key are generated for this test only, are not included in the ZIP, and are removed during cleanup. Never trust or reuse them for production.\n""")
			write_manual_runner(work / "run-manual-e2e.sh")
			write_verifier(work / "verify-linux-updater.py")
			for name in ("run-manual-e2e.sh", "verify-linux-updater.py"):
				output.write(work / name, name)
	print(f"Created isolated manual Linux updater kit: {kit}")


if __name__ == "__main__":
	main()

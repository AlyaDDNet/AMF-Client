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
mkdir -p "$TEST/profile/.local/share/ddnet" "$TEST/install/data/assets"
printf 'cl_show_welcome 0\ncl_dummy 1\ncl_showhud 1\nbind x "+hook"\n# manual updater profile\n' > "$TEST/profile/.local/share/ddnet/settings_ddnet.cfg"
printf 'amf_client_info_agreement_revision 2\namf_show_client_info_on_start 0\namf_music_player 0\nui_scale 100\n# manual updater profile\n' > "$TEST/profile/.local/share/ddnet/settings_amfclient.cfg"
printf '# manual updater HUD profile\n' > "$TEST/profile/.local/share/ddnet/amf_hud_layout.cfg"
mkdir -p "$TEST/profile/.local/share/ddnet/amf_impact"
printf '{"schema_version":1,"runs":[]}\n' > "$TEST/profile/.local/share/ddnet/amf_impact/history.json"
printf 'user-created resource must survive\n' > "$TEST/install/data/assets/amf-updater-e2e-user.marker"
(cd "$TEST/profile/.local/share/ddnet" && sha256sum settings_ddnet.cfg settings_amfclient.cfg amf_hud_layout.cfg amf_impact/history.json > "$TEST/profile-before.sha256")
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
  CURL_CA_BUNDLE="$CERT" SSL_CERT_FILE="$CERT" \
  "$TEST/install/DDNet"
echo "The original client closed. Check that the updater reopened 2.1.1, verify it, then close the relaunched client."
read -r -p "Press Enter only after closing the relaunched client to verify files and clean up: " _
python3 "$KIT/fixture/verify-linux-updater.py" --test-root "$TEST"
echo "Manual update fixture finished. Temporary host and firewall routing are now being removed."
''', encoding="utf-8")
	path.chmod(0o755)


def write_verifier(path: Path) -> None:
	path.write_text(r'''#!/usr/bin/env python3
import argparse
import hashlib
from pathlib import Path

USER_DATA_CONFIGS = {"settings.cfg", "settings_ddnet.cfg", "settings_tclient.cfg", "settings_amfclient.cfg", "amf_hud_layout.cfg", "amf_asset_layout.cfg", "tclient_profiles.cfg", "tclient_chatbinds.cfg", "tclient_warlist.cfg", "autoexec.cfg", "autoexec_client.cfg", "storage.cfg"}

def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

def entries(root):
    return [line.strip() for line in (root / "amf_distribution_manifest.txt").read_text(encoding="utf-8").splitlines() if line.strip() and not line.startswith("#")]

parser = argparse.ArgumentParser()
parser.add_argument("--test-root", required=True, type=Path)
args = parser.parse_args()
install = args.test_root / "install"
target = args.test_root / "target"
profile = args.test_root / "profile/.local/share/ddnet"
manifest = entries(target)
checked = 0
for relative in manifest:
    if Path(relative).name in USER_DATA_CONFIGS and (install / relative).exists():
        continue
    installed, expected = install / relative, target / relative
    if not installed.is_file() or not expected.is_file() or digest(installed) != digest(expected):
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
for name in ("settings_ddnet.cfg", "settings_amfclient.cfg", "amf_hud_layout.cfg", "amf_impact/history.json"):
    if not (profile / name).is_file():
        raise SystemExit(f"Test user-data file is missing: {name}")
for line in (args.test_root / "profile-before.sha256").read_text(encoding="utf-8").splitlines():
    expected, relative = line.split(maxsplit=1)
    if digest(profile / relative) != expected:
        raise SystemExit(f"User settings/HUD/Impact data changed during update: {relative}")
result = f"PASS: {checked} installed package files match the target by SHA-256; version string 2.1.1; new/replaced/obsolete markers correct; untracked resource and seeded CFG/HUD/Impact profile preserved; manifest updated; no partial transaction remains.\n"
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
			output.writestr("README.txt", """AMF Linux Updater V2 manual test (isolated, not a public release)\n\nThe kit uses a disposable local HTTPS fixture and never uploads or publishes an update. The test profile and installation are created under ~/AMF-Updater-Manual-Test, separate from your normal AMF data.\n\n1. Extract this ZIP in Ubuntu.\n2. Open a Terminal in the extracted folder and run: bash run-manual-e2e.sh\n3. Enter your Ubuntu password only when sudo requests it. The script temporarily maps the three update hostnames to this VM and redirects their local HTTPS traffic to a loopback-only fixture. It generates a short-lived local certificate and scopes its trust to the AMF process, so TLS validation remains enabled and the system CA store is not changed. Presence endpoints are blocked locally.\n4. In the launched 2.1.0 client, use Check for updates, Download, then Restart/Update. Confirm the update in the client UI. Do not close the terminal while updating.\n5. Confirm the client reopens as 2.1.1, inspect settings/HUD/Impact and the file markers, then close the relaunched client and press Enter in the terminal. The script verifies SHA-256s and removes the temporary host mapping and firewall rule.\n\nIf interrupted, run `sudo iptables -t nat -D OUTPUT -d 127.0.0.1/32 -p tcp --dport 443 -j REDIRECT --to-ports 8443` if that exact rule exists, and remove only the line ending `# AMF-UPDATER-E2E` from /etc/hosts.\n\nThe local fixture certificate and private key are generated for this test only, are not included in the ZIP, and are removed during cleanup. Never trust or reuse them for production.\n""")
			write_manual_runner(work / "run-manual-e2e.sh")
			write_verifier(work / "verify-linux-updater.py")
			for name in ("run-manual-e2e.sh", "verify-linux-updater.py"):
				output.write(work / name, name)
	print(f"Created isolated manual Linux updater kit: {kit}")


if __name__ == "__main__":
	main()

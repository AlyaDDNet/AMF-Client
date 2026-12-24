#!/usr/bin/env bash
set -euo pipefail

DISTRO=${1:?distro id required}
IMAGE=${2:?container image required}
PACKAGE=${3:?extracted portable directory required}
EVIDENCE=${4:?evidence directory required}
mkdir -p "$EVIDENCE"

docker run --rm \
	--volume "$PACKAGE:/opt/amf:ro" \
	--volume "$(git rev-parse --show-toplevel):/repo:ro" \
	--volume "$EVIDENCE:/evidence" \
	--env "AMF_TEST_DISTRO=$DISTRO" \
	"$IMAGE" bash -euc '
mkdir -p /evidence
cat /etc/os-release > /evidence/os-release.txt
getconf GNU_LIBC_VERSION > /evidence/glibc-version.txt
trap '\''status=$?; printf "Runtime setup failed (exit %s): %s\\n" "$status" "$BASH_COMMAND" > /evidence/runtime-setup-error.txt'\'' ERR
case "$AMF_TEST_DISTRO" in
	arch)
		pacman -Syu --noconfirm
		pacman -S --noconfirm --needed binutils libdrm libglvnd libxkbcommon mesa python vulkan-icd-loader wayland xorg-server-xvfb xorg-xauth
		;;
	ubuntu22)
		apt-get update
		DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends binutils python3 xvfb xauth libvulkan1 libgl1 libglx0 libegl1 libgl1-mesa-dri libdrm2 libgbm1 libwayland-client0 libwayland-cursor0 libwayland-egl1 libwayland-server0 libxkbcommon0
		;;
	ubuntu24|debian)
		apt-get update
		DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends binutils python3 xvfb xauth libvulkan1 libgl1 libglx0 libegl1 libgl1-mesa-dri libdrm2 libgbm1 libwayland-client0 libwayland-cursor0 libwayland-egl1 libwayland-server0 libxkbcommon0
		;;
	fedora)
		dnf install -y binutils python3 xorg-x11-server-Xvfb xorg-x11-xauth vulkan-loader libglvnd mesa-libEGL mesa-libGL mesa-dri-drivers libdrm mesa-libgbm libxkbcommon libwayland-client libwayland-cursor libwayland-egl libwayland-server
		;;
	*) echo "Unknown distro id: $AMF_TEST_DISTRO" >&2; exit 2 ;;
esac

case "$AMF_TEST_DISTRO" in
	arch) pacman -Q > /evidence/runtime-packages.txt ;;
	ubuntu22|ubuntu24|debian) dpkg-query -W > /evidence/runtime-packages.txt ;;
	fedora) rpm -qa --qf="%{NAME} %{VERSION}-%{RELEASE}\n" | sort > /evidence/runtime-packages.txt ;;
esac
python3 /repo/scripts/ci/check_linux_elf.py --root /opt/amf --report /evidence/elf-audit.txt

printf "stdout_output_level 1\nsv_register 0\nsv_sixup 0\nsv_port 29303\nsv_map dm1\n" > /tmp/amf-server.cfg
set +e
timeout --signal=INT --kill-after=3s 8s /opt/amf/DDNet-Server -f /tmp/amf-server.cfg > /evidence/server-smoke.txt 2>&1
server_status=$?
set -e
if [ "$server_status" -ne 124 ] && [ "$server_status" -ne 130 ]; then cat /evidence/server-smoke.txt; echo "DDNet-Server exited unexpectedly: $server_status" >&2; exit 1; fi
grep -Eiq "maps/dm1\.map sha256 is [0-9a-f]{64}" /evidence/server-smoke.txt || { cat /evidence/server-smoke.txt; echo "DDNet-Server did not load dm1" >&2; exit 1; }

set +e
timeout --signal=TERM --kill-after=3s 10s xvfb-run -a env SDL_AUDIODRIVER=dummy /opt/amf/DDNet > /evidence/client-smoke.txt 2>&1
client_status=$?
set -e
if [ "$client_status" -ne 124 ] && [ "$client_status" -ne 143 ] && [ "$client_status" -ne 0 ]; then cat /evidence/client-smoke.txt; echo "DDNet exited unexpectedly: $client_status" >&2; exit 1; fi
if grep -Eiq "segmentation fault|assertion failed|fatal error" /evidence/client-smoke.txt; then cat /evidence/client-smoke.txt; exit 1; fi
printf "PASS: %s (%s) resolved every packaged ELF dependency, launched DDNet under Xvfb, and loaded maps/dm1.map\n" "$AMF_TEST_DISTRO" "$(head -n 1 /etc/os-release)" > /evidence/result.txt
' 

cat "$EVIDENCE/result.txt"

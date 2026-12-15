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
		pacman -S --noconfirm --needed alsa-lib apparmor dbus glib2 libnotify libpulse libx11 libxau libxcb libxdmcp libxcursor libxext libxfixes libxi libxinerama libxkbcommon libxrandr libxrender libxss libxxf86vm libdrm libglvnd wayland mesa vulkan-icd-loader curl sdl2 libdecor libjpeg-turbo python binutils xorg-server-xvfb xorg-xauth
		;;
	ubuntu|debian)
		apt-get update
		DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends binutils python3 xvfb xauth libasound2t64 libapparmor1 libcurl4t64 libdbus-1-3 libglib2.0-0t64 libnotify4 libsdl2-2.0-0 libvulkan1 libgl1 libglx0 libegl1 libgl1-mesa-dri libpulse0 libx11-6 libx11-xcb1 libxau6 libxcb1 libxcb-render0 libxdmcp6 libxcursor1 libxext6 libxfixes3 libxi6 libxinerama1 libxrandr2 libxrender1 libxss1 libxxf86vm1 libxkbcommon0 libwayland-client0 libwayland-cursor0 libwayland-egl1 libwayland-server0 libdrm2 libgbm1 libdecor-0-0
		;;
	fedora)
		dnf install -y binutils python3 xorg-x11-server-Xvfb xorg-x11-xauth alsa-lib libcurl dbus-libs glib2 libnotify SDL2 vulkan-loader libglvnd mesa-libEGL mesa-libGL mesa-dri-drivers pulseaudio-libs libX11 libX11-xcb libXau libxcb libXcursor libXext libXfixes libXi libXinerama libXrandr libXrender libXScrnSaver libXxf86vm libxkbcommon libwayland-client libdrm mesa-libgbm libdecor libjpeg-turbo
		;;
	*) echo "Unknown distro id: $AMF_TEST_DISTRO" >&2; exit 2 ;;
esac

case "$AMF_TEST_DISTRO" in
	arch) pacman -Q > /evidence/runtime-packages.txt ;;
	ubuntu|debian) dpkg-query -W > /evidence/runtime-packages.txt ;;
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

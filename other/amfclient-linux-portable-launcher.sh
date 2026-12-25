#!/usr/bin/env bash
# AMF_PORTABLE_LAUNCHER_VERSION=1
set -u

app_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
client="$app_dir/DDNet.bin"
if [[ ! -x "$client" ]]; then
	echo "AMF Client launcher cannot find executable DDNet.bin in $app_dir" >&2
	exit 1
fi

apparmor_label=
if [[ -r /proc/self/attr/current ]]; then
	IFS= read -r apparmor_label < /proc/self/attr/current || true
fi

if [[ "$apparmor_label" == *nautilus* ]] && command -v systemd-run >/dev/null 2>&1 && command -v systemctl >/dev/null 2>&1 && systemctl --user show-environment >/dev/null 2>&1; then
	service_args=(
		--user
		--quiet
		--collect
		--service-type=exec
		"--working-directory=$app_dir"
	)
	for name in HOME USER LOGNAME PATH DISPLAY WAYLAND_DISPLAY XAUTHORITY XDG_RUNTIME_DIR DBUS_SESSION_BUS_ADDRESS XDG_DATA_HOME XDG_CONFIG_HOME XDG_CACHE_HOME XDG_SESSION_TYPE XDG_CURRENT_DESKTOP DESKTOP_SESSION LANG LC_ALL LC_CTYPE PULSE_SERVER PULSE_COOKIE PIPEWIRE_RUNTIME_DIR SDL_VIDEODRIVER SDL_AUDIODRIVER LD_LIBRARY_PATH LD_PRELOAD VK_ICD_FILENAMES; do
		if [[ -n "${!name-}" ]]; then
			service_args+=("--setenv=$name=${!name}")
		fi
	done
	if systemd-run "${service_args[@]}" "$client" "$@"; then
		exit 0
	fi
fi

exec "$client" "$@"

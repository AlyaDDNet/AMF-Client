#!/usr/bin/env python3
"""Bundle the FFmpeg shared-library closure into a relocatable Linux package."""

from __future__ import annotations

import argparse
import re
import shutil
import subprocess
from collections import deque
from pathlib import Path


FFMPEG_LIBRARY = re.compile(r"^lib(?:avcodec|avformat|avutil|swresample|swscale|x264)\.so(?:\.|$)")
ACCELERATION_DISPATCHER_LIBRARY = re.compile(r"^lib(?:va(?:-(?:drm|glx|wayland|x11))?|vdpau)\.so(?:\.|$)")
SYSTEM_LIBRARY = re.compile(
	r"^(?:linux-vdso|ld-linux|libc\.so|libm\.so|libdl\.so|libpthread\.so|librt\.so|"
	r"libresolv\.so|libgcc_s\.so|libstdc\+\+\.so|libnss_|libutil\.so|libz\.so)"
)
HOST_RUNTIME_LIBRARY = re.compile(
	r"^(?:lib(?:X|xcb|drm|vulkan|GL|EGL|gbm|wayland|pulse|asound|pipewire|dbus|udev|input|systemd))"
)
DEPENDENCY = re.compile(r"^\s*(\S+)\s+=>\s+(\S+)")


def run(args: list[str], *, capture: bool = True) -> str:
	result = subprocess.run(args, check=True, text=True, capture_output=capture)
	return result.stdout if capture else ""


def dependencies(path: Path) -> list[tuple[str, Path]]:
	output = run(["ldd", str(path)])
	if "not found" in output:
		raise RuntimeError(f"Unresolved dependency while inspecting {path}: {output.strip()}")
	result = []
	for line in output.splitlines():
		match = DEPENDENCY.match(line)
		if match and match.group(2).startswith("/"):
			result.append((match.group(1), Path(match.group(2))))
	return result


def copy_license(source: Path, destination: Path, soname: str) -> None:
	packages: list[str] = []
	paths = dict.fromkeys((str(source), str(source.resolve())))
	for path in paths:
		owners = subprocess.run(["dpkg-query", "-S", path], text=True, capture_output=True)
		if owners.returncode != 0:
			continue
		for line in owners.stdout.splitlines():
			package, separator, _ = line.partition(": ")
			if separator:
				package = package.split(":", 1)[0]
				if package and package not in packages:
					packages.append(package)

	for package in packages:
		license_file = Path("/usr/share/doc") / package / "copyright"
		if license_file.is_file():
			license_dir = destination / "licenses" / "linux-runtime"
			license_dir.mkdir(parents=True, exist_ok=True)
			shutil.copy2(license_file, license_dir / f"{soname}.copyright")
			return

	if not packages:
		raise RuntimeError(f"No package license owner found for bundled library {soname}")
	raise RuntimeError(f"No distro copyright notice found for bundled library {soname} (owners: {', '.join(packages)})")


def refresh_distribution_manifest(root: Path) -> None:
	"""Keep the manifest in sync with runtime libraries added after packaging."""
	manifest = root / "amf_distribution_manifest.txt"
	if not manifest.is_file():
		raise RuntimeError("Portable package has no distribution manifest")
	files = sorted(
		path.relative_to(root).as_posix()
		for path in root.rglob("*")
		if path.is_file() and path != manifest
	)
	manifest.write_text(
		"# AMF Client distribution manifest v1\n" + "".join(f"{name}\n" for name in files),
		encoding="utf-8",
	)


def main() -> None:
	parser = argparse.ArgumentParser()
	parser.add_argument("--root", type=Path, required=True, help="Extracted portable package root")
	args = parser.parse_args()
	root = args.root.resolve(strict=True)
	clients = [root / "DDNet", root / "DDNet-Server"]
	clients = [path for path in clients if path.is_file()]
	if not clients:
		raise SystemExit("Portable package contains neither DDNet nor DDNet-Server")

	queue: deque[tuple[str, Path]] = deque()
	for executable in clients:
		queue.extend((name, source) for name, source in dependencies(executable) if FFMPEG_LIBRARY.match(name) or ACCELERATION_DISPATCHER_LIBRARY.match(name))
	if not queue:
		raise SystemExit("FFmpeg shared libraries are not linked by the packaged client")

	visited: set[str] = set()
	bundled = 0
	while queue:
		soname, source = queue.popleft()
		if soname in visited or SYSTEM_LIBRARY.match(soname) or (HOST_RUNTIME_LIBRARY.match(soname) and not ACCELERATION_DISPATCHER_LIBRARY.match(soname)):
			continue
		visited.add(soname)
		if not source.is_file():
			raise RuntimeError(f"Resolved runtime library does not exist: {soname}")

		destination = root / soname
		if not destination.exists():
			shutil.copy2(source, destination)
			run(["patchelf", "--set-rpath", "$ORIGIN", str(destination)])
			# Keep the path reported by ldd: dpkg may own the symlink path rather
			# than its canonical target, so resolving it can lose the license owner.
			copy_license(source, root, soname)
			bundled += 1

		for child_name, child_path in dependencies(destination):
			if child_name not in visited and not SYSTEM_LIBRARY.match(child_name) and (not HOST_RUNTIME_LIBRARY.match(child_name) or ACCELERATION_DISPATCHER_LIBRARY.match(child_name)):
				queue.append((child_name, child_path))

	if bundled == 0:
		# A previous package step may already have supplied the libraries; the
		# normal ELF audit still verifies that they resolve inside this directory.
		print("FFmpeg runtime closure already present in the portable package")
	else:
		print(f"Bundled {bundled} FFmpeg runtime libraries and their non-base dependencies")

	acceleration_dispatchers: set[str] = set()
	for executable in clients:
		for soname, resolved_path in dependencies(executable):
			if FFMPEG_LIBRARY.match(soname) and root not in resolved_path.resolve().parents:
				raise RuntimeError(f"{executable.name} resolves {soname} outside the portable package: {resolved_path}")
			if ACCELERATION_DISPATCHER_LIBRARY.match(soname):
				acceleration_dispatchers.add(soname)
				if root not in resolved_path.resolve().parents:
					raise RuntimeError(f"{executable.name} resolves optional video-acceleration dispatcher {soname} outside the portable package: {resolved_path}")
	if acceleration_dispatchers:
		print("Bundled video-acceleration dispatchers: " + ", ".join(sorted(acceleration_dispatchers)))
	else:
		print("No dynamically linked VAAPI/VDPAU dispatchers are required by this build")

	# RUNPATH is not inherited by indirect dependencies. The host may load a
	# newer system libgio while FFmpeg's bundled closure has already loaded an
	# older bundled libglib, producing an ABI mismatch. Keep the bundled
	# non-system closure coherent for the client/server dependency tree while
	# still resolving only relative to the executable directory, never cwd.
	for executable in clients:
		run(["patchelf", "--force-rpath", "--set-rpath", "$ORIGIN", str(executable)])
		dynamic = run(["readelf", "-dW", str(executable)])
		if "(RPATH)" not in dynamic or "(RUNPATH)" in dynamic or "[$ORIGIN]" not in dynamic:
			raise RuntimeError(f"Could not set a single inheritable $ORIGIN RPATH for {executable.name}")

	refresh_distribution_manifest(root)


if __name__ == "__main__":
	main()

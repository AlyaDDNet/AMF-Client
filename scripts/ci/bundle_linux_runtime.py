#!/usr/bin/env python3
"""Bundle the redistributable Linux runtime closure into a portable package."""

from __future__ import annotations

import argparse
import re
import shutil
import subprocess
from collections import deque
from pathlib import Path


DEPENDENCY = re.compile(r"^\s*(\S+)\s+=>\s+(\S+)")
NEEDED_LIBRARY = re.compile(r"\(NEEDED\).*Shared library: \[([^]]+)\]")
PORTABLE_LAUNCHER_MARKER = b"# AMF_PORTABLE_LAUNCHER_VERSION=1"
REQUIRED_RUNTIME_LIBRARIES = {
	"libavcodec.so.58",
	"libavformat.so.58",
	"libavutil.so.56",
	"libswresample.so.3",
	"libswscale.so.5",
	"libGLEW.so.2.2",
	"libSDL2-2.0.so.0",
	"libnotify.so.4",
	"libpulse-simple.so.0",
	"libpulse.so.0",
}
# GPU drivers and Vulkan ICDs are host components loaded into the client
# process, so they must use the host's C++ runtime and GLIBCXX symbol set.
SYSTEM_LIBRARY = re.compile(
	r"^(?:linux-vdso|ld-linux|libc\.so|libm(?:vec)?\.so|libpthread\.so|libdl\.so|"
	r"librt\.so|libresolv\.so|libnss_|libutil\.so|libanl\.so|libthread_db\.so|libstdc\+\+\.so|"
	r"libwayland-|libxkbcommon\.so)"
)
GRAPHICS_SYSTEM_LIBRARY = re.compile(
	r"^(?:libGL(?:\.so|X|dispatch)|libEGL|libOpenGL|libvulkan|libdrm|libgbm|libnvidia|libcuda)(?:[._-]|$)"
)


def run(args: list[str]) -> str:
	result = subprocess.run(args, check=True, text=True, capture_output=True)
	return result.stdout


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


def needed_libraries(path: Path) -> list[str]:
	output = run(["readelf", "-dW", str(path)])
	return [match.group(1) for match in NEEDED_LIBRARY.finditer(output)]


def is_packaged_library(soname: str) -> bool:
	return not SYSTEM_LIBRARY.match(soname) and not GRAPHICS_SYSTEM_LIBRARY.match(soname)


def elf_files(root: Path) -> list[Path]:
	result = []
	for path in sorted(root.rglob("*")):
		if not path.is_file():
			continue
		try:
			with path.open("rb") as file:
				if file.read(4) == b"\x7fELF":
					result.append(path)
		except OSError as error:
			raise RuntimeError(f"Cannot inspect packaged file {path}: {error}") from error
	return result


def copy_license(source: Path, destination: Path, soname: str) -> None:
	packages: list[str] = []
	for path in dict.fromkeys((str(source), str(source.resolve()))):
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


def set_relative_runpath(path: Path) -> None:
	run(["patchelf", "--set-rpath", "$ORIGIN", str(path)])
	value = run(["patchelf", "--print-rpath", str(path)]).strip()
	if value != "$ORIGIN":
		raise RuntimeError(f"Unexpected RPATH/RUNPATH on {path.name}: {value!r}")


def install_portable_launcher(root: Path) -> None:
	client = root / "DDNet"
	real_client = root / "DDNet.bin"
	launcher_source = Path(__file__).resolve().parents[2] / "other" / "amfclient-linux-portable-launcher.sh"
	if not launcher_source.is_file():
		raise RuntimeError(f"Linux portable launcher source is missing: {launcher_source}")
	run(["bash", "-n", str(launcher_source)])

	if client.is_file() and real_client.is_file():
		if PORTABLE_LAUNCHER_MARKER not in client.read_bytes()[:256]:
			raise RuntimeError("Linux package already has DDNet.bin, but DDNet is not the AMF portable launcher")
	elif client.is_file():
		client.replace(real_client)
	elif not real_client.is_file():
		raise RuntimeError("Linux portable package contains neither DDNet nor DDNet.bin")

	if not client.is_file():
		shutil.copy2(launcher_source, client)
	client.chmod(0o755)
	if PORTABLE_LAUNCHER_MARKER not in client.read_bytes()[:256]:
		raise RuntimeError("Failed to install the AMF Linux portable launcher")
	if real_client.stat().st_mode & 0o111 == 0:
		raise RuntimeError("DDNet.bin is not executable after launcher installation")


def refresh_distribution_manifest(root: Path) -> None:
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


def write_runtime_notes(root: Path) -> None:
	(root / "README-linux-runtime.txt").write_text(
		"AMF Client 2.1 Nova Linux x86_64 Portable\n\n"
		"Start DDNet from Files or a terminal. DDNet is the portable launcher and "
		"starts the bundled DDNet.bin client. If Ubuntu Files' Nautilus AppArmor "
		"profile is inherited, the launcher asks the user's systemd manager to start "
		"the client in a transient user service. This keeps the graphical session and "
		"session D-Bus environment while avoiding that inherited Nautilus label. It "
		"does not disable AppArmor, change system policy, or require administrator "
		"privileges. On systems without an active systemd user manager, it starts the "
		"client directly. The archive contains SDL2, GLEW, FFmpeg, "
		"and the redistributable runtime-library closure used by the client, server, "
		"and Updater V2. Bundled shared libraries use a relative $ORIGIN RUNPATH.\n\n"
		"System requirements are x86_64 Linux with glibc 2.35 or newer, an active "
		"X11 or Wayland display session and the distribution's "
		"OpenGL or Vulkan loader, GPU driver, and C++ standard library. The display "
		"server, Wayland client libraries, graphics loaders and GPU drivers, glibc, "
		"and audio services are "
		"supplied by the operating system and are not included. If a "
		"system component is missing, the dynamic loader reports its shared-library "
		"name before the client starts. Runtime-library copyright notices are in "
		"licenses/linux-runtime/.\n",
		encoding="utf-8",
	)


def main() -> int:
	parser = argparse.ArgumentParser()
	parser.add_argument("--root", type=Path, required=True, help="Extracted Linux portable package root")
	args = parser.parse_args()
	root = args.root.resolve(strict=True)
	install_portable_launcher(root)
	initial_elfs = elf_files(root)
	if not initial_elfs:
		raise SystemExit("Portable package contains no ELF files")

	queue: deque[tuple[str, Path]] = deque()
	for binary in initial_elfs:
		direct = dependencies(binary)
		if direct:
			set_relative_runpath(binary)
		queue.extend((name, source) for name, source in direct if is_packaged_library(name))

	visited: set[str] = set()
	bundled: list[str] = []
	while queue:
		soname, source = queue.popleft()
		if soname in visited or not is_packaged_library(soname):
			continue
		visited.add(soname)
		destination = root / soname
		if not destination.exists():
			shutil.copy2(source, destination)
			copy_license(source, root, soname)
			bundled.append(soname)
		# Resolve the full closure while the library still has its system RUNPATH.
		# Replacing RUNPATH first can hide private dependencies in subdirectories,
		# such as libpulsecommon under /usr/lib/.../pulseaudio.
		queue.extend((name, child) for name, child in dependencies(source) if is_packaged_library(name))

	for library in root.iterdir():
		if library.is_file() and library.name in visited:
			set_relative_runpath(library)

	write_runtime_notes(root)
	missing_runtime_libraries = sorted(name for name in REQUIRED_RUNTIME_LIBRARIES if not (root / name).is_file())
	if missing_runtime_libraries:
		raise RuntimeError(f"Portable package is missing required runtime libraries: {', '.join(missing_runtime_libraries)}")
	for binary in elf_files(root):
		# ldd also lists the host system libraries used transitively by system
		# display components. Require every dynamic dependency to resolve, and
		# require each directly needed redistributable library to be bundled.
		dependencies(binary)
		for soname in needed_libraries(binary):
			if is_packaged_library(soname) and not (root / soname).is_file():
				raise RuntimeError(f"{binary.name} is missing directly needed bundled library {soname}")

	refresh_distribution_manifest(root)
	print(f"Bundled {len(bundled)} redistributable shared libraries for {len(initial_elfs)} packaged ELF files")
	print("Kept glibc, Wayland display libraries, OpenGL/Vulkan loaders, GPU drivers, display server, and audio services as system components")
	return 0


if __name__ == "__main__":
	raise SystemExit(main())

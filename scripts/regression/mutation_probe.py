#!/usr/bin/env python3
"""Detect controlled mutations in actual AMF production policy headers in an isolated CMake project."""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

MUTATIONS = (
	("fast-input-reset", "game/client/components/tclient/fast_input_lifecycle.h",
	 "\tFireAction = false;", "\tFireAction = true;", "fast-input"),
	("game-without-hud-aspect", "game/client/components/tclient/amf_aspect_ratio_policy.h",
	 "return IsActiveGameplay && !AspectBlocked && ApplyMode == 2;",
	 "return IsActiveGameplay && !AspectBlocked && ApplyMode == 1;", "aspect-ratio"),
	("impact-checkpoint-finalized-guard", "game/client/components/tclient/impact/impact_checkpoint_policy.h",
	 "Enabled && HasCurrentRun && !Finalized && !WaitingWithoutParticipants",
	 "Enabled && HasCurrentRun && Finalized && !WaitingWithoutParticipants", "impact"),
	("music-player-center-anchor", "game/client/components/tclient/music_player/music_player_layout_policy.h",
	 "CenterX - Width * 0.5f, CenterY", "CenterX - Width, CenterY", "hud"),
	("presence-client-id-zero", "game/client/components/tclient/amf_presence_policy.h",
	 "ClientId >= 0 && ClientId < MaxClients", "ClientId > 0 && ClientId < MaxClients", "presence"),
	("amf-identity-announcement", "engine/client/client_identity.h",
	 "std::array<EAnnouncement, 1>", "std::array<EAnnouncement, 2>", "identity"),
)


def checked(command: list[str], cwd: Path) -> None:
	result = subprocess.run(command, cwd=cwd, text=True, capture_output=True, check=False)
	if result.returncode:
		raise RuntimeError(f"command failed ({result.returncode}): {' '.join(command)}\n{result.stdout}{result.stderr}")


def main() -> int:
	root = Path(__file__).resolve().parents[2]
	cmake = shutil.which("cmake")
	if not cmake:
		print("FAIL: CMake is required", file=sys.stderr)
		return 1
	probe_source = Path(__file__).with_name("mutation_probe.cpp").resolve()
	try:
		with tempfile.TemporaryDirectory(prefix="amf-mutation-probe-") as temp_dir:
			temp = Path(temp_dir)
			overlay = temp / "overlay" / "src"
			for _, relative_header, _, _, _ in MUTATIONS:
				destination = overlay / relative_header
				destination.parent.mkdir(parents=True, exist_ok=True)
				destination.write_text((root / "src" / relative_header).read_text(encoding="utf-8"), encoding="utf-8")
			project = temp / "project"
			project.mkdir()
			(project / "CMakeLists.txt").write_text(
				"cmake_minimum_required(VERSION 3.20)\n"
				"project(amf_mutation_probe LANGUAGES CXX)\n"
				"set(CMAKE_CXX_STANDARD 20)\nset(CMAKE_CXX_STANDARD_REQUIRED ON)\n"
				"add_executable(amf_mutation_probe \"${AMF_PROBE_SOURCE}\")\n"
				"target_include_directories(amf_mutation_probe PRIVATE \"${AMF_OVERLAY_ROOT}\" \"${AMF_SOURCE_ROOT}\")\n"
				"set_target_properties(amf_mutation_probe PROPERTIES RUNTIME_OUTPUT_DIRECTORY \"${CMAKE_BINARY_DIR}/bin\")\n"
				"foreach(config DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)\n"
				"  set_target_properties(amf_mutation_probe PROPERTIES RUNTIME_OUTPUT_DIRECTORY_${config} \"${CMAKE_BINARY_DIR}/bin\")\n"
				"endforeach()\n", encoding="utf-8")
			build = temp / "build"
			configure = [cmake, "-S", str(project), "-B", str(build), f"-DAMF_PROBE_SOURCE={probe_source}",
				f"-DAMF_OVERLAY_ROOT={overlay}", f"-DAMF_SOURCE_ROOT={root / 'src'}"]
			checked(configure, temp)
			binary = build / "bin" / ("amf_mutation_probe.exe" if os.name == "nt" else "amf_mutation_probe")

			def build_probe() -> None:
				checked([cmake, "--build", str(build), "--config", "Release", "--target", "amf_mutation_probe", "--clean-first", "--parallel", "2"], temp)

			def run(mode: str) -> int:
				result = subprocess.run([str(binary), mode], text=True, capture_output=True, check=False)
				return result.returncode

			build_probe()
			for mode in {entry[4] for entry in MUTATIONS}:
				if run(mode) != 0:
					raise RuntimeError(f"unmodified production assertion failed: {mode}")
			for name, relative_header, before, after, mode in MUTATIONS:
				header = overlay / relative_header
				original = (root / "src" / relative_header).read_text(encoding="utf-8")
				if original.count(before) != 1:
					raise RuntimeError(f"mutation anchor is not unique in {relative_header}")
				header.write_text(original.replace(before, after, 1), encoding="utf-8")
				build_probe()
				status = run(mode)
				if status == 0:
					raise RuntimeError(f"regression probe did not detect mutation {name}")
				print(f"PASS mutation detected: {name} (mutant exit {status})")
				header.write_text(original, encoding="utf-8")
				build_probe()
				if run(mode) != 0:
					raise RuntimeError(f"restored production assertion failed: {name}")
	except (OSError, RuntimeError) as error:
		print(f"FAIL: {error}", file=sys.stderr)
		return 1
	print(f"PASS: {len(MUTATIONS)} controlled mutations detected; temporary source overlays removed on exit")
	return 0


if __name__ == "__main__":
	raise SystemExit(main())

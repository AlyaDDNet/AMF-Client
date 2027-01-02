#!/usr/bin/env python3
"""Write and verify exact-input evidence manifests for staged regression runs."""

from __future__ import annotations

import argparse
import hashlib
import sys
from pathlib import Path


class EvidenceError(RuntimeError):
	pass


STAGE_WORKFLOW_END_STEPS = {
	"smoke": "Upload successful smoke-stage evidence",
	"matrix": "Upload successful matrix-stage evidence",
	"coverage": "Upload successful coverage-stage evidence",
	"mutations": "Upload complete regression gate evidence",
}


def file_set_sha256(root: Path, relative_paths: list[str]) -> str:
	digest = hashlib.sha256()
	for relative_path in sorted(relative_paths):
		path = root / relative_path
		if not path.is_file():
			raise EvidenceError(f"evidence input is missing: {relative_path}")
		digest.update(relative_path.encode("utf-8"))
		digest.update(b"\0")
		digest.update(hashlib.sha256(path.read_bytes()).digest())
		digest.update(b"\n")
	return digest.hexdigest()


def stage_workflow_sha256(root: Path, workflow_file: str, stage: str) -> str:
	if stage not in STAGE_WORKFLOW_END_STEPS:
		raise EvidenceError(f"unknown workflow evidence stage: {stage}")
	path = root / workflow_file
	if not path.is_file():
		raise EvidenceError(f"workflow evidence input is missing: {workflow_file}")
	lines = path.read_text(encoding="utf-8").splitlines(keepends=True)
	step_starts = [index for index, line in enumerate(lines) if line.startswith("      - name: ")]
	end_step = STAGE_WORKFLOW_END_STEPS[stage]
	matching_steps = [index for index in step_starts if lines[index].removeprefix("      - name: ").strip() == end_step]
	if len(matching_steps) != 1:
		raise EvidenceError(f"expected one workflow step named {end_step!r}, found {len(matching_steps)}")
	step_index = matching_steps[0]
	next_steps = [index for index in step_starts if index > step_index]
	end_index = next_steps[0] if next_steps else len(lines)
	# The prefix includes the workflow trigger, job setup, and all prior stages. This
	# keeps earlier evidence stable when only a later-stage block changes.
	payload = (workflow_file + "\0" + "".join(lines[:end_index])).encode("utf-8")
	return hashlib.sha256(payload).hexdigest()


def manifest_values(
	root: Path,
	stage: str,
	result: str,
	baseline_commit: str,
	candidate_commit: str,
	build_cache_key: str,
	toolchain_fingerprint: str,
	scenario_files: list[str],
	instrumentation_files: list[str],
	workflow_file: str,
	parent_manifest: Path | None = None,
) -> dict[str, str]:
	values = {
		"stage": stage,
		"result": result,
		"baseline_commit": baseline_commit,
		"candidate_commit": candidate_commit,
		"build_cache_key": build_cache_key,
		"toolchain_fingerprint": toolchain_fingerprint,
		"scenario_sha256": file_set_sha256(root, scenario_files),
		"instrumentation_sha256": file_set_sha256(root, instrumentation_files),
		"workflow_sha256": file_set_sha256(root, [workflow_file]),
		"workflow_stage_sha256": stage_workflow_sha256(root, workflow_file, stage),
	}
	if parent_manifest is not None:
		if not parent_manifest.is_file():
			raise EvidenceError(f"parent stage manifest is missing: {parent_manifest}")
		values["parent_manifest_sha256"] = hashlib.sha256(parent_manifest.read_bytes()).hexdigest()
	return values


def write_manifest(path: Path, values: dict[str, str]) -> None:
	path.parent.mkdir(parents=True, exist_ok=True)
	path.write_text("".join(f"{key}={values[key]}\n" for key in sorted(values)), encoding="utf-8")


def read_manifest(path: Path) -> dict[str, str]:
	if not path.is_file():
		raise EvidenceError(f"stage evidence manifest is missing: {path}")
	values = {}
	for line_number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
		if not line or "=" not in line:
			raise EvidenceError(f"malformed stage evidence line {line_number} in {path}")
		key, value = line.split("=", 1)
		if not key or key in values:
			raise EvidenceError(f"duplicate or empty manifest key on line {line_number} in {path}")
		values[key] = value
	return values


def verify_manifest(path: Path, expected: dict[str, str]) -> dict[str, str]:
	actual = read_manifest(path)
	if actual.get("result") != "passed":
		raise EvidenceError(f"evidence is not a passed stage result: {actual.get('result')!r}")
	for key, value in expected.items():
		if actual.get(key) != value:
			raise EvidenceError(f"stage evidence mismatch for {key}: expected {value!r}, got {actual.get(key)!r}")
	return actual


def _arguments() -> argparse.ArgumentParser:
	parser = argparse.ArgumentParser(description=__doc__)
	subparsers = parser.add_subparsers(dest="command", required=True)
	fingerprint_parser = subparsers.add_parser("fingerprint")
	fingerprint_parser.add_argument("--root", required=True, type=Path)
	fingerprint_parser.add_argument("--scenario-file", action="append", required=True)
	fingerprint_parser.add_argument("--instrumentation-file", action="append", required=True)
	fingerprint_parser.add_argument("--workflow-file", required=True)
	for command in ("write", "verify"):
		stage_parser = subparsers.add_parser(command)
		stage_parser.add_argument("--root", required=True, type=Path)
		stage_parser.add_argument("--manifest", required=True, type=Path)
		stage_parser.add_argument("--stage", required=True)
		stage_parser.add_argument("--baseline-commit", required=True)
		stage_parser.add_argument("--candidate-commit", required=True)
		stage_parser.add_argument("--build-cache-key", required=True)
		stage_parser.add_argument("--toolchain-fingerprint", required=True)
		stage_parser.add_argument("--scenario-file", action="append", required=True)
		stage_parser.add_argument("--instrumentation-file", action="append", required=True)
		stage_parser.add_argument("--workflow-file", required=True)
		if command == "write":
			stage_parser.add_argument("--result", choices=("passed", "failed"), required=True)
			stage_parser.add_argument("--parent-manifest", type=Path)
	return parser


def main() -> int:
	args = _arguments().parse_args()
	try:
		if args.command == "fingerprint":
			print(f"scenario_sha256={file_set_sha256(args.root, args.scenario_file)}")
			print(f"instrumentation_sha256={file_set_sha256(args.root, args.instrumentation_file)}")
			print(f"workflow_sha256={file_set_sha256(args.root, [args.workflow_file])}")
			return 0
		if args.command == "write":
			values = manifest_values(
				args.root,
				args.stage,
				args.result,
				args.baseline_commit,
				args.candidate_commit,
				args.build_cache_key,
				args.toolchain_fingerprint,
				args.scenario_file,
				args.instrumentation_file,
				args.workflow_file,
				args.parent_manifest,
			)
			write_manifest(args.manifest, values)
			print(f"wrote {args.stage} stage evidence: {args.manifest}")
			return 0
		expected = manifest_values(
			args.root,
			args.stage,
			"passed",
			args.baseline_commit,
			args.candidate_commit,
			args.build_cache_key,
			args.toolchain_fingerprint,
			args.scenario_file,
			args.instrumentation_file,
			args.workflow_file,
		)
		actual = verify_manifest(
			args.manifest,
			{key: value for key, value in expected.items() if key not in {"candidate_commit", "workflow_sha256"}},
		)
		print(f"verified {args.stage} evidence from candidate commit {actual['candidate_commit']}")
	except EvidenceError as error:
		print(f"FAIL: {error}", file=sys.stderr)
		return 1
	return 0


if __name__ == "__main__":
	raise SystemExit(main())

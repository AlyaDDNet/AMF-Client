#!/usr/bin/env python3
"""Fingerprint mutation inputs and validate reusable per-mutant evidence."""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import sys


class MutationEvidenceError(RuntimeError):
	pass


def canonical_sha256(value: object) -> str:
	data = json.dumps(value, sort_keys=True, separators=(",", ":")).encode("utf-8")
	return hashlib.sha256(data).hexdigest()


def mutation_identity(
	*,
	mutation_name: str,
	build_cache_key: str,
	scenario_sha256: str,
	mutator_sha256: str,
	runner_sha256: str,
	runner_contract_version: str,
	spec: dict[str, str],
	source_root: Path,
) -> dict[str, str]:
	if not mutation_name:
		raise MutationEvidenceError("mutation name must not be empty")
	source_path = spec["source_path"]
	source = source_root / source_path
	if not source.is_file():
		raise MutationEvidenceError(f"mutation source is missing: {source_path}")
	source_sha256 = hashlib.sha256(source.read_bytes()).hexdigest()
	spec_sha256 = canonical_sha256(spec)
	fields = (
		mutation_name,
		build_cache_key,
		scenario_sha256,
		mutator_sha256,
		runner_sha256,
		runner_contract_version,
		spec_sha256,
		source_path,
		source_sha256,
	)
	digest = hashlib.sha256()
	for field in fields:
		digest.update(field.encode("utf-8"))
		digest.update(b"\0")
	return {
		"source_path": source_path,
		"source_sha256": source_sha256,
		"spec_sha256": spec_sha256,
		"input_key": digest.hexdigest(),
	}


def read_result(path: Path) -> dict[str, str]:
	if not path.is_file():
		raise MutationEvidenceError(f"mutation result is missing: {path}")
	result: dict[str, str] = {}
	for line_number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
		if not line or "=" not in line:
			raise MutationEvidenceError(f"malformed result line {line_number}: {path}")
		key, value = line.split("=", 1)
		if not key or key in result:
			raise MutationEvidenceError(f"duplicate or empty result key on line {line_number}: {path}")
		result[key] = value
	return result


def _verify_file(directory: Path, result: dict[str, str], file_key: str, sha_key: str, allow_missing: bool) -> None:
	name = result.get(file_key, "")
	expected_sha = result.get(sha_key, "")
	if allow_missing and name == "missing" and expected_sha == "missing":
		return
	if not name or Path(name).name != name:
		raise MutationEvidenceError(f"invalid {file_key} in mutation evidence")
	path = directory / name
	if not path.is_file():
		raise MutationEvidenceError(f"mutation evidence file is missing: {path}")
	actual_sha = hashlib.sha256(path.read_bytes()).hexdigest()
	if actual_sha != expected_sha:
		raise MutationEvidenceError(f"mutation evidence checksum mismatch: {path}")


def reusable_result(result_path: Path, expected_input_key: str) -> bool:
	try:
		result = read_result(result_path)
		if result.get("result") != "killed" or result.get("input_key") != expected_input_key:
			return False
		directory = result_path.parent
		_verify_file(directory, result, "log_file", "log_sha256", False)
		_verify_file(directory, result, "patch_log_file", "patch_log_sha256", False)
		_verify_file(directory, result, "build_log_file", "build_log_sha256", False)
		_verify_file(directory, result, "restore_build_log_file", "restore_build_log_sha256", False)
		_verify_file(directory, result, "trace_file", "trace_sha256", True)
		return True
	except (OSError, MutationEvidenceError, UnicodeError):
		return False


def main() -> int:
	parser = argparse.ArgumentParser(description=__doc__)
	subparsers = parser.add_subparsers(dest="command", required=True)
	identity_parser = subparsers.add_parser("identity")
	identity_parser.add_argument("--spec-file", required=True, type=Path)
	identity_parser.add_argument("--mutation", required=True)
	identity_parser.add_argument("--source-root", required=True, type=Path)
	identity_parser.add_argument("--build-cache-key", required=True)
	identity_parser.add_argument("--scenario-sha256", required=True)
	identity_parser.add_argument("--mutator-sha256", required=True)
	identity_parser.add_argument("--runner-sha256", required=True)
	identity_parser.add_argument("--runner-contract-version", required=True)

	reuse_parser = subparsers.add_parser("can-reuse")
	reuse_parser.add_argument("--result", required=True, type=Path)
	reuse_parser.add_argument("--input-key", required=True)
	args = parser.parse_args()
	try:
		if args.command == "identity":
			specs = json.loads(args.spec_file.read_text(encoding="utf-8"))
			if args.mutation not in specs:
				raise MutationEvidenceError(f"unknown mutation: {args.mutation}")
			identity = mutation_identity(
				mutation_name=args.mutation,
				build_cache_key=args.build_cache_key,
				scenario_sha256=args.scenario_sha256,
				mutator_sha256=args.mutator_sha256,
				runner_sha256=args.runner_sha256,
				runner_contract_version=args.runner_contract_version,
				spec=specs[args.mutation],
				source_root=args.source_root,
			)
			for key in ("source_path", "source_sha256", "spec_sha256", "input_key"):
				print(f"{key}={identity[key]}")
			print(f"failure_kind={specs[args.mutation]['failure_kind']}")
			print(f"expected_failure={specs[args.mutation]['expected_failure']}")
			return 0
		if reusable_result(args.result, args.input_key):
			return 0
		return 1
	except (OSError, ValueError, MutationEvidenceError, UnicodeError) as error:
		print(f"FAIL: {error}", file=sys.stderr)
		return 2


if __name__ == "__main__":
	raise SystemExit(main())

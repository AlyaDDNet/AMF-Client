#!/usr/bin/env python3
"""Verify that a build's generated 32-character Git revision matches its checkout."""

from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

REVISION_PATTERN = re.compile(r'GIT_SHORTREV_HASH\s*=\s*"([0-9a-f]{32})"\s*;')


class RevisionError(RuntimeError):
	pass


def generated_revision(path: Path) -> str:
	try:
		contents = path.read_text(encoding="utf-8")
	except OSError as error:
		raise RevisionError(f"cannot read generated revision source {path}: {error}") from error
	matches = REVISION_PATTERN.findall(contents)
	if len(matches) != 1:
		raise RevisionError(f"expected exactly one lowercase 32-character revision in {path}, found {len(matches)}")
	return matches[0]


def checkout_revision(repository: Path, git_executable: str = "git") -> str:
	try:
		result = subprocess.run(
			[git_executable, "-C", str(repository), "rev-parse", "--short=32", "HEAD"],
			text=True, capture_output=True, check=False)
	except OSError as error:
		raise RevisionError(f"could not run git: {error}") from error
	if result.returncode:
		raise RevisionError(f"git rev-parse failed: {result.stderr.strip()}")
	revision = result.stdout.strip()
	if not re.fullmatch(r"[0-9a-f]{32}", revision):
		raise RevisionError(f"checkout returned an invalid 32-character revision: {revision!r}")
	return revision


def main() -> int:
	repository_default = Path(__file__).resolve().parents[2]
	parser = argparse.ArgumentParser(description=__doc__)
	parser.add_argument("--repository", type=Path, default=repository_default)
	parser.add_argument("--generated", required=True, type=Path, help="CMake-generated git_revision.cpp")
	parser.add_argument("--git", default="git", help="Git executable")
	args = parser.parse_args()
	try:
		expected = checkout_revision(args.repository.resolve(), args.git)
		actual = generated_revision(args.generated.resolve())
	except RevisionError as error:
		print(f"FAIL: {error}", file=sys.stderr)
		return 1
	if actual != expected:
		print(f"FAIL: generated revision {actual} does not match checkout HEAD {expected}", file=sys.stderr)
		return 1
	print(f"PASS: generated build revision matches checkout HEAD ({actual})")
	return 0


if __name__ == "__main__":
	raise SystemExit(main())

#!/usr/bin/env python3
"""Run the same GoogleTest assertions in two builds and compare their outcomes and stable policy trace."""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Any

TRACE_PREFIX = "AMF_REGRESSION_TRACE "


class GateError(RuntimeError):
	pass


def read_gtest_results(path: Path) -> dict[str, str]:
	try:
		data = json.loads(path.read_text(encoding="utf-8"))
	except (OSError, json.JSONDecodeError) as error:
		raise GateError(f"cannot read GoogleTest result {path}: {error}") from error
	results: dict[str, str] = {}
	for suite in data.get("testsuites", []):
		suite_name = suite.get("name", "")
		for test in suite.get("testsuite", suite.get("tests", [])):
			name = f"{suite_name}.{test.get('name', '')}"
			if name in results:
				raise GateError(f"duplicate test case in GoogleTest output: {name}")
			result = str(test.get("result", "")).upper()
			gtest_status = str(test.get("status", "")).upper()
			if test.get("failures") or test.get("errors"):
				status = "FAIL"
			elif result == "SKIPPED" or gtest_status == "SKIPPED":
				status = "SKIP"
			elif result == "SUPPRESSED" or gtest_status == "NOTRUN":
				status = "DISABLED"
			elif result == "COMPLETED":
				status = "PASS"
			else:
				status = "UNKNOWN"
			results[name] = status
	if not results:
		raise GateError(f"GoogleTest output contained no cases: {path}")
	return results


def read_trace(stdout: str) -> dict[str, Any]:
	lines = [line[len(TRACE_PREFIX):] for line in stdout.splitlines() if line.startswith(TRACE_PREFIX)]
	if len(lines) != 1:
		raise GateError(f"expected one stable trace line, found {len(lines)}")
	try:
		trace = json.loads(lines[0])
	except json.JSONDecodeError as error:
		raise GateError(f"invalid trace JSON: {error}") from error
	if trace.get("schema") != 1:
		raise GateError(f"unsupported trace schema: {trace.get('schema')!r}")
	return trace


def execute(binary: Path, cwd: Path, output: Path, test_filter: str, timeout: int) -> tuple[int, str, str, dict[str, str], dict[str, Any]]:
	command = [str(binary), f"--gtest_filter={test_filter}", f"--gtest_output=json:{output}"]
	try:
		process = subprocess.run(command, cwd=cwd, text=True, capture_output=True, timeout=timeout, check=False)
	except (OSError, subprocess.TimeoutExpired) as error:
		raise GateError(f"could not execute {binary}: {error}") from error
	results = read_gtest_results(output)
	trace = read_trace(process.stdout)
	return process.returncode, process.stdout, process.stderr, results, trace


def compare(baseline: dict[str, str], candidate: dict[str, str]) -> list[str]:
	problems: list[str] = []
	for name, status in baseline.items():
		if status in ("FAIL", "UNKNOWN"):
			problems.append(f"baseline test was not clean: {name} ({status})")
		if name not in candidate:
			problems.append(f"baseline test missing from candidate: {name}")
		elif candidate[name] != status:
			problems.append(f"baseline status changed for {name}: {status} -> {candidate[name]}")
	for name in set(candidate) - set(baseline):
		if candidate[name] != "PASS":
			problems.append(f"candidate-only test is not passing: {name} ({candidate[name]})")
	return problems


def main() -> int:
	parser = argparse.ArgumentParser(description=__doc__)
	parser.add_argument("--baseline", required=True, type=Path, help="baseline testrunner executable")
	parser.add_argument("--candidate", required=True, type=Path, help="candidate testrunner executable")
	parser.add_argument("--baseline-cwd", type=Path, help="working directory for the baseline runner")
	parser.add_argument("--candidate-cwd", type=Path, help="working directory for the candidate runner")
	parser.add_argument("--filter", default="*", help="GoogleTest filter; defaults to the full test suite")
	parser.add_argument("--timeout", type=int, default=900, help="per-run timeout in seconds")
	parser.add_argument("--report", type=Path, help="optional JSON report destination")
	args = parser.parse_args()
	baseline = args.baseline.resolve()
	candidate = args.candidate.resolve()
	if not baseline.is_file() or not candidate.is_file():
		parser.error("both testrunner paths must exist")
	baseline_cwd = (args.baseline_cwd or Path.cwd()).resolve()
	candidate_cwd = (args.candidate_cwd or Path.cwd()).resolve()
	with tempfile.TemporaryDirectory(prefix="amf-regression-diff-") as temp:
		root = Path(temp)
		try:
			base_code, base_out, base_err, base_results, base_trace = execute(baseline, baseline_cwd, root / "baseline.json", args.filter, args.timeout)
			cand_code, cand_out, cand_err, cand_results, cand_trace = execute(candidate, candidate_cwd, root / "candidate.json", args.filter, args.timeout)
		except GateError as error:
			print(f"FAIL: {error}", file=sys.stderr)
			return 2
	problems = compare(base_results, cand_results)
	if base_code != 0:
		problems.append(f"baseline runner exited {base_code}")
	if cand_code != 0:
		problems.append(f"candidate runner exited {cand_code}")
	if base_trace != cand_trace:
		problems.append("stable production-policy trace changed")
	new_tests = sorted(set(cand_results) - set(base_results))
	report = {
		"filter": args.filter,
		"baseline_executable": str(baseline),
		"candidate_executable": str(candidate),
		"baseline_test_count": len(base_results),
		"candidate_test_count": len(cand_results),
		"candidate_only_tests": new_tests,
		"trace_equal": base_trace == cand_trace,
		"baseline_trace": base_trace,
		"candidate_trace": cand_trace,
		"problems": problems,
	}
	if args.report:
		args.report.resolve().write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", encoding="utf-8")
	if problems:
		print("FAIL: regression comparison found differences")
		for problem in problems:
			print(f"- {problem}")
		print(f"baseline cases: {len(base_results)}; candidate cases: {len(cand_results)}")
		return 1
	print(f"PASS: {len(base_results)} baseline cases retained and passing; {len(new_tests)} candidate-only cases; production trace identical")
	return 0


if __name__ == "__main__":
	raise SystemExit(main())

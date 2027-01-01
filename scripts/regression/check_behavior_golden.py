#!/usr/bin/env python3
"""Run the production policy-vector test and compare its output to a reviewed baseline."""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
import tempfile
from pathlib import Path

from compare_gtest_runs import GateError, read_gtest_results, read_trace


def main() -> int:
	default_golden = Path(__file__).with_name("golden") / "policy-trace-eef9be90.json"
	parser = argparse.ArgumentParser(description=__doc__)
	parser.add_argument("--testrunner", required=True, type=Path)
	parser.add_argument("--golden", type=Path, default=default_golden)
	parser.add_argument("--cwd", type=Path, default=Path.cwd())
	parser.add_argument("--timeout", type=int, default=180)
	args = parser.parse_args()
	binary = args.testrunner.resolve()
	golden_path = args.golden.resolve()
	if not binary.is_file():
		parser.error(f"testrunner does not exist: {binary}")
	try:
		golden = json.loads(golden_path.read_text(encoding="utf-8"))
		if golden.get("baseline_commit") != "eef9be9096ccea622951d28d7ad2dff9856ca6d7":
			raise GateError("golden does not name the fixed 2.1.1 source baseline")
		with tempfile.TemporaryDirectory(prefix="amf-policy-golden-") as temp:
			result_path = Path(temp) / "gtest.json"
			process = subprocess.run(
				[str(binary), "--gtest_filter=RegressionTrace.StablePolicyVectors", f"--gtest_output=json:{result_path}"],
				cwd=args.cwd.resolve(), text=True, capture_output=True, timeout=args.timeout, check=False)
			if process.returncode:
				raise GateError(f"policy-vector test failed with exit {process.returncode}\n{process.stdout}\n{process.stderr}")
			results = read_gtest_results(result_path)
			if results != {"RegressionTrace.StablePolicyVectors": "PASS"}:
				raise GateError(f"unexpected policy test result: {results}")
			actual = read_trace(process.stdout)
		if actual != golden.get("trace"):
			print("Expected trace:")
			print(json.dumps(golden.get("trace"), indent=2, sort_keys=True))
			print("Actual trace:")
			print(json.dumps(actual, indent=2, sort_keys=True))
			raise GateError("production policy vector differs from the reviewed stable baseline")
	except (OSError, json.JSONDecodeError, subprocess.TimeoutExpired, GateError) as error:
		print(f"FAIL: {error}", file=sys.stderr)
		return 1
	print("PASS: production policy vector matches the reviewed eef9be90 baseline exactly")
	return 0


if __name__ == "__main__":
	raise SystemExit(main())

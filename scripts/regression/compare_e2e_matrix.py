#!/usr/bin/env python3
"""Compare full-client live traces for every AMF input mode and Sub-Tick setting."""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

from compare_e2e_trace import SUPPORTED_INPUT_MODES, SUPPORTED_SUBTICK_VALUES, TraceContractError, compare


def compare_matrix(baseline_dir: Path, candidate_dir: Path) -> dict:
	results = {}
	for input_mode in sorted(SUPPORTED_INPUT_MODES):
		for subtick_aiming in sorted(SUPPORTED_SUBTICK_VALUES):
			key = f"mode-{input_mode}-subtick-{subtick_aiming}"
			baseline_path = baseline_dir / f"{key}.json"
			candidate_path = candidate_dir / f"{key}.json"
			baseline, _ = compare(baseline_path, candidate_path)
			if baseline["input_mode"] != input_mode or baseline["subtick_aiming"] != subtick_aiming:
				raise TraceContractError(
					f"trace file for {key} contains mode {baseline['input_mode']} and Sub-Tick setting {baseline['subtick_aiming']}"
				)
			results[key] = baseline
	return {
		"baseline": str(baseline_dir),
		"candidate": str(candidate_dir),
		"input_modes_compared": sorted(SUPPORTED_INPUT_MODES),
		"subtick_aiming_values_compared": sorted(SUPPORTED_SUBTICK_VALUES),
		"results": results,
	}


def main() -> int:
	parser = argparse.ArgumentParser(description=__doc__)
	parser.add_argument("--baseline-dir", required=True, type=Path)
	parser.add_argument("--candidate-dir", required=True, type=Path)
	parser.add_argument("--output", type=Path)
	args = parser.parse_args()
	try:
		result = compare_matrix(args.baseline_dir, args.candidate_dir)
	except TraceContractError as error:
		print(f"FAIL: {error}", file=sys.stderr)
		return 1
	serialized = json.dumps(result, indent=2, sort_keys=True) + "\n"
	if args.output:
		args.output.parent.mkdir(parents=True, exist_ok=True)
		args.output.write_text(serialized, encoding="utf-8")
	print("PASS: full-client live traces matched for input modes 0 through 9 with Sub-Tick Aiming OFF and ON")
	print(serialized, end="")
	return 0


if __name__ == "__main__":
	raise SystemExit(main())

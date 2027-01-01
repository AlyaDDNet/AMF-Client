#!/usr/bin/env python3
"""Tests for full-client input-mode matrix comparison."""

from __future__ import annotations

import json
import tempfile
import unittest
from pathlib import Path

from compare_e2e_matrix import compare_matrix
from compare_e2e_trace import TraceContractError
from test_compare_e2e_trace import valid_trace


class LiveInputModeMatrixTest(unittest.TestCase):
	PREDICTION_TICKS = {0: 0, 1: 2, 2: 1, 3: 1, 4: 1, 5: 1, 6: 1, 7: 2, 8: 1, 9: 1}
	SETTING_NAMES = {
		1: "amf_fast_input_amount", 2: "amf_best_input_amount", 3: "amf_saiko_input_amount",
		4: "amf_delta_input_amount", 5: "amf_f_input_amount", 6: "amf_cloud_input_amount",
		7: "amf_saiko_plus_input_amount", 8: "amf_meow_input_amount", 9: "amf_salatik_input_offset",
	}
	SETTING_VALUES = {1: 30, 2: 100, 3: 100, 4: 100, 5: 1000, 6: 100, 7: 100, 8: 100, 9: 100}

	def write_trace(self, folder: Path, mode: int, subtick: int) -> None:
		folder.mkdir(parents=True, exist_ok=True)
		trace = valid_trace()
		trace["input_mode"] = mode
		trace["subtick_aiming"] = subtick
		trace["input_setting"] = None if mode == 0 else {
			"name": self.SETTING_NAMES[mode], "value": self.SETTING_VALUES[mode]
		}
		offset = self.PREDICTION_TICKS[mode]
		trace["prediction"] = [
			{
				"input_mode": mode, "subtick_aiming": subtick, "local_tee": tee,
				"regular_tick": 100 + tee * 20, "fast_tick": 100 + tee * 20 + offset,
				"offset_ticks": offset,
				"regular_x": 10, "regular_y": 20,
				"fast_x": 10 + offset, "fast_y": 20,
				"direction": -1 if tee == 0 else 1, "jump": 1, "fire": 1, "hook": 1,
				"target_x": 200 + tee * 100, "target_y": 100,
			}
			for tee in (0, 1)
		]
		(folder / f"mode-{mode}-subtick-{subtick}.json").write_text(
			json.dumps({"traces": [trace]}), encoding="utf-8"
		)

	def test_compares_all_supported_modes(self) -> None:
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			baseline = root / "baseline"
			candidate = root / "candidate"
			for mode in range(10):
				for subtick in range(2):
					self.write_trace(baseline, mode, subtick)
					self.write_trace(candidate, mode, subtick)
			result = compare_matrix(baseline, candidate)
			self.assertEqual(result["input_modes_compared"], list(range(10)))
			self.assertEqual(result["subtick_aiming_values_compared"], [0, 1])
			self.assertEqual(len(result["results"]), 20)

	def test_missing_mode_is_a_hard_failure(self) -> None:
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			baseline = root / "baseline"
			candidate = root / "candidate"
			for mode in range(10):
				for subtick in range(2):
					if (mode, subtick) != (9, 1):
						self.write_trace(baseline, mode, subtick)
						self.write_trace(candidate, mode, subtick)
			with self.assertRaises(TraceContractError):
				compare_matrix(baseline, candidate)

	def test_mode_mismatch_is_detected(self) -> None:
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			baseline = root / "baseline"
			candidate = root / "candidate"
			for mode in range(10):
				for subtick in range(2):
					self.write_trace(baseline, mode, subtick)
					self.write_trace(candidate, mode, subtick)
			wrong_trace = valid_trace()
			wrong_trace["input_mode"] = 9
			wrong_trace["subtick_aiming"] = 0
			wrong_trace["input_setting"] = {"name": self.SETTING_NAMES[9], "value": self.SETTING_VALUES[9]}
			wrong_trace["prediction"] = [
				{
					"input_mode": 9, "subtick_aiming": 0, "local_tee": tee,
					"regular_tick": 100, "fast_tick": 101, "offset_ticks": 1,
					"regular_x": 10, "regular_y": 20, "fast_x": 11, "fast_y": 20,
					"direction": -1 if tee == 0 else 1, "jump": 1, "fire": 1, "hook": 1,
					"target_x": 200 + tee * 100, "target_y": 100,
				}
				for tee in (0, 1)
			]
			(candidate / "mode-9-subtick-1.json").write_text(
				json.dumps({"traces": [wrong_trace]}), encoding="utf-8"
			)
			with self.assertRaises(TraceContractError):
				compare_matrix(baseline, candidate)

	def test_active_mode_requires_nonzero_prediction_and_matching_setting(self) -> None:
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			baseline = root / "baseline"
			candidate = root / "candidate"
			for mode in range(10):
				for subtick in range(2):
					self.write_trace(baseline, mode, subtick)
					self.write_trace(candidate, mode, subtick)
			path = candidate / "mode-1-subtick-0.json"
			trace = json.loads(path.read_text(encoding="utf-8"))["traces"][0]
			trace["prediction"][0]["offset_ticks"] = 0
			trace["prediction"][0]["fast_tick"] = trace["prediction"][0]["regular_tick"]
			path.write_text(json.dumps({"traces": [trace]}), encoding="utf-8")
			with self.assertRaises(TraceContractError):
				compare_matrix(baseline, candidate)


if __name__ == "__main__":
	unittest.main()

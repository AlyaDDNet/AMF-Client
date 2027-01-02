#!/usr/bin/env python3
"""Mutation checks for semantic live-trace validation."""

from __future__ import annotations

import copy
import unittest

from compare_e2e_trace import TraceContractError, project_trace


def valid_trace() -> dict:
	version = "AMF Client 2.1.1 (0123456789abcdef0123456789abcdef)"
	return {
		"input_mode": 1,
		"subtick_aiming": 0,
		"input_setting": {"name": "amf_fast_input_amount", "value": 30},
		"scenario_seed": 2111,
		"randomized_action_plan": [{"tee": tee, "keysyms": ["a" if tee == 0 else "d", "j", "h"], "pointer_deltas": [[-100, 0], [200, 100]]} for tee in (0, 1) for _ in range(2)],
		"cursor_events": [
			{"tee": 0, "dx": 100.0, "dy": 0.0, "mouse_x": 100.0, "mouse_y": 0.0, "state": 6},
			{"tee": 1, "dx": -100.0, "dy": 0.0, "mouse_x": -100.0, "mouse_y": 0.0, "state": 6},
		],
		"prediction": [
			{
				"input_mode": 1,
				"subtick_aiming": 0,
				"local_tee": 0,
				"regular_tick": 100,
				"fast_tick": 102,
				"offset_ticks": 2,
				"regular_x": 10,
				"regular_y": 20,
				"fast_x": 12,
				"fast_y": 20,
				"direction": -1,
				"jump": 1,
				"fire": 1,
				"hook": 1,
				"target_x": 200,
				"target_y": 100,
			},
			{
				"input_mode": 1,
				"subtick_aiming": 0,
				"local_tee": 1,
				"regular_tick": 120,
				"fast_tick": 122,
				"offset_ticks": 2,
				"regular_x": 15,
				"regular_y": 20,
				"fast_x": 18,
				"fast_y": 20,
				"direction": 1,
				"jump": 1,
				"fire": 1,
				"hook": 1,
				"target_x": 300,
				"target_y": 100,
			},
		],
		"generated_git_hash": "0123456789abcdef0123456789abcdef",
		"metadata": [{"client_id": client_id, "ddnet_version": 13010, "version_string": version} for client_id in (0, 1, 0)],
		"wire_sessions": [
			{
				"client_id": client_id,
				"message_order": ["i-am-bestclient", "iamtater", "exe-size", "clientver"],
				"version_string": version,
				"build_payload": "2.1.1 built on Jan  1 2027, 18:30:00",
				"exe_size": 100000,
				"chunk_flags": [1, 1, 1, 1],
			}
			for client_id in (0, 1, 0)
		],
		"inputs": [
			{"client_id": 0, "direction": 0, "target_x": -100, "target_y": 0, "jump": 0, "fire": 0, "hook": 0, "wanted_weapon": 0, "next_weapon": 0, "previous_weapon": 0},
			{"client_id": 0, "direction": 1, "target_x": -100, "target_y": 0, "jump": 1, "fire": 1, "hook": 1, "wanted_weapon": 2, "next_weapon": 0, "previous_weapon": 0},
			{"client_id": 0, "direction": 0, "target_x": 100, "target_y": 0, "jump": 0, "fire": 1, "hook": 0, "wanted_weapon": 0, "next_weapon": 0, "previous_weapon": 0},
			{"client_id": 1, "direction": 0, "target_x": -100, "target_y": 0, "jump": 0, "fire": 0, "hook": 0, "wanted_weapon": 0, "next_weapon": 0, "previous_weapon": 0},
			{"client_id": 1, "direction": -1, "target_x": -100, "target_y": 0, "jump": 1, "fire": 1, "hook": 1, "wanted_weapon": 2, "next_weapon": 0, "previous_weapon": 0},
			{"client_id": 1, "direction": 0, "target_x": 100, "target_y": 0, "jump": 0, "fire": 1, "hook": 0, "wanted_weapon": 0, "next_weapon": 0, "previous_weapon": 0},
		],
		"joins": [0, 1, 0],
		"motion": {"0": {"direction": 1, "delta_x": 40}, "1": {"direction": -1, "delta_x": -42}},
	}


class LiveTraceMutationTest(unittest.TestCase):
	def test_accepts_complete_trace_and_ignores_dynamic_revision(self) -> None:
		trace = valid_trace()
		trace["generated_git_hash"] = "fedcba9876543210fedcba9876543210"
		for metadata in trace["metadata"]:
			metadata["version_string"] = "AMF Client 2.1.1 (fedcba9876543210fedcba9876543210)"
		for session in trace["wire_sessions"]:
			session["version_string"] = "AMF Client 2.1.1 (fedcba9876543210fedcba9876543210)"
		self.assertTrue(project_trace(trace)["metadata_flags_vital"])

	def test_detects_lost_metadata_message(self) -> None:
		trace = valid_trace()
		trace["wire_sessions"][0]["message_order"].remove("iamtater")
		with self.assertRaises(TraceContractError):
			project_trace(trace)

	def test_detects_missing_dummy_lifecycle(self) -> None:
		trace = valid_trace()
		trace["wire_sessions"] = [trace["wire_sessions"][0], trace["wire_sessions"][2]]
		with self.assertRaises(TraceContractError):
			project_trace(trace)

	def test_detects_hook_input_loss(self) -> None:
		trace = valid_trace()
		trace["inputs"][1]["hook"] = 0
		with self.assertRaises(TraceContractError):
			project_trace(trace)

	def test_detects_direction_or_position_regression(self) -> None:
		trace = valid_trace()
		trace["motion"]["0"]["delta_x"] = -40
		with self.assertRaises(TraceContractError):
			project_trace(trace)

	def test_detects_reversed_main_or_dummy_direction(self) -> None:
		for client_id, input_index, reversed_direction in ((0, 1, -1), (1, 4, 1)):
			with self.subTest(client_id=client_id):
				trace = valid_trace()
				trace["inputs"][input_index]["direction"] = reversed_direction
				with self.assertRaisesRegex(TraceContractError, "combined Direction/Jump/Fire/Hook state"):
					project_trace(trace)

	def test_compares_input_channels_independently_of_network_tick_grouping(self) -> None:
		baseline = valid_trace()
		candidate = copy.deepcopy(baseline)
		candidate["inputs"][1:1] = [
			{"client_id": 0, "direction": 1, "target_x": -100, "target_y": 0, "jump": 0, "fire": 0, "hook": 0, "wanted_weapon": 0, "next_weapon": 0, "previous_weapon": 0},
			{"client_id": 0, "direction": 1, "target_x": -100, "target_y": 0, "jump": 1, "fire": 0, "hook": 0, "wanted_weapon": 0, "next_weapon": 0, "previous_weapon": 0},
		]
		self.assertNotEqual(baseline["inputs"], candidate["inputs"])
		self.assertEqual(project_trace(baseline), project_trace(candidate))

	def test_requires_weapon_two_but_preserves_unstable_intermediate_values(self) -> None:
		baseline = valid_trace()
		candidate = copy.deepcopy(baseline)
		candidate["inputs"].insert(1, {"client_id": 0, "direction": 0, "target_x": -100, "target_y": 0, "jump": 0, "fire": 0, "hook": 0, "wanted_weapon": 5, "next_weapon": 0, "previous_weapon": 0})
		self.assertEqual(project_trace(baseline), project_trace(candidate))

		missing_weapon = copy.deepcopy(baseline)
		for item in missing_weapon["inputs"]:
			if item["client_id"] == 0:
				item["wanted_weapon"] = 0
		with self.assertRaisesRegex(TraceContractError, "weapon-selection input missing"):
			project_trace(missing_weapon)

	def test_detects_real_revision_mismatch(self) -> None:
		trace = copy.deepcopy(valid_trace())
		trace["metadata"][0]["version_string"] = "AMF Client 2.1.1 (aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa)"
		with self.assertRaises(TraceContractError):
			project_trace(trace)

	def test_detects_missing_aim_or_weapon_events(self) -> None:
		trace = valid_trace()
		trace["inputs"] = [item for item in trace["inputs"] if item["client_id"] != 0 or item["target_x"] == -100]
		with self.assertRaises(TraceContractError):
			project_trace(trace)

	def test_detects_cursor_x_loss_even_if_vertical_aim_changes(self) -> None:
		trace = valid_trace()
		for index, item in enumerate(trace["inputs"]):
			if item["client_id"] == 0:
				item["target_x"] = 1
				item["target_y"] = index * 10
		with self.assertRaisesRegex(TraceContractError, "cursor X change"):
			project_trace(trace)

	def test_detects_missing_internal_prediction_observations(self) -> None:
		trace = valid_trace()
		trace["prediction"] = []
		with self.assertRaises(TraceContractError):
			project_trace(trace)

	def test_detects_missing_cursor_delivery(self) -> None:
		trace = valid_trace()
		trace["cursor_events"] = []
		with self.assertRaisesRegex(TraceContractError, "OnCursorMove observations"):
			project_trace(trace)

	def test_detects_no_horizontal_cursor_change_in_observer(self) -> None:
		trace = valid_trace()
		for item in trace["cursor_events"]:
			item["mouse_x"] = 1.0
		with self.assertRaisesRegex(TraceContractError, "no horizontal cursor movement"):
			project_trace(trace)

	def test_rejects_malformed_cursor_observation(self) -> None:
		trace = valid_trace()
		trace["cursor_events"][0]["mouse_x"] = "not-a-coordinate"
		with self.assertRaisesRegex(TraceContractError, "invalid CControls::OnCursorMove"):
			project_trace(trace)

	def test_detects_fast_prediction_offset_regression(self) -> None:
		trace = valid_trace()
		trace["prediction"][0]["offset_ticks"] = 0
		trace["prediction"][0]["fast_tick"] = trace["prediction"][0]["regular_tick"]
		with self.assertRaises(TraceContractError):
			project_trace(trace)


if __name__ == "__main__":
	unittest.main()

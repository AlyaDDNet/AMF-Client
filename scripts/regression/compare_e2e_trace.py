#!/usr/bin/env python3
"""Compare stable and candidate live client/server regression traces."""

from __future__ import annotations

from pathlib import Path
import argparse
import json
import re
import sys

REVISION_RE = re.compile(r"[0-9a-f]{32}")
VERSION_RE = re.compile(r"AMF Client 2\.1\.1 \(([0-9a-f]{32})\)")
BUILD_RE = re.compile(r"2\.1\.1 built on .{11}, [0-2][0-9]:[0-5][0-9]:[0-5][0-9]")
EXPECTED_ORDER = ["i-am-bestclient", "iamtater", "exe-size", "clientver"]
SUPPORTED_INPUT_MODES = set(range(10))
MODE_SETTINGS = {
	0: None,
	1: ("amf_fast_input_amount", 30),
	2: ("amf_best_input_amount", 100),
	3: ("amf_saiko_input_amount", 100),
	4: ("amf_delta_input_amount", 100),
	5: ("amf_f_input_amount", 1000),
	6: ("amf_cloud_input_amount", 100),
	7: ("amf_saiko_plus_input_amount", 100),
	8: ("amf_meow_input_amount", 100),
	9: ("amf_salatik_input_offset", 100),
}
SUPPORTED_SUBTICK_VALUES = {0, 1}
EXPECTED_PREDICTION_TICKS = {0: 0, 1: 2, 2: 1, 3: 1, 4: 1, 5: 1, 6: 1, 7: 2, 8: 1, 9: 1}
EXPECTED_SCENARIO_SEED = 2111


class TraceContractError(ValueError):
	pass


def _one_trace(path: Path) -> dict:
	try:
		data = json.loads(path.read_text(encoding="utf-8"))
	except (OSError, json.JSONDecodeError) as error:
		raise TraceContractError(f"could not read trace {path}: {error}") from error
	traces = data.get("traces")
	if not isinstance(traces, list) or len(traces) != 1:
		raise TraceContractError(f"expected exactly one completed live trace in {path}")
	return traces[0]


def project_trace(trace: dict) -> dict:
	input_mode = trace.get("input_mode")
	if type(input_mode) is not int or input_mode not in SUPPORTED_INPUT_MODES:
		raise TraceContractError(f"full client scenario has an unsupported input mode: {input_mode!r}")
	subtick_aiming = trace.get("subtick_aiming")
	if type(subtick_aiming) is not int or subtick_aiming not in SUPPORTED_SUBTICK_VALUES:
		raise TraceContractError(f"full client scenario has an unsupported Sub-Tick Aiming setting: {subtick_aiming!r}")
	expected_setting = MODE_SETTINGS[input_mode]
	input_setting = trace.get("input_setting")
	if expected_setting is None:
		if input_setting is not None:
			raise TraceContractError(f"Off mode unexpectedly has an active amount setting: {input_setting!r}")
	else:
		expected_name, expected_value = expected_setting
		if input_setting != {"name": expected_name, "value": expected_value}:
			raise TraceContractError(f"input mode {input_mode} did not run with its non-zero setting: {input_setting!r}")
	scenario_seed = trace.get("scenario_seed")
	if type(scenario_seed) is not int or scenario_seed != EXPECTED_SCENARIO_SEED:
		raise TraceContractError(f"full-client trace used an unexpected deterministic scenario seed: {scenario_seed!r}")
	randomized_action_plan = trace.get("randomized_action_plan")
	if not isinstance(randomized_action_plan, list) or len(randomized_action_plan) != 4:
		raise TraceContractError("full-client trace is missing the four seeded mixed-input actions")
	if any(
		not isinstance(item, dict)
		or item.get("tee") not in (0, 1)
		or not isinstance(item.get("keysyms"), list)
		or not item["keysyms"]
		or not isinstance(item.get("pointer_deltas"), list)
		or len(item["pointer_deltas"]) != 2
		or any(not isinstance(point, list) or len(point) != 2 or any(type(coordinate) is not int for coordinate in point) for point in item["pointer_deltas"])
		for item in randomized_action_plan
	):
		raise TraceContractError("full-client trace contains an invalid seeded mixed-input action")
	cursor_events = trace.get("cursor_events")
	if not isinstance(cursor_events, list) or not cursor_events:
		raise TraceContractError("full-client trace is missing actual CControls::OnCursorMove observations")
	if any(not isinstance(item, dict) or type(item.get("mouse_x")) not in (int, float) or type(item.get("mouse_y")) not in (int, float) or type(item.get("tee")) is not int for item in cursor_events):
		raise TraceContractError("full-client trace contains an invalid CControls::OnCursorMove observation")
	if len({round(item["mouse_x"]) for item in cursor_events}) < 2:
		raise TraceContractError("actual CControls::OnCursorMove observations contain no horizontal cursor movement")
	prediction = trace.get("prediction")
	if not isinstance(prediction, list) or not prediction:
		raise TraceContractError("full-client trace is missing internal predicted-world observations")
	if any(type(item.get("input_mode")) is not int or item["input_mode"] != input_mode or type(item.get("subtick_aiming")) is not int or item["subtick_aiming"] != subtick_aiming for item in prediction):
		raise TraceContractError("prediction observer recorded a different input mode or Sub-Tick setting")
	expected_ticks = EXPECTED_PREDICTION_TICKS[input_mode]
	observed_ticks = {item.get("offset_ticks") for item in prediction}
	if observed_ticks != {expected_ticks}:
		raise TraceContractError(f"Input mode {input_mode} produced prediction offsets {sorted(observed_ticks)} instead of {expected_ticks} tick(s)")
	worlds_diverged = any((item.get("fast_x"), item.get("fast_y")) != (item.get("regular_x"), item.get("regular_y")) for item in prediction)
	if bool(expected_ticks) != worlds_diverged:
		raise TraceContractError(f"Input mode {input_mode} fast/regular prediction divergence did not match its active offset contract")
	if any(item.get("fast_tick", 0) - item.get("regular_tick", 0) != expected_ticks for item in prediction):
		raise TraceContractError("prediction tick endpoints disagree with the reported mode-specific offset")
	prediction_tees = {item.get("local_tee") for item in prediction}
	if not {0, 1}.issubset(prediction_tees):
		raise TraceContractError(f"client prediction trace did not cover Main and Dummy selection: {sorted(prediction_tees)}")
	revision = trace.get("generated_git_hash")
	if not isinstance(revision, str) or not REVISION_RE.fullmatch(revision):
		raise TraceContractError("generated build revision is not a lowercase 32-character hash")

	metadata = trace.get("metadata")
	if not isinstance(metadata, list) or len(metadata) < 3:
		raise TraceContractError("server did not record metadata for initial Main, Dummy and reconnect")
	for item in metadata:
		match = VERSION_RE.fullmatch(item.get("version_string", ""))
		if not match or match.group(1) != revision:
			raise TraceContractError(f"server-observed CLIENTVER does not match the built revision: {item}")

	sessions = trace.get("wire_sessions")
	if not isinstance(sessions, list) or len(sessions) < 3:
		raise TraceContractError("server wire capture is missing Main, Dummy or reconnect metadata")
	connection_ids = []
	for session in sessions:
		if session.get("message_order") != EXPECTED_ORDER:
			raise TraceContractError(f"AMF metadata message order changed: {session}")
		if not BUILD_RE.fullmatch(session.get("build_payload", "")):
			raise TraceContractError(f"Build Date/Time payload format changed: {session}")
		if not isinstance(session.get("exe_size"), int) or session["exe_size"] <= 0:
			raise TraceContractError(f"invalid live EXE Size value: {session}")
		flags = session.get("chunk_flags", [])
		if len(flags) != 4 or any(flag & 1 == 0 for flag in flags):
			raise TraceContractError(f"metadata messages were not all received with the vital flag: {session}")
		version_match = VERSION_RE.fullmatch(session.get("version_string", ""))
		if not version_match or version_match.group(1) != revision:
			raise TraceContractError(f"wire CLIENTVER does not contain this build's real Git hash: {session}")
		connection_ids.append(session.get("client_id"))
	if not {0, 1}.issubset(set(connection_ids)):
		raise TraceContractError(f"live wire sessions do not cover Main and Dummy: {connection_ids}")

	inputs = trace.get("inputs")
	if not isinstance(inputs, list):
		raise TraceContractError("missing server-applied input history")
	input_channel_values = {}
	for client_id, direction in ((0, 1), (1, -1)):
		states = [(item["direction"], item["jump"], item["fire"], item["hook"], item["wanted_weapon"], item["next_weapon"], item["previous_weapon"]) for item in inputs if item["client_id"] == client_id]
		states = [state for index, state in enumerate(states) if index == 0 or state != states[index - 1]]
		if not states:
			raise TraceContractError(f"no server-applied input states for connection {client_id}")
		if not any(state[0] == direction and state[1] and state[2] and state[3] for state in states):
			raise TraceContractError(f"combined Direction/Jump/Fire/Hook state missing for connection {client_id}: {states}")
		if states[-1][0] != 0 or states[-1][1] != 0 or states[-1][3] != 0:
			raise TraceContractError(f"released input state missing for connection {client_id}: {states[-1]}")
		if not any(state[4] == 2 for state in states):
			raise TraceContractError(f"weapon-selection input missing for connection {client_id}: {states}")
		target_x_values = {item["target_x"] for item in inputs if item["client_id"] == client_id}
		if len(target_x_values) < 2:
			raise TraceContractError(f"the actual client input events did not produce a cursor X change for connection {client_id}")
		input_channel_values[str(client_id)] = {
			"direction_values": sorted({state[0] for state in states}),
			"jump_values": sorted({state[1] for state in states}),
			"fire_counter_values": sorted({state[2] for state in states}),
			"hook_values": sorted({state[3] for state in states}),
			"wanted_weapon_values": sorted({state[4] for state in states}),
			"next_weapon_values": sorted({state[5] for state in states}),
			"previous_weapon_values": sorted({state[6] for state in states}),
			"target_x_values": sorted(target_x_values),
			"full_control_chord_observed": True,
			"released_controls_observed": True,
		}

	motion = trace.get("motion")
	if not isinstance(motion, dict):
		raise TraceContractError("missing server position result for the controlled movement phases")
	motion_signs = {}
	for client_id, direction in ((0, 1), (1, -1)):
		item = motion.get(str(client_id), motion.get(client_id))
		if not isinstance(item, dict) or item.get("direction") != direction:
			raise TraceContractError(f"movement direction summary missing for connection {client_id}: {item}")
		delta = item.get("delta_x")
		if not isinstance(delta, int) or delta * direction <= 0:
			raise TraceContractError(f"server position did not follow the input direction for connection {client_id}: {item}")
		motion_signs[str(client_id)] = direction

	joins = trace.get("joins")
	if not isinstance(joins, list) or not {0, 1}.issubset(set(joins)):
		raise TraceContractError(f"server join trace does not contain Main and Dummy: {joins}")
	return {
		"input_mode": input_mode,
		"subtick_aiming": subtick_aiming,
		"input_setting": input_setting,
		"scenario_seed": scenario_seed,
		"randomized_action_plan": randomized_action_plan,
		"prediction_offset_ticks": expected_ticks,
		"prediction_fast_regular_worlds_diverged": worlds_diverged,
		"prediction_local_tees": sorted(prediction_tees),
		"server_join_ids": joins,
		"metadata_client_ids": connection_ids,
		"metadata_message_order": [session["message_order"] for session in sessions],
		"metadata_flags_vital": True,
		"build_payload_shape": ["2.1.1 built on <11-char compiler date>, <HH:MM:SS>" for _ in sessions],
		"exe_sizes_positive_and_live_checked": True,
		"input_channel_values": input_channel_values,
		"aim_changed": {"0": True, "1": True},
		"motion_signs": motion_signs,
	}


def compare(baseline_path: Path, candidate_path: Path) -> tuple[dict, dict]:
	baseline = project_trace(_one_trace(baseline_path))
	candidate = project_trace(_one_trace(candidate_path))
	if baseline != candidate:
		keys = sorted(key for key in set(baseline) | set(candidate) if baseline.get(key) != candidate.get(key))
		details = "\n".join(f"{key}: baseline={baseline.get(key)!r}; candidate={candidate.get(key)!r}" for key in keys)
		raise TraceContractError(f"baseline and candidate live behavior differ:\n{details}")
	return baseline, candidate


def main() -> int:
	parser = argparse.ArgumentParser(description=__doc__)
	parser.add_argument("--baseline", required=True, type=Path)
	parser.add_argument("--candidate", required=True, type=Path)
	args = parser.parse_args()
	try:
		baseline, _ = compare(args.baseline, args.candidate)
	except TraceContractError as error:
		print(f"FAIL: {error}", file=sys.stderr)
		return 1
	print("PASS: live client/server input, movement, Main/Dummy/reconnect and server-observed metadata contracts match")
	print(json.dumps(baseline, indent=2, sort_keys=True))
	return 0


if __name__ == "__main__":
	raise SystemExit(main())

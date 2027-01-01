#!/usr/bin/env python3
"""Compare stable and candidate live client/server regression traces."""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path


REVISION_RE = re.compile(r"[0-9a-f]{32}")
VERSION_RE = re.compile(r"AMF Client 2\.1\.1 \(([0-9a-f]{32})\)")
BUILD_RE = re.compile(r"2\.1\.1 built on .{11}, [0-2][0-9]:[0-5][0-9]:[0-5][0-9]")
EXPECTED_ORDER = ["i-am-bestclient", "iamtater", "exe-size", "clientver"]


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
	if trace.get("input_mode") != 1:
		raise TraceContractError(f"full client scenario did not run Fast Input mode: {trace.get('input_mode')!r}")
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
	input_states = {}
	for client_id, direction in ((0, -1), (1, 1)):
		states = [
			(item["direction"], item["jump"], item["fire"], item["hook"], item["wanted_weapon"], item["next_weapon"], item["previous_weapon"])
			for item in inputs if item["client_id"] == client_id
		]
		states = [state for index, state in enumerate(states) if index == 0 or state != states[index - 1]]
		if not states:
			raise TraceContractError(f"no server-applied input states for connection {client_id}")
		if not any(state[0] == direction and state[1] and state[2] and state[3] for state in states):
			raise TraceContractError(f"combined Direction/Jump/Fire/Hook state missing for connection {client_id}: {states}")
		if states[-1][0] != 0 or states[-1][1] != 0 or states[-1][3] != 0:
			raise TraceContractError(f"released input state missing for connection {client_id}: {states[-1]}")
		if not any(state[4] == 2 for state in states):
			raise TraceContractError(f"weapon-selection input missing for connection {client_id}: {states}")
		targets = {(item["target_x"], item["target_y"]) for item in inputs if item["client_id"] == client_id}
		if len(targets) < 2:
			raise TraceContractError(f"the actual client input events did not produce a cursor/aim change for connection {client_id}")
		input_states[str(client_id)] = states

	motion = trace.get("motion")
	if not isinstance(motion, dict):
		raise TraceContractError("missing server position result for the controlled movement phases")
	motion_signs = {}
	for client_id, direction in ((0, -1), (1, 1)):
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
		"input_mode": 1,
		"server_join_ids": joins,
		"metadata_client_ids": connection_ids,
		"metadata_message_order": [session["message_order"] for session in sessions],
		"metadata_flags_vital": True,
		"build_payload_shape": ["2.1.1 built on <11-char compiler date>, <HH:MM:SS>" for _ in sessions],
		"exe_sizes_positive_and_live_checked": True,
		"input_states": input_states,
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

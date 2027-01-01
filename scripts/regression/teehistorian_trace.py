#!/usr/bin/env python3
"""Read the stable DDNet TeeHistorian stream fields used by live regression tests."""

from __future__ import annotations

from pathlib import Path
from uuid import UUID
import hashlib
import json
import re

NAMESPACE = bytes.fromhex("e05ddaaac4e64cfbb6425d48e80c0029")
REVISION_RE = re.compile(r'GIT_SHORTREV_HASH\s*=\s*"([0-9a-f]{32})"\s*;')


def _calculate_uuid(name: str) -> bytes:
	value = bytearray(hashlib.md5(NAMESPACE + name.encode("ascii")).digest())
	value[6] = (value[6] & 0x0F) | 0x30
	value[8] = (value[8] & 0x3F) | 0x80
	return bytes(value)


DDNET_VERSION_UUID = _calculate_uuid("teehistorian-ddnetver@ddnet.tw")
AMF_WIRE_UUIDS = {
	"i-am-bestclient": _calculate_uuid("i-am-bestclient@bestclient.fun"),
	"iamtater": _calculate_uuid("iamtater@sjrc6.github.io"),
	"exe-size": _calculate_uuid("exe-size@bestclient.fun"),
	"clientver": _calculate_uuid("clientver@ddnet.tw"),
}
WIRE_LINE_RE = re.compile(r"regression-net: received client=(\d+) msg=(-?\d+) sys=([01]) flags=(\d+) size=(\d+) data=([0-9A-F ]*)")


class TeeHistorianError(ValueError):
	pass


def _read_int(data: bytes, offset: int) -> tuple[int, int]:
	if offset >= len(data):
		raise TeeHistorianError("truncated variable integer")
	first = data[offset]
	offset += 1
	negative = (first >> 6) & 1
	value = first & 0x3F
	shift = 6
	current = first
	for _ in range(4):
		if not current & 0x80:
			return value ^ (-negative), offset
		if offset >= len(data):
			raise TeeHistorianError("truncated variable integer continuation")
		current = data[offset]
		offset += 1
		mask = 0x0F if shift == 27 else 0x7F
		value |= (current & mask) << shift
		shift += 7
	raise TeeHistorianError("variable integer exceeds five bytes")


def _read_cstring(data: bytes, offset: int) -> tuple[str, int]:
	end = data.find(b"\0", offset)
	if end < 0:
		raise TeeHistorianError("unterminated string")
	try:
		return data[offset:end].decode("utf-8"), end + 1
	except UnicodeDecodeError as error:
		raise TeeHistorianError("invalid UTF-8 string") from error


def _take(data: bytes, offset: int, size: int) -> tuple[bytes, int]:
	end = offset + size
	if size < 0 or end > len(data):
		raise TeeHistorianError("truncated record payload")
	return data[offset:end], end


def _decode_ddnet_version(payload: bytes) -> dict:
	offset = 0
	client_id, offset = _read_int(payload, offset)
	connection_id, offset = _take(payload, offset, 16)
	version, offset = _read_int(payload, offset)
	version_string, offset = _read_cstring(payload, offset)
	if offset != len(payload):
		raise TeeHistorianError("unexpected trailing bytes in CLIENTVER historian payload")
	return {
		"client_id": client_id,
		"connection_id": str(UUID(bytes=connection_id)),
		"ddnet_version": version,
		"version_string": version_string,
	}


def parse_teehistorian(data: bytes) -> dict:
	if len(data) < 17:
		raise TeeHistorianError("file is shorter than historian header")
	header_uuid = data[:16]
	if header_uuid != _calculate_uuid("teehistorian@ddnet.tw"):
		raise TeeHistorianError("unexpected TeeHistorian header UUID")
	header_end = data.find(b"\0", 16)
	if header_end < 0:
		raise TeeHistorianError("unterminated TeeHistorian JSON header")
	try:
		header = json.loads(data[16:header_end].decode("utf-8"))
	except (UnicodeDecodeError, json.JSONDecodeError) as error:
		raise TeeHistorianError("invalid TeeHistorian JSON header") from error

	offset = header_end + 1
	tick = 0
	inputs = []
	positions = []
	metadata = []
	previous_inputs: dict[int, list[int]] = {}
	current_positions: dict[int, tuple[int, int]] = {}
	joins = []
	event_index = 0
	finished = False
	while offset < len(data):
		code, offset = _read_int(data, offset)
		current_event_index = event_index
		event_index += 1
		if code == -1:  # FINISH
			finished = True
			break
		if code == -2:  # TICK_SKIP
			delta, offset = _read_int(data, offset)
			if delta < 0:
				raise TeeHistorianError("negative tick delta")
			tick += delta + 1
		elif code == -3:  # PLAYER_NEW
			client_id, offset = _read_int(data, offset)
			x, offset = _read_int(data, offset)
			y, offset = _read_int(data, offset)
			current_positions[client_id] = (x, y)
			positions.append({"event_index": current_event_index, "tick": tick, "client_id": client_id, "x": x, "y": y, "new": True})
		elif code == -4:  # PLAYER_OLD
			client_id, offset = _read_int(data, offset)
			current_positions.pop(client_id, None)
		elif code in (-5, -6):  # INPUT_DIFF / INPUT_NEW
			client_id, offset = _read_int(data, offset)
			fields = []
			for _ in range(10):
				value, offset = _read_int(data, offset)
				fields.append(value)
			if code == -5:
				if client_id not in previous_inputs:
					raise TeeHistorianError("INPUT_DIFF before INPUT_NEW")
				fields = [old + delta for old, delta in zip(previous_inputs[client_id], fields, strict=True)]
			previous_inputs[client_id] = fields
			inputs.append({
				"event_index": current_event_index,
				"tick": tick,
				"client_id": client_id,
				"direction": fields[0],
				"target_x": fields[1],
				"target_y": fields[2],
				"jump": fields[3],
				"fire": fields[4],
				"hook": fields[5],
				"wanted_weapon": fields[7],
				"next_weapon": fields[8],
				"previous_weapon": fields[9],
			})
		elif code == -7:  # MESSAGE
			_, offset = _read_int(data, offset)  # client id
			size, offset = _read_int(data, offset)
			_, offset = _take(data, offset, size)
		elif code == -8:  # JOIN
			client_id, offset = _read_int(data, offset)
			joins.append(client_id)
		elif code == -9:  # DROP
			_, offset = _read_int(data, offset)
			_, offset = _read_cstring(data, offset)
		elif code == -10:  # CONSOLE_COMMAND
			_, offset = _read_int(data, offset)
			_, offset = _read_int(data, offset)
			_, offset = _read_cstring(data, offset)
			argc, offset = _read_int(data, offset)
			if argc < 0 or argc > 4096:
				raise TeeHistorianError("invalid console command argument count")
			for _ in range(argc):
				_, offset = _read_cstring(data, offset)
		elif code == -11:  # EX
			uuid_raw, offset = _take(data, offset, 16)
			size, offset = _read_int(data, offset)
			payload, offset = _take(data, offset, size)
			if uuid_raw == DDNET_VERSION_UUID:
				metadata.append(_decode_ddnet_version(payload))
		elif code >= 0:  # player position delta
			client_id = code
			dx, offset = _read_int(data, offset)
			dy, offset = _read_int(data, offset)
			if client_id not in current_positions:
				raise TeeHistorianError("position delta before PLAYER_NEW")
			x, y = current_positions[client_id]
			current_positions[client_id] = (x + dx, y + dy)
			positions.append({"event_index": current_event_index, "tick": tick, "client_id": client_id, "x": x + dx, "y": y + dy, "dx": dx, "dy": dy})
		else:
			raise TeeHistorianError(f"unknown historian event {code}")
	if not finished:
		raise TeeHistorianError("missing FINISH event")
	return {"header": header, "inputs": inputs, "positions": positions, "metadata": metadata, "joins": joins}


def parse_wire_observations(lines: list[str]) -> list[dict]:
	observations = []
	for line in lines:
		match = WIRE_LINE_RE.search(line)
		if not match:
			continue
		client_id, message_id, system, flags, size, encoded = match.groups()
		try:
			data = bytes.fromhex(encoded)
		except ValueError as error:
			raise TeeHistorianError("invalid hex in server wire observation") from error
		if len(data) != int(size):
			raise TeeHistorianError(f"server wire observation length mismatch: said {size}, captured {len(data)}")
		message, offset = _read_int(data, 0)
		wire_system = message & 1
		wire_message_id = message >> 1
		if wire_system != int(system):
			raise TeeHistorianError("server wire observer system flag disagrees with message bytes")
		message_uuid = None
		payload_offset = offset
		if wire_message_id == 0:
			uuid_raw, payload_offset = _take(data, offset, 16)
			message_uuid = uuid_raw
		observations.append({
			"client_id": int(client_id),
			"message_id": int(message_id),
			"system": bool(int(system)),
			"flags": int(flags),
			"data": data,
			"uuid": message_uuid,
			"payload_offset": payload_offset,
		})
	return observations


def decode_clientver_wire_message(data: bytes, payload_offset: int) -> dict:
	connection_id, offset = _take(data, payload_offset, 16)
	version, offset = _read_int(data, offset)
	version_string, offset = _read_cstring(data, offset)
	if offset != len(data):
		raise TeeHistorianError("unexpected trailing bytes in CLIENTVER wire message")
	return {
		"connection_id": str(UUID(bytes=connection_id)),
		"ddnet_version": version,
		"version_string": version_string,
	}


def decode_string_wire_message(data: bytes, payload_offset: int) -> str:
	value, offset = _read_cstring(data, payload_offset)
	if offset != len(data):
		raise TeeHistorianError("unexpected trailing bytes in string wire message")
	return value


def decode_player_input_wire_message(data: bytes) -> dict:
	message, offset = _read_int(data, 0)
	if message >> 1 != 16 or message & 1 != 1:  # NETMSG_INPUT, system message
		raise TeeHistorianError("wire packet is not a system NETMSG_INPUT")
	last_acked_snapshot, offset = _read_int(data, offset)
	intended_tick, offset = _read_int(data, offset)
	size, offset = _read_int(data, offset)
	if size != 40:
		raise TeeHistorianError(f"unexpected PlayerInput size {size}, wanted 40 bytes")
	fields = []
	for _ in range(size // 4):
		value, offset = _read_int(data, offset)
		fields.append(value)
	if offset != len(data):
		raise TeeHistorianError("unexpected trailing bytes in NETMSG_INPUT")
	return {
		"last_acked_snapshot": last_acked_snapshot,
		"intended_tick": intended_tick,
		"direction": fields[0],
		"target_x": fields[1],
		"target_y": fields[2],
		"jump": fields[3],
		"fire": fields[4],
		"hook": fields[5],
		"wanted_weapon": fields[7],
		"next_weapon": fields[8],
		"previous_weapon": fields[9],
	}


def generated_revision(path: Path) -> str:
	try:
		text = path.read_text(encoding="utf-8")
	except OSError as error:
		raise TeeHistorianError(f"could not read generated revision source {path}: {error}") from error
	matches = REVISION_RE.findall(text)
	if len(matches) != 1:
		raise TeeHistorianError(f"expected one 32-character generated revision, found {len(matches)}")
	return matches[0]

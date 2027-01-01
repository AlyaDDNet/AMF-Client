#!/usr/bin/env python3
"""Tests for decoding server-observed integration traces."""

from __future__ import annotations

from uuid import UUID
import unittest

from teehistorian_trace import (
	DDNET_VERSION_UUID,
	TeeHistorianError,
	_calculate_uuid,
	decode_clientver_wire_message,
	decode_player_input_wire_message,
	parse_teehistorian,
	parse_wire_observations,
)


def pack_int(value: int) -> bytes:
	negative = value < 0
	if negative:
		value = ~value
	result = bytearray([value & 0x3F | (0x40 if negative else 0)])
	value >>= 6
	while value:
		result[-1] |= 0x80
		result.append(value & 0x7F)
		value >>= 7
	return bytes(result)


def pack_string(value: str) -> bytes:
	return value.encode("utf-8") + b"\0"


def historian_fixture() -> bytes:
	connection_id = UUID("fb13a576-d35f-4893-b815-eedc6d98015b").bytes
	version = b"AMF Client 2.1.1 (0123456789abcdef0123456789abcdef)"
	metadata = pack_int(0) + connection_id + pack_int(13010) + pack_string(version.decode())
	input_new = [0, 120, -5, 0, 0, 0, 0, 0, 0, 0]
	input_diff = [-1, 0, 0, 1, 1, 1, 0, 0, 0, 0]
	stream = bytearray()
	stream += pack_int(-2) + pack_int(0)  # first recorded tick
	stream += pack_int(-3) + pack_int(0) + pack_int(512) + pack_int(640)
	stream += pack_int(-6) + pack_int(0) + b"".join(pack_int(x) for x in input_new)
	stream += pack_int(0) + pack_int(-2) + pack_int(0)  # position delta
	stream += pack_int(-5) + pack_int(0) + b"".join(pack_int(x) for x in input_diff)
	stream += pack_int(-11) + DDNET_VERSION_UUID + pack_int(len(metadata)) + metadata
	stream += pack_int(-1)
	header = _calculate_uuid("teehistorian@ddnet.tw") + b'{"version":"2","map_name":"coverage"}\0'
	return header + bytes(stream)


class TeeHistorianTraceTest(unittest.TestCase):
	def test_reads_live_contract_record_shapes(self) -> None:
		trace = parse_teehistorian(historian_fixture())
		self.assertEqual(trace["header"]["map_name"], "coverage")
		self.assertEqual(trace["inputs"][0]["direction"], 0)
		self.assertEqual(trace["inputs"][0]["target_y"], -5)
		self.assertEqual(trace["inputs"][1]["direction"], -1)
		self.assertEqual(trace["inputs"][1]["jump"], 1)
		self.assertEqual(trace["inputs"][1]["fire"], 1)
		self.assertEqual(trace["inputs"][1]["hook"], 1)
		self.assertEqual(trace["positions"][-1]["x"], 510)
		self.assertEqual(trace["positions"][-1]["y"], 640)
		self.assertLess(trace["positions"][0]["event_index"], trace["inputs"][0]["event_index"])
		self.assertLess(trace["inputs"][0]["event_index"], trace["positions"][1]["event_index"])
		self.assertLess(trace["positions"][1]["event_index"], trace["inputs"][1]["event_index"])
		self.assertEqual(trace["metadata"][0]["version_string"], "AMF Client 2.1.1 (0123456789abcdef0123456789abcdef)")

	def test_rejects_invalid_historian_identity(self) -> None:
		data = bytearray(historian_fixture())
		data[0] ^= 1
		with self.assertRaisesRegex(TeeHistorianError, "header UUID"):
			parse_teehistorian(bytes(data))

	def test_rejects_diff_input_without_new_input(self) -> None:
		data = _calculate_uuid("teehistorian@ddnet.tw") + b'{"version":"2"}\0'
		data += pack_int(-5) + pack_int(0) + b"".join(pack_int(0) for _ in range(10)) + pack_int(-1)
		with self.assertRaisesRegex(TeeHistorianError, "INPUT_DIFF before INPUT_NEW"):
			parse_teehistorian(data)

	def test_decodes_server_observed_clientver_payload(self) -> None:
		connection_id = UUID("fb13a576-d35f-4893-b815-eedc6d98015b").bytes
		version = b"AMF Client 2.1.1 (0123456789abcdef0123456789abcdef)"
		data = pack_int(1) + _calculate_uuid("clientver@ddnet.tw") + connection_id + pack_int(13010) + pack_string(version.decode())
		encoded = " ".join(f"{value:02X}" for value in data)
		line = f"server: regression-net: received client=0 msg=65545 sys=1 flags=1 size={len(data)} data={encoded}"
		packet = parse_wire_observations([line])[0]
		self.assertEqual(packet["uuid"], _calculate_uuid("clientver@ddnet.tw"))
		self.assertEqual(decode_clientver_wire_message(packet["data"], packet["payload_offset"])["version_string"], version.decode())

	def test_decodes_server_observed_input_packet(self) -> None:
		fields = [-1, 120, -5, 1, 3, 1, 0, 0, 0, 0]
		data = pack_int((16 << 1) | 1) + pack_int(9) + pack_int(13) + pack_int(40)
		data += b"".join(pack_int(value) for value in fields)
		decoded = decode_player_input_wire_message(data)
		self.assertEqual(decoded["direction"], -1)
		self.assertEqual(decoded["jump"], 1)
		self.assertEqual(decoded["fire"], 3)
		self.assertEqual(decoded["hook"], 1)


if __name__ == "__main__":
	unittest.main()

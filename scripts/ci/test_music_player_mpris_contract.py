#!/usr/bin/env python3
"""Guard the Linux MPRIS Player capability query against interface regressions."""

from pathlib import Path


SOURCE = Path(__file__).resolve().parents[2] / "src/game/client/components/tclient/music_player/music_player.cpp"
TEXT = SOURCE.read_text(encoding="utf-8")


def function_body(signature: str) -> str:
	start = TEXT.index(signature)
	opening = TEXT.index("{", start)
	depth = 0
	for index in range(opening, len(TEXT)):
		if TEXT[index] == "{":
			depth += 1
		elif TEXT[index] == "}":
			depth -= 1
			if depth == 0:
				return TEXT[opening + 1 : index]
	raise AssertionError(f"Unterminated function: {signature}")


read_snapshot = function_body("bool ReadServiceSnapshot(const std::string &Service, SNowPlayingSnapshot &Out)")
assert '"GetAll", "org.mpris.MediaPlayer2.Player"' in read_snapshot, "ReadServiceSnapshot must query the MPRIS Player interface"
assert 'str_comp(pKey, "CanControl") == 0' in read_snapshot, "CanControl must be parsed from the Player properties"
assert "HasCanControl = VariantToBool(ValueVariantIter, Out.m_CanControl);" in read_snapshot
assert "Out.m_CanControlKnown = HasCanControl;" in read_snapshot
assert "ReadCanControl(" not in TEXT, "Do not make a second GetAll request for CanControl"

for capability in ("m_CanPrev", "m_CanPlayPause", "m_CanNext", "m_CanSeek", "m_CanSetVolume"):
	assert f"Out.{capability} = Out.{capability} && m_CanControlKnown && m_CanControl;" in TEXT, (
		f"{capability} must remain gated by the provider's reported CanControl value"
	)

assert "m_CanControl = Out.m_CanControl;" in TEXT
assert "m_CanControlKnown = Out.m_CanControlKnown;" in TEXT
print("Linux MPRIS CanControl is read from Player GetAll and per-action capability gates remain intact")

#!/usr/bin/env python3
"""Apply one narrowly scoped regression to a disposable CI checkout for live E2E mutation tests."""

from __future__ import annotations

import argparse
from pathlib import Path


class MutationError(ValueError):
	pass


def _replace_once(path: Path, old: str, new: str) -> None:
	text = path.read_text(encoding="utf-8")
	if text.count(old) != 1:
		raise MutationError(f"expected one mutation anchor in {path}, found {text.count(old)}")
	path.write_text(text.replace(old, new, 1), encoding="utf-8")


def apply(source: Path, mutation: str) -> Path:
	if mutation == "drop-hook-press":
		path = source / "src/game/client/components/controls.cpp"
		old = """\tint *pVariable = pState->m_apVariables[g_Config.m_ClDummy];
\tconst int Stroke = pResult->GetInteger(0);
"""
		new = """\tint *pVariable = pState->m_apVariables[g_Config.m_ClDummy];
\tconst int Stroke = pResult->GetInteger(0);
\tif(pState->m_Input == INPUT_HOOK && Stroke != 0)
\t\treturn; // deliberate mutation: discard Hook press
"""
		_replace_once(path, old, new)
	elif mutation == "drop-hook-release":
		path = source / "src/game/client/components/controls.cpp"
		old = """\tconst int Stroke = pResult->GetInteger(0);
\tif(Stroke == 0 && *pVariable != 0 && pState->m_Input >= 0 &&
"""
		new = """\tconst int Stroke = pResult->GetInteger(0);
\tif(pState->m_Input == INPUT_HOOK && Stroke == 0)
\t\treturn; // deliberate mutation: discard Hook release
\tif(Stroke == 0 && *pVariable != 0 && pState->m_Input >= 0 &&
"""
		_replace_once(path, old, new)
	elif mutation == "route-dummy-input-to-main":
		path = source / "src/game/client/components/controls.cpp"
		old = """\tint *pVariable = pState->m_apVariables[g_Config.m_ClDummy];
\tconst int Stroke = pResult->GetInteger(0);
"""
		new = """\tint *pVariable = pState->m_apVariables[0]; // deliberate mutation: route all state input to Main
\tconst int Stroke = pResult->GetInteger(0);
"""
		_replace_once(path, old, new)
	elif mutation == "freeze-cursor-x":
		path = source / "src/game/client/components/controls.cpp"
		old = """\t\tTarget = ScaleMouseDistance(Target);
\t\tm_aInputData[g_Config.m_ClDummy].m_TargetX = (int)Target.x;
"""
		new = """\t\tTarget = ScaleMouseDistance(Target);
\t\tm_aInputData[g_Config.m_ClDummy].m_TargetX = 1; // deliberate mutation: drop pointer X
"""
		_replace_once(path, old, new)
	elif mutation == "drop-amf-identity":
		path = source / "src/engine/client/client.cpp"
		old = """\tfor(const auto &InfoMessage : aInfoMessages)
\t{
\t\tCMsgPacker Msg(InfoMessage.m_MsgId, true);
"""
		new = """\tfor(const auto &InfoMessage : aInfoMessages)
\t{
\t\tif(InfoMessage.m_MsgId == NETMSG_IAMBESTCLIENT)
\t\t\tcontinue; // deliberate mutation: omit an AMF identity packet
\t\tCMsgPacker Msg(InfoMessage.m_MsgId, true);
"""
		_replace_once(path, old, new)
	elif mutation == "reverse-amf-metadata-order":
		path = source / "src/engine/client/client.cpp"
		old = """\tconst auto aInfoMessages = AmfClientMetadata::BuildAmfClientInfoMessages(CLIENT_RELEASE_VERSION, __DATE__, __TIME__, ExeSize);
\tfor(const auto &InfoMessage : aInfoMessages)
\t{
\t\tCMsgPacker Msg(InfoMessage.m_MsgId, true);
"""
		new = """\tconst auto aInfoMessages = AmfClientMetadata::BuildAmfClientInfoMessages(CLIENT_RELEASE_VERSION, __DATE__, __TIME__, ExeSize);
\tfor(auto It = aInfoMessages.rbegin(); It != aInfoMessages.rend(); ++It)
\t{
\t\tconst auto &InfoMessage = *It; // deliberate mutation: reverse metadata send order
\t\tCMsgPacker Msg(InfoMessage.m_MsgId, true);
"""
		_replace_once(path, old, new)
	elif mutation == "drop-input-packets":
		path = source / "src/engine/client/client.cpp"
		text = path.read_text(encoding="utf-8")
		function = "int CClient::SendMsg(int Conn, CMsgPacker *pMsg, int Flags)"
		position = text.find(function)
		if position < 0:
			raise MutationError(f"could not find SendMsg in {path}")
		anchor = "\tif(State() == IClient::STATE_OFFLINE)\n\t\treturn 0;\n"
		anchor_position = text.find(anchor, position, position + 1500)
		if anchor_position < 0:
			raise MutationError(f"could not find SendMsg state guard in {path}")
		insertion = "\tif(pMsg->m_MsgId == NETMSG_INPUT)\n\t\treturn 0; // deliberate mutation: drop actual client Input packets\n"
		text = text[:anchor_position] + insertion + text[anchor_position:]
		path.write_text(text, encoding="utf-8")
	elif mutation == "zero-fast-prediction-offset":
		path = source / "src/game/client/components/tclient/inputs.cpp"
		old = "\t\treturn g_Config.m_AmfFastInputAmount / 20.0f;\n"
		new = "\t\treturn 0.0f; // deliberate mutation: disable Fast Input prediction offset\n"
		_replace_once(path, old, new)
	elif mutation == "round-fast-offset-down":
		path = source / "src/game/client/components/tclient/inputs.cpp"
		old = "\treturn (int)std::ceil(OffsetTicks);\n"
		new = "\treturn (int)OffsetTicks; // deliberate mutation: truncate fractional prediction ticks\n"
		_replace_once(path, old, new)
	elif mutation == "drop-saiko-plus-extra-tick":
		path = source / "src/game/client/components/tclient/inputs.cpp"
		old = "\t\treturn (int)std::ceil(OffsetTicks + 1.0f);\n"
		new = "\t\treturn (int)std::ceil(OffsetTicks); // deliberate mutation: remove Saiko+ local tick\n"
		_replace_once(path, old, new)
	elif mutation == "offset-clientver-string":
		path = source / "src/engine/client/client.cpp"
		old = "AmfClientMetadata::PackClientVersionMessage(MsgVer, m_ConnectionId, GameClient()->DDNetVersion(), GameClient()->DDNetVersionStr());"
		new = "AmfClientMetadata::PackClientVersionMessage(MsgVer, m_ConnectionId, GameClient()->DDNetVersion(), GameClient()->DDNetVersionStr() + 1); // deliberate mutation: offset the real CLIENTVER string"
		_replace_once(path, old, new)
	else:
		raise MutationError(f"unknown mutation {mutation!r}")
	return path


def main() -> int:
	parser = argparse.ArgumentParser(description=__doc__)
	parser.add_argument("--source", required=True, type=Path)
	parser.add_argument(
		"--mutation",
		required=True,
		choices=(
			"drop-hook-press",
			"drop-hook-release",
			"route-dummy-input-to-main",
			"freeze-cursor-x",
			"drop-amf-identity",
			"reverse-amf-metadata-order",
			"drop-input-packets",
			"zero-fast-prediction-offset",
			"round-fast-offset-down",
			"drop-saiko-plus-extra-tick",
			"offset-clientver-string",
		),
	)
	args = parser.parse_args()
	try:
		path = apply(args.source, args.mutation)
	except (OSError, MutationError) as error:
		parser.error(str(error))
	print(f"applied disposable E2E mutation {args.mutation} in {path}")
	return 0


if __name__ == "__main__":
	raise SystemExit(main())

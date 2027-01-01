#!/usr/bin/env python3
"""Apply the compile-time-only server wire observer to a disposable baseline checkout."""

from __future__ import annotations

import argparse
from pathlib import Path


ANCHOR = """\tif(Result == UNPACKMESSAGE_ERROR)
\t{
\t\treturn;
\t}
"""
OBSERVER = """\n#if defined(AMF_REGRESSION_TRACE)
\t// Observe received application messages only in dedicated regression builds.
\t// This does not change packet handling and is excluded from product builds.
\tconstexpr int MaxRegressionTraceDataSize = 2048;
\tchar aRegressionTraceData[MaxRegressionTraceDataSize * 3 + 1];
\tstr_hex(aRegressionTraceData, sizeof(aRegressionTraceData), pPacket->m_pData, std::min(pPacket->m_DataSize, MaxRegressionTraceDataSize));
\tlog_info("regression-net", "received client=%d msg=%d sys=%d flags=%d size=%d data=%s",
\t\tClientId, Msg, (int)Sys, pPacket->m_Flags, pPacket->m_DataSize, aRegressionTraceData);
#endif
"""


class ObserverPatchError(ValueError):
	pass


def apply(path: Path) -> bool:
	try:
		text = path.read_text(encoding="utf-8")
	except OSError as error:
		raise ObserverPatchError(f"could not read server source {path}: {error}") from error
	if "#if defined(AMF_REGRESSION_TRACE)" in text:
		return False
	if text.count(ANCHOR) != 1:
		raise ObserverPatchError(f"expected exactly one stable message-unpack anchor in {path}")
	try:
		path.write_text(text.replace(ANCHOR, ANCHOR + OBSERVER, 1), encoding="utf-8")
	except OSError as error:
		raise ObserverPatchError(f"could not apply test-only observer to {path}: {error}") from error
	return True


def main() -> int:
	parser = argparse.ArgumentParser(description=__doc__)
	parser.add_argument("--source", required=True, type=Path, help="server.cpp in a disposable checkout")
	args = parser.parse_args()
	try:
		changed = apply(args.source)
	except ObserverPatchError as error:
		parser.error(str(error))
	print("test-only observer already present" if not changed else "test-only observer added")
	return 0


if __name__ == "__main__":
	raise SystemExit(main())

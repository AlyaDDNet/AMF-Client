#!/usr/bin/env python3
"""Inject a compile-time-only cursor observer into a disposable source tree."""

from __future__ import annotations

import argparse
from pathlib import Path


class ObserverError(ValueError):
	pass


ANCHOR = "\tm_aMousePos[g_Config.m_ClDummy] += vec2(x, y) * Factor;\n"
OBSERVER = """
#if defined(AMF_REGRESSION_TRACE)
	// Test-only observation after normal cursor processing. It does not mutate state.
	log_info("regression-cursor", "tee=%d dx=%.3f dy=%.3f mouse_x=%.3f mouse_y=%.3f state=%d",
		g_Config.m_ClDummy, x, y, m_aMousePos[g_Config.m_ClDummy].x, m_aMousePos[g_Config.m_ClDummy].y, Client()->State());
#endif
"""


def apply(path: Path) -> None:
	try:
		text = path.read_text(encoding="utf-8")
	except OSError as error:
		raise ObserverError(f"could not read controls source {path}: {error}") from error
	if "regression-cursor" in text:
		raise ObserverError(f"cursor observer already exists in {path}")
	if text.count(ANCHOR) != 1:
		raise ObserverError(f"expected one post-cursor-update anchor in {path}, found {text.count(ANCHOR)}")
	try:
		path.write_text(text.replace(ANCHOR, ANCHOR + OBSERVER, 1), encoding="utf-8")
	except OSError as error:
		raise ObserverError(f"could not inject cursor observer into {path}: {error}") from error


def main() -> int:
	parser = argparse.ArgumentParser(description=__doc__)
	parser.add_argument("--source", required=True, type=Path, help="controls.cpp in a disposable source tree")
	args = parser.parse_args()
	try:
		apply(args.source)
	except ObserverError as error:
		parser.error(str(error))
	print(f"injected compile-time-only cursor observer into {args.source}")
	return 0


if __name__ == "__main__":
	raise SystemExit(main())

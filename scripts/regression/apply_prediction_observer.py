#!/usr/bin/env python3
"""Inject compile-time-only prediction observations into a disposable source tree."""

from __future__ import annotations

import argparse
from pathlib import Path


class ObserverError(ValueError):
	pass


OBSERVER = """
#if defined(AMF_REGRESSION_TRACE)
	// Test-only observation. It reads the finished prediction state and does not
	// mutate client state or enter non-regression builds.
	if(m_NewPredictedTick)
	{
		const int RegressionLocalId = m_Snap.m_LocalClientId;
		const int RegressionLocalTee = g_Config.m_ClDummy ^ m_IsDummySwapping;
		const CCharacterCore &RegressionFast = m_aClients[RegressionLocalId].m_Predicted;
		const CCharacterCore &RegressionRegular = m_aClients[RegressionLocalId].m_RegularPredicted;
		const CNetObj_PlayerInput &RegressionInput = m_Controls.m_aInputData[RegressionLocalTee];
		log_info("regression-pred", "mode=%d subtick=%d tee=%d regular_tick=%d fast_tick=%d offset_ticks=%d regular_x=%d regular_y=%d fast_x=%d fast_y=%d direction=%d jump=%d fire=%d hook=%d target_x=%d target_y=%d",
			g_Config.m_AmfInputMode, g_Config.m_ClSubTickAiming, LocalTee, FinalTickRegular, FinalTickSelf, FastInputTicks,
			(int)RegressionRegular.m_Pos.x, (int)RegressionRegular.m_Pos.y,
			(int)RegressionFast.m_Pos.x, (int)RegressionFast.m_Pos.y,
			RegressionInput.m_Direction, RegressionInput.m_Jump, RegressionInput.m_Fire,
			RegressionInput.m_Hook, RegressionInput.m_TargetX, RegressionInput.m_TargetY);
	}
#endif
"""


def apply(path: Path) -> None:
	text = path.read_text(encoding="utf-8")
	marker = "\tm_PredictedTick = FinalTickRegular;\n"
	if text.count(marker) != 1:
		raise ObserverError(f"expected one OnPredict trace anchor in {path}, found {text.count(marker)}")
	if "regression-pred" in text:
		raise ObserverError(f"prediction observer already exists in {path}")
	text = text.replace(marker, marker + OBSERVER, 1)
	path.write_text(text, encoding="utf-8")


def main() -> int:
	parser = argparse.ArgumentParser(description=__doc__)
	parser.add_argument("--source", required=True, type=Path, help="gameclient.cpp in a disposable source tree")
	args = parser.parse_args()
	try:
		apply(args.source)
	except (OSError, ObserverError) as error:
		parser.error(str(error))
	print(f"injected compile-time-only prediction observer into {args.source}")
	return 0


if __name__ == "__main__":
	raise SystemExit(main())

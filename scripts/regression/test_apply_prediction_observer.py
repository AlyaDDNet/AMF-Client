#!/usr/bin/env python3
"""Tests for disposable prediction observer injection."""

from __future__ import annotations

import tempfile
import unittest
from pathlib import Path

from apply_prediction_observer import ObserverError, apply


class PredictionObserverPatchTest(unittest.TestCase):
	def test_injects_read_only_compile_guarded_observer_once(self) -> None:
		with tempfile.TemporaryDirectory() as temporary:
			path = Path(temporary) / "gameclient.cpp"
			path.write_text("void CGameClient::OnPredict()\n{\n\tm_PredictedTick = FinalTickRegular;\n}\n", encoding="utf-8")
			apply(path)
			text = path.read_text(encoding="utf-8")
			self.assertEqual(text.count("regression-pred"), 1)
			self.assertIn("#if defined(AMF_REGRESSION_TRACE)", text)
			self.assertIn("const CCharacterCore &RegressionFast", text)
			self.assertIn("\tm_PredictedTick = FinalTickRegular;\n\n#if defined(AMF_REGRESSION_TRACE)", text)
			with self.assertRaises(ObserverError):
				apply(path)

	def test_missing_or_ambiguous_anchor_is_a_hard_failure(self) -> None:
		with tempfile.TemporaryDirectory() as temporary:
			path = Path(temporary) / "gameclient.cpp"
			path.write_text("void CGameClient::OnPredict() {}\n", encoding="utf-8")
			with self.assertRaises(ObserverError):
				apply(path)


if __name__ == "__main__":
	unittest.main()

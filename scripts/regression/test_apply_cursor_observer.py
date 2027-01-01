#!/usr/bin/env python3
"""Tests for disposable cursor observer injection."""

from __future__ import annotations

import tempfile
import unittest
from pathlib import Path

from apply_cursor_observer import ObserverError, apply


class CursorObserverPatchTest(unittest.TestCase):
	def test_injects_read_only_compile_guarded_observer_once(self) -> None:
		with tempfile.TemporaryDirectory() as temporary:
			path = Path(temporary) / "controls.cpp"
			path.write_text(
				"bool CControls::OnCursorMove(float x, float y)\n{\n"
				"\tm_aMousePos[g_Config.m_ClDummy] += vec2(x, y) * Factor;\n}\n",
				encoding="utf-8",
			)
			apply(path)
			text = path.read_text(encoding="utf-8")
			self.assertEqual(text.count("regression-cursor"), 1)
			self.assertIn("#if defined(AMF_REGRESSION_TRACE)", text)
			self.assertIn('dbg_msg("regression-cursor"', text)
			self.assertNotIn('log_info("regression-cursor"', text)
			self.assertIn("mouse_x=%.3f mouse_y=%.3f", text)
			self.assertIn("m_aMousePos[g_Config.m_ClDummy] += vec2(x, y) * Factor;\n\n#if", text)
			with self.assertRaises(ObserverError):
				apply(path)

	def test_missing_or_ambiguous_anchor_is_a_hard_failure(self) -> None:
		with tempfile.TemporaryDirectory() as temporary:
			path = Path(temporary) / "controls.cpp"
			path.write_text("bool CControls::OnCursorMove(float x, float y) {}\n", encoding="utf-8")
			with self.assertRaises(ObserverError):
				apply(path)


if __name__ == "__main__":
	unittest.main()

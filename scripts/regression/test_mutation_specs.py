#!/usr/bin/env python3
"""Validate per-mutant live E2E expectations."""

from __future__ import annotations

import json
from pathlib import Path
import unittest


class MutationSpecsTest(unittest.TestCase):
	def test_all_eleven_mutations_have_one_supported_failure_contract(self) -> None:
		path = Path(__file__).with_name("mutation_specs.json")
		specs = json.loads(path.read_text(encoding="utf-8"))
		self.assertEqual(len(specs), 11)
		for name, spec in specs.items():
			with self.subTest(mutation=name):
				self.assertIn(name, {
					"drop-hook-press", "drop-hook-release", "route-dummy-input-to-main", "freeze-cursor-x",
					"zero-fast-prediction-offset", "round-fast-offset-down", "drop-saiko-plus-extra-tick",
					"drop-amf-identity", "reverse-amf-metadata-order", "offset-clientver-string", "drop-input-packets",
				})
				self.assertTrue(spec["source_path"].startswith("src/"))
				self.assertIn(spec["failure_kind"], {"fixed", "regex"})
				self.assertTrue(spec["expected_failure"])


if __name__ == "__main__":
	unittest.main()

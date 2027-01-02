#!/usr/bin/env python3
"""Tests for staged regression evidence identity checks."""

from __future__ import annotations

from pathlib import Path
import tempfile
import unittest

from stage_evidence import EvidenceError, manifest_values, verify_manifest, write_manifest


class StageEvidenceTest(unittest.TestCase):
	def setUp(self) -> None:
		self.temp_dir = tempfile.TemporaryDirectory()
		self.root = Path(self.temp_dir.name)
		for path, contents in (
			("scenario.py", "scenario-v1"),
			("observer.py", "observer-v1"),
			("workflow.yml", "workflow-v1"),
		):
			(self.root / path).write_text(contents, encoding="utf-8")

	def tearDown(self) -> None:
		self.temp_dir.cleanup()

	def _manifest(self, result: str = "passed") -> dict[str, str]:
		return manifest_values(
			self.root,
			"matrix",
			result,
			"baseline-sha",
			"candidate-sha",
			"build-key",
			"toolchain",
			["scenario.py"],
			["observer.py"],
			"workflow.yml",
		)

	def test_matching_build_scenario_and_workflow_evidence_is_accepted(self) -> None:
		path = self.root / "matrix-evidence.txt"
		write_manifest(path, self._manifest())

		actual = verify_manifest(path, {"stage": "matrix", "build_cache_key": "build-key"})

		self.assertEqual(actual["candidate_commit"], "candidate-sha")

	def test_changed_scenario_input_is_rejected(self) -> None:
		path = self.root / "matrix-evidence.txt"
		write_manifest(path, self._manifest())
		(self.root / "scenario.py").write_text("scenario-v2", encoding="utf-8")

		with self.assertRaisesRegex(EvidenceError, "scenario_sha256"):
			verify_manifest(path, {"scenario_sha256": self._manifest()["scenario_sha256"]})

	def test_changed_workflow_input_is_rejected(self) -> None:
		path = self.root / "matrix-evidence.txt"
		write_manifest(path, self._manifest())
		(self.root / "workflow.yml").write_text("workflow-v2", encoding="utf-8")

		with self.assertRaisesRegex(EvidenceError, "workflow_sha256"):
			verify_manifest(path, {"workflow_sha256": self._manifest()["workflow_sha256"]})

	def test_failed_stage_is_rejected(self) -> None:
		path = self.root / "matrix-evidence.txt"
		write_manifest(path, self._manifest("failed"))

		with self.assertRaisesRegex(EvidenceError, "not a passed"):
			verify_manifest(path, {"stage": "matrix"})


if __name__ == "__main__":
	unittest.main()

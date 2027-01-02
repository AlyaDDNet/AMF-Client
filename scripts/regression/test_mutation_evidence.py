#!/usr/bin/env python3
"""Tests for mutant-specific identities and safe resume behavior."""

from __future__ import annotations

import hashlib
from pathlib import Path
import tempfile
import unittest

from mutation_evidence import mutation_identity, reusable_result


class MutationEvidenceTest(unittest.TestCase):
	def setUp(self) -> None:
		self.temp_dir = tempfile.TemporaryDirectory()
		self.root = Path(self.temp_dir.name)
		(self.root / "src").mkdir()
		(self.root / "src" / "controls.cpp").write_text("stable source", encoding="utf-8")
		self.spec = {
			"source_path": "src/controls.cpp",
			"failure_kind": "fixed",
			"expected_failure": "expected controlled failure",
		}

	def tearDown(self) -> None:
		self.temp_dir.cleanup()

	def _identity(self, **overrides: str) -> dict[str, str]:
		inputs = {
			"mutation_name": "test-mutant",
			"build_cache_key": "build-v1",
			"scenario_sha256": "scenario-v1",
			"mutator_sha256": "mutator-v1",
			"runner_sha256": "runner-v1",
			"runner_contract_version": "1",
		}
		inputs.update(overrides)
		return mutation_identity(**inputs, spec=self.spec, source_root=self.root)

	def test_mutation_identity_changes_when_any_execution_input_changes(self) -> None:
		original = self._identity()["input_key"]
		for change in (
			{"build_cache_key": "build-v2"},
			{"scenario_sha256": "scenario-v2"},
			{"mutator_sha256": "mutator-v2"},
			{"runner_sha256": "runner-v2"},
			{"runner_contract_version": "2"},
		):
			with self.subTest(change=change):
				self.assertNotEqual(original, self._identity(**change)["input_key"])

	def test_contract_and_source_changes_invalidate_only_their_mutant_identity(self) -> None:
		original = self._identity()
		changed_spec = {**self.spec, "expected_failure": "different failure"}
		changed = mutation_identity(
			mutation_name="test-mutant",
			build_cache_key="build-v1",
			scenario_sha256="scenario-v1",
			mutator_sha256="mutator-v1",
			runner_sha256="runner-v1",
			runner_contract_version="1",
			spec=changed_spec,
			source_root=self.root,
		)
		self.assertNotEqual(original["input_key"], changed["input_key"])
		(self.root / "src" / "controls.cpp").write_text("changed source", encoding="utf-8")
		self.assertNotEqual(original["input_key"], self._identity()["input_key"])

	def test_identical_source_and_contract_still_have_distinct_mutant_keys(self) -> None:
		first = self._identity(mutation_name="drop-amf-identity")
		second = self._identity(mutation_name="reverse-amf-metadata-order")

		self.assertNotEqual(first["input_key"], second["input_key"])

	def test_only_intact_killed_result_with_matching_inputs_can_be_reused(self) -> None:
		identity = self._identity()
		result_dir = self.root / "prior-mutant"
		result_dir.mkdir()
		log = result_dir / "mutation.log"
		trace = result_dir / "mutation.trace.json"
		patch_log = result_dir / "mutation.patch.log"
		build_log = result_dir / "mutation.build.log"
		restore_build_log = result_dir / "mutation.restore-build.log"
		log.write_text("expected controlled failure", encoding="utf-8")
		trace.write_text('{"observed": true}', encoding="utf-8")
		patch_log.write_text("patch applied", encoding="utf-8")
		build_log.write_text("mutated client built", encoding="utf-8")
		restore_build_log.write_text("source restored and built", encoding="utf-8")
		result = result_dir / "result.txt"
		result.write_text(
			"\n".join((
				"result=killed",
				f"input_key={identity['input_key']}",
				"log_file=mutation.log",
				f"log_sha256={hashlib.sha256(log.read_bytes()).hexdigest()}",
				"patch_log_file=mutation.patch.log",
				f"patch_log_sha256={hashlib.sha256(patch_log.read_bytes()).hexdigest()}",
				"build_log_file=mutation.build.log",
				f"build_log_sha256={hashlib.sha256(build_log.read_bytes()).hexdigest()}",
				"restore_build_log_file=mutation.restore-build.log",
				f"restore_build_log_sha256={hashlib.sha256(restore_build_log.read_bytes()).hexdigest()}",
				"trace_file=mutation.trace.json",
				f"trace_sha256={hashlib.sha256(trace.read_bytes()).hexdigest()}",
			)) + "\n",
			encoding="utf-8",
		)
		self.assertTrue(reusable_result(result, identity["input_key"]))
		self.assertFalse(reusable_result(result, "different-inputs"))
		log.write_text("altered log", encoding="utf-8")
		self.assertFalse(reusable_result(result, identity["input_key"]))

	def test_survived_or_malformed_results_are_never_reused(self) -> None:
		result = self.root / "result.txt"
		result.write_text("result=survived\ninput_key=matching\n", encoding="utf-8")
		self.assertFalse(reusable_result(result, "matching"))
		result.write_text("result=killed\nresult=survived\ninput_key=matching\n", encoding="utf-8")
		self.assertFalse(reusable_result(result, "matching"))


if __name__ == "__main__":
	unittest.main()

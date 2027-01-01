import json
import tempfile
import unittest
from pathlib import Path

from check_build_revision import RevisionError, generated_revision
from compare_gtest_runs import GateError, compare, read_gtest_results, read_trace


class RegressionToolTests(unittest.TestCase):
	def test_reads_google_test_pass_fail_and_skip(self):
		data = {"testsuites": [{"name": "Suite", "testsuite": [
			{"name": "Pass", "result": "COMPLETED", "failures": []},
			{"name": "Fail", "result": "COMPLETED", "failures": [{"message": "expected"}]},
			{"name": "Skip", "result": "SKIPPED", "failures": []},
		]}]}
		with tempfile.TemporaryDirectory() as directory:
			path = Path(directory) / "result.json"
			path.write_text(json.dumps(data), encoding="utf-8")
			self.assertEqual(read_gtest_results(path), {
				"Suite.Pass": "PASS", "Suite.Fail": "FAIL", "Suite.Skip": "SKIP"})

	def test_comparison_rejects_removed_or_failing_baseline_cases(self):
		self.assertEqual(compare({"A.One": "PASS", "A.Skip": "SKIP", "A.Disabled": "DISABLED"}, {"A.One": "PASS", "A.Skip": "SKIP", "A.Disabled": "DISABLED", "B.New": "PASS"}), [])
		self.assertEqual(len(compare({"A.One": "PASS"}, {})), 1)
		self.assertEqual(len(compare({"A.One": "PASS"}, {"A.One": "FAIL"})), 1)
		self.assertGreaterEqual(len(compare({"A.One": "FAIL"}, {"A.One": "PASS"})), 1)
		self.assertEqual(len(compare({"A.One": "SKIP"}, {"A.One": "PASS"})), 1)
		self.assertEqual(len(compare({}, {"B.New": "SKIP"})), 1)

	def test_trace_requires_single_valid_schema_one_line(self):
		trace = {"schema": 1, "vector": [True, 2]}
		self.assertEqual(read_trace("AMF_REGRESSION_TRACE " + json.dumps(trace)), trace)
		with self.assertRaises(GateError):
			read_trace("")
		with self.assertRaises(GateError):
			read_trace("AMF_REGRESSION_TRACE {bad}")

	def test_generated_build_revision_requires_lowercase_32_character_value(self):
		with tempfile.TemporaryDirectory() as directory:
			path = Path(directory) / "git_revision.cpp"
			path.write_text('const char *GIT_SHORTREV_HASH = "0123456789abcdef0123456789abcdef";\n', encoding="utf-8")
			self.assertEqual(generated_revision(path), "0123456789abcdef0123456789abcdef")
			path.write_text('const char *GIT_SHORTREV_HASH = "0123456789ABCDEF0123456789ABCDEF";\n', encoding="utf-8")
			with self.assertRaises(RevisionError):
				generated_revision(path)


if __name__ == "__main__":
	unittest.main()

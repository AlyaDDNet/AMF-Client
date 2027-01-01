from pathlib import Path
import tempfile
import unittest

from apply_wire_observer import ObserverPatchError, apply


ANCHOR = "\tif(Result == UNPACKMESSAGE_ERROR)\n\t{\n\t\treturn;\n\t}\n"


class WireObserverPatchTest(unittest.TestCase):
	def test_adds_guarded_observer_to_disposable_baseline_and_is_idempotent(self):
		with tempfile.TemporaryDirectory() as directory:
			path = Path(directory) / "server.cpp"
			path.write_text("prefix\n" + ANCHOR + "suffix\n", encoding="utf-8")
			self.assertTrue(apply(path))
			patched = path.read_text(encoding="utf-8")
			self.assertEqual(patched.count("#if defined(AMF_REGRESSION_TRACE)"), 1)
			self.assertFalse(apply(path))
			self.assertEqual(path.read_text(encoding="utf-8"), patched)

	def test_rejects_ambiguous_baseline_anchor_without_modifying_file(self):
		with tempfile.TemporaryDirectory() as directory:
			path = Path(directory) / "server.cpp"
			path.write_text(ANCHOR + ANCHOR, encoding="utf-8")
			with self.assertRaises(ObserverPatchError):
				apply(path)
			self.assertEqual(path.read_text(encoding="utf-8"), ANCHOR + ANCHOR)


if __name__ == "__main__":
	unittest.main()

import tempfile
import unittest
from pathlib import Path

from client_log import wait_for_log_file_exact


class ClientLogTests(unittest.TestCase):
	def test_wait_finds_exact_message_in_timestamped_client_log(self):
		with tempfile.TemporaryDirectory() as directory:
			path = Path(directory) / "client.log"
			path.write_text("2027-01-01 20:38:48 T client: state change. last=2 current=3\n", encoding="utf-8")
			after_offset = path.stat().st_size
			with path.open("a", encoding="utf-8") as log_file:
				log_file.write("2027-01-01 20:38:55 T client: state change. last=3 current=0\n")
			self.assertTrue(wait_for_log_file_exact(path, "client: state change. last=3 current=0", after_offset=after_offset).endswith(
				"client: state change. last=3 current=0"))


if __name__ == "__main__":
	unittest.main()

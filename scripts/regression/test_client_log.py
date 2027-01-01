import tempfile
import unittest
from pathlib import Path

from client_log import wait_for_log_file_exact


class ClientLogTests(unittest.TestCase):
	def test_wait_finds_exact_message_in_timestamped_client_log(self):
		with tempfile.TemporaryDirectory() as directory:
			path = Path(directory) / "client.log"
			path.write_text(
				"2027-01-01 20:38:48 T client: state change. last=2 current=3\n"
				"2027-01-01 20:38:55 T client: state change. last=3 current=0\n",
				encoding="utf-8",
			)
			self.assertTrue(wait_for_log_file_exact(path, "client: state change. last=3 current=0").endswith(
				"client: state change. last=3 current=0"))


if __name__ == "__main__":
	unittest.main()

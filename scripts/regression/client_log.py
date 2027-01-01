"""Polling helpers for client messages written to its persistent logfile."""

from __future__ import annotations

from pathlib import Path
from time import monotonic, sleep


def wait_for_log_file_exact(path: str | Path, expected_line: str, timeout: float = 10.0, *, after_offset: int = 0) -> str:
	"""Wait for an exact DDNet message in a logfile, returning the full line."""
	log_path = Path(path)
	deadline = monotonic() + timeout
	while True:
		try:
			with log_path.open("r", encoding="utf-8", errors="replace") as log_file:
				log_file.seek(after_offset)
				for raw_line in log_file:
					line = raw_line.rstrip("\r\n")
					parts = line.split(" ", 3)
					message = parts[3] if len(parts) == 4 else line
					if message == expected_line:
						return line
		except FileNotFoundError:
			pass
		if monotonic() >= deadline:
			raise TimeoutError(f"timeout waiting for logfile line exactly matching `{expected_line}` in {log_path}")
		sleep(0.05)

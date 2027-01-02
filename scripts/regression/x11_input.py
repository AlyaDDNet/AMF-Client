#!/usr/bin/env python3
"""Small, testable X11 input helpers for live client integration tests."""

from __future__ import annotations

import subprocess


class X11InputError(RuntimeError):
	pass


def move_pointer_to_window(window_id: str, x: int, y: int) -> None:
	"""Set a deterministic starting pointer position relative to an X11 window."""
	result = subprocess.run(
		["xdotool", "mousemove", "--sync", "--window", str(window_id), str(x), str(y)],
		check=False,
		capture_output=True,
		text=True,
		timeout=10,
	)
	if result.returncode != 0:
		detail = result.stderr.strip() or result.stdout.strip() or "no xdotool diagnostic"
		raise X11InputError(f"xdotool pointer move to window {window_id} ({x}, {y}) failed: {detail}")


def move_pointer_relative(delta_x: int, delta_y: int) -> None:
	"""Move the pointer, delimiting negative coordinates from xdotool options."""
	result = subprocess.run(
		["xdotool", "mousemove_relative", "--", str(delta_x), str(delta_y)],
		check=False,
		capture_output=True,
		text=True,
		timeout=10,
	)
	if result.returncode != 0:
		detail = result.stderr.strip() or result.stdout.strip() or "no xdotool diagnostic"
		raise X11InputError(f"xdotool relative pointer move ({delta_x}, {delta_y}) failed: {detail}")

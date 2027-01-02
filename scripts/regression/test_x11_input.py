#!/usr/bin/env python3
"""Tests for X11 input argument handling in live integration scenarios."""

from __future__ import annotations

from unittest.mock import Mock, patch
import unittest

from x11_input import X11InputError, move_pointer_relative, move_pointer_to_window


class X11InputTest(unittest.TestCase):
	@patch("x11_input.subprocess.run")
	def test_pointer_start_position_is_absolute_to_client_window(self, run: Mock) -> None:
		run.return_value = Mock(returncode=0, stdout="", stderr="")

		move_pointer_to_window("1234", 400, 300)

		self.assertEqual(run.call_args.args[0], ["xdotool", "mousemove", "--sync", "--window", "1234", "400", "300"])

	@patch("x11_input.subprocess.run")
	def test_absolute_pointer_failure_contains_xdotool_diagnostic(self, run: Mock) -> None:
		run.return_value = Mock(returncode=1, stdout="", stderr="window not found")

		with self.assertRaisesRegex(X11InputError, "window not found"):
			move_pointer_to_window("1234", 400, 300)

	@patch("x11_input.subprocess.run")
	def test_negative_relative_coordinates_are_delimited_from_options(self, run: Mock) -> None:
		run.return_value = Mock(returncode=0, stdout="", stderr="")

		move_pointer_relative(-320, 0)

		self.assertEqual(run.call_args.args[0], ["xdotool", "mousemove_relative", "--", "-320", "0"])

	@patch("x11_input.subprocess.run")
	def test_failure_contains_xdotool_diagnostic(self, run: Mock) -> None:
		run.return_value = Mock(returncode=1, stdout="", stderr="negative coordinates require --")

		with self.assertRaisesRegex(X11InputError, "negative coordinates require --"):
			move_pointer_relative(-320, 0)


if __name__ == "__main__":
	unittest.main()

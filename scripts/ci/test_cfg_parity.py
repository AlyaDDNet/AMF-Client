#!/usr/bin/env python3
import unittest

from check_cfg_parity import eval_condition


class PlatformConditionTests(unittest.TestCase):
    def test_family_windows_is_limited_to_windows(self):
        self.assertTrue(eval_condition("defined(CONF_FAMILY_WINDOWS)", "windows"))
        self.assertFalse(eval_condition("defined(CONF_FAMILY_WINDOWS)", "linux"))
        self.assertFalse(eval_condition("defined(CONF_FAMILY_WINDOWS)", "android"))

    def test_family_unix_includes_linux_and_android(self):
        self.assertFalse(eval_condition("defined(CONF_FAMILY_UNIX)", "windows"))
        self.assertTrue(eval_condition("defined(CONF_FAMILY_UNIX)", "linux"))
        self.assertTrue(eval_condition("defined(CONF_FAMILY_UNIX)", "android"))

    def test_unknown_platform_family_is_not_assumed_true(self):
        self.assertFalse(eval_condition("defined(CONF_FAMILY_BSD)", "windows"))
        self.assertFalse(eval_condition("defined(CONF_PLATFORM_MACOS)", "linux"))

    def test_mixed_family_and_platform_expression(self):
        expression = "defined(CONF_FAMILY_UNIX) && !defined(CONF_PLATFORM_ANDROID)"
        self.assertFalse(eval_condition(expression, "windows"))
        self.assertTrue(eval_condition(expression, "linux"))
        self.assertFalse(eval_condition(expression, "android"))

    def test_non_platform_feature_macros_remain_included(self):
        self.assertTrue(eval_condition("defined(CONF_SDL)", "linux"))


if __name__ == "__main__":
    unittest.main()

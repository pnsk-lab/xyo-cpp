"""Optional Web AOT size/count policy tests; no compiler or AWS required."""
import importlib.util
import os
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

spec = importlib.util.spec_from_file_location('web_aot_limits_test', Path(__file__).with_name('limits.py'))
limits = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = limits
spec.loader.exec_module(limits)


class LimitTests(unittest.TestCase):
    def test_every_policy_is_unlimited_by_default(self):
        policy = limits.Limits.from_env({})
        self.assertTrue(all(value == '0' for value in policy.to_env().values()))
        self.assertEqual(set(policy.to_env()), set(limits.LIMIT_ENV_NAMES))

    def test_large_values_are_not_rejected_by_default(self):
        policy = limits.Limits()
        self.assertFalse(limits.exceeds(51 * 1024**2, policy.max_input_bytes))
        self.assertFalse(limits.exceeds(201 * 1024**2, policy.max_output_bytes))
        self.assertEqual(limits.require_within(5 * 1024**3, 0, 'input'), 5 * 1024**3)

    def test_positive_policy_is_enforced_at_exact_boundary(self):
        self.assertFalse(limits.exceeds(10, 10))
        self.assertTrue(limits.exceeds(11, 10))
        self.assertEqual(limits.require_within(10, 10, 'project.json'), 10)
        with self.assertRaisesRegex(ValueError, 'project.json exceeds the configured limit'):
            limits.require_within(11, 10, 'project.json')

    def test_all_environment_policies_roundtrip(self):
        env = {name: str(index * 1000000000) for index, name in enumerate(limits.LIMIT_ENV_NAMES)}
        self.assertEqual(limits.Limits.from_env(env).to_env(), env)

    def test_read_process_environment(self):
        with patch.dict(os.environ, {'XYO_WEB_AOT_MAX_INPUT_BYTES': '123'}, clear=True):
            self.assertEqual(limits.Limits.from_env().max_input_bytes, 123)

    def test_zeros_and_leading_zeros(self):
        self.assertEqual(limits.read_limit({'X': '000'}, 'X'), 0)
        self.assertEqual(limits.read_limit({'X': '00042'}, 'X'), 42)
        self.assertEqual(limits.read_limit({}, 'X', 12), 12)

    def test_invalid_environment_values_are_rejected(self):
        for name in limits.LIMIT_ENV_NAMES:
            for value in ('', '-1', '+1', '1.0', 'NaN', ' 1', '1 ', '１２', True, 12, None):
                with self.subTest(name=name, value=value), self.assertRaises(ValueError):
                    limits.Limits.from_env({name: value})

    def test_invalid_direct_limits_and_sizes_are_rejected(self):
        for value in (-1, True, 1.0, '1', None):
            with self.subTest(value=value):
                with self.assertRaises(ValueError):
                    limits.Limits(max_input_bytes=value)
                with self.assertRaises(ValueError):
                    limits.exceeds(value, 0)
                with self.assertRaises(ValueError):
                    limits.exceeds(0, value)

    def test_lambda_and_exporter_allowlists_match(self):
        root = Path(__file__).resolve().parents[2]
        handler_spec = importlib.util.spec_from_file_location('web_aot_limits_handler_test',
            root / 'deploy/web-aot/handler.py')
        handler = importlib.util.module_from_spec(handler_spec)
        sys.modules[handler_spec.name] = handler
        handler_spec.loader.exec_module(handler)
        self.assertEqual(set(handler.LIMIT_ENV_NAMES), set(limits.LIMIT_ENV_NAMES))


if __name__ == '__main__':
    unittest.main()

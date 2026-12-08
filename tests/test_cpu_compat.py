# SPDX-License-Identifier: GPL-3.0-or-later
"""scripts/cpu_compat.py: without a translation plan the legacy CPU feature is off (rexyness/LBPPC#23)."""
import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'scripts'))
import cpu_compat  # noqa: E402


class CpuCompatTest(unittest.TestCase):
    def test_no_plan_is_off_even_when_forced(self):
        # Upstream issues 29/63: a forced or detected legacy CPU stopped the link with "plan could not be loaded".
        missing = Path(tempfile.gettempdir()) / 'no-such-legacy-cpu-plan.json'
        with mock.patch.object(cpu_compat, 'PLAN', missing), \
                mock.patch.object(cpu_compat, 'missing_host_extensions', return_value=['MOVBE']), \
                mock.patch.dict(os.environ, {'BB_LEGACY_CPU': '1'}):
            self.assertFalse(cpu_compat.enabled())
        with mock.patch.object(cpu_compat, 'PLAN', missing), \
                mock.patch.object(cpu_compat, 'missing_host_extensions', return_value=None), \
                mock.patch.dict(os.environ, {}, clear=False):
            os.environ.pop('BB_LEGACY_CPU', None)
            self.assertFalse(cpu_compat.enabled())

    def test_with_a_plan_the_switch_still_decides(self):
        with tempfile.TemporaryDirectory() as folder:
            plan = Path(folder) / 'legacy-cpu-plan.json'
            plan.write_text('{}', encoding='utf-8')
            with mock.patch.object(cpu_compat, 'PLAN', plan):
                with mock.patch.dict(os.environ, {'BB_LEGACY_CPU': '1'}):
                    self.assertTrue(cpu_compat.enabled())
                with mock.patch.dict(os.environ, {'BB_LEGACY_CPU': '0'}):
                    self.assertFalse(cpu_compat.enabled())


if __name__ == '__main__':
    unittest.main()

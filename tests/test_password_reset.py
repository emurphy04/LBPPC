"""The launcher's Change password card is offered only while lbppc.com says password reset is on (its account service
answers a new recovery flow), so it can't appear before the server side is deployed or after a roll-back.
usage: python tests/test_password_reset.py   (run from the repository)"""
import os
import sys
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / 'scripts'))
import lbppc_signin as S  # noqa: E402


class PasswordReset(unittest.TestCase):
    def setUp(self):
        S._reset_on = False
        self.env = mock.patch.dict(os.environ)
        self.env.start()
        os.environ.pop('LBPPC_PASSWORD_RESET', None)

    def tearDown(self):
        self.env.stop()

    def check(self, answer):
        with mock.patch.object(S, '_kratos', **answer):
            return S.check_password_reset()

    def test_off_until_asked(self):
        self.assertFalse(S.password_reset_enabled())

    def test_server_says_on(self):
        self.assertTrue(self.check({'return_value': (200, {'id': 'a-flow'})}))
        self.assertTrue(S.password_reset_enabled())

    def test_server_says_off_or_is_away(self):
        for answer in ({'return_value': (400, {'error': {}})}, {'return_value': (200, {})},
                       {'return_value': (200, [])}, {'side_effect': S.SignInError('away')}):
            S._reset_on = True
            self.assertFalse(self.check(answer))
            self.assertFalse(S.password_reset_enabled())

    def test_environment_decides(self):
        os.environ['LBPPC_PASSWORD_RESET'] = '1'
        self.assertTrue(self.check({'side_effect': AssertionError('asked')}))
        os.environ['LBPPC_PASSWORD_RESET'] = '0'
        self.assertFalse(self.check({'side_effect': AssertionError('asked')}))

    def test_change_refused_while_off(self):
        calls = []

        def kratos(method, url, *_args, **_kwargs):
            calls.append((method, url))
            return 400, {}
        with mock.patch.object(S, '_kratos', kratos), self.assertRaises(S.SignInError):
            S.change_password('player', 'old-password', 'new-password')
        self.assertEqual([('GET', S.KRATOS + '/self-service/recovery/api')], calls)  # no password was sent


if __name__ == '__main__':
    unittest.main()

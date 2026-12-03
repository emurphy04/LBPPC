"""The launcher's friends list stops signing in by itself after shadNet refuses the account (#80): a saved wrong
password used to be tried again every 20 s, and each try counted as another wrong password, so the 15-minute lock
never ended.
usage: python tests/test_friends_signin.py   (run from the repository)"""
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'launcher'))
import lbppc_launcher as L  # noqa: E402

ACCOUNT = ('shadnet.example:31313', 'player', 'wrong-password')


class FakeLauncher:
    def __init__(self):
        self.later = []

    def after(self, ms, callback):
        self.later.append((ms, callback))


class Thread:
    """Runs the work at once, so finished() sees it done."""

    def __init__(self, target, daemon):
        self.target = target

    def start(self):
        self.target()

    def is_alive(self):
        return False


def panel(code):
    p = L.FriendsPanel.__new__(L.FriendsPanel)
    p.launcher = FakeLauncher()
    p.busy = p.paused = False
    p.friends, p.signed_in_as, p.already_in_since, p.refused = None, None, None, None
    p.account = lambda: ACCOUNT
    p.statuses = []
    p.set_status = lambda text, colour: p.statuses.append(text)
    p.draw = lambda: None
    p.logins = 0

    def session(*_args):
        p.logins += 1
        if code:
            raise L.online_accounts.AccountError('refused', code=code)
        return Session()
    L.online_accounts.ShadnetSession = session
    return p


class Session:
    friends = L.online_accounts.Friends()

    def __enter__(self):
        return self

    def __exit__(self, *_):
        pass


def settle(p):
    """Runs everything the panel scheduled (finished() and retries), as the window would over time."""
    for _ in range(20):
        if not p.launcher.later:
            return
        ms, callback = p.launcher.later.pop(0)
        callback()


def main():
    L.threading.Thread = Thread
    failures = 0

    def check(what, ok):
        nonlocal failures
        print(('ok   ' if ok else 'FAIL ') + what)
        failures += not ok

    # Locked (4), no such account (7), wrong password (8): one try, then nothing by itself (after a lock, a saved
    # wrong password would lock it again).
    for code in (8, 7, 4):
        p = panel(code)
        p.run(None, quiet=True)
        settle(p)
        p.run(None, quiet=True)  # the 60 s refresh
        settle(p)
        check(f'code {code}: refused account is not tried again quietly ({p.logins} sign-in)', p.logins == 1)
        p.run(None)  # the player asks (game closed, friend added): tried
        settle(p)
        check(f'code {code}: tried again when asked', p.logins == 2)

    # Another error (server unreachable): still tried again every RETRY_MS until it works.
    p = panel(5)
    p.run(None, quiet=True)
    for _ in range(3):
        ms, callback = p.launcher.later.pop(0)
        callback()
    check(f'other errors: still retried ({p.logins} sign-ins)', p.logins >= 2)

    # A new password for the same name is a new account tuple: tried.
    p = panel(8)
    p.run(None, quiet=True)
    settle(p)
    p.account = lambda: ACCOUNT[:2] + ('right-password',)
    p.run(None, quiet=True)
    settle(p)
    check('a changed password is tried', p.logins == 2)

    # Success clears the refusal.
    p = panel(0)
    p.refused = ACCOUNT
    p.run(None)
    settle(p)
    check('success clears the refusal', p.refused is None and p.signed_in_as == ACCOUNT)

    print('all passed' if not failures else f'{failures} FAILED')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())

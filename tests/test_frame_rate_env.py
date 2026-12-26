# SPDX-License-Identifier: GPL-3.0-or-later
"""scripts/frame_rate_env.py: the frame rate limit at start (merge S2/S3)."""
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'scripts'))
import frame_rate_env  # noqa: E402


class FrameRateEnvTest(unittest.TestCase):
    def ini(self, text):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        path = Path(folder.name) / 'lbppc.ini'
        path.write_text(text, encoding='utf-8')
        return path

    def test_default_is_60(self):
        # 0.2.0 (Ethan): no frame_rate_limit line = 60; an explicit 30 stays the original game.
        for ini in (self.ini('upscaler=fsr3\n'), Path('missing.ini')):
            env = {}
            self.assertIn('limit 60, extra frames on', frame_rate_env.apply(env, ini))
            self.assertEqual(env['LBPPC_FRAME_RATE_LIMIT'], '60')
        self.assertEqual(frame_rate_env.read_limit(self.ini('frame_gen=off\n')), 60)
        env = {}
        self.assertEqual(frame_rate_env.apply(env, self.ini('frame_rate_limit=30\n')), '')
        self.assertEqual(env, {})

    def test_frame_generation_off_by_default(self):
        # 0.2.0-beta2 (Ethan): no frame_gen line = Off (the launcher's FRAME_GEN_DEFAULT, BbSettings' FrameGenOff): 60
        # from the game's own extra frames only.
        env = {}
        line = frame_rate_env.apply(env, self.ini('frame_rate_limit=60\n'))
        self.assertEqual(line, f'Frame rate: limit 60, extra frames on (mode {frame_rate_env.DEFAULT_MODE})')
        env = {}
        self.assertIn('frame generation dlss too', frame_rate_env.apply(env, self.ini('frame_gen=dlss\n')))

    def test_limit_above_30_installs_the_extra_frames(self):
        env = {}
        line = frame_rate_env.apply(env, self.ini('frame_rate_limit=60\n'))
        self.assertIn('extra frames on', line)
        self.assertEqual(env['LBPPC_FRAME_RATE_LIMIT'], '60')
        self.assertEqual(env['LBPPC_60FPS'], frame_rate_env.DEFAULT_MODE)
        self.assertEqual(env['BB_VBLANK_HZ'], '60')
        self.assertEqual(env['BB_FPS_LIMIT'], '0')

    def test_values_are_normalized(self):
        self.assertEqual(frame_rate_env.read_limit(self.ini('frame_rate_limit=12\n')), 30)
        self.assertEqual(frame_rate_env.read_limit(self.ini('frame_rate_limit=5000\n')), 1000)
        self.assertEqual(frame_rate_env.read_limit(self.ini('frame_rate_limit=-7\n')), -1)
        self.assertEqual(frame_rate_env.read_limit(self.ini('frame_rate_limit=0\n')), 0)
        self.assertEqual(frame_rate_env.read_limit(self.ini('frame_rate_limit=x\n')), 60)
        self.assertEqual(frame_rate_env.read_limit(self.ini('frame_rate_limit=60\nframe_rate_limit=120\n')), 120)

    def test_online_runs_the_limit_too(self):
        # 0.2.0 (Ethan's co-op test at 60): online as offline; M-R17: the free camera's hooks on there too, off only
        # with LBPPC_MOUSE_FREECAM_OFFLINE_ONLY=1.
        for online in ({'BB_ONLINE': '1'}, {'BB_SHADNET_NPID': 'player'}, {'LBPPC_NP_USER': 'player'}):
            for opt in ({}, {'LBPPC_60FPS_ONLINE': '1'}):
                env = dict(online, **opt)
                self.assertIn('extra frames on', frame_rate_env.apply(env, self.ini('frame_rate_limit=144\n')))
                self.assertEqual(env['LBPPC_FRAME_RATE_LIMIT'], '144')
                self.assertEqual(env['LBPPC_60FPS'], frame_rate_env.DEFAULT_MODE)
                self.assertNotIn('LBPPC_FREECAM', env)
                env = dict(online, LBPPC_MOUSE_FREECAM_OFFLINE_ONLY='1', **opt)
                frame_rate_env.apply(env, self.ini('frame_rate_limit=144\n'))
                self.assertEqual(env['LBPPC_FREECAM'], '0')
        env = {}
        frame_rate_env.apply(env, self.ini('frame_rate_limit=60\n'))
        self.assertNotIn('LBPPC_FREECAM', env)  # offline: the free camera as before

    def test_online_opt_out_stays_at_30(self):
        for online in ({'BB_ONLINE': '1'}, {'BB_SHADNET_NPID': 'player'}, {'LBPPC_NP_USER': 'player'}):
            env = dict(online, LBPPC_60FPS_ONLINE='0')
            line = frame_rate_env.apply(env, self.ini('frame_rate_limit=144\n'))
            self.assertIn('kept at 30 online (LBPPC_60FPS_ONLINE=0)', line)
            self.assertEqual(env['LBPPC_FRAME_RATE_LIMIT'], '30')
            self.assertNotIn('LBPPC_60FPS', env)
            self.assertNotIn('BB_VBLANK_HZ', env)
        env = {'LBPPC_60FPS_ONLINE': '0'}  # offline: no effect
        self.assertIn('extra frames on', frame_rate_env.apply(env, self.ini('')))

    def test_session_override_and_tester_choices_win(self):
        env = {'LBPPC_FRAME_RATE_LIMIT': '120', 'LBPPC_60FPS': '3', 'BB_VBLANK_HZ': '0',
               'LBPPC_FRAME_RATE_PACING': 'keep'}
        frame_rate_env.apply(env, self.ini('frame_rate_limit=30\n'))
        self.assertEqual(env['LBPPC_FRAME_RATE_LIMIT'], '120')
        self.assertEqual(env['LBPPC_60FPS'], '3')
        self.assertEqual(env['BB_VBLANK_HZ'], '0')
        env = {'LBPPC_60FPS': '0'}
        self.assertEqual(frame_rate_env.apply(env, self.ini('frame_rate_limit=60\n')), '')
        self.assertNotIn('BB_VBLANK_HZ', env)

    def test_launcher_pacing_is_replaced(self):
        # The launcher always sends LBPPC's 30 FPS pacing (its latency setting); 60 fps needs 60 Hz vblanks.
        for latency in ({'BB_VBLANK_HZ': '0', 'BB_FPS_LIMIT': '30'}, {'BB_VBLANK_HZ': '60', 'BB_FPS_LIMIT': '-1'}):
            env = dict(latency, BB_LOW_LATENCY='on')
            self.assertIn('extra frames on', frame_rate_env.apply(env, self.ini('frame_rate_limit=60\n')))
            self.assertEqual(env['BB_VBLANK_HZ'], '60')
            self.assertEqual(env['BB_FPS_LIMIT'], '0')

    def test_frame_generation_and_extra_frames_together(self):
        # merge M-R11 (Ethan): both run; LBPPC_60FPS_WITH_FG=0 brings back their never-both rule.
        for fg in ({'BB_FRAME_GEN': 'dlss'}, {}):
            env = dict(fg, BB_VBLANK_HZ='0', BB_FPS_LIMIT='30')
            line = frame_rate_env.apply(env, self.ini('frame_rate_limit=60\nframe_gen=fsr3\n'))
            self.assertIn('extra frames on', line)
            self.assertIn('frame generation', line)
            self.assertEqual((env['LBPPC_FRAME_RATE_LIMIT'], env['BB_VBLANK_HZ'], env['BB_FPS_LIMIT']), ('60', '60', '0'))
        env = {'LBPPC_60FPS_WITH_FG': '0'}
        self.assertIn('off while frame generation', frame_rate_env.apply(env, self.ini('frame_rate_limit=60\n'
                                                                                        'frame_gen=fsr3\n')))
        self.assertEqual(env['LBPPC_FRAME_RATE_LIMIT'], '30')
        self.assertNotIn('LBPPC_60FPS', env)

    def test_launcher_values_every_path(self):
        # What the launcher always sends (its latency choice, the Debug page's switches as 0/1, online values) with
        # each lbppc.ini: run.py's defaults must not be left to setdefault where the launcher already set a value.
        launcher = {'BB_LOW_LATENCY': 'on', 'BB_VBLANK_HZ': '0', 'BB_FPS_LIMIT': '30', 'LBPPC_60FPS_SLOW_START': '0',
                    'LBPPC_60FPS_SLOW_PC': '0', 'BB_FRAME_STATS': '1'}
        off = dict(launcher, BB_LOW_LATENCY='off', BB_VBLANK_HZ='60', BB_FPS_LIMIT='-1')
        for base in (launcher, off):
            env = dict(base)
            frame_rate_env.session(env, self.ini('frame_rate_limit=120\n'))
            self.assertEqual((env['BB_VBLANK_HZ'], env['BB_FPS_LIMIT'], env['LBPPC_FRAME_RATE_LIMIT']), ('60', '0', '120'))
            self.assertEqual(env['BB_LOW_LATENCY'], base['BB_LOW_LATENCY'])
            env = dict(base)
            self.assertEqual(frame_rate_env.session(env, self.ini('frame_rate_limit=30\nmouse_create=0\n')), '')
            self.assertEqual((env['BB_VBLANK_HZ'], env['BB_FPS_LIMIT']), (base['BB_VBLANK_HZ'], base['BB_FPS_LIMIT']))
        # Online (the launcher signed in): the limit as offline; beta.env's opt-out (run.py's environment): 30, the
        # launcher's pacing kept.
        env = dict(launcher, BB_SHADNET_NPID='player')
        self.assertIn('extra frames on', frame_rate_env.session(env, self.ini('frame_rate_limit=60\n')))
        self.assertEqual(env['BB_VBLANK_HZ'], '60')
        env = dict(launcher, BB_SHADNET_NPID='player', LBPPC_60FPS_ONLINE='0')
        self.assertIn('online', frame_rate_env.session(env, self.ini('frame_rate_limit=60\n')))
        self.assertEqual((env['BB_VBLANK_HZ'], env['BB_FPS_LIMIT'], env['LBPPC_FRAME_RATE_LIMIT']), ('0', '30', '30'))
        # Slow-PC start rule from the Debug page ('1'), off as the launcher sends it ('0').
        ini = self.ini('frame_rate_limit=60\n')
        self.history(ini, 'gpu_id=\nwindows=20\nsteps_per_s=11.8\n')
        env = dict(launcher)
        self.assertIn('extra frames on', frame_rate_env.session(env, ini))
        env = dict(launcher, LBPPC_60FPS_SLOW_START='1')
        self.assertIn('started at 30', frame_rate_env.session(env, ini))
        self.assertEqual((env['BB_VBLANK_HZ'], env['BB_FPS_LIMIT']), ('0', '30'))

    def test_restart_uses_the_saved_limit(self):
        # The menu's Apply and restart: run.py sets the frame rate again from lbppc.ini over the first start's values.
        base = {'BB_LOW_LATENCY': 'on', 'BB_VBLANK_HZ': '0', 'BB_FPS_LIMIT': '30'}
        ini = self.ini('frame_rate_limit=30\nmouse_create=0\n')
        env = dict(base, OTHER='kept')
        self.assertEqual(frame_rate_env.session(env, ini), '')
        ini.write_text('frame_rate_limit=60\nmouse_create=0\n', encoding='utf-8')
        self.assertIn('limit 60', frame_rate_env.session(env, ini, base=base))
        self.assertEqual((env['BB_VBLANK_HZ'], env['BB_FPS_LIMIT'], env['LBPPC_60FPS'], env['OTHER']),
                         ('60', '0', frame_rate_env.DEFAULT_MODE, 'kept'))
        ini.write_text('frame_rate_limit=30\nmouse_create=0\n', encoding='utf-8')
        self.assertEqual(frame_rate_env.session(env, ini, base=base), '')
        self.assertNotIn('LBPPC_60FPS', env)
        self.assertNotIn('LBPPC_FRAME_RATE_LIMIT', env)
        self.assertEqual((env['BB_VBLANK_HZ'], env['BB_FPS_LIMIT']), ('0', '30'))

    def test_create_mouse_is_on_by_default(self):
        # 0.2.0-beta2 (Ethan): no mouse_create line = on, offline and online, at 60 and at 30; an explicit 0 stays off.
        self.assertEqual(frame_rate_env.MOUSE_CREATE_DEFAULT, '1')
        for text in ('', 'frame_rate_limit=30\n', 'frame_rate_limit=60\n'):
            for online in ({}, {'BB_SHADNET_NPID': 'player'}, {'BB_ONLINE': '1'}):
                env = dict(online)
                self.assertIn('Create mode mouse: on', frame_rate_env.session(env, self.ini(text)), (text, online))
                self.assertEqual(env['LBPPC_FREECAM'], '1')
        env = {}
        frame_rate_env.session(env, Path('missing-dir/lbppc.ini'))  # a new install: no lbppc.ini yet
        self.assertEqual(env['LBPPC_FREECAM'], '1')
        env = {'BB_ONLINE': '1'}
        self.assertNotIn('Create mode mouse', frame_rate_env.session(env, self.ini('mouse_create=0\n')))
        self.assertNotIn('LBPPC_FREECAM', env)

    def test_create_mouse_installs_its_hooks(self):
        ini = self.ini('mouse_create=1\n')
        env = {}
        self.assertIn('Create mode mouse: on', frame_rate_env.session(env, ini))
        self.assertEqual(env['LBPPC_FREECAM'], '1')
        for online in ({'BB_SHADNET_NPID': 'player'}, {'BB_ONLINE': '1'}):
            # 0.2.0-beta1 (Ethan): online too, at 60 and at 30.
            env = dict(online)
            self.assertIn('Create mode mouse: on', frame_rate_env.session(env, ini))
            self.assertEqual(env['LBPPC_FREECAM'], '1')
            env = dict(online)
            frame_rate_env.session(env, self.ini('mouse_create=1\nframe_rate_limit=30\n'))
            self.assertEqual(env['LBPPC_FREECAM'], '1')
            env = dict(online, LBPPC_MOUSE_ONLINE='0')  # its own off switch
            self.assertIn('Create mode mouse: offline only', frame_rate_env.session(env, ini))
            self.assertNotIn('LBPPC_FREECAM', env)  # at 60 the free camera's hooks stay
            for limit in ('frame_rate_limit=60\n', 'frame_rate_limit=30\n'):
                env = dict(online, LBPPC_MOUSE_FREECAM_OFFLINE_ONLY='1')  # the kill switch: the rule before 0.2.0
                self.assertNotIn('Create mode mouse: on',
                                 frame_rate_env.session(env, self.ini('mouse_create=1\n' + limit)))
                self.assertNotEqual(env.get('LBPPC_FREECAM'), '1')
        env = {'LBPPC_FREECAM': '0'}  # a tester's choice
        frame_rate_env.session(env, ini)
        self.assertEqual(env['LBPPC_FREECAM'], '0')
        env = {}
        frame_rate_env.session(env, self.ini('mouse_create=0\n'))
        self.assertNotIn('LBPPC_FREECAM', env)
        # A restart after the menu turned it off: not set again.
        env, base = {}, {}
        frame_rate_env.session(env, ini)
        ini.write_text('mouse_create=0\n', encoding='utf-8')
        frame_rate_env.session(env, ini, base=base)
        self.assertNotIn('LBPPC_FREECAM', env)

    def history(self, ini, text):
        (ini.parent / frame_rate_env.HISTORY).write_text(text, encoding='utf-8')

    def test_slow_start_rule_is_off_by_default(self):
        ini = self.ini('frame_rate_limit=60\n')
        self.history(ini, 'gpu_id=\nwindows=20\nsteps_per_s=11.8\n')
        env = {}
        self.assertIn('extra frames on', frame_rate_env.apply(env, ini))
        self.assertEqual(env['LBPPC_FRAME_RATE_LIMIT'], '60')

    def test_slow_start_rule_starts_a_slow_pc_at_30(self):
        ini = self.ini('frame_rate_limit=60\n')
        self.history(ini, '# note\ngpu_id=1\nwindows=20\nsteps_per_s=11.8\nlimit=60\n')
        env = {'LBPPC_60FPS_SLOW_START': '1', 'BB_GPU_ID': '1'}
        line = frame_rate_env.apply(env, ini)
        self.assertIn('started at 30', line)
        self.assertEqual(env['LBPPC_FRAME_RATE_LIMIT'], '30')
        self.assertEqual(env['LBPPC_60FPS_SLOW_STARTED'], '11.8')
        self.assertNotIn('LBPPC_60FPS', env)
        # Another GPU, too short a session, a fast session, a broken file: 60 as chosen.
        for text, gpu in (('gpu_id=1\nwindows=20\nsteps_per_s=11.8\n', '0'),
                          ('gpu_id=1\nwindows=3\nsteps_per_s=11.8\n', '1'),
                          ('gpu_id=1\nwindows=20\nsteps_per_s=29.9\n', '1'),
                          ('gpu_id=1\nwindows=x\n', '1')):
            self.history(ini, text)
            env = {'LBPPC_60FPS_SLOW_START': '1', 'BB_GPU_ID': gpu}
            self.assertIn('extra frames on', frame_rate_env.apply(env, ini))
            self.assertEqual(env['LBPPC_FRAME_RATE_LIMIT'], '60')
        # A tester's session limit is not second-guessed.
        self.history(ini, 'gpu_id=\nwindows=20\nsteps_per_s=11.8\n')
        env = {'LBPPC_60FPS_SLOW_START': '1', 'LBPPC_FRAME_RATE_LIMIT': '60'}
        self.assertIn('extra frames on', frame_rate_env.apply(env, ini))


    def test_safe_start_is_one_start_at_30_without_frame_generation(self):
        # The launcher's "Start once with safe settings" after a crash: this start only; lbppc.ini isn't touched.
        text = 'frame_rate_limit=120\nframe_gen=dlss\n'
        ini = self.ini(text)
        env = {'LBPPC_SAFE_START': '1', 'LBPPC_FRAME_RATE_LIMIT': '60', 'BB_FRAME_GEN': 'fsr'}  # beta.env's lose
        self.assertIn('Safe start', frame_rate_env.safe_start(env))
        base = dict(env)
        self.assertNotIn('extra frames', frame_rate_env.session(env, ini))  # 30: no extra frames
        self.assertNotIn('LBPPC_60FPS', env)
        self.assertEqual((env['LBPPC_FRAME_RATE_LIMIT'], env['BB_FRAME_GEN']), ('30', 'off'))
        self.assertEqual((env['BB_VBLANK_HZ'], env['BB_FPS_LIMIT']), ('0', '30'))  # LBPPC's 30 FPS pacing
        frame_rate_env.session(env, ini, base=base)  # Apply and restart in the same start: still safe
        self.assertEqual(env['LBPPC_FRAME_RATE_LIMIT'], '30')
        self.assertEqual(ini.read_text(encoding='utf-8'), text)
        # Without the switch: nothing changes.
        env = {'BB_FRAME_GEN': 'fsr'}
        self.assertEqual(frame_rate_env.safe_start(env), '')
        self.assertEqual(env, {'BB_FRAME_GEN': 'fsr'})
        self.assertIn('extra frames on', frame_rate_env.session(env, ini))


if __name__ == '__main__':
    unittest.main()

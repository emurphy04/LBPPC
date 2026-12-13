# SPDX-License-Identifier: GPL-2.0-or-later
"""scripts/vulkan_check.py: what run.py says before starting the game on a graphics driver too old for it. Made-up
cards and versions only; the required Vulkan version is the renderer's."""
import re
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))
import vulkan_check as vk  # noqa: E402

V1_0, V1_2, V1_3 = 1 << 22, (1 << 22) | (2 << 12), (1 << 22) | (3 << 12)


def card(api=V1_3, extensions=vk.REQUIRED_EXTENSIONS, name='Test GPU'):
    return {'name': name, 'api': api, 'type': 1, 'memory': 1 << 30, 'extensions': set(extensions),
            'features': {feature: True for feature in vk.REQUIRED_FEATURES}}


class VulkanCheckTest(unittest.TestCase):
    def test_same_version_as_the_renderer(self):
        header = (ROOT / 'gpu' / 'shadps4' / 'video_core' / 'renderer_vulkan' / 'vk_platform.h').read_text()
        major, minor = re.search(r'TargetVulkanApiVersion = VK_API_VERSION_(\d+)_(\d+)', header).groups()
        self.assertEqual(vk.API, (int(major) << 22) | (int(minor) << 12))

    def test_new_enough_driver_starts_silently(self):
        self.assertEqual(vk.explain(vk.evaluate(V1_3, [card()])), (False, None))

    def test_old_driver_stops_with_what_to_do(self):
        stop, message = vk.explain(vk.evaluate(V1_0 | 61, []))
        self.assertTrue(stop)
        self.assertTrue(message.startswith("Can't start"))
        self.assertIn('Vulkan 1.0,', message)
        self.assertIn('Vulkan 1.3', message)
        self.assertIn('driver', message)
        self.assertTrue(vk.explain(vk.evaluate(V1_2, []))[0])

    def test_no_driver_stops(self):
        stop, message = vk.explain(vk.evaluate(None, []))
        self.assertTrue(stop)
        self.assertIn('no Vulkan', message)

    def test_doubtful_card_only_warns(self):
        for result in (vk.evaluate(V1_3, []), vk.evaluate(V1_3, [card(extensions=())]),
                       vk.evaluate(V1_3, [card(api=V1_2)])):
            stop, message = vk.explain(result)
            self.assertFalse(stop)
            self.assertTrue(message.startswith('Graphics: '))

    def test_no_answer_starts(self):
        self.assertEqual(vk.explain(None), (False, None))
        self.assertEqual(vk.explain({}), (False, None))

    def test_intel_driver_encoding(self):
        self.assertEqual(vk.intel_driver(intel_version(101, 2141)), (101, 2141))

    def test_old_intel_driver_warns_and_starts(self):
        for build, number in ((101, 2140), (101, 2141), (101, 2145), (101, 1999), (100, 9466)):
            stop, message = vk.explain(vk.evaluate(V1_3, [intel_card(build, number)], windows=True))
            self.assertFalse(stop)
            self.assertTrue(message.startswith('Graphics: '), (build, number))
            self.assertIn(f'{build}.{number}', message)
            self.assertIn('update the Intel graphics driver', message)
            self.assertEqual(len(message.splitlines()), 1)

    def test_newer_intel_driver_is_silent(self):
        for build, number in ((101, 2146), (101, 6979), (102, 0)):
            self.assertEqual(vk.explain(vk.evaluate(V1_3, [intel_card(build, number)], windows=True)), (False, None))

    def test_intel_driver_only_on_windows(self):
        # Mesa's driverVersion is a Vulkan version, not Intel's Windows build number.
        self.assertEqual(vk.explain(vk.evaluate(V1_3, [intel_card(101, 2141)], windows=False)), (False, None))

    def test_other_vendor_same_number_is_silent(self):
        other = dict(intel_card(101, 2141), vendor=0x10de)
        self.assertEqual(vk.explain(vk.evaluate(V1_3, [other], windows=True)), (False, None))

    def test_intel_warning_follows_the_card_used(self):
        cards = [intel_card(101, 2141), dict(card(name='Big GPU'), type=2, vendor=0x10de, driver=1)]
        self.assertEqual(vk.explain(vk.evaluate(V1_3, cards, windows=True)), (False, None))  # the discrete one is used
        self.assertFalse(vk.explain(vk.evaluate(V1_3, cards, gpu_id='0', windows=True))[0])
        self.assertIsNotNone(vk.explain(vk.evaluate(V1_3, cards, gpu_id='0', windows=True))[1])

    def test_old_intel_driver_with_a_doubtful_card_says_both(self):
        doubtful = dict(intel_card(101, 2141), extensions=set())
        stop, message = vk.explain(vk.evaluate(V1_3, [doubtful], windows=True))
        self.assertFalse(stop)
        self.assertEqual(len(message.splitlines()), 2)

    def test_frame_gen_on_weak_cards_warns(self):
        integrated = card(name='Small iGPU')  # card(): integrated, 1 GiB
        small = dict(card(name='GTX 1650'), type=vk.DISCRETE, memory=4 << 30)
        for device in (integrated, small):
            for frame_gen in ('fsr3', 'dlss'):
                stop, message = vk.explain(vk.evaluate(V1_3, [device], windows=True), frame_gen)
                self.assertFalse(stop)
                self.assertTrue(message.startswith('Graphics: frame generation is on'), message)
                self.assertIn(device['name'], message)
                self.assertIn('steady base frame rate', message)
        self.assertIn('integrated GPU', vk.explain(vk.evaluate(V1_3, [integrated]), 'fsr3')[1])
        self.assertIn('4.0 GB', vk.explain(vk.evaluate(V1_3, [small]), 'fsr3')[1])

    def test_frame_gen_on_a_big_card_or_off_is_silent(self):
        big = dict(card(name='RTX 4070'), type=vk.DISCRETE, memory=12 << 30)
        six = dict(card(name='RTX 2060'), type=vk.DISCRETE, memory=(6 << 30) - (100 << 20))  # a "6 GB" card
        for device in (big, six):
            self.assertEqual(vk.explain(vk.evaluate(V1_3, [device]), 'fsr3'), (False, None))
        self.assertEqual(vk.explain(vk.evaluate(V1_3, [card()]), 'off'), (False, None))
        self.assertEqual(vk.explain(vk.evaluate(V1_3, [card()])), (False, None))

    def test_frame_gen_no_warning_without_a_card(self):
        self.assertEqual(vk.explain(None, 'fsr3'), (False, None))
        self.assertFalse(vk.explain(vk.evaluate(V1_3, []), 'fsr3')[0])
        self.assertEqual(len(vk.explain(vk.evaluate(V1_3, []), 'fsr3')[1].splitlines()), 1)


def intel_version(build, number):
    return (build << 14) | number


def intel_card(build, number):
    return dict(card(name='Intel(R) HD Graphics 620'), vendor=vk.INTEL, driver=intel_version(build, number))


if __name__ == '__main__':
    unittest.main()

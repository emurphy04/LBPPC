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


if __name__ == '__main__':
    unittest.main()

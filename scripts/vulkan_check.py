#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Can the game's renderer start on this PC? Asks the Vulkan loader (vulkan-1.dll) for exactly what the
renderer refuses to start without (gpu/shadps4/video_core/renderer_vulkan: vk_platform.cpp and
vk_instance.cpp), on the graphics card it would use: no list of card names, the driver's own answer.

The launcher runs it in a process of its own (a broken driver ends that one, not the launcher). It
prints one JSON object:

    {"ok": true/false, "problem": null | "loader" | "loader_version" | "devices" | "device",
     "loader": "1.3.280", "device": {"name", "api", "type", "missing": [...], "memory_mb",
     ["intel_driver", "intel_driver_bad"]}, "devices": [...]}

tests/test_vulkan_check.py keeps API, REQUIRED_EXTENSIONS and REQUIRED_FEATURES equal to the renderer's."""
import ctypes
import json
import os
import sys

API = (1 << 22) | (3 << 12)  # VK_API_VERSION_1_3: the loader and the card need at least this
REQUIRED_EXTENSIONS = ('VK_KHR_swapchain', 'VK_KHR_push_descriptor', 'VK_EXT_vertex_attribute_divisor',
                       'VK_EXT_robustness2')
REQUIRED_FEATURES = ('robustBufferAccess2', 'robustImageAccess2', 'nullDescriptor')  # of VK_EXT_robustness2
INTEGRATED, DISCRETE, CPU = 1, 2, 4  # VkPhysicalDeviceType
TYPES = {0: 'other', 1: 'integrated', 2: 'discrete', 3: 'virtual', 4: 'cpu'}
INTEL = 0x8086  # VkPhysicalDeviceProperties vendorID
# Intel's Windows drivers whose shader compiler (igc64.dll) crashed LBPPC: HD 620/630 on 101.2140 to 101.2145, and a
# device loss on UHD (Gen11) with 101.2141 (support tickets, December 2026). Kept conservative: those builds and every
# older one (the tickets show nothing newer failing). Intel's Windows driverVersion is (build << 14) | number, the last
# two parts of "31.0.101.2141"; elsewhere (Mesa on Linux) it is a Vulkan version, so this is checked on Windows only.
INTEL_BAD_UP_TO = (101, 2145)
# Frame generation on a card with less video memory than this (or an integrated GPU) gets a warning. 5.5 GiB, not 6:
# a "6 GB" card lists a little under 6 GiB of device-local memory.
FRAME_GEN_MEMORY = 5.5 * (1 << 30)


def version_text(version):
    return f'{(version >> 22) & 0x7f}.{(version >> 12) & 0x3ff}.{version & 0xfff}'


def intel_driver(version):
    """(build, number) of an Intel Windows driverVersion: 101.2141 from (101 << 14) | 2141."""
    return version >> 14, version & 0x3fff


def intel_driver_bad(device, windows=os.name == 'nt'):
    """An Intel card on Windows with a driver in or under the range that crashed in Intel's shader compiler."""
    if not windows or device.get('vendor') != INTEL or not device.get('driver'):
        return False
    return intel_driver(device['driver']) <= INTEL_BAD_UP_TO


def ranked(devices):
    """The order vk_instance.cpp picks a card in when BB_GPU_ID is not set: Vulkan 1.3 first, then a
    discrete card, then anything but a software renderer, then the most video memory."""
    return sorted(range(len(devices)), key=lambda i: (devices[i]['api'] < API, devices[i]['type'] != DISCRETE,
                                                      devices[i]['type'] == CPU, -devices[i]['memory']))


def missing(device):
    """What the renderer needs and this card's driver does not offer, in the renderer's order."""
    lacking = [] if device['api'] >= API else [f'Vulkan 1.3 ({version_text(device["api"])})']
    lacking += [name for name in REQUIRED_EXTENSIONS if name not in device['extensions']]
    if 'VK_EXT_robustness2' in device['extensions']:
        lacking += [name for name in REQUIRED_FEATURES if not device['features'].get(name)]
    return lacking


def evaluate(loader, devices, gpu_id=None, windows=os.name == 'nt'):
    """The verdict from what the loader said (pure: tests give it made-up cards). loader: the loader's
    version, or None without a usable vulkan-1.dll; gpu_id: BB_GPU_ID as the game reads it. Each card's
    entry also says how much video memory it has (memory_mb) and, for an Intel driver on Windows, its
    version (intel_driver) and whether it is one that crashed (intel_driver_bad): warnings, not problems."""
    result = {'ok': False, 'problem': None, 'loader': version_text(loader) if loader else None, 'device': None,
              'devices': [{'name': d['name'], 'api': version_text(d['api']), 'type': TYPES.get(d['type'], '?'),
                           'missing': missing(d), 'memory_mb': int(d.get('memory', 0)) >> 20}
                          for d in devices]}
    for entry, d in zip(result['devices'], devices):
        if windows and d.get('vendor') == INTEL and d.get('driver'):
            entry['intel_driver'] = '%d.%d' % intel_driver(d['driver'])
            entry['intel_driver_bad'] = intel_driver_bad(d, windows)
    if loader is None:
        result['problem'] = 'loader'
    elif loader < API:
        result['problem'] = 'loader_version'
    elif not devices:
        result['problem'] = 'devices'
    else:
        index = ranked(devices)[0]
        if gpu_id not in (None, ''):
            try:
                index = int(gpu_id)
            except ValueError:
                index = -1
            if not 0 <= index < len(devices):
                result['problem'] = 'devices'  # the game stops: no card with that number
                return result
        result['device'] = result['devices'][index]
        result['problem'] = 'device' if result['device']['missing'] else None
    result['ok'] = result['problem'] is None
    return result


DRIVER_ADVICE = ('Install the latest driver for your graphics card (Intel, AMD or NVIDIA), restart the PC and start '
                 'LBPPC again.')


def explain(result, frame_gen='off'):
    """(stop, message) for run.py from evaluate()'s answer: stop is True only when the game can't start at all (no
    Vulkan, or a driver older than Vulkan 1.3: Windows then refuses the game with 0xC0000139, "entry point not
    found", naming LBPPC-Game.exe). A card the check doubts is a warning: the game starts and says for itself. An
    Intel driver known to crash, or frame generation (lbppc.ini frame_gen) on a weak card, adds a warning line
    (warnings())."""
    stop, message = verdict(result)
    lines = [message] if message else []
    if not stop:
        lines += warnings(result, frame_gen)
    return stop, '\n'.join(lines) or None


def weak_for_frame_gen(device):
    """An integrated GPU, or a card with under 6 GB of video memory (FRAME_GEN_MEMORY): where players saw frame
    generation do nothing or make the game feel worse (support tickets)."""
    if device.get('type') == TYPES[INTEGRATED]:
        return True
    memory = device.get('memory_mb')
    return memory is not None and 0 < memory * (1 << 20) < FRAME_GEN_MEMORY


def warnings(result, frame_gen='off'):
    """Lines that change nothing: the game starts as it would have, with the settings it has (no setting is changed
    for a weak PC: the player can lower their own)."""
    device = (result or {}).get('device') or {}
    lines = []
    if frame_gen not in ('', 'off') and device and weak_for_frame_gen(device):
        what = 'is an integrated GPU' if device.get('type') == TYPES[INTEGRATED] else \
            f"has {device['memory_mb'] / 1024:.1f} GB of video memory"
        lines.append(f"Graphics: frame generation is on, and {device['name']} {what}. Frame generation needs a "
                     "steady base frame rate and may make the game feel worse on this PC; if it does, turn it off "
                     "(Frame generation: Off).")
    if device.get('intel_driver_bad'):
        lines.append(f"Graphics: {device['name']} has Intel driver {device['intel_driver']}, which has crashed LBPPC "
                     "inside Intel's shader compiler (igc64.dll) on other PCs. If the game crashes or the picture "
                     "stops, update the Intel graphics driver (Intel's driver download page, or your PC maker's), "
                     "restart the PC and start LBPPC again.")
    return lines


def verdict(result):
    """(stop, message) for what stops or may stop the game (explain() without the warnings)."""
    problem = (result or {}).get('problem')
    if problem == 'loader':
        return True, "Can't start: no Vulkan graphics driver was found, and LBPPC needs Vulkan 1.3. " + DRIVER_ADVICE
    if problem == 'loader_version':
        return True, (f"Can't start: your graphics driver is too old for LBPPC. It supports Vulkan "
                      f"{result['loader'].rsplit('.', 1)[0]}, and LBPPC needs Vulkan 1.3. " + DRIVER_ADVICE)
    if problem == 'devices':
        return False, 'Graphics: Vulkan lists no graphics card the game can use. ' + DRIVER_ADVICE
    if problem == 'device':
        device = result['device']
        return False, (f"Graphics: {device['name']} may be missing what LBPPC needs ({', '.join(device['missing'])}). "
                       "If the game doesn't start, " + DRIVER_ADVICE[0].lower() + DRIVER_ADVICE[1:])
    return False, None


# ---- the Vulkan loader, through ctypes ----------------------------------------------------------
c = ctypes


class ApplicationInfo(c.Structure):
    _fields_ = [('sType', c.c_uint32), ('pNext', c.c_void_p), ('pApplicationName', c.c_char_p),
                ('applicationVersion', c.c_uint32), ('pEngineName', c.c_char_p), ('engineVersion', c.c_uint32),
                ('apiVersion', c.c_uint32)]


class InstanceCreateInfo(c.Structure):
    _fields_ = [('sType', c.c_uint32), ('pNext', c.c_void_p), ('flags', c.c_uint32),
                ('pApplicationInfo', c.POINTER(ApplicationInfo)), ('enabledLayerCount', c.c_uint32),
                ('ppEnabledLayerNames', c.c_void_p), ('enabledExtensionCount', c.c_uint32),
                ('ppEnabledExtensionNames', c.c_void_p)]


class ExtensionProperties(c.Structure):
    _fields_ = [('extensionName', c.c_char * 256), ('specVersion', c.c_uint32)]


class Robustness2Features(c.Structure):
    _fields_ = [('sType', c.c_uint32), ('pNext', c.c_void_p)] + [(name, c.c_uint32) for name in REQUIRED_FEATURES]


class Features2(c.Structure):
    _fields_ = [('sType', c.c_uint32), ('pNext', c.c_void_p), ('features', c.c_uint32 * 55)]


class MemoryHeap(c.Structure):
    _fields_ = [('size', c.c_uint64), ('flags', c.c_uint32)]


class MemoryProperties(c.Structure):
    _fields_ = [('memoryTypeCount', c.c_uint32), ('memoryTypes', c.c_uint32 * 64), ('memoryHeapCount', c.c_uint32),
                ('memoryHeaps', MemoryHeap * 16)]


FEATURES_2, ROBUSTNESS_2_FEATURES = 1000059000, 1000286000  # VkStructureType
DEVICE_LOCAL = 1


def query():
    """(loader version or None, [card]) as vulkan-1.dll answers."""
    try:
        vk = c.WinDLL('vulkan-1') if os.name == 'nt' else c.CDLL('libvulkan.so.1')
    except OSError:
        return None, []
    version = c.c_uint32(1 << 22)  # a 1.0 loader has no vkEnumerateInstanceVersion
    if hasattr(vk, 'vkEnumerateInstanceVersion') and vk.vkEnumerateInstanceVersion(c.byref(version)) != 0:
        return None, []
    if version.value < API:
        return version.value, []
    app = ApplicationInfo(0, None, b'bbport start check', 1, b'bbport', 1, API)
    create = InstanceCreateInfo(1, None, 0, c.pointer(app), 0, None, 0, None)
    instance = c.c_void_p()
    if vk.vkCreateInstance(c.byref(create), None, c.byref(instance)) != 0:
        return version.value, []
    vk.vkDestroyInstance.argtypes = [c.c_void_p, c.c_void_p]
    try:
        vk.vkEnumeratePhysicalDevices.argtypes = [c.c_void_p, c.POINTER(c.c_uint32), c.c_void_p]
        count = c.c_uint32()
        if vk.vkEnumeratePhysicalDevices(instance, c.byref(count), None) != 0 or not count.value:
            return version.value, []
        handles = (c.c_void_p * count.value)()
        if vk.vkEnumeratePhysicalDevices(instance, c.byref(count), handles) not in (0, 5):  # 5: VK_INCOMPLETE
            return version.value, []
        for name in ('vkGetPhysicalDeviceProperties', 'vkGetPhysicalDeviceMemoryProperties',
                     'vkGetPhysicalDeviceFeatures2'):
            getattr(vk, name).argtypes = [c.c_void_p, c.c_void_p]
            getattr(vk, name).restype = None
        vk.vkEnumerateDeviceExtensionProperties.argtypes = [c.c_void_p, c.c_char_p, c.POINTER(c.c_uint32),
                                                            c.c_void_p]
        devices = []
        for handle in handles[:count.value]:
            properties = (c.c_ubyte * 2048)()  # VkPhysicalDeviceProperties: 824 bytes; only its start is read
            vk.vkGetPhysicalDeviceProperties(handle, properties)
            api, device_type = c.c_uint32.from_buffer(properties, 0).value, c.c_uint32.from_buffer(properties, 16).value
            driver, vendor = c.c_uint32.from_buffer(properties, 4).value, c.c_uint32.from_buffer(properties, 8).value
            name = bytes(properties[20:276]).split(b'\0', 1)[0].decode('utf-8', 'replace')
            memory = MemoryProperties()
            vk.vkGetPhysicalDeviceMemoryProperties(handle, c.byref(memory))
            local = max((memory.memoryHeaps[i].size for i in range(min(memory.memoryHeapCount, 16))
                         if memory.memoryHeaps[i].flags & DEVICE_LOCAL), default=0)
            number = c.c_uint32()
            extensions = set()
            if vk.vkEnumerateDeviceExtensionProperties(handle, None, c.byref(number), None) == 0 and number.value:
                listed = (ExtensionProperties * number.value)()
                if vk.vkEnumerateDeviceExtensionProperties(handle, None, c.byref(number), listed) in (0, 5):
                    extensions = {e.extensionName.decode('ascii', 'replace') for e in listed[:number.value]}
            features = {}
            if 'VK_EXT_robustness2' in extensions:
                robustness = Robustness2Features(ROBUSTNESS_2_FEATURES, None)
                chain = Features2(FEATURES_2, c.cast(c.pointer(robustness), c.c_void_p))
                vk.vkGetPhysicalDeviceFeatures2(handle, c.byref(chain))
                features = {name: bool(getattr(robustness, name)) for name in REQUIRED_FEATURES}
            devices.append({'name': name, 'api': api, 'type': device_type, 'memory': local, 'vendor': vendor,
                            'driver': driver,
                            'extensions': extensions, 'features': features})
        return version.value, devices
    finally:
        vk.vkDestroyInstance(instance, None)


def main():
    loader, devices = query()
    result = evaluate(loader, devices, os.environ.get('BB_GPU_ID'))
    print(json.dumps(result, ensure_ascii=False))
    return 0 if result['ok'] else 2


if __name__ == '__main__':
    sys.exit(main())

# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Checks of what the player generates, against the specification metadata of the Level
# Zero loader.

import re
import sys
import tempfile
import unittest
from pathlib import Path

CODEGEN_DIR = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(CODEGEN_DIR))

from command_support import resolve_command_support  # noqa: E402
from generator_layer_interface import structure_types  # noqa: E402
from generator_player import (  # noqa: E402
    NOT_REPLAYED_COMMANDS,
    generate_player_files,
    replay_structures,
    runner_replays,
)
from intermediates_creator import load_registry  # noqa: E402
from test_real_specification import INPUT_JSON_PATH  # noqa: E402


@unittest.skipUnless(INPUT_JSON_PATH.is_file(), f'{INPUT_JSON_PATH} has not been fetched')
class ReplayStructuresTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.registry = load_registry(INPUT_JSON_PATH)
        capture, cls.structs = resolve_command_support(cls.registry)
        cls.structures = {s.name: s for s in replay_structures(cls.registry, cls.structs)}
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)
            generate_player_files(cls.registry, capture, cls.structs, output)
            cls.source = (output / 'player' / 'replayStructuresAuto.cpp').read_text(
                encoding='utf-8')

    def test_every_captured_structure(self):
        self.assertEqual(set(self.structures),
                         {name for name, capture in self.structs.items() if capture.enabled})

    def test_members_are_set_one_by_one(self):
        self.assertEqual(self.structures['ze_module_desc_t'].members,
                         ('stype', 'pNext', 'format', 'inputSize', 'pInputModule',
                          'pBuildFlags', 'pConstants'))
        self.assertIn('  ResolveMember(resolver, structure.pInputModule, arg.m_pInputModule);\n',
                      self.source)

    def test_input_members_are_checked_against_their_counts(self):
        self.assertIn('CheckInputRange("ze_module_desc_t.pInputModule", arg.m_pInputModule, '
                      'static_cast<size_t>(arg.m_inputSize.Value));', self.source)

    def test_string_members_are_checked_for_terminators(self):
        for name in ('ze_module_desc_t',):
            self.assertIn(f'CheckInputString("{name}.pBuildFlags", arg.m_pBuildFlags);',
                          self.structures[name].input_checks)

    def test_structures_held_as_bytes_are_copied_whole(self):
        self.assertTrue(self.structures['ze_group_count_t'].plain)
        self.assertRegex(self.source, r'const Structure<ze_group_count_t>& arg,\s*'
                                      r'ze_group_count_t& structure\) \{\n'
                                      r'  structure = arg.m_Value;')

    def test_chains_hold_every_captured_structure_type(self):
        cases = set(re.findall(r'^  case (\w+): \{$', self.source, re.MULTILINE))
        for enumeration in structure_types(self.registry, self.structs):
            with self.subTest(enumeration.name):
                self.assertLessEqual({value for value, _ in enumeration.captured}, cases)
                self.assertFalse({value for value, _ in enumeration.refused} & cases)


@unittest.skipUnless(INPUT_JSON_PATH.is_file(), f'{INPUT_JSON_PATH} has not been fetched')
class RunnerReplaysTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.registry = load_registry(INPUT_JSON_PATH)
        cls.capture, _ = resolve_command_support(cls.registry)
        cls.replays = runner_replays(cls.registry, cls.capture)

    def test_every_enabled_command_but_those_not_replayed(self):
        enabled = {command.name for command in self.registry.commands if command.enabled}
        self.assertEqual(set(self.replays), enabled - NOT_REPLAYED_COMMANDS.keys())

    def test_found_objects_take_the_keys_of_the_stream(self):
        replay = self.replays['zeDeviceGet']
        self.assertEqual(replay.handle_updates, ('ResolveHandle(resolver, command.m_hDriver);',))
        self.assertIn('ze_device_handle_t* phDevices = AsParameter<ze_device_handle_t*>('
                      'ResolveOutput(resolver, command.m_phDevices, Count(command.m_pCount)));',
                      replay.before_call)
        self.assertIn('RegisterHandles("zeDeviceGet", command.m_phDevices);',
                      replay.after_success)
        self.assertIn('command.m_pCount = ArrayArgument<uint32_t>(pCount, 1);',
                      replay.after_success)

    def test_count_without_elements_asks_for_the_number(self):
        before = self.replays['zeDeviceGet'].before_call
        self.assertEqual(before[-3:], ('if (pCount != nullptr && phDevices == nullptr) {',
                                       '  *pCount = 0;', '}'))
        self.assertNotIn('  *pCount = 0;', self.replays['zeDeviceGetProperties'].before_call)

    def test_input_arrays_are_checked_against_their_counts(self):
        for command, parameter, count in (
                ('zeModuleDynamicLink', 'phModules', 'numModules'),
                ('zeCommandListAppendMemoryRangesBarrier', 'pRangeSizes', 'numRanges'),
                ('zeCommandListAppendMemoryRangesBarrier', 'pRanges', 'numRanges'),
                ('zeCommandListAppendMemoryFill', 'pattern', 'pattern_size'),
                ('zeCommandListUpdateMutableCommandKernelsExt', 'pCommandId', 'numKernels')):
            with self.subTest(command=command, parameter=parameter):
                self.assertIn(f'CheckInputRange("{command}.{parameter}", command.m_{parameter}, '
                              f'static_cast<size_t>(command.m_{count}.Value));',
                              self.replays[command].before_call)
        self.assertIn('CheckInputRange("zesPowerSetLimitsExt.pSustained", command.m_pSustained, '
                      'Count(command.m_pCount));', self.replays['zesPowerSetLimitsExt'].before_call)
        self.assertNotIn('CheckInputRange', ''.join(self.replays['zeDeviceGet'].before_call))
        self.assertNotIn('CheckInputRange', ''.join(
            self.replays['zeCommandListAppendMemoryPrefetch'].before_call))

    def test_outputs_have_room_for_the_count_the_replay_passes(self):
        self.assertIn('ze_device_memory_properties_t* pMemProperties = AsParameter<'
                      'ze_device_memory_properties_t*>(ResolveOutput(resolver, '
                      'command.m_pMemProperties, Count(command.m_pCount), '
                      'ZE_STRUCTURE_TYPE_DEVICE_MEMORY_PROPERTIES));',
                      self.replays['zeDeviceGetMemoryProperties'].before_call)
        self.assertIn('zes_ras_state_exp2_t* pState = AsParameter<zes_ras_state_exp2_t*>('
                      'ResolveOutput(resolver, command.m_pState, '
                      'static_cast<size_t>(command.m_count.Value), '
                      'ZES_STRUCTURE_TYPE_RAS_STATE_EXP2));',
                      self.replays['zesRasGetStateExp2'].before_call)

    def test_outputs_of_failures_are_registered(self):
        replay = self.replays['zeModuleCreate']
        self.assertEqual((replay.failed_with_outputs, replay.after_failure),
                         ('command.m_Return.Value == ZE_RESULT_ERROR_MODULE_BUILD_FAILURE',
                          ('RegisterHandles("zeModuleCreate", command.m_phBuildLog);',)))
        self.assertIn('RegisterHandles("zeModuleCreate", command.m_phModule);',
                      replay.after_success)
        self.assertEqual(self.replays['zeModuleDestroy'].after_failure, ())

    def test_destroyed_objects_are_released(self):
        replay = self.replays['zeContextDestroy']
        self.assertEqual(replay.handle_updates, ('ResolveHandle(resolver, command.m_hContext);',))
        self.assertEqual(replay.after_success, ('ReleaseHandle(command.m_hContext);',))

    def test_returned_objects_are_registered_whether_or_not_the_call_succeeded(self):
        self.assertEqual(self.replays['zeDriverGetDefaultContext'].after_call,
                         ('RegisterHandle(command.m_Return);',))

    def test_waits_follow_the_recorded_result(self):
        replay = self.replays['zeEventHostSynchronize']
        self.assertIn('const ze_result_t recorded = command.m_Return.Value;', replay.before_call)
        self.assertIn('uint64_t timeout = WaitTimeout(recorded, command.m_timeout.Value);',
                      replay.before_call)
        query = self.replays['zeFenceQueryStatus'].call
        self.assertTrue(query.startswith('recorded == ZE_RESULT_SUCCESS ? g_DispatchTable.'
                                         'zeFenceHostSynchronize.load('), query)
        self.assertTrue(query.endswith('(hFence, UINT64_MAX) : g_DispatchTable.'
                                       'zeFenceQueryStatus.load(std::memory_order_acquire)'
                                       '(hFence)'), query)

    def test_unreplayable_arguments_are_refused(self):
        with self.assertRaisesRegex(ValueError, 'zeMemAllocHost.pptr: no replay for an address'):
            runner_replays(self.registry, self.capture, not_replayed={
                name: reason for name, reason in NOT_REPLAYED_COMMANDS.items()
                if name != 'zeMemAllocHost'})


if __name__ == '__main__':
    unittest.main()

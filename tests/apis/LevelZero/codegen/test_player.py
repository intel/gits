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

CODEGEN_DIR = Path(__file__).resolve().parents[4] / 'apis' / 'LevelZero' / 'codegen'
sys.path.insert(0, str(CODEGEN_DIR))

from command_support import resolve_command_support  # noqa: E402
from generator_layer_interface import structure_types  # noqa: E402
from generator_player import (  # noqa: E402
    BLOCKING_HOOKS,
    COMMAND_ID_HOOKS,
    MEMORY_HOOKS,
    NOT_REPLAYED_COMMANDS,
    generate_player_files,
    merged_hooks,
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
        self.assertIn('CheckInputRange("ze_module_program_exp_desc_t.pBuildFlags", '
                      'arg.m_pBuildFlags, static_cast<size_t>(arg.m_count.Value));', self.source)
        for suffix in ('exp', 'ext'):
            name = f'ze_mutable_kernel_argument_{suffix}_desc_t'
            self.assertIn(f'CheckInputRange("{name}.pArgValue", arg.m_pArgValue, '
                          'static_cast<size_t>(arg.m_argSize.Value));', self.source)

    def test_string_members_are_checked_for_terminators(self):
        for name in ('ze_module_desc_t', 'ze_module_program_exp_desc_t'):
            self.assertIn(f'CheckInputString("{name}.pBuildFlags", arg.m_pBuildFlags);',
                          self.structures[name].input_checks)

    def test_custom_module_arguments_are_checked_against_their_siblings(self):
        self.assertIn('CheckInputConstants("ze_module_desc_t.pConstants", arg.m_pConstants, '
                      'arg.m_format, arg.m_inputSize, arg.m_pInputModule);',
                      self.structures['ze_module_desc_t'].input_checks)
        program = self.structures['ze_module_program_exp_desc_t'].input_checks
        self.assertIn('CheckInputModules("ze_module_program_exp_desc_t.pInputModules", '
                      'arg.m_pInputModules, arg.m_count, arg.m_inputSizes);', program)
        self.assertIn('CheckInputProgramConstants("ze_module_program_exp_desc_t.pConstants", '
                      'arg.m_pConstants, arg.m_count, arg.m_inputSizes, arg.m_pInputModules);',
                      program)

    def test_identifiers_of_mutable_commands_are_resolved(self):
        self.assertEqual({name for name, s in self.structures.items() if s.command_ids},
                         {f'ze_mutable_{what}_{suffix}_t'
                          for what in ('kernel_argument', 'group_count', 'group_size',
                                       'global_offset')
                          for suffix in ('exp_desc', 'ext_desc')})
        self.assertIn('  ResolveCommandId(resolver, structure.commandId, arg.m_commandId);\n',
                      self.source)
        self.assertNotIn('ResolveMember(resolver, structure.commandId', self.source)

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

    def test_addresses_the_player_does_not_map_are_not_replayed(self):
        self.assertIn('zeEventCounterBasedGetDeviceAddress', NOT_REPLAYED_COMMANDS)
        self.assertNotIn('zeEventCounterBasedGetDeviceAddress', self.replays)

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
        timestamps = self.replays['zeEventQueryKernelTimestampsExt'].before_call
        self.assertEqual(timestamps[-3:], ('if (pCount != nullptr && pResults == nullptr) {',
                                           '  *pCount = 0;', '}'))

    def test_only_input_strings_require_terminators(self):
        before = self.replays['zeModuleGetGlobalPointer'].before_call
        self.assertIn('CheckInputString("zeModuleGetGlobalPointer.pGlobalName", '
                      'command.m_pGlobalName);', before)
        self.assertNotIn('CheckInputString', ''.join(
            self.replays['zeModuleGetKernelNames'].before_call))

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

    def test_fills_resolve_the_checked_pattern_at_the_recorded_destination(self):
        fills = {'zeCommandListAppendMemoryFill', 'zeCommandListAppendMemoryFillWithParameters'}
        self.assertEqual({name for name, replay in self.replays.items()
                          if 'ResolveFillPattern(' in ''.join(replay.before_call)}, fills)
        for name in fills:
            with self.subTest(command=name):
                replay = self.replays[name]
                check = (f'CheckInputRange("{name}.pattern", command.m_pattern, '
                         'static_cast<size_t>(command.m_pattern_size.Value));')
                resolve = ('const void* pattern = AsParameter<const void*>(ResolveFillPattern('
                           'resolver, command.m_ptr, command.m_pattern));')
                self.assertLess(replay.before_call.index(check), replay.before_call.index(resolve))
                self.assertEqual(replay.blocking_target, 'hCommandList')
                self.assertIn('(hCommandList, ptr, pattern, pattern_size, size, ', replay.call)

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
        self.assertIn('ze_event_query_kernel_timestamps_results_ext_properties_t* pResults = '
                      'AsParameter<ze_event_query_kernel_timestamps_results_ext_properties_t*>('
                      'Resolve(resolver, command.m_pResults, Count(command.m_pCount)));',
                      self.replays['zeEventQueryKernelTimestampsExt'].before_call)

    def test_outputs_of_failures_are_registered(self):
        replay = self.replays['zeModuleCreate']
        self.assertEqual((replay.failed_with_outputs, replay.after_failure),
                         ('command.m_Return.Value == ZE_RESULT_ERROR_MODULE_BUILD_FAILURE',
                          ('RegisterHandles("zeModuleCreate", command.m_phBuildLog);',)))
        self.assertIn('RegisterHandles("zeModuleCreate", command.m_phModule);',
                      replay.after_success)
        self.assertEqual(self.replays['zeModuleDestroy'].after_failure, ())

    def test_functions_are_mapped(self):
        replay = self.replays['zeModuleGetFunctionPointer']
        self.assertIn('void** pfnFunction = AsParameter<void**>(ResolveOutput(resolver, '
                      'command.m_pfnFunction));', replay.before_call)
        self.assertEqual(replay.before_call[-1],
                         'const uint64_t recordedFunction = command.m_pfnFunction.Value;')
        self.assertEqual(replay.after_success[-1],
                         'MapFunctionPointer(recordedFunction, pfnFunction ? *pfnFunction : '
                         'nullptr, hModule);')
        # Addresses of the functions and the global variables of a module destroyed later may
        # be those of memory allocated since.
        self.assertEqual(self.replays['zeModuleDestroy'].after_success,
                         ('ReleaseHandle(command.m_hModule);', 'UnmapModule(hModule);'))

    def test_buffers_passed_by_reference_are_provided(self):
        replay = self.replays['zeKernelGetSourceAttributes']
        self.assertIn('char** pString = AsParameter<char**>(ResolveIndirectOutput(resolver, '
                      'command.m_pString, Count(command.m_pSize)));', replay.before_call)
        self.assertIn('command.m_pString = ArrayArgument<char>((pString ? *pString : nullptr), '
                      '(pSize ? static_cast<size_t>(*pSize) : 0));', replay.after_success)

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

    def test_timestamp_queries_wait_for_their_event_before_reading_it(self):
        for name in ('zeEventQueryKernelTimestamp', 'zeEventQueryKernelTimestampsExt'):
            with self.subTest(name):
                replay = self.replays[name]
                wait = ('if (recorded == ZE_RESULT_SUCCESS) {',
                        '  g_DispatchTable.zeEventHostSynchronize.load(std::memory_order_acquire)'
                        '(hEvent, UINT64_MAX);',
                        '}')
                start = replay.before_call.index(wait[0])
                self.assertEqual(replay.before_call[start:start + 3], wait)
                self.assertIn('const ze_result_t recorded = command.m_Return.Value;',
                              replay.before_call[:start])
                self.assertTrue(replay.call.startswith(
                    f'g_DispatchTable.{name}.load(std::memory_order_acquire)(hEvent'), replay.call)

    def test_allocations_are_mapped(self):
        replay = self.replays['zeMemAllocHost']
        self.assertIn('void** pptr = AsParameter<void**>(ResolveOutput(resolver, command.m_pptr));',
                      replay.before_call)
        self.assertEqual(replay.after_success,
                         ('MapAllocation(command.m_pptr, pptr ? *pptr : nullptr, size, '
                          'AllocationKind::Host, ChainImportsMemory(host_desc));',))
        self.assertEqual(self.replays['zeMemAllocShared'].after_success,
                         ('MapAllocation(command.m_pptr, pptr ? *pptr : nullptr, size, '
                          'AllocationKind::Shared, ChainImportsMemory(device_desc) || '
                          'ChainImportsMemory(host_desc));',))
        self.assertEqual(self.replays['zeMemFree'].after_success,
                         ('UnmapAllocation(command.m_ptr);',
                          'MemoryExportsReleased(command.m_ptr);'))

    def test_returned_addresses_need_hooks(self):
        with self.assertRaisesRegex(ValueError, 'zeMemAllocHost returns an address'):
            runner_replays(self.registry, self.capture, hooks={
                name: hooks for name, hooks in MEMORY_HOOKS.items() if name != 'zeMemAllocHost'})
        with self.assertRaisesRegex(ValueError, 'zeMemOpenIpcHandle returns an address'):
            runner_replays(self.registry, self.capture, hooks={
                name: hooks for name, hooks in MEMORY_HOOKS.items()
                if name != 'zeMemOpenIpcHandle'})

    def test_virtual_memory_is_mapped(self):
        reserve = self.replays['zeVirtualMemReserve']
        self.assertIn('const void* pStart = AsParameter<const void*>(AddressHint('
                      'command.m_pStart));', reserve.before_call)
        self.assertEqual(reserve.after_success,
                         ('MapAllocation(command.m_pptr, pptr ? *pptr : nullptr, size, '
                          'AllocationKind::Device);',))
        self.assertEqual(self.replays['zeVirtualMemFree'].after_success,
                         ('UnmapAllocation(command.m_ptr);',))
        self.assertIn('const void* ptr = AsParameter<const void*>(Resolve(resolver, '
                      'command.m_ptr));', self.replays['zeVirtualMemMap'].before_call)

    def test_ipc_handles_are_mapped(self):
        get = self.replays['zeMemGetIpcHandle']
        self.assertEqual(get.before_call[-1], 'const StructArrayArgument<ze_ipc_mem_handle_t> '
                                              'recordedIpcHandle = command.m_pIpcHandle;')
        self.assertEqual(get.after_success[-1], 'MapIpcHandle(recordedIpcHandle, pIpcHandle);')
        self.assertEqual(self.replays['zeMemPutIpcHandle'].after_success,
                         ('UnmapIpcHandle(command.m_handle);',))
        open_handle = self.replays['zeMemOpenIpcHandle']
        self.assertTrue(open_handle.call.startswith(
            'ReplaysIpcHandle(command.m_Return.Value, handle) ? g_DispatchTable.'
            'zeMemOpenIpcHandle.load('), open_handle.call)
        self.assertTrue(open_handle.call.endswith(' : command.m_Return.Value'), open_handle.call)
        self.assertEqual(open_handle.after_success,
                         ('MapIpcAllocation(command.m_pptr, hContext, pptr ? *pptr : nullptr);',))
        self.assertEqual(self.replays['zeMemCloseIpcHandle'].after_success,
                         ('UnmapAllocation(command.m_ptr);',))

    def test_ipc_handles_of_events_are_mapped(self):
        get = self.replays['zeEventPoolGetIpcHandle']
        self.assertEqual(get.before_call[-1], 'const StructArrayArgument<'
                                              'ze_ipc_event_pool_handle_t> recordedIpcHandle = '
                                              'command.m_phIpc;')
        self.assertEqual(get.after_success[-1], 'MapIpcHandle(recordedIpcHandle, phIpc);')
        self.assertEqual(self.replays['zeEventPoolPutIpcHandle'].after_success,
                         ('UnmapIpcHandle(command.m_hIpc);',))
        self.assertEqual(self.replays['zeEventCounterBasedGetIpcHandle'].after_success[-1],
                         'MapIpcHandle(recordedIpcHandle, phIpc);')
        for name in ('zeEventPoolOpenIpcHandle', 'zeEventPoolPutIpcHandle',
                     'zeEventCounterBasedOpenIpcHandle'):
            with self.subTest(name=name):
                call = self.replays[name].call
                self.assertTrue(call.startswith('ReplaysIpcHandle(command.m_Return.Value, hIpc) '
                                                f'? g_DispatchTable.{name}.load('), call)

    def test_plain_memory_is_known_by_the_bytes_the_command_uses(self):
        copy = self.replays['zeCommandListAppendMemoryCopy'].before_call
        self.assertIn('void* dstptr = AsParameter<void*>(Resolve(resolver, command.m_dstptr, '
                      'size));', copy)
        self.assertLess(copy.index('size_t size = static_cast<size_t>(command.m_size.Value);'),
                        copy.index('void* dstptr = AsParameter<void*>(Resolve(resolver, '
                                   'command.m_dstptr, size));'))
        self.assertIn('void* dstptr = AsParameter<void*>(ResolveRegion(resolver, '
                      'command.m_dstptr, dstRegion, dstPitch, dstSlicePitch));',
                      self.replays['zeCommandListAppendMemoryCopyRegion'].before_call)
        self.assertIn('const void* ptr = AsParameter<const void*>(Resolve(resolver, '
                      'command.m_ptr));',
                      self.replays['zeCommandListAppendMemoryPrefetch'].before_call)
        image_copy = self.replays['zeCommandListAppendImageCopyToMemoryExt'].before_call
        self.assertEqual(image_copy[-1], 'void* dstptr = AsParameter<void*>(ResolveImageCopy('
                                         'resolver, command.m_dstptr, hSrcImage, pSrcRegion, '
                                         'destRowPitch, destSlicePitch));')

    def test_images_are_known(self):
        self.assertEqual(self.replays['zeImageCreate'].after_success[-1],
                         'ImageService::Get().Created(*phImage, *desc);')
        self.assertIn('ImageService::Get().Destroyed(hImage);',
                      self.replays['zeImageDestroy'].after_success)

    def test_kernel_arguments_are_resolved(self):
        before = self.replays['zeKernelSetArgumentValue'].before_call
        self.assertIn('CheckInputRange("zeKernelSetArgumentValue.pArgValue", command.m_pArgValue, '
                      'static_cast<size_t>(command.m_argSize.Value));', before[:-1])
        self.assertEqual(before[-1], 'const void* pArgValue = AsParameter<const void*>('
                                     'Resolve(resolver, command.m_pArgValue));')

    def test_identifiers_of_mutable_commands_are_mapped(self):
        get = self.replays['zeCommandListGetNextCommandIdExp']
        self.assertIn('const ArrayArgument<uint64_t> recordedCommandId = command.m_pCommandId;',
                      get.before_call)
        self.assertIn('MapCommandId(command.m_hCommandList, recordedCommandId, pCommandId);',
                      get.after_success)
        signal = self.replays['zeCommandListUpdateMutableCommandSignalEventExp'].before_call
        self.assertEqual(signal[0], 'resolver.SetCommandList(command.m_hCommandList.Key);')
        self.assertIn('uint64_t commandId = ResolveCommandId(resolver, command.m_commandId);',
                      signal)
        self.assertIn('uint64_t* pCommandId = AsParameter<uint64_t*>(ResolveCommandIds('
                      'resolver, command.m_pCommandId));',
                      self.replays['zeCommandListUpdateMutableCommandKernelsExt'].before_call)
        for name in ('zeCommandListReset', 'zeCommandListDestroy'):
            with self.subTest(name):
                self.assertIn('UnmapCommandIds(command.m_hCommandList);',
                              self.replays[name].after_success)
        self.assertNotIn('resolver.SetCommandList', ''.join(
            self.replays['zeContextDestroy'].before_call))

    def test_clone_copies_command_ids_only_after_success(self):
        clone = self.replays['zeCommandListCreateCloneExp']
        copy = 'CloneCommandIds(command.m_hCommandList, command.m_phClonedCommandList);'
        self.assertIn(copy, clone.after_success)
        self.assertNotIn(copy, clone.before_call + clone.after_call + clone.after_failure)

    def test_calls_that_may_block_name_their_queue_or_command_list(self):
        targets = {name: replay.blocking_target for name, replay in self.replays.items()
                   if replay.blocking_target is not None}
        self.assertEqual(targets['zeCommandQueueExecuteCommandLists'], 'hCommandQueue')
        self.assertEqual(targets['zeCommandListAppendLaunchKernel'], 'hCommandList')
        self.assertEqual(targets['zeCommandListImmediateAppendCommandListsExp'],
                         'hCommandListImmediate')
        self.assertEqual(targets['zetCommandListAppendMarkerExp'], 'hCommandList')
        for name in ('zeCommandListHostSynchronize', 'zeCommandListCreateImmediate',
                     'zeCommandListUpdateMutableCommandsExp'):
            with self.subTest(name):
                self.assertNotIn(name, targets)

    def test_queues_and_command_lists_that_block_are_known(self):
        self.assertEqual(self.replays['zeCommandQueueCreate'].after_success[-1],
                         'BlockingCallService::Get().QueueCreated(*phCommandQueue, desc->mode);')
        self.assertEqual(self.replays['zeCommandListCreateImmediate'].after_success[-1],
                         'BlockingCallService::Get().CommandListCreated(*phCommandList, altdesc->mode);')
        self.assertEqual(self.replays['zeCommandListDestroy'].after_success[-2:],
                         ('UnmapCommandIds(command.m_hCommandList);',
                          'BlockingCallService::Get().Destroyed(hCommandList);'))
        for name, what in (('zeCommandListBeginGraphCaptureExt', 'Started'),
                           ('zeCommandListBeginCaptureIntoGraphExt', 'Started'),
                           ('zeCommandListEndGraphCaptureExt', 'Ended')):
            with self.subTest(name):
                self.assertEqual(self.replays[name].after_success[-1],
                                 f'BlockingCallService::Get().GraphCapture{what}();')
        for name in ('zeGraphPauseCaptureExt', 'zeGraphResumeCaptureExt'):
            with self.subTest(name):
                self.assertNotIn('GraphCapture', ''.join(self.replays[name].after_success))

    def test_calls_that_may_block_have_no_statements_after_them(self):
        hooks = merged_hooks(MEMORY_HOOKS, COMMAND_ID_HOOKS, BLOCKING_HOOKS,
                             {'zeCommandListAppendBarrier': ((), ('Finished();',))})
        with self.assertRaisesRegex(ValueError, 'zeCommandListAppendBarrier: statements after'):
            runner_replays(self.registry, self.capture, hooks=hooks)


class MergedHooksTest(unittest.TestCase):
    def test_statements_of_earlier_tables_come_first(self):
        merged = merged_hooks({'a': (('1',), ('2',))}, {'a': (('3',), ()), 'b': ((), ('4',))})
        self.assertEqual(merged, {'a': (('1', '3'), ('2',)), 'b': ((), ('4',))})


if __name__ == '__main__':
    unittest.main()

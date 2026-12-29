# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Checks of the generator against the specification metadata of the Level Zero loader this
# repository pins in third_party/dependencies.yaml. Skipped when the dependency has not
# been fetched.

import re
import sys
import tempfile
import unittest
from pathlib import Path

CODEGEN_DIR = Path(__file__).resolve().parents[4] / 'apis' / 'LevelZero' / 'codegen'
sys.path.insert(0, str(CODEGEN_DIR))

from annotation_overrides import MEMBER_OVERRIDES  # noqa: E402
from command_support import (  # noqa: E402
    ArgumentKind,
    HandleRole,
    Length,
    LengthKind,
    Unsupported,
    resolve_command_support,
)
from ddi_tables import ddi_tables  # noqa: E402
from generator_dispatch import generate_dispatch_files  # noqa: E402
from generator_interceptor import WINDOWS_LIBRARY_NAME, generate_interceptor_files  # noqa: E402
from generator_layer_interface import (  # noqa: E402
    CUSTOM_ARGUMENT_SIBLINGS,
    structures_holding_handles,
    structures_importing_handles,
)
from generator_player import generate_player_files  # noqa: E402
from generator_recorder import (  # noqa: E402
    MEMORY_USES,
    WAITED_SIGNALS,
    WAITING_COMMANDS,
    blocking_targets,
    generate_recorder_files,
    memory_hooks,
    wrapper_capture,
)
from intermediates_creator import load_registry  # noqa: E402
from loader_functions import load_loader_functions, parse_loader_header  # noqa: E402
from test_generators import def_file_words  # noqa: E402

LEVEL_ZERO_ROOT = CODEGEN_DIR.parents[2] / 'third_party' / 'level-zero'
INPUT_JSON_PATH = LEVEL_ZERO_ROOT / 'scripts' / 'spec_metadata' / 'input.json'
INCLUDE_DIR = LEVEL_ZERO_ROOT / 'include'

# Commands that neither the annotations nor annotation_overrides.py describe completely.
# A change to this set is a change of what GITS captures, so it is listed here on purpose.
NOT_ENABLED_COMMANDS = frozenset({
    'zeCommandListAppendHostFunction',
    'zeCommandListAppendLaunchKernelWithArguments',
    'zeCommandListVisitExt',
    'zeGraphSetDestructionCallbackExt',
    'zeGraphVisitExt',
    'zeRTASBuilderBuildExp',
    'zeRTASBuilderBuildExt',
    'zeRTASBuilderGetBuildPropertiesExp',
    'zeRTASBuilderGetBuildPropertiesExt',
    'zesFabricPortGetMultiPortThroughput',
    'zetTracerExpCreate',
    'zetTracerExpSetEpilogues',
    'zetTracerExpSetPrologues',
})


@unittest.skipUnless(INPUT_JSON_PATH.is_file(), f'{INPUT_JSON_PATH} has not been fetched')
class RealSpecificationTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.registry = load_registry(INPUT_JSON_PATH)
        cls.capture, cls.structs = resolve_command_support(cls.registry)

    def argument(self, command: str, name: str):
        return next(a for a in self.capture[command].arguments if a.name == name)

    def test_namespaces(self):
        self.assertEqual([n.prefix for n in self.registry.namespaces],
                         ['ze', 'zet', 'zes', 'zer'])

    def test_not_enabled_commands(self):
        self.assertEqual({name for name, entry in self.capture.items() if not entry.enabled},
                         NOT_ENABLED_COMMANDS)

    def test_every_extendable_structure_has_a_structure_type(self):
        for struct in self.registry.structs.values():
            if struct.pnext is not None and re.fullmatch(r'z[a-z]*_base_\w+_t',
                                                         struct.name) is None:
                with self.subTest(struct.name):
                    self.assertTrue(struct.stypes)

    def test_structure_types_are_unique(self):
        values = [value for struct in self.registry.structs.values() for value in struct.stypes]
        self.assertEqual(len(values), len(set(values)))

    def test_unified_shared_memory(self):
        self.assertEqual(self.argument('zeMemAllocDevice', 'pptr').kind, ArgumentKind.MEMORY)
        free = self.argument('zeMemFree', 'ptr')
        self.assertEqual((free.kind, free.release), (ArgumentKind.MEMORY, True))
        for name in ('dstptr', 'srcptr'):
            argument = self.argument('zeCommandListAppendMemoryCopy', name)
            self.assertEqual((argument.kind, argument.length),
                             (ArgumentKind.MEMORY, Length(kind=LengthKind.RANGE, count='size')))

    def test_buffers_the_device_reads_are_not_read_by_the_host(self):
        # They may be device memory, which the host cannot dereference.
        for command, name in (
                ('zeCommandListAppendQueryKernelTimestamps', 'pOffsets'),
                ('zeCommandListAppendLaunchKernelIndirect', 'pLaunchArgumentsBuffer'),
                ('zeCommandListAppendLaunchMultipleKernelsIndirect', 'pCountBuffer')):
            with self.subTest(command=command, name=name):
                self.assertEqual(self.argument(command, name).kind, ArgumentKind.MEMORY)

    def test_memory_ranges_and_source_attributes(self):
        ranges = self.argument('zeCommandListAppendMemoryRangesBarrier', 'pRanges')
        self.assertEqual((ranges.kind, ranges.length.count, ranges.element_lengths),
                         (ArgumentKind.MEMORY_ARRAY, 'numRanges', 'pRangeSizes'))
        source = self.argument('zeKernelGetSourceAttributes', 'pString')
        self.assertEqual((source.kind, source.indirect, source.length.count),
                         (ArgumentKind.ARRAY, True, 'pSize'))

    def test_texts_and_descriptors_declared_as_bytes(self):
        self.assertEqual(self.argument('zesFirmwareGetSecurityVersionExp', 'pVersion').length,
                         Length(kind=LengthKind.FIXED, count='ZES_STRING_PROPERTY_SIZE'))
        self.assertEqual(self.argument('zeDeviceGetCompilerInfoSupported', 'pElement').kind,
                         ArgumentKind.STRING)
        self.assertEqual(self.argument('zeDeviceGetRuntimeRequirements', 'pObjDesc').kind,
                         ArgumentKind.CHAIN)
        results = self.argument('zeEventQueryKernelTimestampsExt', 'pResults')
        self.assertEqual((results.kind, results.type),
                         (ArgumentKind.CUSTOM, 'KernelTimestampsResultsArgument'))

    def test_kernel_arguments(self):
        argument = self.argument('zeKernelSetArgumentValue', 'pArgValue')
        self.assertEqual((argument.kind, argument.type),
                         (ArgumentKind.CUSTOM, 'KernelArgumentValue'))
        mutable = {m.name: m for m in self.structs['ze_mutable_kernel_argument_exp_desc_t'].members}
        self.assertEqual(mutable['pArgValue'].type, 'KernelArgumentValue')
        self.assertIn('ze_mutable_kernel_argument_exp_desc_t',
                      structures_holding_handles(self.structs))
        self.assertIn('UpdateHandles(manager, command.m_pArgValue);',
                      self.wrapper('zeKernelSetArgumentValue').before_call)
        members = {m.name: m for m in self.structs['ze_module_desc_t'].members}
        self.assertEqual(members['pInputModule'].kind, ArgumentKind.BYTES)
        self.assertEqual((members['pConstants'].kind, members['pConstants'].type),
                         (ArgumentKind.CUSTOM, 'ModuleConstantsArgument'))
        self.assertEqual(CUSTOM_ARGUMENT_SIBLINGS['ModuleConstantsArgument'],
                         ('format', 'inputSize', 'pInputModule'))

    def test_imported_windows_handles(self):
        win32 = self.structs['ze_external_semaphore_win32_ext_desc_t']
        self.assertTrue(win32.enabled)
        members = {m.name: m for m in win32.members}
        self.assertEqual((members['handle'].kind, members['handle'].type),
                         (ArgumentKind.CUSTOM, 'ExternalHandleArgument'))
        self.assertEqual(CUSTOM_ARGUMENT_SIBLINGS['ExternalHandleArgument'], ('name',))
        self.assertIn('ze_external_semaphore_win32_ext_desc_t',
                      structures_holding_handles(self.structs))
        name = 'zeDeviceImportExternalSemaphoreExt'
        imported = self.wrapper(name)
        self.assertIn('UpdateHandles(manager, command.m_desc);', imported.before_call)
        self.assertEqual(imported.memory_after_success,
                         (f'UpdateExportKeys("{name}", command.m_desc, command.m_Key);',))
        self.assertFalse(imported.key_after_call)

        memory_import = self.structs['ze_external_memory_import_win32_handle_t']
        memory = {m.name: m for m in memory_import.members}
        self.assertEqual((memory['handle'].type, memory['name'].type),
                         ('ExternalHandleArgument', 'ExternalNameArgument'))
        name = 'zeMemAllocDevice'
        allocation = self.wrapper(name, memory=memory_hooks(WAITING_COMMANDS)[name])
        self.assertEqual(allocation.memory_after_success, (
            'if (pptr != nullptr) {', '  UsmPlaced(*pptr, size);', '}',
            f'UpdateExportKeys("{name}", command.m_device_desc, command.m_Key);'))
        self.assertTrue(allocation.key_after_call)

        for name in ('ze_external_memory_import_fd_t', 'ze_external_semaphore_fd_ext_desc_t'):
            self.assertEqual(self.structs[name].unsupported, ((Unsupported.PROCESS, 'fd'),))

        exported = {m.name: m for m in
                    self.structs['ze_external_memory_export_win32_handle_t'].members}
        self.assertEqual((exported['handle'].kind, exported['handle'].type),
                         (ArgumentKind.CUSTOM, 'ExportedHandleArgument'))
        name = 'zeMemGetAllocProperties'
        properties = self.wrapper(name, memory=memory_hooks(WAITING_COMMANDS)[name])
        self.assertEqual(properties.memory_after_success[0],
                         'RecordMemoryExports(pMemAllocProperties, hContext, ptr, command.m_Key);')
        for name in ('zeMemFree', 'zeMemFreeExt'):
            with self.subTest(name=name):
                free = self.wrapper(name, memory=memory_hooks(WAITING_COMMANDS)[name])
                self.assertEqual(free.before_key, ('usmAllocation = UsmAllocationAt(ptr);',))
                self.assertEqual(free.memory_after_success[:2], (
                    'UsmFreed(ptr, usmAllocation);',
                    'MemoryExportsReleased(usmAllocation.RangeId());'))

        # A chain may hold an import wherever the application passes one.
        name = 'zeMemAllocShared'
        shared = self.wrapper(name, memory=memory_hooks(WAITING_COMMANDS)[name])
        self.assertEqual(shared.memory_after_success, (
            'if (pptr != nullptr) {',
            '  UsmAllocated(*pptr, size, true, hContext, hDevice, '
            'ChainImportsMemory(device_desc) || ChainImportsMemory(host_desc));', '}',
            f'UpdateExportKeys("{name}", command.m_device_desc, command.m_Key);',
            f'UpdateExportKeys("{name}", command.m_host_desc, command.m_Key);'))
        copy = self.wrapper('zeCommandListAppendMemoryCopy')
        self.assertFalse(any('UpdateExportKeys' in s for s in copy.memory_after_success))

    def test_module_programs(self):
        program = self.structs['ze_module_program_exp_desc_t']
        self.assertTrue(program.enabled)
        members = {m.name: m for m in program.members}
        self.assertEqual((members['pInputModules'].kind, members['pInputModules'].type),
                         (ArgumentKind.CUSTOM, 'ModuleInputsArgument'))
        self.assertEqual((members['pBuildFlags'].kind, members['pBuildFlags'].length.count),
                         (ArgumentKind.STRING_ARRAY, 'count'))
        self.assertEqual((members['pConstants'].kind, members['pConstants'].type),
                         (ArgumentKind.CUSTOM, 'ModuleProgramConstantsArgument'))

    def test_handle_roles(self):
        self.assertEqual(self.argument('zeDriverGet', 'phDrivers').role, HandleRole.GET)
        self.assertEqual(self.argument('zeDeviceGetSubDevices', 'phSubdevices').role,
                         HandleRole.GET)
        self.assertEqual(self.argument('zeContextCreate', 'phContext').role, HandleRole.CREATE)
        self.assertEqual(self.argument('zeContextDestroy', 'hContext').role, HandleRole.RELEASE)
        self.assertEqual(self.argument('zeCommandListAppendMemoryCopy', 'phWaitEvents').role,
                         HandleRole.USE)

    def wrapper(self, command: str, waits: bool = False, memory=((), ())):
        return wrapper_capture(self.registry, self.registry.command(command),
                               self.capture[command], structures_holding_handles(self.structs),
                               waits, memory,
                               importing=structures_importing_handles(self.structs))

    def test_memory_uses_name_parameters_of_their_commands(self):
        not_parameters = {'UsmRange', 'UsmRegionRange', 'UsmImageRange', 'sizeof', 'uint64_t'}
        for name, use in MEMORY_USES.items():
            with self.subTest(name):
                params = {param.name for param in self.registry.command(name).params}
                expressions = [*(memory_range.expression
                                 for memory_range in (*use.reads, *use.writes)),
                               use.command_list, *(use.kernels or ()), use.signal or '',
                               use.graph or '']
                named = {word for expression in expressions
                         for word in re.findall(r'[A-Za-z_]\w*', expression)}
                self.assertLessEqual(named - not_parameters, params)

    def test_graph_memory_follows_successful_calls_and_executable_keys(self):
        hooks = memory_hooks()
        for name, statement in (
                ('zeCommandListBeginGraphCaptureExt', 'UsmGraphCaptureStarted();'),
                ('zeCommandListBeginCaptureIntoGraphExt', 'UsmGraphCaptureStarted();'),
                ('zeCommandListEndGraphCaptureExt',
                 'UsmGraphCaptureEnded(*phGraph, command.m_phGraph.Key[0]);'),
                ('zeGraphInstantiateExt',
                 'UsmGraphInstantiated(command.m_hGraph.Key, '
                 'command.m_phExecutableGraph.Key[0]);'),
                ('zeGraphDestroyExt', 'UsmGraphDestroyed(command.m_hGraph.Key);'),
                ('zeExecutableGraphDestroyExt', 'UsmGraphDestroyed(command.m_hGraph.Key);')):
            with self.subTest(name):
                wrapper = self.wrapper(name, memory=hooks[name])
                self.assertIn(statement, wrapper.memory_after_success)
        name = 'zeCommandListAppendGraphExt'
        append = self.wrapper(name, memory=hooks[name])
        self.assertEqual(append.before_key, (
            'usmUse = UsmUseOfGraph(hGraph);',
            'usmCaptured = CaptureUsmBeforeAppend(submissionMode, usmUse, hSignalEvent);'))

    def test_barriers_tell_the_end_of_the_commands_before_them(self):
        hooks = memory_hooks()
        for name in ('zeCommandListAppendBarrier', 'zeCommandListAppendMemoryRangesBarrier'):
            with self.subTest(name):
                append = self.wrapper(name, memory=hooks[name])
                self.assertEqual(append.before_key, (
                    'usmUse = UsmUseOfBarrier();',
                    'usmCaptured = CaptureUsmBeforeAppend(submissionMode, usmUse, '
                    'hSignalEvent);'))
                self.assertEqual(append.memory_after_success, (
                    'UsmAppended(hCommandList, usmUse, usmCaptured, hSignalEvent);',))

    def test_events_of_commands_of_lists_that_run_in_order_end_the_commands_before(self):
        hooks = memory_hooks()
        create = self.wrapper('zeCommandListCreate', memory=hooks['zeCommandListCreate'])
        self.assertEqual(create.memory_after_success[0],
                         'UsmCommandListCreated(*phCommandList, hContext, hDevice, std::nullopt, '
                         'desc != nullptr && (desc->flags & ZE_COMMAND_LIST_FLAG_IN_ORDER) != 0);')
        for name in ('zeCommandListAppendSignalEvent',
                     'zeCommandListAppendSignalEventWithParameters'):
            with self.subTest(name):
                append = self.wrapper(name, memory=hooks[name])
                self.assertEqual(append.before_key, (
                    'usmUse = UsmUseOf({}, {}, {});',
                    'usmCaptured = CaptureUsmBeforeAppend(submissionMode, usmUse, hEvent);'))
                self.assertEqual(
                    append.memory_after_success[0],
                    'UsmAppended(hCommandList, usmUse, usmCaptured, hEvent);')

    def test_changing_the_signal_event_of_a_command_is_refused_while_memory_is_followed(self):
        hooks = memory_hooks()
        for name in ('zeCommandListUpdateMutableCommandSignalEventExp',
                     'zeCommandListUpdateMutableCommandSignalEventExt'):
            with self.subTest(name):
                self.assertEqual(self.wrapper(name, memory=hooks[name]).before_key,
                                 ('CheckUsmSignalEventUpdate();',))

    def test_updating_mutable_commands_is_refused_while_memory_is_followed(self):
        hooks = memory_hooks()
        for name in ('zeCommandListUpdateMutableCommandsExp',
                     'zeCommandListUpdateMutableCommandKernelsExp',
                     'zeCommandListUpdateMutableCommandsExt',
                     'zeCommandListUpdateMutableCommandKernelsExt'):
            with self.subTest(name):
                capture = self.wrapper(name, memory=hooks[name])
                self.assertEqual(capture.before_key, ('CheckUsmCommandListMutation();',))

    def test_counter_storage_in_host_memory_is_refused(self):
        self.assertTrue(MEMBER_OVERRIDES[('ze_event_counter_based_external_sync_allocation_desc_t',
                                   'hostAddress')].process_local)

    def test_wrappers_follow_memory(self):
        hooks = memory_hooks(WAITING_COMMANDS)
        copy = self.wrapper('zeCommandListAppendMemoryCopy',
                            memory=hooks['zeCommandListAppendMemoryCopy'])
        self.assertEqual(copy.memory_declarations, ('UsmUse usmUse{};',))
        self.assertEqual(copy.recovery_state, (('UsmCaptured', 'usmCaptured'),))
        self.assertEqual(copy.before_key,
                         ('usmUse = UsmUseOf({UsmRange{srcptr, size}}, '
                          '{UsmRange{dstptr, size}}, {});',
                          'usmCaptured = CaptureUsmBeforeAppend(submissionMode, usmUse, '
                          'hSignalEvent);'))
        self.assertEqual(copy.memory_after_success,
                         ('UsmAppended(hCommandList, usmUse, usmCaptured, hSignalEvent);',))
        image_copy = self.wrapper('zeCommandListAppendImageCopyFromMemory',
                                  memory=hooks['zeCommandListAppendImageCopyFromMemory'])
        self.assertEqual(image_copy.before_key[0],
                         'usmUse = UsmUseOf({UsmImageRange(srcptr, hDstImage, pDstRegion, 0, 0)}, '
                         '{}, {});')
        image = self.wrapper('zeImageCreate', memory=hooks['zeImageCreate'])
        self.assertEqual(image.memory_after_success, (
            'UsmImageCreated(*phImage, desc, command.m_phImage.Key[0]);',
            'UpdateExportKeys("zeImageCreate", command.m_desc, command.m_Key);'))
        for name in ('zeImageViewCreateExt', 'zeImageViewCreateExp'):
            with self.subTest(name):
                view = self.wrapper(name, memory=hooks[name])
                self.assertEqual(
                    view.memory_after_success[0],
                    'UsmImageCreated(*phImageView, desc, command.m_phImageView.Key[0]);')
        global_pointer = self.wrapper('zeModuleGetGlobalPointer',
                                      memory=hooks['zeModuleGetGlobalPointer'])
        self.assertEqual(global_pointer.memory_after_success,
                         ('UsmGlobalPlaced(hModule, command.m_hModule.Key, pGlobalName);',))
        function = self.wrapper('zeModuleGetFunctionPointer',
                                memory=hooks['zeModuleGetFunctionPointer'])
        self.assertEqual(function.memory_after_success, (
            'if (pfnFunction != nullptr) {',
            '  UsmFunctionPlaced(command.m_hModule.Key, *pfnFunction);', '}'))
        argument = self.wrapper('zeKernelSetArgumentValue',
                                memory=hooks['zeKernelSetArgumentValue'])
        self.assertEqual(argument.memory_after_success, (
            'UsmKernelArgSet(command.m_hKernel.Key, argIndex, argSize, pArgValue);',))
        indirect = self.wrapper('zeKernelSetIndirectAccess',
                                memory=hooks['zeKernelSetIndirectAccess'])
        self.assertEqual(indirect.memory_after_success,
                         ('UsmKernelIndirectAccess(command.m_hKernel.Key, flags);',))
        allocation = self.wrapper('zeMemAllocHost', memory=hooks['zeMemAllocHost'])
        self.assertEqual(allocation.after_success, ('command.CaptureWritten(pptr);',))
        self.assertEqual(allocation.memory_after_success, (
            'if (pptr != nullptr) {',
            '  UsmAllocated(*pptr, size, false, hContext, nullptr, '
            'ChainImportsMemory(host_desc));', '}',
            'UpdateExportKeys("zeMemAllocHost", command.m_host_desc, command.m_Key);'))
        free = self.wrapper('zeMemFree', memory=hooks['zeMemFree'])
        self.assertEqual((free.recovery_state, free.before_key),
                         ((('UsmAllocation', 'usmAllocation'),),
                          ('usmAllocation = UsmAllocationAt(ptr);',)))
        # Another thread may get the memory of a free from the driver before the free returns.
        self.assertEqual((allocation.key_after_call, free.key_after_call), (True, False))
        destroy = self.wrapper('zeCommandListDestroy', memory=hooks['zeCommandListDestroy'])
        self.assertEqual(destroy.memory_declarations, ('uint64_t usmListId{};',))
        self.assertEqual(destroy.before_key, ('usmListId = UsmCommandListId(hCommandList);',))
        self.assertEqual(destroy.memory_after_success,
                         ('UsmCommandListDestroyed(hCommandList, usmListId);',))
        for name in ('zeCommandQueueCreate', 'zeCommandListCreate',
                     'zeCommandListCreateImmediate'):
            with self.subTest(name):
                self.assertEqual(self.wrapper(name, memory=hooks[name]).before_key,
                                 ('CheckUsmDevice(hDevice);',))
        # Host memory mapped to virtual memory is written by the CPU without a command.
        self.assertEqual(self.wrapper('zePhysicalMemCreate',
                                      memory=hooks['zePhysicalMemCreate']).before_key,
                         ('CheckUsmPhysicalMemory(desc);',))
        synchronize = self.wrapper('zeFenceHostSynchronize', True,
                                   hooks['zeFenceHostSynchronize'])
        self.assertEqual((synchronize.before_key, synchronize.memory_after_success),
                         ((), ('UsmWaited(hFence);',)))
        # A timestamp query succeeds only once the event was signaled.
        for name in ('zeEventQueryKernelTimestamp', 'zeEventQueryKernelTimestampsExt'):
            with self.subTest(name):
                query = self.wrapper(name, True, hooks[name])
                self.assertTrue(query.key_after_call)
                self.assertEqual(query.memory_after_success, ('UsmWaited(hEvent);',))
        for name, scope in (('zeDeviceSynchronize', 'hDevice'),
                            ('zeCommandQueueSynchronize', 'UsmScopeOf(hCommandQueue)'),
                            ('zeCommandListHostSynchronize', 'UsmScopeOf(hCommandList)')):
            wait = self.wrapper(name, True, hooks[name])
            self.assertTrue(wait.key_after_call)
            self.assertEqual(wait.wait_scope, scope)
            self.assertEqual(wait.memory_after_success, ('UsmWaited(usmWait);',))
        execute = self.wrapper('zeCommandQueueExecuteCommandLists',
                               memory=hooks['zeCommandQueueExecuteCommandLists'])
        self.assertEqual(execute.before_key, (
            'usmCaptured = CaptureUsmBeforeExecute(numCommandLists, phCommandLists, hFence);',))
        self.assertEqual(execute.memory_after_success,
                         ('UsmExecuted(hCommandQueue, usmCaptured);',))
        for name in ('zeCommandListImmediateAppendCommandListsExp',
                     'zeCommandListImmediateAppendCommandListsWithParameters'):
            append = self.wrapper(name, memory=hooks[name])
            self.assertEqual(append.before_key, (
                'usmUse = UsmUseOfLists(numCommandLists, phCommandLists);',
                'usmCaptured = CaptureUsmBeforeAppend(submissionMode, usmUse, hSignalEvent);'))
            self.assertIn('UsmAppended(hCommandListImmediate, usmUse, usmCaptured, hSignalEvent);',
                          append.memory_after_success)
        for name, param in (('zeEventHostReset', 'hEvent'), ('zeFenceDestroy', 'hFence')):
            with self.subTest(name):
                self.assertEqual(self.wrapper(name, memory=hooks[name]).before_key,
                                 (f'UsmSignalReset({param});',))

    def test_usm_destroy_forgets_only_the_original_object_on_success(self):
        hooks = memory_hooks(WAITING_COMMANDS)
        for name, handle, before, after in (
                ('zeCommandQueueDestroy', 'hCommandQueue',
                 ('usmQueueId = UsmBeforeQueueDestroy(hCommandQueue);',),
                 ('UsmQueueDestroyed(hCommandQueue, usmQueueId);',)),
                ('zeContextDestroy', 'hContext',
                 ('usmLastId = UsmBeforeContextDestroy(hContext);',),
                 ('UsmContextDestroyed(hContext, usmLastId);',)),
                ('zeKernelDestroy', 'hKernel', (),
                 ('UsmKernelDestroyed(command.m_hKernel.Key);',)),
                ('zeModuleDestroy', 'hModule', (),
                 ('UsmModuleDestroyed(command.m_hModule.Key);',)),
                ('zeImageDestroy', 'hImage', (),
                 ('UsmImageDestroyed(hImage, command.m_hImage.Key);',
                  'ImageExportsReleased(command.m_hImage.Key);'))):
            with self.subTest(name):
                destroy = self.wrapper(name, memory=hooks[name])
                self.assertEqual(destroy.before_key, before)
                self.assertEqual(destroy.before_call,
                                 (f'UpdateReleasedHandle(manager, command.m_{handle});',))
                self.assertEqual(destroy.after_call, ())
                self.assertEqual(destroy.after_failure, ())
                self.assertEqual(destroy.succeeded, 'command.m_Return.Value == ZE_RESULT_SUCCESS')
                self.assertEqual(destroy.memory_after_success, after)

    def test_wrappers_give_objects_their_keys(self):
        create = self.wrapper('zeContextCreate')
        self.assertEqual(create.before_call, ('UpdateHandle(manager, command.m_hDriver);',
                                              'UpdateHandles(manager, command.m_desc);'))
        self.assertEqual(create.after_success,
                         ('command.CaptureWritten(phContext);',
                          'UpdateCreatedHandle(manager, command.m_phContext);'))
        destroy = self.wrapper('zeContextDestroy')
        self.assertEqual(destroy.before_call,
                         ('UpdateReleasedHandle(manager, command.m_hContext);',))
        self.assertEqual(destroy.after_success, ('ReleaseHandle(command.m_hContext);',))
        devices = self.wrapper('zeDeviceGet')
        self.assertIn('UpdateHandle(manager, command.m_phDevices);', devices.after_success)
        module = self.wrapper('zeModuleCreate')
        self.assertEqual(module.after_success[0], 'command.CaptureWritten(phModule, phBuildLog);')
        # The log of a module that failed to build, without the module, which is undefined.
        self.assertEqual((module.failed_with_outputs, module.after_failure), (
            'command.m_Return.Value == ZE_RESULT_ERROR_MODULE_BUILD_FAILURE',
            ('command.m_phBuildLog = HandleArrayArgument<ze_module_build_log_handle_t>('
             'phBuildLog, 1);', 'UpdateCreatedHandle(manager, command.m_phBuildLog);')))
        context = self.wrapper('zeDriverGetDefaultContext')
        self.assertEqual((context.after_call, context.succeeded),
                         (('UpdateHandle(manager, command.m_Return);',),
                          'command.m_Return.Value != nullptr'))
        self.assertIn('UpdateHandles(manager, command.m_pObjDesc);',
                      self.wrapper('zeDeviceGetRuntimeRequirements').before_call)

    def test_waiting_commands_are_enabled(self):
        for name in WAITING_COMMANDS:
            with self.subTest(name):
                self.assertTrue(self.capture[name].enabled)
        for name, param in WAITED_SIGNALS.items():
            with self.subTest(name):
                self.assertIn(name, WAITING_COMMANDS)
                self.assertIn(param, {p.name for p in self.registry.command(name).params})

    def test_calls_that_may_block_mark_their_return(self):
        targets = blocking_targets(self.registry.commands)
        self.assertFalse(targets.keys() & WAITING_COMMANDS)
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)
            generate_recorder_files(self.registry, self.capture, self.structs, output)
            source = (output / 'recorder' / 'recorderWrappersAuto.cpp').read_text(
                encoding='utf-8')
        # The player waits for each call that may block where it returned, also one that failed.
        self.assertIn('UsmQueueCreated(*phCommandQueue, hContext, hDevice, desc->ordinal, '
                      'desc->mode);', source)
        self.assertIn('UsmCommandListCreated(*phCommandList, hContext, hDevice, altdesc->mode);',
                      source)
        for target in ('hCommandList', 'hCommandQueue', 'hCommandListImmediate'):
            self.assertIn(f'usmCaptured.Submitting(UsmScopeOf({target}));\n'
                          '    }\n    command.m_Return.Value = realFunction(', source)
        for target in ('UsmScopeOf(hCommandList)', 'UsmScopeOf(hCommandQueue)', 'hDevice'):
            self.assertIn(f'UsmBeforeWait({target}) : UsmWait{{}};\n'
                          '    command.m_Return.Value = realFunction(', source)
        self.assertIn('    if (submissionMode && *submissionMode != '
                      'ZE_COMMAND_QUEUE_MODE_ASYNCHRONOUS) {\n'
                      '      manager.RecordBlockingCallReturned(command);\n', source)
        self.assertEqual(source.count('manager.RecordBlockingCallReturned(command);'),
                         len(targets))
        publish = 'stream::RecordingSession::Get().PublishHostWrites();'
        self.assertEqual(source.count(publish), len(targets))
        for name, target in targets.items():
            with self.subTest(name):
                wrapper = source.split(f'Wrapper_{name}(', 1)[1].split('\n}', 1)[0]
                # Queue executions always submit. Appends submit only on immediate lists
                # outside graph capture. Neither path depends on a tracked USM allocation.
                condition = ('recording' if name == 'zeCommandQueueExecuteCommandLists'
                             else 'submissionMode')
                mode = f'recording ? UsmSubmissionMode({target}) : std::nullopt;'
                submission = wrapper.split(mode, 1)[1]
                self.assertIn(f'if ({condition}) {{\n      {publish}\n    }}', submission)
                at = submission.index(publish)
                self.assertLess(at, submission.index('manager.LockSubmission()'))
                self.assertLess(at, submission.index('manager.CreateCommandKey()'))
        self.assertIn('    if (submissionMode == ZE_COMMAND_QUEUE_MODE_ASYNCHRONOUS) {\n'
                      '      manager.LockSubmission();\n'
                      '    }\n'
                      '    command.m_Key = manager.CreateCommandKey();\n', source)
        self.assertEqual(source.count('manager.LockSubmission();'), len(targets))
        self.assertEqual(source.count('    manager.UnlockSubmission();\n'), len(targets))
        self.assertIn('InvokeRecorderOrDie<UsmCaptured>("zeCommandQueueExecuteCommandLists", '
                      '[&](UsmCaptured& usmCaptured)', source)
        self.assertIn('InvokeRecorderOrDie<UsmAllocation>("zeMemFree", '
                      '[&](UsmAllocation& usmAllocation)', source)
        with self.assertRaisesRegex(ValueError, 'both a waiting command and one that may block'):
            wrapper_capture(self.registry, self.registry.command('zeCommandQueueSynchronize'),
                            self.capture['zeCommandQueueSynchronize'], set(), True,
                            blocking_target='hCommandQueue')

    def test_commands_without_arguments_when_no_layer_reads_them(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)
            generate_recorder_files(self.registry, self.capture, self.structs, output)
            source = (output / 'recorder' / 'recorderWrappersAuto.cpp').read_text(
                encoding='utf-8')
        self.assertEqual(source.count('if (!manager.BuildsCommandArguments()) {'),
                         source.count('Command command(CurrentThreadId()'))
        self.assertIn('    CaptureManager& manager = CaptureManager::Get();\n'
                      '    if (!manager.BuildsCommandArguments()) {\n'
                      '      zeCommandListAppendLaunchKernelCommand command;\n'
                      '      command.m_ThreadId = CurrentThreadId();\n'
                      '      command.m_Key = manager.CreateCommandKey();\n'
                      '      for (Layer* layer : manager.GetPreLayers()) {\n'
                      '        layer->Pre(command);\n'
                      '      }\n'
                      '      command.m_Return.Value = realFunction(hCommandList, hKernel, '
                      'pLaunchFuncArgs, hSignalEvent, numWaitEvents, phWaitEvents);\n'
                      '      for (Layer* layer : manager.GetPostLayers()) {\n'
                      '        layer->Post(command);\n'
                      '      }\n'
                      '      return command.m_Return.Value;\n'
                      '    }\n'
                      '    // Whether this call goes to the stream, decided once so that its work '
                      'before and after the\n'
                      '    // driver matches. A recorder a plugin closed early takes no more '
                      'commands.\n'
                      '    [[maybe_unused]] const bool recording = manager.RecorderAcceptsCommands();\n'
                      '    const auto submissionMode = recording ? '
                      'UsmSubmissionMode(hCommandList) : std::nullopt;\n'
                      '    UsmUse usmUse{};\n', source)
        # A waiting command takes its key when the driver returned, with or without arguments.
        self.assertIn('      zeEventHostSynchronizeCommand command;\n'
                      '      command.m_ThreadId = CurrentThreadId();\n'
                      '      for (Layer* layer : manager.GetPreLayers()) {\n'
                      '        layer->Pre(command);\n'
                      '      }\n'
                      '      command.m_Return.Value = realFunction(hEvent, timeout);\n'
                      '      command.m_Key = manager.CreateCommandKey();\n', source)

    def test_generation(self):
        loader_functions = load_loader_functions(
            INCLUDE_DIR, {command.name for command in self.registry.commands})
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)
            generate_dispatch_files(self.registry.commands, output)
            generate_recorder_files(self.registry, self.capture, self.structs, output)
            generate_player_files(self.registry, self.capture, self.structs, output)
            generate_interceptor_files(self.registry.commands, loader_functions,
                                       ddi_tables(self.registry.commands), output)
            exports = def_file_words((output / 'interceptor' / 'interceptorAuto.def')
                                     .read_text())
        self.assertEqual(exports[:3], ['LIBRARY', WINDOWS_LIBRARY_NAME, 'EXPORTS'])
        # Everything the headers of the loader declare for export, and nothing else.
        declared = [function.name for header in sorted(INCLUDE_DIR.rglob('*.h'))
                    for function in parse_loader_header(header.read_text(encoding='utf-8'))]
        self.assertEqual(len(declared), len(set(declared)))
        self.assertEqual(sorted(exports[3:]), sorted(declared))

    def test_tables_match_the_headers(self):
        text = ''.join((INCLUDE_DIR / f'{prefix}_ddi.h').read_text(encoding='utf-8')
                       for prefix in ('ze', 'zet', 'zes', 'zer'))
        for table in ddi_tables(self.registry.commands):
            with self.subTest(table.export):
                self.assertRegex(text, rf'\b{table.export}\(\s*ze_api_version_t version,'
                                       rf'[^\n]*\n\s*{table.type}\* pDdiTable')
                body = re.search(rf'typedef struct _{table.type}\s*\{{(.*?)\}}', text,
                                 re.DOTALL)
                # The interceptor sets the members by name, in whatever order they come.
                self.assertCountEqual([e.member for e in table.entries],
                                      re.findall(r'\b(pfn\w+);', body.group(1)))


if __name__ == '__main__':
    unittest.main()

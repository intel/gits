# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Checks of the generator against the cl.xml this repository pins in
# third_party/dependencies.yaml, merged with supplementary_cl.xml. Skipped when the
# dependency has not been fetched.

import json
import sys
import tempfile
import unittest
from pathlib import Path

CODEGEN_DIR = Path(__file__).resolve().parents[4] / 'apis' / 'OpenCL' / 'codegen'
sys.path.insert(0, str(CODEGEN_DIR))

from command_exclusion import EXCLUDED_EXTENSIONS, select_commands
from command_routing import (
    CUSTOM_DRIVER_KEYS,
    DISPATCH_CUSTOM_COMMANDS,
    LIBRARY_COMMANDS,
    CustomRoute,
    command_routes,
    object_parameter,
)
from command_ids import command_id_name
from handle_metadata import HandleRole
from command_support import (
    STREAM_TYPES,
    SUPPORTED_COMMANDS,
    SUPPORTED_EXTENSIONS,
    ArgumentKind,
    Unsupported,
    resolve_command_support,
    stream_type,
)
from generator import COMMAND_IDS_PATH, SUPPLEMENTARY_XML_PATH, summary_lines
from generator_dispatch import (
    check_thunk_local_names,
    unavailable_command_statements,
    unroutable_call_statements,
)
from generator_cl_layer import LAYER_ENTRY_POINTS, layer_entry_points
from generator_helpers import blocking_param
from generator_interceptor import windows_export_commands
from generator_player import (BUILD_COMMANDS, COMMANDS_WITHOUT_CALLBACK,
                              CUSTOM_RUNNER_COMMANDS, SKIPPABLE_COMMANDS, WAITING_QUERIES,
                              generate_player_files, runner_replay)
from generator_player import HANDLE_EXPORTS as REPLAYED_HANDLE_EXPORTS
from generator_recorder import HANDLE_EXPORTS as RECORDED_HANDLE_EXPORTS
from generator_recorder import (APPLICATION_CALLBACK_ENDS, APPLICATION_CALLBACKS,
                                CUSTOM_WRAPPER_COMMANDS, CUSTOM_WRAPPERS_OF_ENABLED_COMMANDS,
                                HOST_PTR_CAPTURE_POINTS, PROGRAM_BINARY_QUERIES,
                                SYSTEM_SVM_CHECKS, USM_CAPTURE_POINTS, WAITING_COMMANDS,
                                generate_recorder_files, generated_wrapper_commands,
                                wrapper_capture)
from generator_layer_interface import command_members
from generator_trace import (ERROR_CODES, enum_names, info_result_tables, info_statement,
                             member_names, print_statement, property_list_names,
                             property_list_statement)
from trace_metadata import INFO_RESULTS, PROPERTY_LISTS
from generator_types import type_declaration
from info_query_metadata import INFO_QUERIES, QUERY_PARAMS, InfoValueKind
from intermediates import Platform, TypeCategory
from intermediates_creator import load_registry
from pointer_metadata import POINTER_PARAMS

CL_XML_PATH = CODEGEN_DIR.parents[2] / 'third_party' / 'OpenCL-Docs' / 'xml' / 'cl.xml'

# Commands of the tracing interface that take a tracing handle and no OpenCL object.
TRACING_HANDLE_COMMANDS = {
    'clDestroyTracingHandleINTEL',
    'clDisableTracingINTEL',
    'clEnableTracingINTEL',
    'clGetTracingStateINTEL',
    'clSetTracingPointINTEL',
}

# Entry points of the ICD loader's interfaces to drivers and to layers.
LOADER_PLUMBING_COMMANDS = {
    'clDeinitLayer',
    'clGetLayerInfo',
    'clIcdGetFunctionAddressForPlatformKHR',
    'clIcdGetPlatformIDsKHR',
    'clIcdSetPlatformDispatchDataKHR',
    'clInitLayer',
    'clInitLayerWithProperties',
}


@unittest.skipUnless(CL_XML_PATH.is_file(), f'{CL_XML_PATH} has not been fetched')
class RealRegistryTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.registry = load_registry(CL_XML_PATH, [SUPPLEMENTARY_XML_PATH])
        cls.selection = select_commands(cls.registry)
        cls.commands = cls.selection.intercepted
        cls.capture = resolve_command_support(cls.registry, cls.commands)
        cls.routes = command_routes(cls.commands, cls.registry)

    def test_every_command_has_a_source(self):
        self.assertGreater(len(self.registry.commands), 200)
        for command in self.registry.commands:
            self.assertTrue(command.is_core or command.extensions, command.name)

    def test_loader_plumbing_is_excluded_by_its_extensions(self):
        self.assertEqual(set(self.selection.excluded), set(EXCLUDED_EXTENSIONS))
        self.assertEqual({c.name for c in self.selection.excluded_commands},
                         LOADER_PLUMBING_COMMANDS)
        intercepted = {c.name for c in self.commands}
        self.assertFalse(intercepted & LOADER_PLUMBING_COMMANDS)
        # Describes the loader to applications; it is not part of either interface.
        self.assertIn('clGetICDLoaderInfoOCLICD', intercepted)

    def test_every_other_command_is_intercepted(self):
        generated = generated_wrapper_commands(self.commands)
        self.assertEqual(len(generated) + len(CUSTOM_WRAPPER_COMMANDS)
                         + len(LOADER_PLUMBING_COMMANDS),
                         len(self.registry.commands))

    def test_summary_adds_up(self):
        entry_points = layer_entry_points(self.selection)
        lines = summary_lines(self.registry, self.selection, self.routes, entry_points,
                              self.capture)
        self.assertIn(f'Excluded: 7 commands of {len(self.registry.commands)}.', lines)
        self.assertTrue(any(line.startswith(f'Recorder: {len(self.commands)} commands')
                            for line in lines))
        self.assertTrue(any(line.startswith(f'Interceptor: {len(self.commands)} trampolines')
                            for line in lines))
        self.assertTrue(any(line.startswith('Layer: 4 entry points exported')
                            for line in lines))

    def test_metadata_fits_the_registry_and_enables_commands(self):
        enabled = {name for name, entry in self.capture.items() if entry.enabled}
        self.assertGreater(len(enabled), 40)
        for name in ('clGetPlatformIDs', 'clGetDeviceInfo', 'clCreateContext', 'clCreateBuffer',
                     'clCreateProgramWithSource', 'clBuildProgram', 'clSetKernelArg',
                     'clEnqueueNDRangeKernel', 'clEnqueueReadBuffer', 'clFinish',
                     'clReleaseMemObject'):
            self.assertIn(name, enabled)
        for command in self.registry.commands:
            self.assertEqual(command.enabled, command.name in enabled, command.name)

    def test_written_runners_map_the_handles_a_generated_runner_maps(self):
        runners = (CODEGEN_DIR.parent / 'player' / 'commandRunnersCustom.cpp').read_text()

        def body_of(start):
            start = runners.index(start)
            return runners[start:runners.index('\n}\n', start)]

        checked = 0
        for name in CUSTOM_RUNNER_COMMANDS:
            if not self.capture[name].enabled:
                continue
            try:
                replay = runner_replay(self.registry.command(name), self.capture[name])
            except ValueError:
                continue
            body = body_of(f'void {name}Runner::Run() {{')
            # A runner that shares the body of another command maps the handles there.
            for shared in ('RunCopy', 'RunFill', 'RunUsmFree'):
                if f'{shared}(' in body:
                    body += body_of(f'void {shared}(')
            for update in replay.handle_updates:
                self.assertIn(update, body, name)
            checked += 1
        self.assertGreater(checked, 10)

    def test_program_and_kernel_commands_are_replayed(self):
        def replay(name: str, **kwargs):
            return runner_replay(self.registry.command(name), self.capture[name], **kwargs)

        source = replay('clCreateProgramWithSource')
        self.assertEqual(source.before_call, ('ArrayPointers arrays_strings(command.m_strings);',))
        self.assertEqual(source.call_arguments[2:4],
                         ('arrays_strings.Pointers()', 'arrays_strings.Lengths()'))
        kernel_arg = replay('clSetKernelArg')
        self.assertEqual(kernel_arg.handle_updates, ('UpdateHandle(command.m_kernel);',
                                                     'UpdateHandle(command.m_arg_value);'))
        self.assertEqual(kernel_arg.call_arguments[3], 'InputPointer(command.m_arg_value)')
        self.assertIn('clBuildProgram', COMMANDS_WITHOUT_CALLBACK)
        build = replay('clBuildProgram', pass_callbacks=False)
        self.assertEqual(build.call_arguments[-2:], (
            'nullptr',
            'ReplayUserDataWithoutCallback(command.m_user_data, command.m_pfn_notify)'))
        for name in ('clCreateContext', 'clCreateContextFromType', 'clSetEventCallback'):
            self.assertIn('ReplayUserData(command.m_user_data)',
                          replay(name).call_arguments, name)
        with tempfile.TemporaryDirectory() as directory:
            generate_player_files(self.commands, self.capture, Path(directory))
            runners = (Path(directory) / 'player' / 'commandRunnersAuto.cpp').read_text()
        self.assertNotIn('ThrowNotReplayed', runners)

    def test_a_skipped_launch_is_replaced_with_a_marker(self):
        self.assertEqual(list(SKIPPABLE_COMMANDS), ['clEnqueueNDRangeKernel'])
        launch = runner_replay(self.registry.command('clEnqueueNDRangeKernel'),
                               self.capture['clEnqueueNDRangeKernel'])
        self.assertEqual(launch.skipped_call, (
            'EnqueueSkippedCommand('
            'command.m_command_queue.Value, command.m_num_events_in_wait_list.Value, '
            'InputPointer(command.m_event_wait_list), OutputHandles(command.m_event, 1))'))
        task = runner_replay(self.registry.command('clEnqueueTask'), self.capture['clEnqueueTask'])
        self.assertIsNone(task.skipped_call)
        with tempfile.TemporaryDirectory() as directory:
            generate_player_files(self.commands, self.capture, Path(directory))
            runners = (Path(directory) / 'player' / 'commandRunnersAuto.cpp').read_text()
        self.assertEqual(runners.count('if (command.m_Skip) {'), 1)

    def test_the_trace_names_enumerants_flags_and_error_codes(self):
        names = enum_names(self.registry)
        errors = dict(names[ERROR_CODES].values)
        self.assertEqual((errors[0], errors[-30], errors[-54]),
                         ('CL_SUCCESS', 'CL_INVALID_VALUE', 'CL_INVALID_WORK_GROUP_SIZE'))
        self.assertEqual(dict(names['cl_bool'].values)[0], 'CL_FALSE')
        self.assertFalse(names['cl_device_info'].bitmask)
        self.assertEqual(dict(names['cl_device_info'].values)[0x102B], 'CL_DEVICE_NAME')
        self.assertTrue(names['cl_mem_flags'].bitmask)
        self.assertEqual(dict(names['cl_mem_flags'].values)[1 << 2], 'CL_MEM_READ_ONLY')
        self.assertEqual(dict(names['cl_device_type'].values)[0xFFFFFFFF], 'CL_DEVICE_TYPE_ALL')
        launch = self.registry.command('clEnqueueNDRangeKernel')
        members = command_members(launch, self.capture[launch.name])
        self.assertEqual(print_statement(members[-1], member_names(members[-1], launch, names)),
                         'printer.ResultEnum(command.m_Return, ERROR_CODE_NAMES);')
        query = self.registry.command('clGetDeviceInfo')
        members = command_members(query, self.capture[query.name])
        self.assertEqual(print_statement(members[1], member_names(members[1], query, names)),
                         'printer.AddEnum(command.m_param_name, CL_DEVICE_INFO_NAMES);')

    def test_the_trace_names_property_lists_and_query_results(self):
        names = enum_names(self.registry)
        lists = property_list_names(self.registry, names, PROPERTY_LISTS)
        results = info_result_tables(self.registry, names, lists, INFO_RESULTS)

        def statements(name: str) -> list[str]:
            command = self.registry.command(name)
            members = command_members(command, self.capture[name])
            return [property_list_statement(member, command, lists) or
                    info_statement(member, members, results.get(name)) or ''
                    for member in members]

        self.assertIn('printer.AddProperties(command.m_properties, CL_QUEUE_PROPERTIES_LIST);',
                      statements('clCreateCommandQueueWithProperties'))
        self.assertIn('printer.AddProperties(command.m_properties, CL_CONTEXT_PROPERTIES_LIST);',
                      statements('clCreateContext'))
        self.assertIn('printer.AddProperties(command.m_properties, '
                      'CL_DEVICE_PARTITION_PROPERTY_LIST);', statements('clCreateSubDevices'))
        self.assertIn('printer.AddInfo(command.m_param_value, command.m_param_name, '
                      'CL_GET_DEVICE_INFO_RESULTS);', statements('clGetDeviceInfo'))
        queue = lists['cl_queue_properties']
        self.assertIn((0x1093, 'CL_QUEUE_PROPERTIES'), queue.names)
        partition = {value.number: value for value in lists['cl_device_partition_property'].values}
        self.assertEqual(partition[0x1087].list_end, (0, 'CL_DEVICE_PARTITION_BY_COUNTS_LIST_END'))
        device = {result.number: result for result in results['clGetDeviceInfo'].results}
        self.assertEqual((device[0x1000].kind, device[0x1000].names),
                         ('Flags', 'CL_DEVICE_TYPE_NAMES'))
        image = {result.number: result for result in results['clGetImageInfo'].results}
        self.assertEqual(image[0x1110].kind, 'ImageFormat')

    def test_the_pattern_of_a_fill_is_captured_and_replayed(self):
        capture = self.capture['clEnqueueFillBuffer']
        self.assertTrue(capture.enabled)
        pattern = next(a for a in capture.arguments if a.name == 'pattern')
        self.assertEqual((pattern.kind, pattern.type),
                         (ArgumentKind.CUSTOM, 'SvmOrHostPointerArgument'))
        wrapper = wrapper_capture(self.registry.command('clEnqueueFillBuffer'), capture)
        self.assertIn('LocateAddress(command.m_pattern, pattern, pattern_size);',
                      wrapper.before_call)
        fill = runner_replay(self.registry.command('clEnqueueFillBuffer'), capture)
        self.assertEqual(fill.call_arguments[2], 'InputPointer(command.m_pattern)')

    def test_a_program_is_created_from_binaries(self):
        capture = self.capture['clCreateProgramWithBinary']
        self.assertTrue(capture.enabled)
        self.assertNotIn('lengths', [argument.name for argument in capture.arguments])
        wrapper = wrapper_capture(self.registry.command('clCreateProgramWithBinary'), capture)
        self.assertIn('command.m_binary_status.Capture(binary_status, num_devices);',
                      wrapper.after_call)
        replay = runner_replay(self.registry.command('clCreateProgramWithBinary'), capture)
        self.assertEqual(replay.call_arguments[3:6],
                         ('arrays_binaries.Lengths()', 'arrays_binaries.Pointers()',
                          'OutputPointer(command.m_binary_status, command.m_num_devices.Value)'))
        self.assertNotIn('DiscardOutput(command.m_binary_status);', replay.after_failure)

    def test_a_binary_from_a_program_of_the_stream_is_replaced(self):
        create = self.registry.command('clCreateProgramWithBinary')
        capture = self.capture['clCreateProgramWithBinary']
        binaries = next(a for a in capture.arguments if a.name == 'binaries')
        self.assertEqual((binaries.kind, binaries.type),
                         (ArgumentKind.CUSTOM, 'ProgramBinariesArgument'))
        self.assertIn('UpdateHandle(manager, command.m_binaries);',
                      wrapper_capture(create, capture).before_call)
        # The recorder tells which of the devices with the same binary it came from.
        self.assertIn('device_list', binaries.pointer.captured_with)
        replay = runner_replay(create, capture)
        self.assertIn('UpdateHandle(command.m_binaries);', replay.handle_updates)
        self.assertEqual(replay.before_call, (
            'ArrayPointers arrays_binaries(command.m_binaries);',
            'const GITSKey recordedProgram = command.m_Return.Key;'))
        self.assertEqual(replay.after_call[-2:], (
            'ReportProgramBinaryResult(recordedProgram, command.m_Return.Value, '
            'command.m_binaries, command.m_binary_status, command.m_errcode_ret);',
            'UpdateCreatedHandle(command.m_Return);'))

        query = self.registry.command('clGetProgramInfo')
        capture = self.capture['clGetProgramInfo']
        self.assertIn('KeepProgramBinaries(command.m_program, command.m_param_name.Value, '
                      'command.m_param_value, command.m_Return.Value);',
                      runner_replay(query, capture).after_call)
        # A build marks the program by its key, which it has once looked up, and forgets its
        # binaries after the call, by what the call returned.
        for name in ('clBuildProgram', 'clCompileProgram'):
            wrapper = wrapper_capture(self.registry.command(name), self.capture[name])
            self.assertLess(wrapper.before_call.index('UpdateHandle(manager, command.m_program);'),
                            wrapper.before_call.index(
                                'ProgramBinariesBuilding(command.m_program);'),
                            name)
            self.assertIn('ProgramBinariesBuilt(command.m_program, command.m_Return.Value);',
                          wrapper.after_call, name)
        with tempfile.TemporaryDirectory() as directory:
            generate_recorder_files(self.commands, self.capture, Path(directory))
            wrappers = (Path(directory) / 'recorder' / 'recorderWrappersAuto.cpp').read_text()
            self.assertIn(PROGRAM_BINARY_QUERIES['clGetProgramInfo'][0], wrappers)
            self.assertIn(PROGRAM_BINARY_QUERIES['clGetProgramInfo'][1], wrappers)
            self.assertEqual(wrappers.count('ProgramBinariesBuilding(command.m_program);'), 2)
            self.assertEqual(wrappers.count(
                'ProgramBinariesBuilt(command.m_program, command.m_Return.Value);'), 2)
            with self.assertRaisesRegex(ValueError, 'take program binaries have no generated '
                                                    'runner: clGetProgramInfo'):
                generate_player_files(self.commands, self.capture, Path(directory),
                                      {**CUSTOM_RUNNER_COMMANDS, 'clGetProgramInfo': 'test'})
            with self.assertRaisesRegex(ValueError, 'Queries of program binaries without a '
                                                    'generated wrapper'):
                generate_recorder_files(self.commands, self.capture, Path(directory),
                                        CUSTOM_WRAPPER_COMMANDS | {'clGetProgramInfo'})

    def test_system_svm_is_checked_before_the_call(self):
        for name, check in SYSTEM_SVM_CHECKS.items():
            wrapper = wrapper_capture(self.registry.command(name), self.capture[name],
                                      system_svm_check=check)
            self.assertEqual(wrapper.before_call[0], check, name)
        with tempfile.TemporaryDirectory() as directory:
            generate_recorder_files(self.commands, self.capture, Path(directory))
            wrappers = (Path(directory) / 'recorder' / 'recorderWrappersAuto.cpp').read_text()
            for check in SYSTEM_SVM_CHECKS.values():
                self.assertIn(check, wrappers)
            with self.assertRaisesRegex(ValueError, 'Checks of system shared virtual memory '
                                                    'without a generated wrapper'):
                generate_recorder_files(self.commands, self.capture, Path(directory),
                                        CUSTOM_WRAPPER_COMMANDS | {'clSetKernelExecInfo'})

    def test_usm_commands_are_recorded(self):
        extensions = {command: extension.name for extension in self.registry.extensions
                      for command in extension.commands}
        usm = {name for name, extension in extensions.items()
               if extension == 'cl_intel_unified_shared_memory'}
        for name in usm:
            self.assertTrue(self.capture[name].enabled, name)
        kept = {'clDeviceMemAllocINTEL', 'clHostMemAllocINTEL', 'clSharedMemAllocINTEL',
                'clMemFreeINTEL', 'clMemBlockingFreeINTEL', 'clEnqueueMemcpyINTEL'}
        self.assertLessEqual(kept, CUSTOM_WRAPPERS_OF_ENABLED_COMMANDS)
        self.assertLessEqual(kept | {'clEnqueueMemFillINTEL'}, set(CUSTOM_RUNNER_COMMANDS))
        for name in ('clSetKernelArgMemPointerINTEL', 'clEnqueueMemsetINTEL',
                     'clEnqueueMemFillINTEL'):
            self.assertIn(name, SYSTEM_SVM_CHECKS)

    def test_usm_is_captured_before_the_key_of_the_command(self):
        # What the host wrote is recorded before the command that reads it.
        with tempfile.TemporaryDirectory() as directory:
            generate_recorder_files(self.commands, self.capture, Path(directory))
            wrappers = (Path(directory) / 'recorder' / 'recorderWrappersAuto.cpp').read_text()
            for name, statement in USM_CAPTURE_POINTS.items():
                self.assertTrue(self.capture[name].enabled, name)
                body = wrappers[wrappers.index(f'Wrapper_{name}('):]
                self.assertLess(body.index(f'    {statement}\n'),
                                body.index('CreateCommandKey()'), name)
            with self.assertRaisesRegex(ValueError, 'Capture points of unified shared memory '
                                                    'without a generated wrapper that records '
                                                    'the command: clCreateBuffer'):
                generate_recorder_files(self.commands, self.capture, Path(directory),
                                        usm_capture_points={'clCreateBuffer': 'Capture();'})
        # A pointer into the memory of a memory object does not use the object.
        for name, statement in USM_CAPTURE_POINTS.items():
            if 'CaptureUsmAt(' in statement:
                self.assertNotIn('command_queue', statement, name)
        custom = (CODEGEN_DIR.parent / 'recorder' / 'recorderWrappersCustom.cpp').read_text()
        for function, statement in (('RecordCopy', 'CaptureUsmOfCopy(dst_ptr, src_ptr);'),
                                    ('Wrapper_clEnqueueWriteImage', 'CaptureUsmAt(ptr);'),
                                    ('Wrapper_clCreateBuffer(', 'CaptureUsmOfMemObject('),
                                    ('RecordBufferWithProperties(', 'CaptureUsmOfMemObject(')):
            body = custom[custom.index(function):]
            self.assertLess(body.index(statement), body.index('CreateCommandKey()'), function)

    def test_host_ptr_memory_is_checked_before_the_key_of_the_command(self):
        with tempfile.TemporaryDirectory() as directory:
            generate_recorder_files(self.commands, self.capture, Path(directory))
            wrappers = (Path(directory) / 'recorder' / 'recorderWrappersAuto.cpp').read_text()
            for name, statement in HOST_PTR_CAPTURE_POINTS.items():
                body = wrappers[wrappers.index(f'Wrapper_{name}('):]
                self.assertLess(body.index(f'    {statement}\n'),
                                body.index('CreateCommandKey()'), name)
        custom = (CODEGEN_DIR.parent / 'recorder' / 'recorderWrappersCustom.cpp').read_text()
        for name, statement in (
                ('clEnqueueMapBuffer',
                 'CaptureHostPtrOf("clEnqueueMapBuffer", command_queue, buffer);'),
                ('clEnqueueMapImage',
                 'CaptureHostPtrOf("clEnqueueMapImage", command_queue, image);'),
                ('clEnqueueUnmapMemObject',
                 'CheckHostPtrOf("clEnqueueUnmapMemObject", command_queue, memobj);'),
                ('clEnqueueWriteImage',
                 'CaptureHostPtrOf("clEnqueueWriteImage", command_queue, image);')):
            body = custom[custom.index(f'Wrapper_{name}('):]
            self.assertLess(body.index(statement), body.index('CreateCommandKey()'), name)
        # Every recorded enqueue that takes a memory object the application may have created
        # with CL_MEM_USE_HOST_PTR; objects shared with other APIs cannot be such objects.
        custom_names = {'clEnqueueMapBuffer', 'clEnqueueMapImage', 'clEnqueueUnmapMemObject',
                        'clEnqueueWriteImage'}
        for command in self.commands:
            if (self.capture[command.name].enabled and command.name.startswith('clEnqueue')
                    and 'cl_mem' in {param.type for param in command.params}
                    and 'Acquire' not in command.name and 'Release' not in command.name):
                self.assertTrue(command.name in HOST_PTR_CAPTURE_POINTS
                                or command.name in custom_names, command.name)

    def test_every_recorded_kernel_run_is_a_capture_point(self):
        for command in self.commands:
            types = {param.type for param in command.params}
            if (self.capture[command.name].enabled and 'cl_kernel' in types
                    and command.name.startswith(('clEnqueue', 'clCommand'))):
                self.assertIn(command.name, USM_CAPTURE_POINTS)

    def test_a_sub_buffer_holds_a_reference_to_its_buffer(self):
        command = self.registry.command('clCreateSubBuffer')
        capture = self.capture['clCreateSubBuffer']
        self.assertTrue(capture.enabled)
        region = next(argument for argument in capture.arguments
                      if argument.name == 'buffer_create_info')
        self.assertEqual((region.kind, region.type), (ArgumentKind.CUSTOM, 'BufferRegionArgument'))
        wrapper = wrapper_capture(command, capture)
        self.assertIn('HoldParent(command.m_Return, command.m_buffer);', wrapper.after_success)
        replay = runner_replay(command, capture)
        self.assertEqual(replay.call_arguments[3], 'InputPointer(command.m_buffer_create_info)')
        self.assertIn('HoldParent(command.m_Return, command.m_buffer);', replay.after_success)

    def test_an_image_holds_a_reference_to_what_it_is_made_of(self):
        runners = (CODEGEN_DIR.parent / 'player' / 'commandRunnersCustom.cpp').read_text()
        for name, desc in (('clCreateImage', 'image_desc'),
                           ('clCreateImageWithProperties', 'image_desc'),
                           ('clCreateImageWithPropertiesINTEL', 'imageDesc')):
            with self.subTest(name):
                command, capture = self.registry.command(name), self.capture[name]
                expected = f'HoldParent(command.m_Return, command.m_{desc});'
                self.assertIn(expected, wrapper_capture(command, capture).after_success)
                self.assertIn(name, CUSTOM_RUNNER_COMMANDS)
                start = runners.index(f'void {name}Runner::Run() {{')
                runner = runners[start:runners.index('\n}\n', start)]
                self.assertIn(f'UpdateCreatedHandle(command.m_Return);\n    {expected}\n', runner)
        command, capture = self.registry.command('clCreateImage2D'), self.capture['clCreateImage2D']
        self.assertFalse(any('HoldParent' in line
                             for line in wrapper_capture(command, capture).after_success))

    def test_memory_of_the_host_a_wrapper_copies_is_checked_before(self):
        expected = {
            'clEnqueueWriteBuffer': 'CheckHostMemory("clEnqueueWriteBuffer", "ptr", '
                                    'command_queue, ptr)',
            'clEnqueueWriteBufferRect': 'CheckHostMemory("clEnqueueWriteBufferRect", "ptr", '
                                        'command_queue, ptr)',
            'clEnqueueFillBuffer': 'CheckHostMemory("clEnqueueFillBuffer", "pattern", '
                                   'command_queue, pattern)',
            'clCreateImage': 'CheckHostMemory("clCreateImage", "host_ptr", context, host_ptr)',
            'clGetKernelSubGroupInfo': 'CheckHostMemory("clGetKernelSubGroupInfo", '
                                       '"input_value", kernel, input_value)',
        }
        for name, check in expected.items():
            wrapper = wrapper_capture(self.registry.command(name), self.capture[name])
            self.assertIn(check, wrapper.host_memory_checks, name)
        # Memory the recorder cannot copy sends the command to the driver uncaptured.
        with tempfile.TemporaryDirectory() as directory:
            generate_recorder_files(self.commands, self.capture, Path(directory))
            wrappers = (Path(directory) / 'recorder' / 'recorderWrappersAuto.cpp').read_text()
        self.assertIn('    if (!CaptureActive() || !CheckHostMemory("clCreateImage", "host_ptr", '
                      'context, host_ptr)) {\n'
                      '      return realFunction(context, flags, image_format, image_desc, '
                      'host_ptr, errcode_ret);\n'
                      '    }\n', wrappers)
        # Memory of the driver, an address in shared virtual memory and a mapped region are
        # not copied from memory of the host the application allocated.
        for name in ('clEnqueueReadBuffer', 'clSetKernelArgSVMPointer', 'clEnqueueSVMMap',
                     'clEnqueueUnmapMemObject'):
            wrapper = wrapper_capture(self.registry.command(name), self.capture[name])
            self.assertEqual(wrapper.host_memory_checks, (), name)

    def test_a_map_returns_the_address_its_unmap_names(self):
        capture = self.capture['clEnqueueMapBuffer']
        self.assertTrue(capture.enabled)
        self.assertEqual(capture.return_value.kind, ArgumentKind.POINTER)
        wrapper = wrapper_capture(self.registry.command('clEnqueueMapBuffer'), capture)
        self.assertEqual(wrapper.succeeded, 'command.m_Return.Value != 0')
        self.assertIn('command.m_errcode_ret.Capture(errcode_ret, 1);', wrapper.after_call)
        unmap = self.capture['clEnqueueUnmapMemObject']
        self.assertTrue(unmap.enabled)
        mapped = next(argument for argument in unmap.arguments if argument.name == 'mapped_ptr')
        self.assertEqual((mapped.kind, mapped.type), (ArgumentKind.CUSTOM, 'MappedPointerArgument'))

    def test_coarse_grained_svm_is_recorded_with_its_addresses(self):
        alloc = self.capture['clSVMAlloc']
        self.assertTrue(alloc.enabled)
        self.assertEqual(alloc.return_value.kind, ArgumentKind.POINTER)
        for name, param in (('clSVMFree', 'svm_pointer'), ('clSetKernelArgSVMPointer', 'arg_value'),
                            ('clEnqueueSVMMap', 'svm_ptr')):
            capture = self.capture[name]
            self.assertTrue(capture.enabled, name)
            pointer = next(a for a in capture.arguments if a.name == param)
            self.assertEqual((pointer.kind, pointer.type),
                             (ArgumentKind.CUSTOM, 'SvmPointerArgument'), name)
        unmap = self.capture['clEnqueueSVMUnmap']
        mapped = next(a for a in unmap.arguments if a.name == 'svm_ptr')
        self.assertEqual((mapped.kind, mapped.type), (ArgumentKind.CUSTOM, 'MappedPointerArgument'))
        # The address the driver allocated, or mapped, is kept for the commands after it.
        for name in ('clSVMAlloc', 'clEnqueueSVMMap', 'clEnqueueSVMUnmap'):
            self.assertIn(name, CUSTOM_WRAPPERS_OF_ENABLED_COMMANDS)
        for name in ('clSVMAlloc', 'clSVMFree', 'clEnqueueSVMMap', 'clEnqueueSVMUnmap'):
            self.assertIn(name, CUSTOM_RUNNER_COMMANDS)
        replay = runner_replay(self.registry.command('clSetKernelArgSVMPointer'),
                               self.capture['clSetKernelArgSVMPointer'])
        self.assertEqual(replay.call_arguments[2], 'InputPointer(command.m_arg_value)')

    def test_kernel_exec_info_is_recorded_with_its_value(self):
        capture = self.capture['clSetKernelExecInfo']
        self.assertTrue(capture.enabled)
        value = next(a for a in capture.arguments if a.name == 'param_value')
        self.assertEqual((value.kind, value.type), (ArgumentKind.CUSTOM, 'KernelExecInfoArgument'))
        # The addresses of the value are those of the replay, which the generated runner passes.
        self.assertNotIn('clSetKernelExecInfo', CUSTOM_WRAPPERS_OF_ENABLED_COMMANDS)
        self.assertNotIn('clSetKernelExecInfo', CUSTOM_RUNNER_COMMANDS)
        replay = runner_replay(self.registry.command('clSetKernelExecInfo'), capture)
        self.assertEqual(replay.call_arguments[3], 'InputPointer(command.m_param_value)')

    def test_a_buffer_may_use_svm_or_memory_of_the_host(self):
        for name in ('clCreateBuffer', 'clCreateBufferWithProperties'):
            capture = self.capture[name]
            self.assertTrue(capture.enabled, name)
            memory = next(a for a in capture.arguments if a.name == 'host_ptr')
            self.assertEqual((memory.kind, memory.type),
                             (ArgumentKind.CUSTOM, 'SvmOrHostPointerArgument'), name)
            # The recorder tells the two apart; the player keeps the memory of the host.
            self.assertIn(name, CUSTOM_WRAPPERS_OF_ENABLED_COMMANDS)
            self.assertIn(name, CUSTOM_RUNNER_COMMANDS)

    def test_svm_is_filled_copied_migrated_and_freed_by_enqueued_commands(self):
        def argument(name, param):
            capture = self.capture[name]
            self.assertTrue(capture.enabled, name)
            found = next(a for a in capture.arguments if a.name == param)
            return found.kind, found.type

        self.assertEqual(argument('clEnqueueSVMMemFill', 'svm_ptr'),
                         (ArgumentKind.CUSTOM, 'SvmPointerArgument'))
        self.assertEqual(argument('clEnqueueSVMMemFill', 'pattern'),
                         (ArgumentKind.ARRAY, 'uint8_t'))
        for name in ('clEnqueueSVMMigrateMem', 'clEnqueueSVMFree'):
            self.assertEqual(argument(name, 'svm_pointers'),
                             (ArgumentKind.CUSTOM, 'SvmPointerArrayArgument'), name)
        self.assertEqual(argument('clEnqueueSVMMigrateMem', 'sizes'),
                         (ArgumentKind.ARRAY, 'uint64_t'))
        for param in ('dst_ptr', 'src_ptr'):
            self.assertEqual(argument('clEnqueueSVMMemcpy', param),
                             (ArgumentKind.CUSTOM, 'SvmOrHostPointerArgument'))
        # A fill and a migration are recorded by generated wrappers. A migration is replayed by
        # a generated runner; a fill by a hand-written one, which relocates the addresses its
        # pattern holds.
        for name in ('clEnqueueSVMMemFill', 'clEnqueueSVMMigrateMem'):
            self.assertNotIn(name, CUSTOM_WRAPPERS_OF_ENABLED_COMMANDS)
        self.assertNotIn('clEnqueueSVMMigrateMem', CUSTOM_RUNNER_COMMANDS)
        self.assertIn('clEnqueueSVMMemFill', CUSTOM_RUNNER_COMMANDS)
        replay = runner_replay(self.registry.command('clEnqueueSVMMigrateMem'),
                               self.capture['clEnqueueSVMMigrateMem'])
        self.assertEqual(replay.call_arguments[2:4], ('InputPointer(command.m_svm_pointers)',
                                                      'InputPointer(command.m_sizes)'))
        # The recorder keeps the memory not freed yet, which tells the memory of the host apart.
        for name in ('clSVMFree', 'clEnqueueSVMFree', 'clEnqueueSVMMemcpy'):
            self.assertIn(name, CUSTOM_WRAPPERS_OF_ENABLED_COMMANDS)
        for name in ('clEnqueueSVMFree', 'clEnqueueSVMMemcpy'):
            self.assertIn(name, CUSTOM_RUNNER_COMMANDS)

    def test_the_allocation_query_takes_any_address(self):
        capture = self.capture['clGetMemAllocInfoINTEL']
        ptr = next(a for a in capture.arguments if a.name == 'ptr')
        self.assertEqual((ptr.kind, ptr.type), (ArgumentKind.CUSTOM, 'AddressArgument'))
        self.assertNotIn('clGetMemAllocInfoINTEL', SYSTEM_SVM_CHECKS)
        replay = runner_replay(self.registry.command('clGetMemAllocInfoINTEL'), capture)
        self.assertEqual(replay.call_arguments[1], 'InputPointer(command.m_ptr)')

    def test_a_lookup_of_an_extension_function_is_recorded_and_repeated(self):
        runners = (CODEGEN_DIR.parent / 'player' / 'commandRunnersCustom.cpp').read_text()
        for name in ('clGetExtensionFunctionAddress', 'clGetExtensionFunctionAddressForPlatform'):
            capture = self.capture[name]
            self.assertTrue(capture.enabled, name)
            self.assertEqual(capture.return_value.kind, ArgumentKind.POINTER)
            func_name = next(a for a in capture.arguments if a.name == 'func_name')
            self.assertEqual((func_name.kind, func_name.type), (ArgumentKind.ARRAY, 'char'))
            self.assertIn(name, CUSTOM_WRAPPERS_OF_ENABLED_COMMANDS)
            self.assertIn(name, CUSTOM_RUNNER_COMMANDS)
            # The trace of the replay prints the function the application got, as that of the
            # recorder does.
            start = runners.index(f'void {name}Runner::Run() {{')
            runner = runners[start:runners.index('\n}\n', start)]
            self.assertIn('UseLookedUpFunction(name, function, ', runner, name)
            self.assertNotIn('command.m_Return.Value =', runner, name)

    def test_timers_are_recorded_with_the_timestamps_the_driver_read(self):
        for name, timestamps in (('clGetDeviceAndHostTimer', {'device_timestamp',
                                                              'host_timestamp'}),
                                 ('clGetHostTimer', {'host_timestamp'})):
            capture = self.capture[name]
            self.assertTrue(capture.enabled, name)
            kinds = {(a.name, a.kind, a.type) for a in capture.arguments if a.name in timestamps}
            self.assertEqual(kinds, {(t, ArgumentKind.ARRAY, 'cl_ulong') for t in timestamps})

    def test_sub_group_query_is_recorded_with_its_input(self):
        for name in ('clGetKernelSubGroupInfo', 'clGetKernelSubGroupInfoKHR'):
            capture = self.capture[name]
            self.assertTrue(capture.enabled, capture.unsupported)
            kinds = {a.name: (a.kind, a.type) for a in capture.arguments}
            self.assertEqual(kinds['input_value'], (ArgumentKind.ARRAY, 'uint8_t'))
            self.assertEqual(kinds['param_value'][0], ArgumentKind.INFO_QUERY)
            self.assertEqual({value.kind for value in capture.info_query.values()},
                             {InfoValueKind.SIZES})
        self.assertEqual(set(self.capture['clGetKernelSubGroupInfoKHR'].info_query),
                         {'CL_KERNEL_MAX_SUB_GROUP_SIZE_FOR_NDRANGE_KHR',
                          'CL_KERNEL_SUB_GROUP_COUNT_FOR_NDRANGE_KHR'})

    def test_a_query_of_the_status_of_an_event_waits_for_the_recorded_status(self):
        self.assertIn('clGetEventInfo', WAITING_COMMANDS)
        replay = runner_replay(self.registry.command('clGetEventInfo'),
                               self.capture['clGetEventInfo'])
        self.assertEqual(replay.before_call[-1], WAITING_QUERIES['clGetEventInfo'])
        self.assertIn('OutputPointer(command.m_param_value, command.m_param_value_size.Value)',
                      replay.call_arguments)
        with tempfile.TemporaryDirectory() as directory:
            with self.assertRaisesRegex(ValueError, 'Queries that wait have no generated '
                                                    'runner: clGetEventInfo'):
                generate_player_files(self.commands, self.capture, Path(directory),
                                      custom_runners=CUSTOM_RUNNER_COMMANDS | {
                                          'clGetEventInfo': ''})

    def test_a_query_of_the_end_of_a_command_waits_for_it_to_complete(self):
        self.assertIn('clGetEventProfilingInfo', WAITING_COMMANDS)
        replay = runner_replay(self.registry.command('clGetEventProfilingInfo'),
                               self.capture['clGetEventProfilingInfo'])
        self.assertEqual(replay.before_call[-1], WAITING_QUERIES['clGetEventProfilingInfo'])
        self.assertIn('WaitForEventEnd(', replay.before_call[-1])

    def test_waiting_commands_take_their_key_when_they_returned(self):
        for name in WAITING_COMMANDS:
            capture = wrapper_capture(self.registry.command(name), self.capture[name], True)
            self.assertTrue(capture.key_after_call, name)
        with tempfile.TemporaryDirectory() as directory:
            generate_recorder_files(self.commands, self.capture, Path(directory))
            wrappers = (Path(directory) / 'recorder' / 'recorderWrappersAuto.cpp').read_text()
        for name in WAITING_COMMANDS:
            start = wrappers.index(f'Wrapper_{name}(')
            wrapper = wrappers[start:wrappers.index('\n}\n', start)]
            self.assertLess(wrapper.index('realFunction('),
                            wrapper.index('command.m_Key = manager.CreateCommandKey();'), name)

    def test_blocking_calls_record_where_they_returned(self):
        generated = {command.name: blocking_param(command)
                     for command in generated_wrapper_commands(self.commands)
                     if command.enabled and blocking_param(command)}
        self.assertLessEqual({'clEnqueueReadBuffer': 'blocking_read',
                              'clEnqueueWriteBuffer': 'blocking_write',
                              'clEnqueueReadBufferRect': 'blocking_read',
                              'clEnqueueWriteBufferRect': 'blocking_write',
                              'clEnqueueReadImage': 'blocking_read'}.items(), generated.items())
        with tempfile.TemporaryDirectory() as directory:
            generate_recorder_files(self.commands, self.capture, Path(directory))
            wrappers = (Path(directory) / 'recorder' / 'recorderWrappersAuto.cpp').read_text()
        custom = (CODEGEN_DIR.parent / 'recorder' / 'recorderWrappersCustom.cpp').read_text()
        written_by_hand = {name: blocking_param(self.registry.command(name))
                           for name in CUSTOM_WRAPPERS_OF_ENABLED_COMMANDS
                           if blocking_param(self.registry.command(name))}
        self.assertEqual(set(written_by_hand), {
            'clEnqueueMapBuffer', 'clEnqueueWriteImage', 'clEnqueueMapImage',
            'clEnqueueSVMMemcpy', 'clEnqueueMemcpyINTEL', 'clEnqueueSVMMap'})
        def body_of(text, start):
            start = text.index(start)
            return text[start:text.index('\n}\n', start)]

        # The copies, which take the same arguments, share the body of the wrapper and of the
        # runner, in which the blocking parameter is `blocking`.
        copies = {'clEnqueueSVMMemcpy', 'clEnqueueMemcpyINTEL'}
        # The command takes its key before the call; the marker of where the call returned
        # follows the Post of the layers.
        for name, param in (generated | written_by_hand).items():
            wrapper = body_of(wrappers if name in generated else custom, f'Wrapper_{name}(')
            indent = '    '
            if name in copies:
                self.assertIn(f'return RecordCopy<{name}Command>(', wrapper)
                wrapper, param = body_of(custom, 'cl_int RecordCopy('), 'blocking'
                indent = '  '
            key = wrapper.index('const uint64_t key = manager.CreateCommandKey();\n')
            call = wrapper.index('realFunction(', wrapper.index('layer->Pre(command);'))
            post = wrapper.index('layer->Post(command);')
            returned = wrapper.index(f'{indent}if ({param} != CL_FALSE) {{\n'
                                     f'{indent}  manager.RecordBlockingCallReturned(command);\n'
                                     f'{indent}}}\n')
            self.assertLess(key, call, name)
            self.assertLess(post, returned, name)
        # The player enqueues the command without blocking and gives it to the Post of the
        # layers where the call returned.
        runners = (CODEGEN_DIR.parent / 'player' / 'commandRunnersCustom.cpp').read_text()
        for name, param in (generated | written_by_hand).items():
            self.assertIn(name, CUSTOM_RUNNER_COMMANDS)
            runner = body_of(runners, f'void {name}Runner::Run() {{')
            if name in copies:
                self.assertIn(f'RunCopy("{name}", command, command.m_{param}.Value,', runner)
                runner = body_of(runners, 'void RunCopy(')
            else:
                self.assertIn(f'const cl_bool blocking = command.m_{param}.Value;\n', runner,
                              name)
            self.assertIn('NonBlocking(blocking)', runner, name)
            self.assertIn('EventOf(command.m_event, blocking, own)', runner, name)
            self.assertIn('PostEnqueue(manager, command, blocking, ', runner, name)
            self.assertNotIn('layer->Post(command);', runner, name)

    def test_a_finish_keeps_its_key_and_records_where_it_returned(self):
        self.assertNotIn('clFinish', WAITING_COMMANDS)
        capture = wrapper_capture(self.registry.command('clFinish'), self.capture['clFinish'])
        self.assertFalse(capture.key_after_call)
        self.assertTrue(capture.marks_return)
        with tempfile.TemporaryDirectory() as directory:
            generate_recorder_files(self.commands, self.capture, Path(directory))
            wrappers = (Path(directory) / 'recorder' / 'recorderWrappersAuto.cpp').read_text()
        start = wrappers.index('Wrapper_clFinish(')
        wrapper = wrappers[start:wrappers.index('\n}\n', start)]
        key = wrapper.index('const uint64_t key = manager.CreateCommandKey();\n')
        call = wrapper.index('realFunction(', wrapper.index('layer->Pre(command);'))
        post = wrapper.index('layer->Post(command);')
        returned = wrapper.index('    }\n    manager.RecordBlockingCallReturned(command);\n')
        self.assertLess(key, call)
        self.assertLess(post, returned)
        # The player enqueues a marker at the call and waits for it where the call returned.
        runners = (CODEGEN_DIR.parent / 'player' / 'commandRunnersCustom.cpp').read_text()
        self.assertIn('clFinish', CUSTOM_RUNNER_COMMANDS)
        start = runners.index('void clFinishRunner::Run() {')
        runner = runners[start:runners.index('\n}\n', start)]
        self.assertIn('clEnqueueMarkerWithWaitList', runner)
        self.assertIn('GetBlockingCallService().Called(', runner)
        self.assertNotIn('g_DispatchTable.clFinish', runner)
        self.assertNotIn('layer->Post(command);', runner)

    def test_origins_regions_and_colours_have_the_count_the_command_fixes(self):
        expected = {
            ('clEnqueueCopyImage', 'src_origin'): 3, ('clEnqueueCopyImage', 'dst_origin'): 3,
            ('clEnqueueCopyImage', 'region'): 3, ('clEnqueueCopyBufferRect', 'region'): 3,
            ('clEnqueueCopyImageToBuffer', 'src_origin'): 3,
            ('clEnqueueCopyBufferToImage', 'dst_origin'): 3,
            ('clEnqueueFillImage', 'origin'): 3, ('clEnqueueFillImage', 'fill_color'): 16,
        }
        for (command, name), count in expected.items():
            with self.subTest(command=command, parameter=name):
                self.assertTrue(self.capture[command].enabled)
                argument = next(a for a in self.capture[command].arguments if a.name == name)
                self.assertEqual((argument.kind, argument.pointer.count),
                                 (ArgumentKind.ARRAY, count))
        # The colour is bytes, whatever the format of the image.
        color = next(a for a in self.capture['clEnqueueFillImage'].arguments
                     if a.name == 'fill_color')
        self.assertEqual(color.type, 'uint8_t')

    def test_origins_of_images_get_the_mip_level(self):
        origins = {
            ('clEnqueueMapImage', 'origin'): 'image', ('clEnqueueReadImage', 'origin'): 'image',
            ('clEnqueueWriteImage', 'origin'): 'image', ('clEnqueueFillImage', 'origin'): 'image',
            ('clEnqueueCopyImage', 'src_origin'): 'src_image',
            ('clEnqueueCopyImage', 'dst_origin'): 'dst_image',
            ('clEnqueueCopyImageToBuffer', 'src_origin'): 'src_image',
            ('clEnqueueCopyBufferToImage', 'dst_origin'): 'dst_image',
        }
        imaged = {key for key, metadata in POINTER_PARAMS.items() if metadata.image is not None}
        self.assertEqual(imaged, set(origins))
        custom = {'clEnqueueMapImage', 'clEnqueueWriteImage'}
        for (command, name), image in origins.items():
            with self.subTest(command=command, parameter=name):
                self.assertEqual(POINTER_PARAMS[(command, name)].image, image)
                argument = next(a for a in self.capture[command].arguments if a.name == name)
                self.assertEqual((argument.kind, argument.pointer.count), (ArgumentKind.ARRAY, 3))
                statement = f'command.m_{name}.Capture({name}, ImageOriginCount({image}));'
                if command in custom:
                    self.assertIn(command, CUSTOM_WRAPPER_COMMANDS)
                    continue
                before = wrapper_capture(self.registry.command(command),
                                         self.capture[command]).before_call
                self.assertIn(statement, before)
                self.assertLess(before.index(f'UpdateHandle(manager, command.m_{image});'),
                                before.index(statement))
        # The regions and the rectangles of buffers keep three coordinates.
        for key in (('clEnqueueCopyImage', 'region'), ('clEnqueueReadBufferRect', 'host_origin'),
                    ('clEnqueueCopyBufferRect', 'src_origin')):
            self.assertIsNone(POINTER_PARAMS[key].image, key)

    def test_commands_that_create_objects_from_simple_arguments_are_enabled(self):
        created = {
            'clCreateSamplerWithProperties': 'return', 'clCreateBufferWithProperties': 'return',
            'clCreateProgramWithIL': 'return', 'clCreateProgramWithILKHR': 'return',
            'clCreateProgramWithBuiltInKernels': 'return',
            'clLinkProgram': 'return', 'clCloneKernel': 'return',
            'clCreateKernelsInProgram': 'kernels',
        }
        for command, name in created.items():
            with self.subTest(command=command):
                capture = self.capture[command]
                self.assertTrue(capture.enabled, capture.unsupported)
                argument = (capture.return_value if name == 'return' else
                            next(a for a in capture.arguments if a.name == name))
                self.assertEqual(argument.role, HandleRole.CREATE)

    def test_kernels_a_program_creates_are_counted_by_what_the_driver_wrote(self):
        kernels = next(a for a in self.capture['clCreateKernelsInProgram'].arguments
                       if a.name == 'kernels')
        self.assertEqual((kernels.pointer.length_param, kernels.pointer.count_param),
                         ('num_kernels', 'num_kernels_ret'))
        replay = runner_replay(self.registry.command('clCreateKernelsInProgram'),
                               self.capture['clCreateKernelsInProgram'])
        self.assertEqual(replay.after_success, ('UpdateCreatedHandles("clCreateKernelsInProgram", '
                                                'command.m_kernels);',))

    def test_a_command_that_may_use_host_memory_has_a_hand_written_runner(self):
        # The driver uses the memory of CL_MEM_USE_HOST_PTR after the command returned, and
        # the generated runner does not keep it.
        for command in self.commands:
            if self.capture[command.name].enabled and command.param('host_ptr') is not None:
                self.assertIn(command.name, CUSTOM_RUNNER_COMMANDS)

    def test_images_are_created_with_their_format_description_and_memory(self):
        for command in ('clCreateImage', 'clCreateImageWithProperties', 'clCreateImage2D',
                        'clCreateImage3D'):
            with self.subTest(command=command):
                capture = self.capture[command]
                self.assertTrue(capture.enabled, capture.unsupported)
                arguments = {a.name: a for a in capture.arguments}
                self.assertEqual(arguments['image_format'].type, 'ImageFormatArgument')
                self.assertEqual(arguments['host_ptr'].type, 'SvmOrHostPointerArgument')
                self.assertTrue(arguments['host_ptr'].pointer.bytes_read.startswith(
                    'ImageHostMemoryBytes(flags, image_format, '))
                # Without memory the size is not computed, and a size that cannot be computed
                # copies nothing: the driver reports invalid dimensions. An image it created
                # anyway is refused.
                wrapper = wrapper_capture(self.registry.command(command), capture)
                self.assertTrue(any(line.startswith(
                    'const HostBytes host_ptr_bytes = host_ptr != nullptr ? CountHostBytes([&] '
                    '{ return ImageHostMemoryBytes(') for line in wrapper.before_call), command)
                self.assertIn('LocateAddress(command.m_host_ptr, host_ptr, host_ptr_bytes.Count);',
                              wrapper.before_call)
                self.assertIn(f'RefuseUncountedHostBytes("{command}", "host_ptr", '
                              f'host_ptr_bytes, command.m_Return.Value != nullptr);',
                              wrapper.after_call)
        description = next(a for a in self.capture['clCreateImage'].arguments
                           if a.name == 'image_desc')
        self.assertEqual(description.type, 'ImageDescArgument')
        self.assertTrue(description.pointer.handles)

    def test_devices_among_the_properties_of_memory_objects_are_objects(self):
        for command in ('clCreateBufferWithProperties', 'clCreateImageWithProperties'):
            with self.subTest(command=command):
                properties = next(a for a in self.capture[command].arguments
                                  if a.name == 'properties')
                self.assertEqual(properties.type, 'MemPropertiesArgument')
                self.assertTrue(properties.pointer.handles)
                self.assertTrue(properties.pointer.external_handles)

    def test_handles_vulkan_exported_are_held_as_the_keys_of_their_exports(self):
        # The properties hold the latest export before the command, found by its key, and a
        # handle no recorded command exported stops the recording once the driver took it.
        for command, name in (('clCreateImageWithProperties', 'properties'),
                              ('clCreateSemaphoreWithPropertiesKHR', 'sema_props')):
            with self.subTest(command=command):
                capture = self.capture[command]
                self.assertTrue(capture.enabled, capture.unsupported)
                wrapper = wrapper_capture(self.registry.command(command), capture)
                self.assertIn(f'UpdateExportKeys(command.m_{name}, command.m_Key);',
                              wrapper.before_call)
                self.assertEqual(wrapper.after_call[0], f'RefuseUnexportedHandles("{command}", '
                                 f'"{name}", command.m_{name}, command.m_Return.Value != '
                                 f'nullptr);')
                replay = runner_replay(self.registry.command(command), capture)
                self.assertIn(f'UpdateHandle(command.m_{name});', replay.handle_updates)

    def test_semaphores_and_external_memory_are_captured(self):
        for command in ('clCreateSemaphoreWithPropertiesKHR', 'clEnqueueWaitSemaphoresKHR',
                        'clEnqueueSignalSemaphoresKHR', 'clGetSemaphoreInfoKHR',
                        'clRetainSemaphoreKHR', 'clReleaseSemaphoreKHR',
                        'clGetSemaphoreHandleForTypeKHR', 'clEnqueueAcquireExternalMemObjectsKHR',
                        'clEnqueueReleaseExternalMemObjectsKHR'):
            with self.subTest(command=command):
                self.assertTrue(self.capture[command].enabled, self.capture[command].unsupported)
        semaphores = next(a for a in self.capture['clEnqueueWaitSemaphoresKHR'].arguments
                          if a.name == 'sema_objects')
        self.assertEqual((semaphores.kind, semaphores.type),
                         (ArgumentKind.HANDLE_ARRAY, 'cl_semaphore_khr'))

    def test_a_semaphore_handle_export_is_kept_with_the_key_of_its_command(self):
        command = 'clGetSemaphoreHandleForTypeKHR'
        handle = next(a for a in self.capture[command].arguments if a.name == 'handle_ptr')
        self.assertEqual(handle.type, 'ExportedHandleArgument')
        wrapper = wrapper_capture(self.registry.command(command), self.capture[command],
                                  handle_export=RECORDED_HANDLE_EXPORTS[command])
        self.assertIn(RECORDED_HANDLE_EXPORTS[command], wrapper.after_success)
        replay = runner_replay(self.registry.command(command), self.capture[command])
        self.assertIn(REPLAYED_HANDLE_EXPORTS[command], replay.after_success)
        self.assertIn('InputPointer(command.m_handle_ptr)', replay.call_arguments)
        with tempfile.TemporaryDirectory() as directory:
            generate_recorder_files(self.commands, self.capture, Path(directory))
            wrappers = (Path(directory) / 'recorder' / 'recorderWrappersAuto.cpp').read_text()
            self.assertIn(RECORDED_HANDLE_EXPORTS[command], wrappers)
            with self.assertRaisesRegex(ValueError, 'Exports of handles without a generated '
                                                    'wrapper'):
                generate_recorder_files(self.commands, self.capture, Path(directory),
                                        CUSTOM_WRAPPER_COMMANDS | {command})
            with self.assertRaisesRegex(ValueError, 'export handles have no generated runner'):
                generate_player_files(self.commands, self.capture, Path(directory),
                                      {**CUSTOM_RUNNER_COMMANDS, command: 'test'})

    def test_callbacks_of_the_application_go_through_the_recorder(self):
        with tempfile.TemporaryDirectory() as directory:
            generate_recorder_files(self.commands, self.capture, Path(directory))
            wrappers = (Path(directory) / 'recorder' / 'recorderWrappersAuto.cpp').read_text()
        custom = (CODEGEN_DIR.parent / 'recorder' / 'recorderWrappersCustom.cpp').read_text()

        def body(text: str, name: str) -> str:
            start = text.index(f'Wrapper_{name}(')
            return text[start:text.index('\n}\n', start)]

        for name, (calls, statement) in APPLICATION_CALLBACKS.items():
            wrapper = body(wrappers, name)
            result = 'command.m_Return.Value' if self.capture[name].enabled else 'result'
            self.assertIn(f'CallbackCalls::{calls}, FollowsApplicationCallbacks());', wrapper)
            self.assertEqual(wrapper.count('applicationCallback.Callback(), '
                                           'applicationCallback.UserData()'), 1, name)
            self.assertIn(f'applicationCallback.{statement.replace("{result}", result)};',
                          wrapper)
        for name, (take, failed) in APPLICATION_CALLBACK_ENDS.items():
            wrapper = body(wrappers, name)
            result = 'command.m_Return.Value' if self.capture[name].enabled else 'result'
            call = wrapper.rindex('realFunction(')
            self.assertLess(wrapper.index(take), call, name)
            self.assertGreater(wrapper.index(failed.replace('{result}', result)), call, name)
        # Before the driver may give the address of the handle to one another thread creates.
        destroy = body(wrappers, 'clDestroyTracingHandleINTEL')
        self.assertLess(destroy.index(' = TakeTracingCallbackData(handle);'),
                        destroy.rindex('realFunction('))
        # The hand-written wrappers give the driver a callback of the recorder as well.
        for command in self.commands:
            if (command.name in CUSTOM_WRAPPER_COMMANDS
                    and any(param.is_callback for param in command.params)):
                wrapper = body(custom, command.name)
                self.assertTrue('applicationCallback.Callback()' in wrapper
                                or '&RecorderEventCallback' in wrapper, command.name)

    def test_sub_devices_are_created_counted_and_checked_in_the_replay(self):
        capture = self.capture['clCreateSubDevices']
        self.assertTrue(capture.enabled, capture.unsupported)
        arguments = {a.name: a for a in capture.arguments}
        # A list of counts ends with a zero before the zero that ends the properties.
        self.assertEqual(arguments['properties'].type, 'DevicePartitionPropertiesArgument')
        devices = arguments['out_devices']
        self.assertEqual((devices.kind, devices.role), (ArgumentKind.HANDLE_ARRAY,
                                                         HandleRole.CREATE))
        self.assertEqual((devices.pointer.length_param, devices.pointer.count_param),
                         ('num_devices', 'num_devices_ret'))
        self.assertEqual(arguments['in_device'].role, HandleRole.LOOKUP)
        self.assertIn('clCreateSubDevices', CUSTOM_RUNNER_COMMANDS)
        for name, role in (('clRetainDevice', HandleRole.RETAIN),
                           ('clReleaseDevice', HandleRole.RELEASE)):
            self.assertEqual(self.capture[name].arguments[0].role, role, name)
        queries = self.capture['clGetDeviceInfo'].info_query
        self.assertEqual(queries['CL_DEVICE_PARENT_DEVICE'].kind, InfoValueKind.HANDLES)
        for name in ('CL_DEVICE_PARTITION_PROPERTIES', 'CL_DEVICE_PARTITION_TYPE'):
            self.assertEqual(queries[name].kind, InfoValueKind.INTPTRS, name)

    def test_sub_devices_of_device_fission_are_created_as_the_core_ones(self):
        capture = self.capture['clCreateSubDevicesEXT']
        self.assertTrue(capture.enabled, capture.unsupported)
        arguments = {a.name: a for a in capture.arguments}
        # The properties are 64-bit numbers with other list ends than those of the core.
        self.assertEqual(arguments['properties'].type, 'DevicePartitionPropertiesExtArgument')
        devices = arguments['out_devices']
        self.assertEqual((devices.kind, devices.role), (ArgumentKind.HANDLE_ARRAY,
                                                         HandleRole.CREATE))
        self.assertEqual((devices.pointer.length_param, devices.pointer.count_param),
                         ('num_entries', 'num_devices'))
        self.assertIn('clCreateSubDevicesEXT', CUSTOM_RUNNER_COMMANDS)
        for name, role in (('clRetainDeviceEXT', HandleRole.RETAIN),
                           ('clReleaseDeviceEXT', HandleRole.RELEASE)):
            self.assertTrue(self.capture[name].enabled, name)
            self.assertEqual(self.capture[name].arguments[0].role, role, name)
        queries = self.capture['clGetDeviceInfo'].info_query
        self.assertEqual(queries['CL_DEVICE_PARENT_DEVICE_EXT'].kind, InfoValueKind.HANDLES)

    def test_intel_memory_objects_with_properties_are_created_as_the_core_ones(self):
        for command in ('clCreateBufferWithPropertiesINTEL', 'clCreateImageWithPropertiesINTEL'):
            with self.subTest(command=command):
                capture = self.capture[command]
                self.assertTrue(capture.enabled, capture.unsupported)
                self.assertEqual(capture.return_value.role, HandleRole.CREATE)
                arguments = {a.name: a for a in capture.arguments}
                self.assertEqual(arguments['properties'].type, 'MemPropertiesArgument')
                self.assertTrue(arguments['properties'].pointer.handles)
                self.assertIn(command, CUSTOM_RUNNER_COMMANDS)
        self.assertIn('clCreateBufferWithPropertiesINTEL', CUSTOM_WRAPPERS_OF_ENABLED_COMMANDS)
        # The flags in the properties tell whether the image reads or uses memory of the host.
        image = {a.name: a for a in self.capture['clCreateImageWithPropertiesINTEL'].arguments}
        self.assertEqual(image['imageFormat'].type, 'ImageFormatArgument')
        self.assertEqual(image['imageDesc'].type, 'ImageDescArgument')
        self.assertEqual(image['hostPtr'].type, 'SvmOrHostPointerArgument')
        self.assertEqual(image['hostPtr'].pointer.bytes_read,
                         'ImageHostMemoryBytes(IntelMemFlags(flags, properties), imageFormat, '
                         'imageDesc)')
        self.assertIn('IntelMemFlags(flags, properties)',
                      USM_CAPTURE_POINTS['clCreateImageWithPropertiesINTEL'])
        # Of the entry points the driver returns without an extension, only those listed are.
        unregistered = next(e for e in self.registry.extensions
                            if e.name == 'Commands.intel_unregistered')
        self.assertEqual({name for name in unregistered.commands if self.capture[name].enabled},
                         set(SUPPORTED_COMMANDS))

    def test_supported_image_formats_are_an_array_with_a_count(self):
        formats = next(a for a in self.capture['clGetSupportedImageFormats'].arguments
                       if a.name == 'image_formats')
        self.assertEqual((formats.kind, formats.type), (ArgumentKind.ARRAY, 'cl_image_format'))
        replay = runner_replay(self.registry.command('clGetSupportedImageFormats'),
                               self.capture['clGetSupportedImageFormats'])
        self.assertIn('TrimOutput(command.m_image_formats, command.m_num_entries.Value, '
                      'real_num_image_formats);', replay.after_success)

    def test_regions_of_images_and_rectangles_are_read_written_and_mapped(self):
        for command in ('clEnqueueReadImage', 'clEnqueueWriteImage', 'clEnqueueMapImage',
                        'clEnqueueReadBufferRect', 'clEnqueueWriteBufferRect'):
            with self.subTest(command=command):
                self.assertTrue(self.capture[command].enabled, self.capture[command].unsupported)
        # The memory of a read or a write is an allocation the recorder keeps or memory of the
        # host; of the memory of the host, the wrapper copies what a write reads.
        for command in ('clEnqueueReadImage', 'clEnqueueWriteImage', 'clEnqueueReadBufferRect',
                        'clEnqueueWriteBufferRect'):
            ptr = next(a for a in self.capture[command].arguments if a.name == 'ptr')
            self.assertEqual(ptr.type, 'SvmOrHostPointerArgument', command)
        wrapper = wrapper_capture(self.registry.command('clEnqueueReadBufferRect'),
                                  self.capture['clEnqueueReadBufferRect'])
        self.assertIn('LocateAddress(command.m_ptr, ptr, 0);', wrapper.before_call)
        wrapper = wrapper_capture(self.registry.command('clEnqueueWriteBufferRect'),
                                  self.capture['clEnqueueWriteBufferRect'])
        self.assertIn('const HostBytes ptr_bytes = ptr != nullptr ? CountHostBytes([&] { return '
                      'host_origin != nullptr && region != nullptr ? HostRectBytes(host_origin, '
                      'region, host_row_pitch, host_slice_pitch) : 0; }) : HostBytes{};',
                      wrapper.before_call)
        self.assertIn('LocateAddress(command.m_ptr, ptr, ptr_bytes.Count);', wrapper.before_call)
        # What a map returns is an address of the application.
        self.assertEqual(self.capture['clEnqueueMapImage'].return_value.kind,
                         ArgumentKind.POINTER)
        for command in ('clEnqueueReadImage', 'clEnqueueWriteImage', 'clEnqueueMapImage',
                        'clEnqueueReadBufferRect', 'clEnqueueWriteBufferRect'):
            self.assertIn(command, CUSTOM_RUNNER_COMMANDS)
        self.assertIn('clEnqueueMapImage', CUSTOM_WRAPPER_COMMANDS)
        self.assertIn('clEnqueueWriteImage', CUSTOM_WRAPPER_COMMANDS)

    def test_programs_are_compiled_and_linked_without_the_callback_of_the_application(self):
        for command in ('clCompileProgram', 'clLinkProgram'):
            self.assertTrue(self.capture[command].enabled, self.capture[command].unsupported)
            self.assertIn(command, COMMANDS_WITHOUT_CALLBACK)
        names = next(a for a in self.capture['clCompileProgram'].arguments
                     if a.name == 'header_include_names')
        self.assertEqual((names.kind, names.type), (ArgumentKind.CUSTOM, 'ArrayOfArrays<char>'))
        self.assertEqual(names.pointer.captured_with, ('num_input_headers',))

    def test_the_build_options_of_programs_hold_the_files_of_their_include_directories(self):
        for name in ('clBuildProgram', 'clCompileProgram'):
            command, capture = self.registry.command(name), self.capture[name]
            options = next(a for a in capture.arguments if a.name == 'options')
            self.assertEqual((options.kind, options.type),
                             (ArgumentKind.CUSTOM, 'BuildOptionsArgument'))
            wrapper = wrapper_capture(command, capture)
            self.assertIn(f'HoldIncludeDirectories("{name}", command.m_options);',
                          wrapper.before_call)
            replay = runner_replay(command, capture, pass_callbacks=False)
            self.assertIn('InputPointer(command.m_options)', replay.call_arguments)
            self.assertEqual(replay.before_call[0],
                             'const cl_int recordedResult = command.m_Return.Value;')
            self.assertIn(f'ReportBuildResult("{name}", command.m_program.Value, recordedResult, '
                          f'command.m_Return.Value, &command.m_options);', replay.after_call)
        link = wrapper_capture(self.registry.command('clLinkProgram'),
                               self.capture['clLinkProgram'])
        self.assertFalse(any('HoldIncludeDirectories' in line for line in link.before_call))
        # A link reports its result through the error code, after it took the program.
        replay = runner_replay(self.registry.command('clLinkProgram'),
                               self.capture['clLinkProgram'], pass_callbacks=False)
        self.assertEqual(replay.before_call[0],
                         'const cl_int recordedResult = WrittenErrorCode(command.m_errcode_ret);')
        self.assertEqual(replay.after_call, (
            'ReportBuildResult("clLinkProgram", command.m_Return.Value, recordedResult, '
            'WrittenErrorCode(command.m_errcode_ret), nullptr);',
            'UpdateCreatedHandle(command.m_Return);'))
        self.assertEqual(set(BUILD_COMMANDS), {'clBuildProgram', 'clCompileProgram',
                                               'clLinkProgram'})
        with tempfile.TemporaryDirectory() as directory:
            with self.assertRaisesRegex(ValueError, 'build a program have no generated runner: '
                                                    'clLinkProgram'):
                generate_player_files(self.commands, self.capture, Path(directory),
                                      {**CUSTOM_RUNNER_COMMANDS, 'clLinkProgram': 'test'})

    def test_platforms_and_devices_go_through_their_selection(self):
        def after_success(name: str):
            return runner_replay(self.registry.command(name), self.capture[name]).after_success

        self.assertIn('UpdateFoundHandles("clGetPlatformIDs", command.m_platforms);',
                      after_success('clGetPlatformIDs'))
        self.assertIn('UpdateFoundHandles("clGetDeviceIDs", command.m_devices);',
                      after_success('clGetDeviceIDs'))

    def test_no_argument_has_a_type_whose_width_depends_on_the_process(self):
        for name, entry in self.capture.items():
            arguments = [*entry.arguments, *([entry.return_value] if entry.return_value else [])]
            for argument in arguments:
                if argument.kind in (ArgumentKind.VALUE, ArgumentKind.ARRAY):
                    self.assertNotIn(self.registry.alias_chain(argument.type)[-1], STREAM_TYPES,
                                     f'{name}: {argument.name}')

        def types(name):
            return {argument.name: argument.type for argument in self.capture[name].arguments}

        self.assertEqual(types('clCreateBuffer')['size'], 'uint64_t')
        self.assertEqual(types('clEnqueueNDRangeKernel')['global_work_size'], 'uint64_t')
        self.assertEqual(types('clGetDeviceInfo')['param_value_size_ret'], 'uint64_t')
        self.assertEqual(types('clCreateBuffer')['flags'], 'cl_mem_flags')
        # Types declared from one of them follow it.
        self.assertEqual(stream_type('cl_context_properties', self.registry), 'int64_t')
        self.assertEqual(stream_type('cl_device_partition_property', self.registry), 'int64_t')

    def test_only_core_commands_and_those_of_supported_extensions_are_enabled(self):
        extensions = {command: extension.name for extension in self.registry.extensions
                      for command in extension.commands}
        for command in self.commands:
            entry = self.capture[command.name]
            if (not command.is_core and command.name not in SUPPORTED_COMMANDS
                    and extensions.get(command.name) not in SUPPORTED_EXTENSIONS):
                self.assertEqual(entry.unsupported[0][0], Unsupported.EXTENSION, command.name)
        for name in ('clCreateCommandQueueWithPropertiesKHR',
                     'clGetKernelSuggestedLocalWorkSizeKHR'):
            self.assertTrue(self.capture[name].enabled, name)

    def test_what_a_command_lacks_is_stated(self):
        def lacks(name):
            return [reason for reason, _ in self.capture[name].unsupported]

        self.assertIn(Unsupported.RETURN, lacks('clSVMAllocWithPropertiesKHR'))
        self.assertIn(Unsupported.POINTER, lacks('clEnqueueNativeKernel'))
        # The value of a query whose handle and pointer values are not described.
        for command in self.commands:
            names = [param.name for param in command.params]
            if all(name in names for name in QUERY_PARAMS) and command.name not in INFO_QUERIES:
                self.assertIn((Unsupported.POINTER, 'param_value'),
                              self.capture[command.name].unsupported, command.name)

    def test_pipes_are_recorded_with_their_properties(self):
        create = self.capture['clCreatePipe']
        self.assertTrue(create.enabled)
        properties = next(a for a in create.arguments if a.name == 'properties')
        self.assertEqual((properties.kind, properties.type), (ArgumentKind.ARRAY, 'int64_t'))
        self.assertEqual(create.return_value.kind, ArgumentKind.HANDLE)
        query = self.capture['clGetPipeInfo']
        self.assertTrue(query.enabled)
        self.assertEqual(query.info_query['CL_PIPE_PROPERTIES'].kind, InfoValueKind.INTPTRS)

    def test_commands_of_the_sharing_with_opengl_are_recorded_with_the_keys_of_opengl(self):
        for command in ('clCreateFromGLBuffer', 'clCreateFromGLTexture',
                        'clCreateFromGLTexture2D', 'clCreateFromGLTexture3D',
                        'clCreateFromGLRenderbuffer', 'clGetGLObjectInfo', 'clGetGLTextureInfo',
                        'clEnqueueAcquireGLObjects', 'clEnqueueReleaseGLObjects',
                        'clGetGLContextInfoKHR', 'clCreateEventFromGLsyncKHR'):
            with self.subTest(command=command):
                self.assertTrue(self.capture[command].enabled, self.capture[command].unsupported)
        objects = {'clCreateFromGLBuffer': ('bufobj', 'cl_GLuint', 'Buffer'),
                   'clCreateFromGLTexture': ('texture', 'cl_GLuint', 'Texture'),
                   'clCreateFromGLRenderbuffer': ('renderbuffer', 'cl_GLuint', 'Renderbuffer'),
                   'clCreateEventFromGLsyncKHR': ('sync', 'cl_GLsync', 'Sync')}
        for command, (name, type_, kind) in objects.items():
            with self.subTest(command=command):
                capture = self.capture[command]
                argument = next(a for a in capture.arguments if a.name == name)
                self.assertEqual((argument.kind, argument.type),
                                 (ArgumentKind.GL_OBJECT, type_))
                self.assertEqual(capture.return_value.role, HandleRole.CREATE)
                wrapper = wrapper_capture(self.registry.command(command), capture)
                self.assertIn(f'UpdateGlObject(command.m_{name}, GlObject::{kind}, context);',
                              wrapper.before_call)
                self.assertIn(f'RefuseUnrecordedGlObject("{command}", "{name}", '
                              f'command.m_{name}, command.m_Return.Value != nullptr);',
                              wrapper.after_call)
                replay = runner_replay(self.registry.command(command), capture)
                self.assertIn(f'UpdateGlObject(command.m_{name}, GlObject::{kind});',
                              replay.handle_updates)
                self.assertIn(f'command.m_{name}.Value', replay.call_arguments)
        context = self.capture['clGetGLContextInfoKHR']
        properties = next(a for a in context.arguments if a.name == 'properties')
        self.assertEqual(properties.type, 'ContextPropertiesArgument')
        self.assertEqual(context.info_query['CL_DEVICES_FOR_GL_CONTEXT_KHR'].kind,
                         InfoValueKind.HANDLES)
        acquire = next(a for a in self.capture['clEnqueueAcquireGLObjects'].arguments
                       if a.name == 'mem_objects')
        self.assertEqual((acquire.kind, acquire.type), (ArgumentKind.HANDLE_ARRAY, 'cl_mem'))

    def test_every_enabled_command_has_an_identifier(self):
        allocated = json.loads(COMMAND_IDS_PATH.read_text(encoding='utf-8'))['command_ids']
        missing = [command.name for command in self.commands
                   if command.enabled and command_id_name(command) not in allocated]
        self.assertEqual(missing, [], 'Run the generator and commit command_ids.json.')

    def test_layer_entry_points_are_the_commands_of_its_extension(self):
        entry_points = {command.name for command in layer_entry_points(self.selection)}
        self.assertEqual(entry_points, LAYER_ENTRY_POINTS)
        self.assertLess(entry_points, LOADER_PLUMBING_COMMANDS)
        self.assertFalse(entry_points & {command.name for command in self.commands})

    def test_icd_dispatch_table_is_opaque_in_the_registry(self):
        # The layer therefore takes the members of the table from CL/cl_icd.h when it is
        # compiled (see layerDispatchAuto.h.mako).
        table = self.registry.types['cl_icd_dispatch']
        self.assertEqual(table.category, TypeCategory.OPAQUE_STRUCT)
        self.assertEqual(table.members, ())

    def test_every_command_can_fail(self):
        check_thunk_local_names(self.commands)
        for command in self.commands:
            self.assertTrue(unavailable_command_statements(command, self.registry), command.name)
            self.assertTrue(unroutable_call_statements(command, self.registry), command.name)

    def test_platform_specific_commands_are_sharing_extensions(self):
        for command in self.registry.commands:
            if command.platform == Platform.WINDOWS:
                self.assertRegex(command.name, r'D3D1[01]|DX9', command.name)
            elif command.platform == Platform.LINUX:
                self.assertIn('VA_API', command.name)

    def test_windows_exports_include_the_core_api(self):
        exported = {command.name for command in windows_export_commands(self.commands)}
        core = {command.name for command in self.registry.commands if command.is_core}
        self.assertLessEqual(core, exported)

    def test_parameter_declarations_are_unambiguous(self):
        for command in self.registry.commands:
            names = [param.name for param in command.params]
            self.assertEqual(len(names), len(set(names)), command.name)
            for param in command.params:
                named = rf'\b{param.name}\b'
                self.assertRegex(param.declaration, named, command.name)
                # The type is the declaration without the name it declares.
                self.assertNotRegex(param.type.split('(')[0], named, command.name)

    def test_commands_without_an_object_parameter_are_exactly_those_with_a_rule(self):
        without = {command.name for command in self.commands
                   if object_parameter(command, self.registry) is None}
        self.assertEqual(without, set(CUSTOM_DRIVER_KEYS) | set(LIBRARY_COMMANDS)
                         | TRACING_HANDLE_COMMANDS)
        self.assertFalse(set(CUSTOM_DRIVER_KEYS) & set(LIBRARY_COMMANDS))
        self.assertFalse((set(CUSTOM_DRIVER_KEYS) | set(LIBRARY_COMMANDS))
                         & set(DISPATCH_CUSTOM_COMMANDS))

    def test_tracing_commands_are_routed_by_hand_written_functions(self):
        self.assertEqual(set(DISPATCH_CUSTOM_COMMANDS),
                         TRACING_HANDLE_COMMANDS | {'clCreateTracingHandleINTEL'})
        self.assertEqual({name for name, route in self.routes.items()
                          if isinstance(route, CustomRoute)}, set(DISPATCH_CUSTOM_COMMANDS))
        # A tracing handle is declared like an object handle and is not an OpenCL object.
        self.assertEqual(self.registry.types['cl_tracing_handle'].category,
                         TypeCategory.HANDLE)
        for name in TRACING_HANDLE_COMMANDS:
            command = self.registry.command(name)
            self.assertEqual(command.params[0].type, 'cl_tracing_handle', name)
            self.assertEqual(command.return_value.type, 'cl_int', name)
        # The handle is created for a device, which a hand-written route can remember.
        create = self.registry.command('clCreateTracingHandleINTEL')
        self.assertEqual([param.type for param in create.params],
                         ['cl_device_id',
                          'void (*)(ClFunctionId fid, cl_callback_data* callbackData, '
                          'void* userData)',
                          'void*', 'cl_tracing_handle*'])
        self.assertEqual(object_parameter(create, self.registry).name, 'device')

    def test_custom_rules(self):
        expressions = {name: self.routes[name].expression for name in CUSTOM_DRIVER_KEYS}
        self.assertEqual(expressions, {
            'clCancelCommandsIMG': 'FirstHandle(event_list, num_events_in_list)',
            'clCreateCommandBufferKHR': 'FirstHandle(queues, num_queues)',
            'clCreateContext': 'FirstHandle(devices, num_devices)',
            'clCreateContextFromType': 'PlatformOfContextProperties(properties)',
            'clGetGLContextInfoKHR': 'PlatformOfContextProperties(properties)',
            'clWaitForEvents': 'FirstHandle(event_list, num_events)',
        })
        self.assertEqual(self.routes['clCreateContext'].null_error, 'CL_INVALID_DEVICE')
        self.assertEqual(self.routes['clCreateContextFromType'].null_error,
                         'CL_INVALID_PLATFORM')
        for name in LIBRARY_COMMANDS:
            self.assertIsNone(self.routes[name], name)

    def test_driver_is_selected_by_the_first_opencl_object(self):
        def key(name: str) -> tuple[str, str]:
            route = self.routes[name]
            return route.expression, route.null_error

        self.assertEqual(key('clHostMemAllocINTEL'), ('context', 'CL_INVALID_CONTEXT'))
        self.assertEqual(key('clGetExtensionFunctionAddressForPlatform'),
                         ('platform', 'CL_INVALID_PLATFORM'))
        # The command queue of these commands may be null; the command buffer may not.
        self.assertEqual(key('clCommandCopyBufferKHR'),
                         ('command_buffer', 'CL_INVALID_COMMAND_BUFFER_KHR'))
        self.assertEqual(key('clGetSemaphoreHandleForTypeKHR'),
                         ('sema_object', 'CL_INVALID_SEMAPHORE_KHR'))
        # An OpenGL sync object is not an OpenCL object.
        self.assertEqual(key('clCreateEventFromGLsyncKHR'), ('context', 'CL_INVALID_CONTEXT'))
        self.assertEqual(key('clAddCommentINTEL'), ('device', 'CL_INVALID_DEVICE'))
        self.assertEqual(key('clCreatePerfCountersCommandQueueINTEL'),
                         ('context', 'CL_INVALID_CONTEXT'))
        self.assertEqual(key('clSetPerformanceConfigurationINTEL'),
                         ('device', 'CL_INVALID_DEVICE'))

    def test_supplementary_registry_adds_what_the_khronos_registry_lacks(self):
        self.assertEqual(self.registry.supplementary, (SUPPLEMENTARY_XML_PATH.name,))
        added = {c.name for c in self.registry.commands if c.supplementary}
        self.assertEqual(added, {
            'clAddCommentINTEL',
            'clCreateImageWithPropertiesINTEL',
            'clCreatePerfCountersCommandQueueINTEL',
            'clCreateTracingHandleINTEL',
            'clDestroyTracingHandleINTEL',
            'clDisableTracingINTEL',
            'clEnableTracingINTEL',
            'clEnqueueNDCountKernelINTEL',
            'clEnqueueVerifyMemoryINTEL',
            'clGetDeviceFunctionPointerINTEL',
            'clGetDeviceGlobalVariablePointerINTEL',
            'clGetKernelMaxConcurrentWorkGroupCountINTEL',
            'clGetKernelSuggestedLocalWorkSizeINTEL',
            'clGetTracingStateINTEL',
            'clSetPerformanceConfigurationINTEL',
            'clSetTracingPointINTEL',
        })
        self.assertLessEqual(added, {c.name for c in windows_export_commands(self.commands)})
        for command in self.registry.commands:
            if command.supplementary:
                self.assertIsNotNone(self.routes[command.name], command.name)

    def test_supplementary_types_can_be_declared(self):
        for declared in self.registry.types.values():
            if declared.supplementary:
                self.assertTrue(type_declaration(declared), declared.name)

    def test_tracing_types_are_declared_as_the_driver_lays_them_out(self):
        types = self.registry.types
        self.assertEqual(type_declaration(types['cl_tracing_handle']),
                         ['typedef struct _cl_tracing_handle* cl_tracing_handle;'])
        # Enumerations of the driver, which are 32 bits wide.
        for name in ('ClCallbackSite', 'ClFunctionId'):
            self.assertEqual(type_declaration(types[name]), [f'typedef cl_uint {name};'])
        self.assertEqual(type_declaration(types['cl_callback_data']),
                         ['typedef struct _cl_callback_data {',
                          '  ClCallbackSite site;',
                          '  cl_uint correlationId;',
                          '  cl_ulong* correlationData;',
                          '  const char* functionName;',
                          '  const void* functionParams;',
                          '  void* functionReturnValue;',
                          '} cl_callback_data;'])

    def test_traced_functions_are_numbered_without_gaps(self):
        (block,) = [block for block in self.registry.enum_blocks if block.name == 'ClFunctionId']
        function_ids = block.values
        self.assertEqual([int(enum.value) for enum in function_ids],
                         list(range(len(function_ids))))
        self.assertEqual(function_ids[0].name, 'CL_FUNCTION_clBuildProgram')
        self.assertGreater(len(function_ids), 150)
        for enum in function_ids:
            self.assertRegex(enum.name, r'^CL_FUNCTION_cl[A-Z]\w+$')


if __name__ == '__main__':
    unittest.main()

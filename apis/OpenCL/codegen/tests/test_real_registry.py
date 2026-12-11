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

CODEGEN_DIR = Path(__file__).resolve().parents[1]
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
from command_support import (
    STREAM_TYPES,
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
from generator_interceptor import windows_export_commands
from generator_player import COMMANDS_WITHOUT_CALLBACK, generate_player_files, runner_replay
from generator_recorder import (CUSTOM_WRAPPER_COMMANDS, generated_wrapper_commands,
                                wrapper_capture)
from generator_types import type_declaration
from intermediates import Platform, TypeCategory
from intermediates_creator import load_registry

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
        self.assertEqual(build.call_arguments[-2:], ('nullptr', 'nullptr'))
        with tempfile.TemporaryDirectory() as directory:
            generate_player_files(self.commands, self.capture, Path(directory))
            runners = (Path(directory) / 'player' / 'commandRunnersAuto.cpp').read_text()
        self.assertNotIn('ThrowNotReplayed', runners)

    def test_the_pattern_of_a_fill_is_captured_and_replayed(self):
        capture = self.capture['clEnqueueFillBuffer']
        self.assertTrue(capture.enabled)
        pattern = next(a for a in capture.arguments if a.name == 'pattern')
        self.assertEqual((pattern.kind, pattern.type), (ArgumentKind.ARRAY, 'uint8_t'))
        self.assertEqual(pattern.pointer.length_param, 'pattern_size')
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

    def test_only_core_commands_are_enabled(self):
        for command in self.commands:
            entry = self.capture[command.name]
            if not command.is_core:
                self.assertEqual(entry.unsupported[0][0], Unsupported.EXTENSION, command.name)

    def test_what_a_command_lacks_is_stated(self):
        def lacks(name):
            return [reason for reason, _ in self.capture[name].unsupported]

        self.assertEqual(lacks('clSVMAlloc'), [Unsupported.RETURN])
        self.assertEqual(lacks('clCloneKernel'), [Unsupported.HANDLE])
        self.assertIn(Unsupported.POINTER, lacks('clCreateImage'))
        # The value of a query whose handle and pointer values are not described.
        self.assertEqual(self.capture['clGetPipeInfo'].unsupported,
                         ((Unsupported.POINTER, 'param_value'),
                          (Unsupported.POINTER, 'param_value_size_ret')))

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

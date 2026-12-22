# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

import tempfile
import unittest
from dataclasses import replace
from pathlib import Path

from registry_fixture import (
    APPLICATION_CALLBACKS,
    CUSTOM_WRAPPER_COMMANDS,
    LAYER_ENTRY_POINTS,
    LAYER_EXTENSION,
    REGISTRY_WITH_LAYER_XML,
    SUPPLEMENTARY_NAME,
    SUPPLEMENTARY_WITH_TOKENS_XML,
    SUPPLEMENTARY_XML,
    TOKEN_UNWRAPPED_CALLBACKS,
    build_test_registry,
    capture_test_commands,
    route_test_commands,
    select_test_commands,
)

from generator import summary_lines
from generator_cl_layer import (
    LayerEntryPointError,
    generate_cl_layer_files,
    layer_entry_points,
)
from generator_dispatch import (
    check_thunk_local_names,
    generate_dispatch_files,
    unavailable_command_statements,
    unroutable_call_statements,
)
from generator_helpers import (
    group_by_platform_guard,
    param_declarations,
    param_names,
    param_types,
)
from generator_interceptor import generate_interceptor_files, windows_export_commands
from generator_recorder import generate_recorder_files, generated_wrapper_commands
from command_exclusion import select_commands
from intermediates import Parameter, ReturnValue


def generated_wrappers(commands):
    """Those of `commands` that get a generated wrapper in the test registry."""
    return generated_wrapper_commands(commands, CUSTOM_WRAPPER_COMMANDS)


class HelpersTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.registry = build_test_registry()

    def test_parameter_lists(self):
        command = self.registry.command('clEnqueueSVMFree')
        callback = ('void (CL_CALLBACK*{})(cl_command_queue queue, cl_uint num_svm_pointers, '
                    'void* svm_pointers[], void* user_data)')
        self.assertEqual(
            param_declarations(command),
            'cl_command_queue command_queue, cl_uint num_svm_pointers, void* svm_pointers[], '
            + callback.format(' pfn_free_func') + ', void* user_data')
        self.assertEqual(
            param_types(command),
            'cl_command_queue, cl_uint, void*[], ' + callback.format('') + ', void*')
        self.assertEqual(param_names(command),
                         'command_queue, num_svm_pointers, svm_pointers, pfn_free_func, user_data')

    def test_command_without_parameters_has_empty_lists(self):
        command = self.registry.command('clUnloadCompiler')
        self.assertEqual(
            (param_declarations(command), param_types(command), param_names(command)),
            ('', '', ''))

    def test_commands_are_grouped_by_guard_in_order(self):
        groups = group_by_platform_guard(self.registry.commands)
        self.assertEqual([guard for guard, _ in groups],
                         [None, 'defined(_WIN32)', '!defined(_WIN32)', None])
        self.assertEqual([c.name for c in groups[1][1]],
                         ['clCreateFromD3D10BufferKHR', 'clGetDeviceIDsFromD3D10KHR'])
        self.assertEqual(sum(len(group) for _, group in groups), len(self.registry.commands))


class FailureStatementsTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.registry = build_test_registry()

    def statements(self, name: str) -> list[str]:
        return unavailable_command_statements(self.registry.command(name), self.registry)

    def test_error_code_return(self):
        self.assertEqual(self.statements('clReleaseContext'), ['return CL_INVALID_OPERATION;'])

    def test_void_return(self):
        self.assertEqual(self.statements('clSVMFree'), ['return;'])

    def test_handle_return_reports_through_errcode_ret(self):
        self.assertEqual(self.statements('clCreateImage'), [
            'if (errcode_ret != nullptr) {',
            '  *errcode_ret = CL_INVALID_OPERATION;',
            '}',
            'return nullptr;',
        ])

    def test_pointer_return_without_errcode_ret(self):
        self.assertEqual(self.statements('clSVMAlloc'), ['return nullptr;'])

    def test_unroutable_call_reports_the_error_of_the_lookup(self):
        def statements(name: str) -> list[str]:
            return unroutable_call_statements(self.registry.command(name), self.registry)

        self.assertEqual(statements('clReleaseContext'), ['return driverLookup.Error;'])
        self.assertEqual(statements('clSVMFree'), ['return;'])
        self.assertEqual(statements('clCreateImage'), [
            'if (errcode_ret != nullptr) {',
            '  *errcode_ret = driverLookup.Error;',
            '}',
            'return nullptr;',
        ])

    def test_other_return_types_are_rejected(self):
        command = replace(self.registry.command('clReleaseContext'),
                          return_value=ReturnValue(type='cl_uint', base_type='cl_uint'))
        with self.assertRaisesRegex(ValueError, 'clReleaseContext.*cl_uint'):
            unavailable_command_statements(command, self.registry)

    def test_error_parameter_under_another_name_is_rejected(self):
        command = self.registry.command('clSVMAlloc')
        error = Parameter(name='errcodeRet', declaration='cl_int* errcodeRet', type='cl_int*',
                          base_type='cl_int', pointer_depth=1)
        with self.assertRaisesRegex(ValueError, 'clSVMAlloc.*errcodeRet.*errcode_ret'):
            unavailable_command_statements(
                replace(command, params=[*command.params, error]), self.registry)

    def test_parameter_named_like_a_thunk_local_is_rejected(self):
        command = self.registry.command('clSVMFree')
        for local in ('realFunction', 'resolveThunk', 'driverLookup'):
            clashing = replace(command, params=[replace(command.params[0], name=local)])
            with self.assertRaisesRegex(ValueError, f'clSVMFree.*{local}'):
                check_thunk_local_names([clashing])


class InterceptedCommandsTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.registry = build_test_registry()
        cls.commands = select_test_commands(cls.registry).intercepted

    def test_custom_commands_get_no_generated_wrapper(self):
        generated = {command.name for command in generated_wrappers(self.commands)}
        self.assertEqual(len(generated), len(self.commands) - 2)
        self.assertFalse(generated & CUSTOM_WRAPPER_COMMANDS)

    def test_custom_command_that_is_not_intercepted_is_rejected(self):
        commands = [c for c in self.commands if c.name != 'clGetExtensionFunctionAddress']
        with self.assertRaisesRegex(ValueError, 'clGetExtensionFunctionAddress'):
            generated_wrappers(commands)

    def test_windows_exports_cover_everything_but_other_platforms(self):
        exported = {command.name for command in windows_export_commands(self.commands)}
        self.assertEqual(len(exported), len(self.commands) - 1)
        self.assertNotIn('clCreateFromVA_APIMediaSurfaceINTEL', exported)
        self.assertLessEqual(CUSTOM_WRAPPER_COMMANDS, exported)

    def test_excluded_commands_are_neither_generated_nor_exported(self):
        self.assertIn('clCreateFromEGLImageKHR', [c.name for c in self.registry.commands])
        for commands in (generated_wrappers(self.commands),
                         windows_export_commands(self.commands)):
            self.assertNotIn('clCreateFromEGLImageKHR', [c.name for c in commands])

    def test_disabled_commands_are_still_intercepted(self):
        self.assertFalse(any(command.enabled for command in self.registry.commands))
        self.assertEqual(len(generated_wrappers(self.commands)), 11)


class GeneratedFilesTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.registry = build_test_registry(supplementary_xml=SUPPLEMENTARY_XML)
        cls.selection = select_test_commands(cls.registry)
        cls.commands = cls.selection.intercepted
        cls.routes = route_test_commands(cls.registry, cls.selection)
        cls.directory = tempfile.TemporaryDirectory()
        output_dir = Path(cls.directory.name)
        generate_dispatch_files(cls.registry, cls.commands, cls.routes, output_dir)
        generate_recorder_files(cls.commands, capture_test_commands(cls.registry, cls.selection),
                                output_dir, CUSTOM_WRAPPER_COMMANDS, frozenset(), frozenset(), {},
                                system_svm_checks={}, usm_capture_points={},
                                handle_exports={}, host_ptr_capture_points={},
                                application_callbacks=APPLICATION_CALLBACKS,
                                application_callback_ends={}, unwrapped_callbacks={})
        generate_interceptor_files(cls.commands, output_dir)
        cls.dispatch_header = (output_dir / 'common/dispatch/clDispatchAuto.h').read_text()
        cls.dispatch_source = (output_dir / 'common/dispatch/clDispatchAuto.cpp').read_text()
        cls.wrappers = (output_dir / 'recorder/recorderWrappersAuto.cpp').read_text()
        cls.trampolines = (output_dir / 'interceptor/interceptorAuto.cpp').read_text()
        cls.exports = (output_dir / 'interceptor/interceptorAuto.def').read_text()
        cls.sources = (cls.dispatch_header, cls.dispatch_source, cls.wrappers,
                       cls.trampolines)

    @classmethod
    def tearDownClass(cls):
        cls.directory.cleanup()

    def test_files_are_marked_generated(self):
        for text in self.sources:
            self.assertIn('// FILE AUTO-GENERATED BY THE GITS CODE GENERATOR.', text)
        self.assertIn('; FILE AUTO-GENERATED BY THE GITS CODE GENERATOR.', self.exports)

    def test_dispatch_table_has_a_member_per_command(self):
        for command in self.commands:
            self.assertIn(f'std::atomic<{command.name}Ptr> {command.name}'
                          f'{{&ResolveAndCall_{command.name}}};', self.dispatch_header)
        self.assertIn('using clSVMAllocPtr = void* (CL_API_CALL*)(cl_context, size_t);',
                      self.dispatch_header)
        self.assertIn('using clUnloadCompilerPtr = cl_int (CL_API_CALL*)();',
                      self.dispatch_header)

    def test_supplementary_commands_are_generated_like_any_other(self):
        self.assertIn('std::atomic<clEnqueueBarrierTESTPtr> clEnqueueBarrierTEST'
                      '{&ResolveAndCall_clEnqueueBarrierTEST};', self.dispatch_header)
        self.assertIn(
            'cl_int CL_API_CALL Wrapper_clEnqueueBarrierTEST(cl_command_queue command_queue, '
            'const cl_barrier_test* barriers) noexcept {\n'
            '  return InvokeRecorderOrDie("clEnqueueBarrierTEST", [&] {\n'
            '    LogCommandName("clEnqueueBarrierTEST");\n', self.wrappers)
        self.assertIn(
            'CL_INTERCEPTOR_EXPORT cl_int CL_API_CALL clEnqueueBarrierTEST(cl_command_queue '
            'command_queue, const cl_barrier_test* barriers) {\n'
            '  static const auto wrapper = reinterpret_cast<decltype(&clEnqueueBarrierTEST)>'
            '(\n', self.trampolines)
        self.assertIn('\tclEnqueueBarrierTEST\n', self.exports)

    def test_excluded_commands_are_not_generated(self):
        for text in (*self.sources, self.exports):
            self.assertNotIn('clCreateFromEGLImageKHR', text)

    def test_commands_routed_by_driver_have_a_function_list(self):
        table = self.dispatch_source[self.dispatch_source.index('struct DriverFunctionTable {'):
                                     self.dispatch_source.index('DriverFunctionTable '
                                                                'g_DriverFunctions;')]
        for command in self.commands:
            member = f'  DriverFunctions {command.name};\n'
            if self.routes[command.name] is None:
                self.assertNotIn(member, table)
            else:
                self.assertIn(member, table)
        self.assertIn('#if defined(_WIN32)\n'
                      '  DriverFunctions clCreateFromD3D10BufferKHR;\n'
                      '  DriverFunctions clGetDeviceIDsFromD3D10KHR;\n'
                      '#endif\n', table)

    def test_driver_route(self):
        self.assertIn(
            'cl_mem CL_API_CALL RouteToDriver_clCreateImage(cl_context context, cl_mem_flags '
            'flags, const cl_image_desc* image_desc, const char** names, cl_int* errcode_ret) '
            '{\n'
            '  const DriverFunctionLookup driverLookup = FindDriverFunction(\n'
            '      "clCreateImage", g_DriverFunctions.clCreateImage, context,\n'
            '      {CL_INVALID_CONTEXT, "CL_INVALID_CONTEXT"});\n'
            '  if (driverLookup.Function == nullptr) {\n'
            '    if (errcode_ret != nullptr) {\n'
            '      *errcode_ret = driverLookup.Error;\n'
            '    }\n'
            '    return nullptr;\n'
            '  }\n'
            '  return reinterpret_cast<OpenCLDispatchTable::clCreateImagePtr>'
            '(driverLookup.Function)(\n'
            '      context, flags, image_desc, names, errcode_ret);\n'
            '}\n', self.dispatch_source)

    def test_driver_route_through_a_custom_rule(self):
        self.assertIn(
            '      "clWaitForQueuesTEST", g_DriverFunctions.clWaitForQueuesTEST, '
            'FirstHandle(queues, num_queues),\n'
            '      {CL_INVALID_COMMAND_QUEUE, "CL_INVALID_COMMAND_QUEUE"});\n',
            self.dispatch_source)

    def test_library_commands_have_no_driver_route(self):
        for name in ('clCreateContext', 'clUnloadCompiler', 'clGetExtensionFunctionAddress'):
            self.assertNotIn(f'RouteToDriver_{name}(', self.dispatch_source)
        self.assertEqual(self.dispatch_source.count(' RouteToDriver_'),
                         len([key for key in self.routes.values() if key is not None]))

    def test_resolve_thunk_of_a_command_routed_by_driver(self):
        self.assertIn(
            'void CL_API_CALL ResolveAndCall_clSVMFree(cl_context context, void* svm_pointer) '
            '{\n'
            '  auto realFunction = reinterpret_cast<OpenCLDispatchTable::clSVMFreePtr>(\n'
            '      dispatch::GetRealFunction("clSVMFree"));\n'
            '  if (realFunction == nullptr) {\n'
            '    realFunction = &RouteToDriver_clSVMFree;\n'
            '  }\n'
            '  OpenCLDispatchTable::clSVMFreePtr resolveThunk = &ResolveAndCall_clSVMFree;\n'
            '  g_DispatchTable.clSVMFree.compare_exchange_strong(resolveThunk, realFunction);\n'
            '  return realFunction(context, svm_pointer);\n'
            '}\n', self.dispatch_source)

    def test_resolve_thunk_of_a_library_command(self):
        self.assertIn(
            'cl_context CL_API_CALL ResolveAndCall_clCreateContext(const cl_uint* properties, '
            'void (CL_CALLBACK* pfn_notify)(const char* errinfo, const void* private_info, '
            'size_t cb, void* user_data), void* user_data, cl_int* errcode_ret) {\n'
            '  auto realFunction = reinterpret_cast<OpenCLDispatchTable::clCreateContextPtr>(\n'
            '      ResolveLibraryFunction("clCreateContext"));\n'
            '  if (realFunction == nullptr) {\n'
            '    if (errcode_ret != nullptr) {\n'
            '      *errcode_ret = CL_INVALID_OPERATION;\n'
            '    }\n'
            '    return nullptr;\n'
            '  }\n', self.dispatch_source)

    def test_every_command_has_a_binding(self):
        for command in self.commands:
            if self.routes[command.name] is None:
                binding = (f'      {{"{command.name}",\n'
                           '       CommandBinding([](void* function) {\n'
                           f'         return BindSlot(g_DispatchTable.{command.name}, '
                           f'&ResolveAndCall_{command.name}, function);\n'
                           '       })},\n')
            else:
                binding = (f'      {{"{command.name}", '
                           f'CommandBinding(g_DriverFunctions.{command.name})}},\n')
            self.assertIn(binding, self.dispatch_source)
        self.assertEqual(self.dispatch_source.count(' CommandBinding('), len(self.commands))

    def test_templates_emit_balanced_brackets(self):
        for text in self.sources:
            for opening, closing in ('()', '{}', '[]'):
                self.assertEqual(text.count(opening), text.count(closing))

    def test_platform_specific_commands_are_guarded(self):
        guarded = ('#if defined(_WIN32)\n'
                   'cl_mem CL_API_CALL ResolveAndCall_clCreateFromD3D10BufferKHR(')
        self.assertIn(guarded, self.dispatch_header)
        self.assertIn('#if defined(_WIN32)\n'
                      'cl_mem CL_API_CALL RouteToDriver_clCreateFromD3D10BufferKHR(',
                      self.dispatch_source)
        self.assertIn('#if !defined(_WIN32)\n'
                      'CL_INTERCEPTOR_EXPORT cl_mem CL_API_CALL '
                      'clCreateFromVA_APIMediaSurfaceINTEL(', self.trampolines)
        self.assertIn('#if !defined(_WIN32)\n'
                      'cl_mem CL_API_CALL Wrapper_clCreateFromVA_APIMediaSurfaceINTEL(',
                      self.wrappers)
        self.assertIn(
            '#if !defined(_WIN32)\n'
            '      {"clCreateFromVA_APIMediaSurfaceINTEL", '
            'CheckedWrapper<decltype(&::clCreateFromVA_APIMediaSurfaceINTEL)>'
            '(&Wrapper_clCreateFromVA_APIMediaSurfaceINTEL)},\n'
            '#endif\n', self.wrappers)
        for text in self.sources:
            self.assertEqual(text.count('#if '), text.count('#endif'))

    def test_wrappers(self):
        self.assertIn(
            'void CL_API_CALL Wrapper_clSVMFree(cl_context context, void* svm_pointer) '
            'noexcept {\n'
            '  return InvokeRecorderOrDie("clSVMFree", [&] {\n'
            '    LogCommandName("clSVMFree");\n'
            '    const auto realFunction = '
            'g_DispatchTable.clSVMFree.load(std::memory_order_acquire);\n'
            '    if (!CaptureActive()) {\n'
            '      return realFunction(context, svm_pointer);\n'
            '    }\n'
            '    const uint64_t key = CaptureManager::Get().CreateCommandKey();\n'
            '    realFunction(context, svm_pointer);\n'
            '    ReportUnsupportedCommand("clSVMFree", key);\n'
            '  });\n'
            '}\n', self.wrappers)
        self.assertIn(
            '    LogCommandName("clSVMAlloc");\n'
            '    const auto realFunction = '
            'g_DispatchTable.clSVMAlloc.load(std::memory_order_acquire);\n'
            '    if (!CaptureActive()) {\n'
            '      return realFunction(context, size);\n'
            '    }\n'
            '    const uint64_t key = CaptureManager::Get().CreateCommandKey();\n'
            '    const auto result = realFunction(context, size);\n'
            '    ReportUnsupportedCommand("clSVMAlloc", key);\n'
            '    return result;\n'
            '  });\n'
            '}\n', self.wrappers)
        # A command that is enabled for capture is recorded with its arguments.
        self.assertIn(
            '    LogCommandName("clReleaseContext");\n'
            '    const auto realFunction = '
            'g_DispatchTable.clReleaseContext.load(std::memory_order_acquire);\n'
            '    if (!CaptureActive()) {\n'
            '      return realFunction(context);\n'
            '    }\n'
            '    CaptureManager& manager = CaptureManager::Get();\n'
            '    const uint64_t key = manager.CreateCommandKey();\n'
            '    clReleaseContextCommand command(GetCurrentThreadId(), context);\n'
            '    command.m_Key = key;\n'
            '    UpdateReleasedHandle(manager, command.m_context);\n'
            '    for (Layer* layer : manager.GetPreLayers()) {\n'
            '      layer->Pre(command);\n'
            '    }\n'
            '    command.m_Return.Value = realFunction(context);\n'
            '    for (Layer* layer : manager.GetPostLayers()) {\n'
            '      layer->Post(command);\n'
            '    }\n'
            '    if (command.m_Return.Value == CL_SUCCESS) {\n'
            '      ReleaseHandle(command.m_context);\n'
            '    }\n'
            '    return command.m_Return.Value;\n'
            '  });\n'
            '}\n', self.wrappers)
        for name in CUSTOM_WRAPPER_COMMANDS:
            self.assertNotIn(f'Wrapper_{name}(', self.wrappers)

    def test_wrappers_are_found_by_name_and_checked_against_their_declarations(self):
        generated = generated_wrappers(self.commands)
        for command in generated:
            self.assertIn(f'      {{"{command.name}", CheckedWrapper<decltype(&::'
                          f'{command.name})>(&Wrapper_{command.name})}},\n', self.wrappers)
        self.assertEqual(self.wrappers.count('CheckedWrapper<'), len(generated))

    def test_trampolines(self):
        self.assertIn(
            'CL_INTERCEPTOR_EXPORT void CL_API_CALL clSVMFree(cl_context context, '
            'void* svm_pointer) {\n'
            '  static const auto wrapper = reinterpret_cast<decltype(&clSVMFree)>(\n'
            '      gits::opencl::GetRecorderWrapper("clSVMFree"));\n'
            '  return wrapper(context, svm_pointer);\n'
            '}\n', self.trampolines)
        self.assertNotIn('g_DispatchTable', self.trampolines)

    def test_every_trampoline_has_a_wrapper_to_forward_to(self):
        wrapped = ({command.name for command in generated_wrappers(self.commands)}
                   | CUSTOM_WRAPPER_COMMANDS)
        for command in self.commands:
            self.assertIn(f'gits::opencl::GetRecorderWrapper("{command.name}")',
                          self.trampolines)
            self.assertIn(command.name, wrapped)
        self.assertEqual(self.trampolines.count('GetRecorderWrapper("'), len(self.commands))

    def test_export_list(self):
        lines = self.exports.splitlines()
        start = lines.index('EXPORTS')
        self.assertEqual(lines[start - 1], 'LIBRARY OpenCL.dll')
        exported = [line.strip() for line in lines[start + 1:]]
        self.assertEqual(exported, [c.name for c in windows_export_commands(self.commands)])
        self.assertIn('clGetExtensionFunctionAddress', exported)


class CustomRouteFilesTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.registry = build_test_registry(supplementary_xml=SUPPLEMENTARY_WITH_TOKENS_XML)
        cls.selection = select_test_commands(cls.registry)
        cls.commands = cls.selection.intercepted
        cls.routes = route_test_commands(cls.registry, cls.selection, with_tokens=True)
        cls.directory = tempfile.TemporaryDirectory()
        output_dir = Path(cls.directory.name)
        generate_dispatch_files(cls.registry, cls.commands, cls.routes, output_dir)
        generate_recorder_files(cls.commands, capture_test_commands(cls.registry, cls.selection),
                                output_dir, CUSTOM_WRAPPER_COMMANDS, frozenset(), frozenset(), {},
                                system_svm_checks={}, usm_capture_points={},
                                handle_exports={}, host_ptr_capture_points={},
                                application_callbacks=APPLICATION_CALLBACKS,
                                application_callback_ends={},
                                unwrapped_callbacks=TOKEN_UNWRAPPED_CALLBACKS)
        generate_interceptor_files(cls.commands, output_dir)
        cls.dispatch_header = (output_dir / 'common/dispatch/clDispatchAuto.h').read_text()
        cls.dispatch_source = (output_dir / 'common/dispatch/clDispatchAuto.cpp').read_text()
        cls.wrappers = (output_dir / 'recorder/recorderWrappersAuto.cpp').read_text()
        cls.trampolines = (output_dir / 'interceptor/interceptorAuto.cpp').read_text()

    @classmethod
    def tearDownClass(cls):
        cls.directory.cleanup()

    def test_hand_written_routes_are_declared(self):
        self.assertIn(
            'cl_int CustomRoute_clCreateTokenTEST(DriverFunctions& functions, cl_context '
            'context, void (*notify)(cl_barrier_type_test type, void* user_data), '
            'cl_token_test* token);\n'
            'cl_int CustomRoute_clReleaseTokenTEST(DriverFunctions& functions, cl_token_test '
            'token);\n', self.dispatch_header)
        self.assertEqual(self.dispatch_header.count(' CustomRoute_'), 2)

    def test_generated_route_calls_the_hand_written_one(self):
        self.assertIn(
            'cl_int CL_API_CALL RouteToDriver_clReleaseTokenTEST(cl_token_test token) {\n'
            '  return CustomRoute_clReleaseTokenTEST(g_DriverFunctions.clReleaseTokenTEST, '
            'token);\n'
            '}\n', self.dispatch_source)
        self.assertIn(
            '  return CustomRoute_clCreateTokenTEST(g_DriverFunctions.clCreateTokenTEST, '
            'context, notify, token);\n', self.dispatch_source)
        self.assertNotIn('"clReleaseTokenTEST", g_DriverFunctions.clReleaseTokenTEST,',
                         self.dispatch_source)

    def test_everything_else_is_generated_as_for_any_command_routed_by_driver(self):
        for name in ('clCreateTokenTEST', 'clReleaseTokenTEST'):
            self.assertIn(f'  DriverFunctions {name};\n', self.dispatch_source)
            self.assertIn(f'      {{"{name}", CommandBinding(g_DriverFunctions.{name})}},\n',
                          self.dispatch_source)
            self.assertIn(f'    realFunction = &RouteToDriver_{name};\n', self.dispatch_source)
            self.assertIn(f'    LogCommandName("{name}");\n', self.wrappers)
            self.assertIn(f'gits::opencl::GetRecorderWrapper("{name}")', self.trampolines)
        self.assertIn('using clCreateTokenTESTPtr = cl_int (CL_API_CALL*)(cl_context, '
                      'void (*)(cl_barrier_type_test type, void* user_data), cl_token_test*);',
                      self.dispatch_header)

    def test_other_routes_are_not_affected(self):
        self.assertIn('      "clSVMAlloc", g_DriverFunctions.clSVMAlloc, context,\n',
                      self.dispatch_source)

    def test_templates_emit_balanced_brackets(self):
        for text in (self.dispatch_header, self.dispatch_source, self.wrappers,
                     self.trampolines):
            for opening, closing in ('()', '{}', '[]'):
                self.assertEqual(text.count(opening), text.count(closing))

    def test_summary_counts_the_hand_written_routes(self):
        self.assertIn('Routing: 14 commands routed by the driver of an object (1 through a '
                      'hand-written rule, 2 by a hand-written function), 3 of the OpenCL '
                      'library as a whole.',
                      summary_lines(self.registry, self.selection, self.routes, [], {},
                                    CUSTOM_WRAPPER_COMMANDS))


class LayerFilesTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.registry = build_test_registry(supplementary_xml=SUPPLEMENTARY_XML,
                                           registry_xml=REGISTRY_WITH_LAYER_XML)
        cls.selection = select_test_commands(cls.registry, with_layer=True)
        cls.commands = cls.selection.intercepted
        cls.routes = route_test_commands(cls.registry, cls.selection)
        cls.entry_points = layer_entry_points(cls.selection, LAYER_EXTENSION,
                                              LAYER_ENTRY_POINTS)
        cls.directory = tempfile.TemporaryDirectory()
        output_dir = Path(cls.directory.name)
        generate_dispatch_files(cls.registry, cls.commands, cls.routes, output_dir)
        generate_recorder_files(cls.commands, capture_test_commands(cls.registry, cls.selection),
                                output_dir, CUSTOM_WRAPPER_COMMANDS, frozenset(), frozenset(), {},
                                system_svm_checks={}, usm_capture_points={},
                                handle_exports={}, host_ptr_capture_points={},
                                application_callbacks=APPLICATION_CALLBACKS,
                                application_callback_ends={}, unwrapped_callbacks={})
        generate_interceptor_files(cls.commands, output_dir)
        generate_cl_layer_files(cls.commands, cls.entry_points, output_dir)
        cls.members = (output_dir / 'layer/layerDispatchAuto.h').read_text()
        cls.exports = (output_dir / 'layer/layerAuto.def').read_text()
        cls.other_files = [(output_dir / name).read_text() for name in (
            'common/dispatch/clDispatchAuto.h', 'common/dispatch/clDispatchAuto.cpp',
            'recorder/recorderWrappersAuto.cpp', 'interceptor/interceptorAuto.cpp',
            'interceptor/interceptorAuto.def')]

    @classmethod
    def tearDownClass(cls):
        cls.directory.cleanup()

    def test_entry_points_are_the_commands_of_the_layer_extension(self):
        self.assertEqual([c.name for c in self.entry_points],
                         ['clGetLayerInfoTEST', 'clInitLayerTEST'])
        self.assertFalse({c.name for c in self.entry_points}
                         & {c.name for c in self.commands})

    def test_files_are_marked_generated(self):
        self.assertIn('// FILE AUTO-GENERATED BY THE GITS CODE GENERATOR.', self.members)
        self.assertIn('; FILE AUTO-GENERATED BY THE GITS CODE GENERATOR.', self.exports)

    def test_export_list_names_the_entry_points_only(self):
        lines = self.exports.splitlines()
        start = lines.index('EXPORTS')
        self.assertEqual([line.strip() for line in lines[start + 1:]],
                         ['clGetLayerInfoTEST', 'clInitLayerTEST'])
        # The library is not named: its name is that of the layer, given by the build.
        self.assertFalse(any(line.startswith('LIBRARY') for line in lines))

    def test_entry_points_are_exported_by_the_layer_only(self):
        for text in (self.members, *self.other_files):
            for name in LAYER_ENTRY_POINTS:
                self.assertNotIn(name, text)

    def test_every_intercepted_command_is_looked_for_in_the_dispatch_table(self):
        for command in self.commands:
            name = command.name
            self.assertIn(
                f'  if constexpr (requires(Table table) {{ table.{name}; }}) {{\n'
                f'    static_assert(std::is_same_v<decltype(std::declval<Table>().{name}),\n'
                f'                                 decltype(&::{name})>,\n'
                f'                  "cl_icd_dispatch::{name} does not have the type of the '
                f'command");\n'
                f'    found.Members[found.Count++] = {{"{name}", offsetof(Table, {name}) / '
                f'sizeof(void*)}};\n'
                f'  }}\n', self.members)
        self.assertEqual(self.members.count('  if constexpr (requires(Table table) {'),
                         len(self.commands))

    def test_found_members_have_room_for_every_intercepted_command(self):
        self.assertIn(f'  std::array<IcdDispatchMember, {len(self.commands)}> Members{{}};\n',
                      self.members)

    def test_platform_specific_commands_are_guarded(self):
        self.assertIn('#if defined(_WIN32)\n'
                      '  if constexpr (requires(Table table) { '
                      'table.clCreateFromD3D10BufferKHR; }) {\n', self.members)
        self.assertIn('#if !defined(_WIN32)\n'
                      '  if constexpr (requires(Table table) { '
                      'table.clCreateFromVA_APIMediaSurfaceINTEL; }) {\n', self.members)
        self.assertEqual(self.members.count('#if '), self.members.count('#endif'))

    def test_template_emits_balanced_brackets(self):
        for opening, closing in ('()', '{}', '[]'):
            self.assertEqual(self.members.count(opening), self.members.count(closing))

    def test_entry_point_the_layer_does_not_implement_is_rejected(self):
        with self.assertRaisesRegex(LayerEntryPointError,
                                    'does not implement: clGetLayerInfoTEST$'):
            layer_entry_points(self.selection, LAYER_EXTENSION,
                               frozenset({'clInitLayerTEST'}))

    def test_entry_point_the_registry_lacks_is_rejected(self):
        with self.assertRaisesRegex(LayerEntryPointError,
                                    'cl_test_layer does not define: clDeinitLayerTEST$'):
            layer_entry_points(self.selection, LAYER_EXTENSION,
                               LAYER_ENTRY_POINTS | {'clDeinitLayerTEST'})

    def test_entry_points_that_are_intercepted_are_rejected(self):
        selection = select_commands(self.registry, {})
        with self.assertRaisesRegex(LayerEntryPointError, 'cannot be intercepted'):
            layer_entry_points(selection, LAYER_EXTENSION, LAYER_ENTRY_POINTS)

    def test_summary_reports_the_layer(self):
        lines = summary_lines(self.registry, self.selection, self.routes, self.entry_points,
                              {}, CUSTOM_WRAPPER_COMMANDS)
        self.assertIn('Excluded: 3 commands of 18.', lines)
        self.assertIn('Interceptor: 15 trampolines, 14 exported on Windows.', lines)
        self.assertIn('Layer: 2 entry points exported, written by hand; 15 commands matched '
                      'against the members of cl_icd_dispatch when the layer is compiled.',
                      lines)

    def test_summary_rejects_entry_points_that_are_not_excluded(self):
        with self.assertRaisesRegex(ValueError, 'not among the excluded commands'):
            summary_lines(self.registry, self.selection, self.routes, self.commands[:1], {},
                          CUSTOM_WRAPPER_COMMANDS)


class SummaryTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.registry = build_test_registry(supplementary_xml=SUPPLEMENTARY_XML)
        cls.selection = select_test_commands(cls.registry)
        cls.routes = route_test_commands(cls.registry, cls.selection)
        cls.capture = capture_test_commands(cls.registry, cls.selection)
        cls.lines = summary_lines(cls.registry, cls.selection, cls.routes, [], cls.capture,
                                  CUSTOM_WRAPPER_COMMANDS)

    def test_registries_are_counted_apart(self):
        self.assertEqual(self.lines[0],
                         'OpenCL registry: 14 commands (9 core, 5 from 4 of 5 extensions), '
                         '21 types, 7 enumerants.')
        self.assertEqual(self.lines[1], 'Supplementary registries: 2 commands in 1 file.')
        self.assertEqual(self.lines[2],
                         f'  {SUPPLEMENTARY_NAME}: 2 commands, 5 types, 2 enumerants.')

    def test_excluded_commands_are_reported_with_the_reason(self):
        self.assertEqual(self.lines[3], 'Excluded: 1 command of 16.')
        self.assertEqual(self.lines[4], '  cl_khr_egl_image: 1 command '
                                        '(clCreateFromEGLImageKHR). Left out for the test.')

    def test_numbers_add_up_to_the_registries(self):
        self.assertEqual(self.lines[5],
                         'Recorder: 15 commands intercepted (13 generated wrappers, '
                         '2 hand-written).')
        self.assertIn('Interceptor: 15 trampolines, 14 exported on Windows.', self.lines)
        self.assertIn('Layer: 0 entry points exported, written by hand; 15 commands matched '
                      'against the members of cl_icd_dispatch when the layer is compiled.',
                      self.lines)
        self.assertIn('Routing: 12 commands routed by the driver of an object (1 through a '
                      'hand-written rule, 0 by a hand-written function), 3 of the OpenCL '
                      'library as a whole.', self.lines)

    def test_commands_that_are_not_captured_are_counted_by_what_they_lack(self):
        self.assertEqual(self.lines[-4:], [
            'Capture: 2 of 15 commands enabled (see command_support.py).',
            '  Not enabled: 6 commands of extensions that are not supported.',
            '  Not enabled: 6 commands with a pointer parameter that has no metadata.',
            '  Not enabled: 1 command with a return value that is not captured.',
        ])

    def test_commands_that_do_not_add_up_are_rejected(self):
        selection = replace(self.selection, intercepted=self.selection.intercepted[1:])
        with self.assertRaisesRegex(ValueError, 'do not add up'):
            summary_lines(self.registry, selection, self.routes, [], self.capture,
                          CUSTOM_WRAPPER_COMMANDS)


if __name__ == '__main__':
    unittest.main()

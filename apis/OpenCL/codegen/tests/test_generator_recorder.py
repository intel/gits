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

from registry_fixture import APPLICATION_CALLBACKS, CUSTOM_WRAPPER_COMMANDS, capture_test_commands
from test_generator_layer_interface import (
    IN,
    INFO_QUERIES,
    POINTER_PARAMS,
    ROLES,
    LayerInterfaceTestCase,
    pointer,
)

from generator_helpers import blocking_param
from generator_recorder import callback_statements, generate_recorder_files, wrapper_capture
from handle_metadata import HandleRole
from info_query_metadata import InfoValue, InfoValueKind
from intermediates import Parameter
from pointer_metadata import LengthSourceKind


class WrapperCaptureTest(LayerInterfaceTestCase):
    def wrapper(self, name: str):
        return wrapper_capture(self.registry.command(name), self.capture[name])

    def test_constructor_gets_the_thread_and_what_the_command_reads(self):
        self.assertEqual(self.wrapper('clUnloadCompiler').constructor_arguments,
                         'GetCurrentThreadId()')
        self.assertEqual(self.wrapper('clGetContextInfo').constructor_arguments,
                         'GetCurrentThreadId(), context, param_name, param_value_size')

    def test_objects_the_command_takes_get_their_keys_before_the_call(self):
        self.assertEqual(self.wrapper('clEnqueueWriteBuffer').before_call, (
            'UpdateHandle(manager, command.m_command_queue);',
            'UpdateHandle(manager, command.m_buffer);',
            'UpdateHandle(manager, command.m_event_wait_list);'))

    def test_memory_of_the_host_is_checked_before_the_command_copies_it(self):
        # Under the condition under which the command class copies it.
        self.assertEqual(self.wrapper('clEnqueueWriteBuffer').host_memory_checks, (
            'CheckHostMemory("clEnqueueWriteBuffer", "ptr", command_queue, '
            '(buffer != nullptr) ? ptr : nullptr)',))
        self.assertEqual(self.wrapper('clGetContextInfo').host_memory_checks, ())

    def svm_or_host_write(self, bytes_read: str | None):
        metadata = pointer(IN, LengthSourceKind.CUSTOM, argument='SvmOrHostPointerArgument',
                           bytes_read=bytes_read)
        capture = capture_test_commands(
            self.registry, self.selection,
            pointer_params={**POINTER_PARAMS, ('clEnqueueWriteBuffer', 'ptr'): metadata},
            roles=ROLES, info_queries=INFO_QUERIES)
        return self.registry.command('clEnqueueWriteBuffer'), capture['clEnqueueWriteBuffer']

    def test_memory_that_may_be_an_allocation_is_located_before_the_call(self):
        wrapper = wrapper_capture(*self.svm_or_host_write('size'))
        self.assertIn('LocateAddress(command.m_ptr, ptr, size);', wrapper.before_call)
        self.assertEqual(wrapper.host_memory_checks, (
            'CheckHostMemory("clEnqueueWriteBuffer", "ptr", command_queue, ptr)',))
        wrapper = wrapper_capture(*self.svm_or_host_write('0'))
        self.assertIn('LocateAddress(command.m_ptr, ptr, 0);', wrapper.before_call)
        self.assertEqual(wrapper.host_memory_checks, ())
        # Bytes counted from other arguments, which may be invalid, only for an address, and
        # without throwing; a call the driver took although they could not be counted is
        # refused right after it.
        wrapper = wrapper_capture(*self.svm_or_host_write('Bytes(size, 2)'))
        located = wrapper.before_call.index('const HostBytes ptr_bytes = ptr != nullptr ? '
                                            'CountHostBytes([&] { return Bytes(size, 2); }) : '
                                            'HostBytes{};')
        self.assertEqual(wrapper.before_call[located + 1],
                         'LocateAddress(command.m_ptr, ptr, ptr_bytes.Count);')
        self.assertEqual(wrapper.after_call[0], 'RefuseUncountedHostBytes("clEnqueueWriteBuffer", '
                         '"ptr", ptr_bytes, command.m_Return.Value == CL_SUCCESS);')
        with self.assertRaisesRegex(ValueError, 'clEnqueueWriteBuffer: .* \\(bytes_read\\)'):
            wrapper_capture(*self.svm_or_host_write(None))

    def test_command_that_reads_memory_of_the_host_needs_an_object_with_a_context(self):
        command = self.registry.command('clEnqueueWriteBuffer')
        params = [replace(param, base_type='cl_mem', type='cl_mem')
                  if param.name == 'command_queue' else param for param in command.params]
        with self.assertRaisesRegex(ValueError, 'clEnqueueWriteBuffer reads memory of the host'):
            wrapper_capture(replace(command, params=params), self.capture['clEnqueueWriteBuffer'])

    def test_error_code_and_created_object_are_captured_whether_the_command_succeeded(self):
        wrapper = self.wrapper('clCreateContext')
        self.assertEqual(wrapper.after_call, (
            'command.m_errcode_ret.Capture(errcode_ret, 1);',
            'UpdateOutputHandle(manager, command.m_Return);'))
        self.assertEqual(wrapper.after_success, ())
        self.assertEqual(wrapper.after_failure, ())
        self.assertEqual(wrapper.succeeded, 'command.m_Return.Value != nullptr')

    def test_what_a_command_writes_is_captured_if_it_succeeded(self):
        wrapper = self.wrapper('clEnqueueWriteBuffer')
        self.assertEqual(wrapper.after_call, ())
        self.assertEqual(wrapper.after_success, (
            'command.m_event.Capture(event, 1);',
            'UpdateOutputHandle(manager, command.m_event);'))
        self.assertEqual(wrapper.succeeded, 'command.m_Return.Value == CL_SUCCESS')

    def test_only_the_pointer_is_captured_if_the_command_failed(self):
        wrapper = self.wrapper('clEnqueueWriteBuffer')
        self.assertEqual(wrapper.after_failure, ('command.m_event.Capture(event, 0);',))
        self.assertEqual(wrapper.call_arguments,
                         'command_queue, buffer, size, ptr, num_events_in_wait_list, '
                         'event_wait_list, event')

    def test_driver_gets_a_count_pointer_when_the_application_gives_only_an_array(self):
        wrapper = self.wrapper('clGetContextInfo')
        self.assertEqual(wrapper.before_call, (
            'UpdateHandle(manager, command.m_context);',
            'size_t written_param_value_size_ret = 0;',
            'size_t* const real_param_value_size_ret = '
            '(param_value_size_ret == nullptr && param_value != nullptr) '
            '? &written_param_value_size_ret : param_value_size_ret;'))
        self.assertEqual(wrapper.call_arguments,
                         'context, param_name, param_value_size, param_value, '
                         'real_param_value_size_ret')
        self.assertEqual(wrapper.after_success[0],
                         'command.m_param_value.Capture(param_value, WrittenCount('
                         'param_value_size, real_param_value_size_ret));')
        # The application gets what it asked for: the count only through its own pointer.
        self.assertEqual(wrapper.after_success[-1],
                         'command.m_param_value_size_ret.Capture(param_value_size_ret, 1);')

    def test_value_of_a_query_gets_its_content_by_the_name_queried(self):
        self.assertEqual(self.wrapper('clGetContextInfo').after_success[1:-1], (
            'switch (command.m_param_name.Value) {',
            'case CL_NAME_SIZE:',
            '  UpdateInfoQueryHandles<cl_command_queue>(manager, command.m_param_value);',
            '  break;',
            'default:',
            '  break;',
            '}'))

    def test_value_of_a_query_as_wide_as_a_pointer_gets_its_content(self):
        for kind, content in ((InfoValueKind.POINTERS, 'Pointers'),
                              (InfoValueKind.SIZES, 'Sizes'),
                              (InfoValueKind.INTPTRS, 'IntPtrs')):
            capture = replace(self.capture['clGetContextInfo'],
                              info_query={'CL_NAME_SIZE': InfoValue(kind=kind)})
            wrapper = wrapper_capture(self.registry.command('clGetContextInfo'), capture)
            self.assertEqual(wrapper.after_success[3],
                             f'  UpdateInfoQueryElements(command.m_param_value, '
                             f'InfoQueryArgument::Content::{content});')

    def test_reference_is_counted_after_the_layers_had_the_command(self):
        released = self.wrapper('clReleaseContext')
        # A release does not start to map a handle the recorder does not know.
        self.assertEqual(released.before_call,
                         ('UpdateReleasedHandle(manager, command.m_context);',))
        self.assertEqual(released.after_layers, ('ReleaseHandle(command.m_context);',))
        self.assertEqual(released.succeeded, 'command.m_Return.Value == CL_SUCCESS')
        # The fixture has no command that retains.
        capture = self.capture['clReleaseContext']
        retains = replace(capture, arguments=tuple(
            replace(argument, role=HandleRole.RETAIN) for argument in capture.arguments))
        retained = wrapper_capture(self.registry.command('clReleaseContext'), retains)
        self.assertEqual(retained.before_call, ('UpdateHandle(manager, command.m_context);',))
        self.assertEqual(retained.after_layers, ('RetainHandle(command.m_context);',))
        # A command that only looks its objects up does nothing after the layers.
        self.assertEqual(self.wrapper('clEnqueueWriteBuffer').after_layers, ())

    def test_command_that_releases_and_reports_no_failure_is_rejected(self):
        capture = replace(self.capture['clReleaseContext'], return_value=None)
        with self.assertRaisesRegex(ValueError, 'clReleaseContext retains or releases'):
            wrapper_capture(self.registry.command('clReleaseContext'), capture)

    def test_a_blocking_call_records_where_it_returned(self):
        command = self.registry.command('clEnqueueWriteBuffer')
        self.assertIsNone(blocking_param(command))
        self.assertIsNone(self.wrapper('clEnqueueWriteBuffer').blocking_parameter)

        def declared(name: str, type_: str, pointer_depth: int = 0) -> Parameter:
            return Parameter(name=name, declaration=f'{type_} {name}', type=type_,
                             base_type='cl_bool', pointer_depth=pointer_depth)

        for name in ('blocking', 'blocking_write'):
            blocking = replace(command, params=[declared(name, 'cl_bool'), *command.params])
            self.assertEqual(blocking_param(blocking), name)
        for param in (declared('blocking_write', 'cl_bool*', 1),
                      declared('non_blocking', 'cl_bool')):
            self.assertIsNone(blocking_param(replace(command, params=[param])))
        blocking = replace(command, params=[declared('blocking_write', 'cl_bool'),
                                            *command.params])
        capture = self.capture['clEnqueueWriteBuffer']
        recorded = wrapper_capture(blocking, capture)
        self.assertEqual(recorded.blocking_parameter, 'blocking_write')
        self.assertFalse(recorded.key_after_call)
        # A command that waits takes its key when the driver returned whatever the call.
        waiting = wrapper_capture(blocking, capture, True)
        self.assertTrue(waiting.key_after_call)
        self.assertIsNone(waiting.blocking_parameter)
        # clFinish records where any call returned, and keeps its key at the call.
        self.assertFalse(recorded.marks_return)
        finish = wrapper_capture(replace(command, name='clFinish'), capture)
        self.assertTrue(finish.marks_return)
        self.assertFalse(finish.key_after_call)
        self.assertFalse(wrapper_capture(replace(command, name='clFinish'), capture,
                                         True).marks_return)

    def test_query_of_program_binaries_keeps_them_after_it_succeeded(self):
        command = self.registry.command('clGetContextInfo')
        capture = self.capture['clGetContextInfo']
        queried = wrapper_capture(command, capture, binary_query=('Before();', 'Queried();'))
        self.assertEqual(queried.before_call[-1], 'Before();')
        self.assertEqual(queried.after_success[-1], 'Queried();')
        self.assertNotIn('Queried();', wrapper_capture(command, capture).after_success)

    def test_command_that_writes_and_reports_no_failure_is_rejected(self):
        capture = replace(self.capture['clGetContextInfo'], return_value=None)
        with self.assertRaisesRegex(ValueError, 'clGetContextInfo'):
            wrapper_capture(self.registry.command('clGetContextInfo'), capture)


class GeneratedFilesTest(LayerInterfaceTestCase):
    @classmethod
    def setUpClass(cls):
        super().setUpClass()
        cls.directory = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.directory.cleanup)
        cls.commands = cls.selection.intercepted
        cls.custom_wrappers = CUSTOM_WRAPPER_COMMANDS | {'clUnloadCompiler'}
        cls.callbacks = APPLICATION_CALLBACKS
        generate_recorder_files(cls.commands, cls.capture, Path(cls.directory.name),
                                cls.custom_wrappers, frozenset({'clUnloadCompiler'}),
                                frozenset({'clEnqueueWriteBuffer'}), {}, {}, {}, {}, {},
                                cls.callbacks, {}, {})
        cls.files = {path.name: path.read_text()
                     for path in Path(cls.directory.name).rglob('*Auto.*')}
        cls.enabled = [c.name for c in cls.commands if c.enabled]

    def test_files(self):
        self.assertEqual(set(self.files), {'recorderWrappersAuto.cpp', 'encoderLayerAuto.h',
                                           'encoderLayerAuto.cpp'})
        for text in self.files.values():
            self.assertIn('// FILE AUTO-GENERATED BY THE GITS CODE GENERATOR.', text)
            for opening, closing in ('()', '{}', '[]'):
                self.assertEqual(text.count(opening), text.count(closing))

    def test_wrapper_of_an_enabled_command(self):
        self.assertIn("""\
    LogCommandName("clGetContextInfo");
    const auto realFunction = g_DispatchTable.clGetContextInfo.load(std::memory_order_acquire);
    if (!CaptureActive()) {
      return realFunction(context, param_name, param_value_size, param_value, \
param_value_size_ret);
    }
    CaptureManager& manager = CaptureManager::Get();
    const uint64_t key = manager.CreateCommandKey();
    clGetContextInfoCommand command(GetCurrentThreadId(), context, param_name, param_value_size);
    command.m_Key = key;
    UpdateHandle(manager, command.m_context);
    size_t written_param_value_size_ret = 0;
    size_t* const real_param_value_size_ret = (param_value_size_ret == nullptr && \
param_value != nullptr) ? &written_param_value_size_ret : param_value_size_ret;
    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }
    command.m_Return.Value = realFunction(context, param_name, param_value_size, param_value, \
real_param_value_size_ret);
    if (command.m_Return.Value == CL_SUCCESS) {
      command.m_param_value.Capture(param_value, WrittenCount(param_value_size, \
real_param_value_size_ret));
      switch (command.m_param_name.Value) {
      case CL_NAME_SIZE:
        UpdateInfoQueryHandles<cl_command_queue>(manager, command.m_param_value);
        break;
      default:
        break;
      }
      command.m_param_value_size_ret.Capture(param_value_size_ret, 1);
    } else {
      command.m_param_value.Capture(param_value, 0);
      command.m_param_value_size_ret.Capture(param_value_size_ret, 0);
    }
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
    return command.m_Return.Value;
  });
}
""", self.files['recorderWrappersAuto.cpp'])

    def test_wrapper_of_an_enabled_command_that_returns_nothing(self):
        self.assertIn("""\
    clSVMFreeCommand command(GetCurrentThreadId(), context, svm_pointer);
    command.m_Key = key;
    UpdateHandle(manager, command.m_context);
    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }
    realFunction(context, svm_pointer);
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
  });
}
""", self.files['recorderWrappersAuto.cpp'])

    def test_wrapper_of_a_waiting_command_takes_its_key_when_the_driver_returned(self):
        wrappers = self.files['recorderWrappersAuto.cpp']
        start = wrappers.index('Wrapper_clEnqueueWriteBuffer(')
        wrapper = wrappers[start:wrappers.index('\n}\n', start)]
        self.assertNotIn('const uint64_t key', wrapper)
        self.assertIn("""\
    clEnqueueWriteBufferCommand command(GetCurrentThreadId(), command_queue, buffer, size, \
ptr, num_events_in_wait_list, event_wait_list);
    UpdateHandle(manager, command.m_command_queue);
""", wrapper)
        self.assertIn("""\
    command.m_Return.Value = realFunction(command_queue, buffer, size, ptr, \
num_events_in_wait_list, event_wait_list, event);
    command.m_Key = manager.CreateCommandKey();
""", wrapper)

    def test_wrapper_of_a_release_counts_the_reference_if_the_command_succeeded(self):
        self.assertIn("""\
    UpdateReleasedHandle(manager, command.m_context);
    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }
    command.m_Return.Value = realFunction(context);
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
    if (command.m_Return.Value == CL_SUCCESS) {
      ReleaseHandle(command.m_context);
    }
    return command.m_Return.Value;
  });
}
""", self.files['recorderWrappersAuto.cpp'])

    def test_wrapper_of_a_created_object_captures_before_it_asks_for_success(self):
        self.assertIn("""\
    command.m_Return.Value = realFunction(properties, applicationCallback.Callback(), \
applicationCallback.UserData(), errcode_ret);
    applicationCallback.KeptWithContext(command.m_Return.Value);
    command.m_errcode_ret.Capture(errcode_ret, 1);
    UpdateOutputHandle(manager, command.m_Return);
    for (Layer* layer : manager.GetPostLayers()) {
""", self.files['recorderWrappersAuto.cpp'])

    def test_driver_gets_the_recorders_callback_while_callbacks_are_followed(self):
        wrappers = self.files['recorderWrappersAuto.cpp']
        start = wrappers.index('Wrapper_clCreateContext(')
        wrapper = wrappers[start:wrappers.index('\n}\n', start)]
        # Without capture, the driver gets the application's.
        self.assertIn('return realFunction(properties, pfn_notify, user_data, errcode_ret);',
                      wrapper)
        self.assertIn("""\
    ApplicationCallback applicationCallback(pfn_notify, user_data, CallbackCalls::Repeatedly, \
FollowsApplicationCallbacks());
    for (Layer* layer : manager.GetPreLayers()) {
""", wrapper)

    def test_callback_statements_of_a_command_that_is_not_recorded(self):
        command = self.registry.command('clEnqueueSVMFree')
        statements = callback_statements(
            command, 'result', {'clEnqueueSVMFree': ('Once', 'Taken({result} == CL_SUCCESS)')},
            {'clEnqueueSVMFree': ('auto ended = Ending();',
                                  'if ({result} != CL_SUCCESS) { Kept(ended); }')})
        self.assertEqual(statements.before_call, (
            'ApplicationCallback applicationCallback(pfn_free_func, user_data, '
            'CallbackCalls::Once, FollowsApplicationCallbacks());',
            'auto ended = Ending();'))
        self.assertEqual(statements.call_arguments(command),
                         'command_queue, num_svm_pointers, svm_pointers, '
                         'applicationCallback.Callback(), applicationCallback.UserData()')
        self.assertEqual(statements.after_call, (
            'applicationCallback.Taken(result == CL_SUCCESS);',
            'if (result != CL_SUCCESS) { Kept(ended); }'))
        self.assertIsNone(callback_statements(command, 'result', {}, {}))
        for callbacks, error in (
                ({'clEnqueueSVMFree': ('Twice', 'Taken(true)')}, 'Once or Repeatedly'),
                ({'clUnloadCompiler': ('Once', 'Taken(true)')}, 'no callback followed')):
            with self.assertRaisesRegex(ValueError, error):
                callback_statements(self.registry.command(next(iter(callbacks))), 'result',
                                    callbacks, {})

    def test_every_callback_of_the_application_is_kept_or_given_as_it_is(self):
        with tempfile.TemporaryDirectory() as directory:
            for callbacks, unwrapped, ends, error in (
                    ({}, {}, {}, 'once: clCreateContext'),
                    (self.callbacks, {'clCreateContext': 'Reason.'}, {}, 'once: clCreateContext'),
                    ({**self.callbacks, 'clGetExtensionFunctionAddress': ('Once', 'Taken(true)')},
                     {}, {}, 'kept without a generated wrapper of a command that takes one: '
                             'clGetExtensionFunctionAddress'),
                    (self.callbacks, {'clReleaseContext': 'Reason.'}, {},
                     'as they are without a generated wrapper of a command that takes one: '
                     'clReleaseContext'),
                    (self.callbacks, {}, {'clGetExtensionFunctionAddress': ('Ending();', '')},
                     'without a generated wrapper: clGetExtensionFunctionAddress')):
                with self.assertRaisesRegex(ValueError, error):
                    generate_recorder_files(self.commands, self.capture, Path(directory),
                                            self.custom_wrappers, frozenset(), frozenset(), {},
                                            {}, {}, {}, {}, callbacks, ends, unwrapped)
            self.assertEqual(list(Path(directory).rglob('*')), [])

    def test_commands_that_are_not_enabled_are_recorded_as_markers(self):
        wrappers = self.files['recorderWrappersAuto.cpp']
        for command in self.commands:
            if command.name in self.custom_wrappers:
                self.assertNotIn(f'Wrapper_{command.name}(', wrappers)
            elif command.enabled:
                self.assertIn(f'    {command.name}Command command(', wrappers)
                self.assertNotIn(f'ReportUnsupportedCommand("{command.name}"', wrappers)
            else:
                self.assertNotIn(f'{command.name}Command', wrappers)
                self.assertIn(f'    ReportUnsupportedCommand("{command.name}", key);\n', wrappers)

    def test_encoder_layer_records_every_enabled_command(self):
        header, source = self.files['encoderLayerAuto.h'], self.files['encoderLayerAuto.cpp']
        # Also the command whose wrapper is written by hand.
        self.assertIn('clUnloadCompiler', self.enabled)
        for name in self.enabled:
            self.assertIn(f'  void Post({name}Command& command) override;\n', header)
            self.assertIn(f'void EncoderLayer::Post({name}Command& command) {{\n'
                          f'  m_Manager.RecordCommand(command, new {name}CommandSerializer('
                          f'command));\n'
                          f'}}\n', source)
        # And the marker of a command that is not enabled, that of where a blocking call
        # returned, what the host wrote to unified shared memory, and the events of the commands
        # that may write it.
        for marker in ('UnsupportedCommand', 'BlockingCallReturnedCommand',
                       'UsmMemoryUpdateCommand', 'UsmWriterEventCommand'):
            self.assertIn(f'  void Post({marker}& command) override;\n', header)
            self.assertIn(f'void EncoderLayer::Post({marker}& command) {{\n'
                          f'  m_Manager.RecordCommand(command, '
                          f'new {marker}Serializer(command));\n'
                          f'}}\n', source)
        self.assertEqual(header.count('void Post('), len(self.enabled) + 4)
        self.assertEqual(source.count('void EncoderLayer::Post('), len(self.enabled) + 4)

    def test_hand_written_wrapper_that_records_needs_its_command_enabled(self):
        with tempfile.TemporaryDirectory() as directory:
            with self.assertRaisesRegex(ValueError, 'not enabled for capture: clSVMAlloc'):
                generate_recorder_files(self.commands, self.capture, Path(directory),
                                        CUSTOM_WRAPPER_COMMANDS | {'clSVMAlloc'},
                                        frozenset({'clSVMAlloc'}))
            with self.assertRaisesRegex(ValueError, 'not among the commands'):
                generate_recorder_files(self.commands, self.capture, Path(directory),
                                        CUSTOM_WRAPPER_COMMANDS, frozenset({'clUnloadCompiler'}))
            self.assertEqual(list(Path(directory).rglob('*')), [])

    def test_waiting_command_needs_a_generated_wrapper_that_records_it(self):
        with tempfile.TemporaryDirectory() as directory:
            for name in ('clSVMAlloc', 'clUnloadCompiler', 'clDoesNotExist'):
                with self.assertRaisesRegex(ValueError, f'that records them: {name}'):
                    generate_recorder_files(self.commands, self.capture, Path(directory),
                                            self.custom_wrappers, frozenset(),
                                            frozenset({name}))
            self.assertEqual(list(Path(directory).rglob('*')), [])

    def test_query_of_program_binaries_needs_a_generated_wrapper_that_records_it(self):
        with tempfile.TemporaryDirectory() as directory:
            for name in ('clSVMAlloc', 'clUnloadCompiler', 'clDoesNotExist'):
                with self.assertRaisesRegex(ValueError, f'binaries without a generated wrapper '
                                                        f'that records them: {name}'):
                    generate_recorder_files(self.commands, self.capture, Path(directory),
                                            self.custom_wrappers, frozenset(), frozenset(),
                                            {name: 'Queried();'})
            self.assertEqual(list(Path(directory).rglob('*')), [])


if __name__ == '__main__':
    unittest.main()

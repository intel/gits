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
from unittest.mock import patch

from test_generator_layer_interface import LayerInterfaceTestCase

import generator_player
from generator_player import generate_player_files, runner_replay
from intermediates import Parameter

# The commands of the test registry the generated runners cannot pass the arguments of.
CUSTOM_RUNNERS = {'clSVMFree': 'Its pointer is a value only.'}
NOT_REPLAYED = {'clEnqueueSVMFree': 'Its argument class captures another parameter.'}


class RunnerReplayTest(LayerInterfaceTestCase):
    def replay(self, name: str, **kwargs):
        return runner_replay(self.registry.command(name), self.capture[name], **kwargs)

    def test_objects_get_their_handles_before_the_layers(self):
        replay = self.replay('clEnqueueWriteBuffer')
        self.assertEqual(replay.handle_updates, (
            'UpdateHandle(command.m_command_queue);',
            'UpdateHandle(command.m_buffer);',
            'UpdateHandle(command.m_event_wait_list);'))
        self.assertEqual(replay.call_arguments, (
            'command.m_command_queue.Value', 'command.m_buffer.Value', 'command.m_size.Value',
            'InputPointer(command.m_ptr)', 'command.m_num_events_in_wait_list.Value',
            'InputPointer(command.m_event_wait_list)', 'OutputHandles(command.m_event, 1)'))

    def test_objects_the_command_wrote_are_mapped_if_it_succeeded(self):
        replay = self.replay('clEnqueueWriteBuffer')
        self.assertEqual(replay.succeeded, 'command.m_Return.Value == CL_SUCCESS')
        self.assertEqual(replay.after_call, ())
        self.assertEqual(replay.after_success,
                         ('UpdateCreatedHandles("clEnqueueWriteBuffer", command.m_event);',))
        self.assertEqual(replay.after_failure, ('DiscardOutput(command.m_event);',))

    def test_created_object_is_mapped_and_callbacks_do_nothing(self):
        replay = self.replay('clCreateContext')
        self.assertEqual(replay.handle_updates, ())
        self.assertEqual(replay.call_arguments, (
            'InputPointer(command.m_properties)', 'ReplayCallback(command.m_pfn_notify)',
            'ReplayUserData(command.m_user_data)', 'OutputPointer(command.m_errcode_ret, 1)'))
        self.assertEqual(replay.after_call, ('UpdateCreatedHandle(command.m_Return);',))
        self.assertEqual(replay.succeeded, 'command.m_Return.Value != nullptr')
        self.assertEqual(replay.after_failure, ())

    def test_released_object_is_counted_if_the_command_succeeded(self):
        replay = self.replay('clReleaseContext')
        self.assertEqual(replay.handle_updates, ('UpdateHandle(command.m_context);',))
        self.assertEqual(replay.succeeded, 'command.m_Return.Value == CL_SUCCESS')
        self.assertEqual(replay.after_success, ('ReleaseHandle(command.m_context);',))

    def test_callbacks_can_be_left_out(self):
        replay = self.replay('clCreateContext', pass_callbacks=False)
        self.assertEqual(replay.call_arguments[1:3], (
            'nullptr',
            'ReplayUserDataWithoutCallback(command.m_user_data, command.m_pfn_notify)'))

    def test_query_gets_a_count_pointer_when_the_stream_has_only_the_value(self):
        replay = self.replay('clGetContextInfo')
        self.assertEqual(replay.before_call, (
            'uint64_t written_param_value_size_ret = 0;',
            'uint64_t* const real_param_value_size_ret = OutputCount('
            'command.m_param_value_size_ret, written_param_value_size_ret, '
            'command.m_param_value.HasValue);'))
        self.assertEqual(replay.call_arguments[3:], (
            'OutputPointer(command.m_param_value, command.m_param_value_size.Value)',
            'real_param_value_size_ret'))
        self.assertEqual(replay.after_success, (
            'UpdateInfoQueryOutput(command.m_param_value, command.m_param_value_size.Value, '
            'real_param_value_size_ret);',))
        self.assertEqual(replay.after_failure, (
            'DiscardOutput(command.m_param_value);',
            'DiscardOutput(command.m_param_value_size_ret);'))

    def test_a_skippable_command_takes_what_a_marker_takes(self):
        with patch.dict(generator_player.SKIPPABLE_COMMANDS,
                        {'clEnqueueWriteBuffer': '', 'clReleaseContext': ''}):
            self.assertEqual(self.replay('clEnqueueWriteBuffer').skipped_call, (
                'EnqueueSkippedCommand('
                'command.m_command_queue.Value, command.m_num_events_in_wait_list.Value, '
                'InputPointer(command.m_event_wait_list), OutputHandles(command.m_event, 1))'))
            with self.assertRaisesRegex(ValueError, 'clReleaseContext cannot be skipped'):
                self.replay('clReleaseContext')
        self.assertIsNone(self.replay('clEnqueueWriteBuffer').skipped_call)

    def test_arguments_it_cannot_pass_need_a_hand_written_runner(self):
        with self.assertRaisesRegex(ValueError, r'clSVMFree\.svm_pointer: .*pointer whose '
                                                r'value is all the stream holds'):
            self.replay('clSVMFree')
        with self.assertRaisesRegex(ValueError, r'clEnqueueSVMFree\.svm_pointers: .*an '
                                                r'argument that captures other parameters'):
            self.replay('clEnqueueSVMFree')


class GeneratedFilesTest(LayerInterfaceTestCase):
    @classmethod
    def setUpClass(cls):
        super().setUpClass()
        cls.directory = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.directory.cleanup)
        cls.commands = cls.selection.intercepted
        generate_player_files(cls.commands, cls.capture, Path(cls.directory.name),
                              custom_runners=CUSTOM_RUNNERS, not_replayed=NOT_REPLAYED,
                              without_callback={})
        cls.files = {path.relative_to(cls.directory.name).as_posix(): path.read_text()
                     for path in Path(cls.directory.name).rglob('*Auto.*')}
        cls.enabled = [c.name for c in cls.commands if c.enabled]

    def test_files(self):
        self.assertEqual(set(self.files), {'player/commandRunnersAuto.h',
                                           'player/commandRunnersAuto.cpp',
                                           'player/openCLCommandFactoryAuto.cpp'})
        for text in self.files.values():
            self.assertIn('// FILE AUTO-GENERATED BY THE GITS CODE GENERATOR.', text)
            for opening, closing in ('()', '{}', '[]'):
                self.assertEqual(text.count(opening), text.count(closing))

    def test_only_enabled_commands_have_a_runner(self):
        header = self.files['player/commandRunnersAuto.h']
        factory = self.files['player/openCLCommandFactoryAuto.cpp']
        for command in self.commands:
            self.assertEqual(f'class {command.name}Runner ' in header, command.enabled)
            self.assertEqual(f'return new {command.name}Runner();' in factory, command.enabled)
        self.assertTrue(self.enabled)

    def test_runner_decodes_its_command_from_the_bytes_of_the_stream(self):
        self.assertIn("""\
class clReleaseContextRunner : public CommandRunnerBase {
public:
  clReleaseContextRunner() : CommandRunnerBase("clReleaseContext") {}
  void Run() override;

protected:
  void DecodeFrom(const char* data) override {
    Decode(data, command);
  }

  clReleaseContextCommand command;
};
""", self.files['player/commandRunnersAuto.h'])

    def test_runner_calls_the_driver_between_the_layers_when_executing(self):
        self.assertIn("""\
void clEnqueueWriteBufferRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_command_queue);
    UpdateHandle(command.m_buffer);
    UpdateHandle(command.m_event_wait_list);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  if (manager.ExecuteCommands()) {
    command.m_Return.Value = g_DispatchTable.clEnqueueWriteBuffer.load(std::memory_order_acquire)(
        command.m_command_queue.Value,
        command.m_buffer.Value,
        command.m_size.Value,
        InputPointer(command.m_ptr),
        command.m_num_events_in_wait_list.Value,
        InputPointer(command.m_event_wait_list),
        OutputHandles(command.m_event, 1));
    if (command.m_Return.Value == CL_SUCCESS) {
      UpdateCreatedHandles("clEnqueueWriteBuffer", command.m_event);
    } else {
      DiscardOutput(command.m_event);
    }
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
}
""", self.files['player/commandRunnersAuto.cpp'])

    def test_runner_of_a_command_without_arguments(self):
        self.assertIn("""\
  if (manager.ExecuteCommands()) {
    command.m_Return.Value = g_DispatchTable.clUnloadCompiler.load(std::memory_order_acquire)();
  }
""", self.files['player/commandRunnersAuto.cpp'])

    def test_runner_of_a_command_not_replayed_throws_when_executing(self):
        self.assertIn("""\
void clEnqueueSVMFreeRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    ThrowNotReplayed();
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
}
""", self.files['player/commandRunnersAuto.cpp'])

    def test_hand_written_runner_is_declared_and_not_defined(self):
        self.assertIn('class clSVMFreeRunner ', self.files['player/commandRunnersAuto.h'])
        self.assertNotIn('clSVMFreeRunner::Run', self.files['player/commandRunnersAuto.cpp'])

    def test_factory_creates_runners_by_identifier(self):
        factory = self.files['player/openCLCommandFactoryAuto.cpp']
        self.assertIn("""\
  case CommandId::ID_META_UNSUPPORTED_COMMAND:
    return new UnsupportedCommandRunner();
  case CommandId::ID_META_BLOCKING_CALL_RETURNED:
    return new BlockingCallReturnedRunner();
  case CommandId::ID_META_USM_MEMORY_UPDATE:
    return new UsmMemoryUpdateRunner();
  case CommandId::ID_META_USM_WRITER_EVENT:
    return new UsmWriterEventRunner();
  case CommandId::ID_META_BUFFER_CONTENTS:
    return new BufferContentsRunner();
""", factory)
        self.assertIn("""\
  case CommandId::ID_CLRELEASECONTEXT:
    return new clReleaseContextRunner();
""", factory)
        self.assertIn("""\
  default:
    return nullptr;
""", factory)
        self.assertEqual(factory.count('  case CommandId::'), len(self.enabled) + 5)


class CommandListsTest(LayerInterfaceTestCase):
    def generate(self, **kwargs):
        kwargs.setdefault('without_callback', {})
        with tempfile.TemporaryDirectory() as directory:
            generate_player_files(self.selection.intercepted, self.capture, Path(directory),
                                  **kwargs)

    def test_listed_commands_must_be_enabled(self):
        with self.assertRaisesRegex(ValueError, 'hand-written runners are not enabled for '
                                                'capture: clNotACommand'):
            self.generate(custom_runners=CUSTOM_RUNNERS | {'clNotACommand': ''},
                          not_replayed=NOT_REPLAYED)
        with self.assertRaisesRegex(ValueError, 'not replayed are not enabled for capture: '
                                                'clNotACommand'):
            self.generate(custom_runners=CUSTOM_RUNNERS,
                          not_replayed=NOT_REPLAYED | {'clNotACommand': ''})

    def test_a_command_is_either_hand_written_or_not_replayed(self):
        with self.assertRaisesRegex(ValueError, 'hand-written runners are not replayed: '
                                                'clSVMFree'):
            self.generate(custom_runners=CUSTOM_RUNNERS, not_replayed=NOT_REPLAYED | CUSTOM_RUNNERS)

    def test_a_skippable_command_has_a_generated_runner(self):
        with patch.dict(generator_player.SKIPPABLE_COMMANDS, {'clSVMFree': ''}):
            with self.assertRaisesRegex(ValueError, 'may be skipped have no generated runner: '
                                                    'clSVMFree'):
                self.generate(custom_runners=CUSTOM_RUNNERS, not_replayed=NOT_REPLAYED)

    def test_commands_given_no_callback_take_one(self):
        lists = {'custom_runners': CUSTOM_RUNNERS, 'not_replayed': NOT_REPLAYED}
        with self.assertRaisesRegex(ValueError, 'given no callback are not enabled for '
                                                'capture: clNotACommand'):
            self.generate(**lists, without_callback={'clNotACommand': ''})
        with self.assertRaisesRegex(ValueError, 'no generated runner that takes one: '
                                                'clReleaseContext'):
            self.generate(**lists, without_callback={'clReleaseContext': ''})
        self.generate(**lists, without_callback={'clCreateContext': ''})

    def test_a_command_that_may_be_called_blocking_has_a_hand_written_runner(self):
        blocking = Parameter(name='blocking_write', declaration='cl_bool blocking_write',
                             type='cl_bool', base_type='cl_bool')
        commands = [replace(command, params=[blocking, *command.params])
                    if command.name == 'clEnqueueWriteBuffer' else command
                    for command in self.selection.intercepted]
        lists = {'not_replayed': NOT_REPLAYED, 'without_callback': {}}
        with tempfile.TemporaryDirectory() as directory:
            with self.assertRaisesRegex(ValueError, 'may be called blocking have no generated '
                                                    'runner: clEnqueueWriteBuffer'):
                generate_player_files(commands, self.capture, Path(directory),
                                      custom_runners=CUSTOM_RUNNERS, **lists)
            generate_player_files(commands, self.capture, Path(directory),
                                  custom_runners=CUSTOM_RUNNERS | {'clEnqueueWriteBuffer': ''},
                                  **lists)


if __name__ == '__main__':
    unittest.main()

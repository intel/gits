# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

import tempfile
import unittest
from pathlib import Path

from registry_fixture import (
    REGISTRY_WITH_CAPTURE_XML,
    build_test_registry,
    capture_test_commands,
    select_test_commands,
)

from generator_layer_interface import (
    command_members,
    constructor_params,
    error_code,
    generate_handle_type_index,
    generate_layer_interface_files,
    handle_types,
)
from handle_metadata import RETURN, HandleRole
from info_query_metadata import InfoValue, InfoValueKind
from pointer_metadata import LengthSourceKind, PointerDirection, PointerMetadata

IN, OUT = PointerDirection.IN, PointerDirection.OUT


def pointer(direction: PointerDirection, kind: LengthSourceKind, **kwargs) -> PointerMetadata:
    return PointerMetadata(direction=direction, kind=kind, **kwargs)


POINTER_PARAMS = {
    ('clCreateContext', 'properties'): pointer(IN, LengthSourceKind.ZERO_TERMINATED_LIST),
    ('clEnqueueWriteBuffer', 'ptr'): pointer(IN, LengthSourceKind.SIBLING_PARAM,
                                             length_param='size',
                                             condition='buffer != nullptr'),
    ('clEnqueueSVMFree', 'svm_pointers'): pointer(
        IN, LengthSourceKind.CUSTOM, argument='PointerArrayArgument',
        captured_with=('num_svm_pointers',), consumes=('num_svm_pointers',)),
    ('clGetExtensionFunctionAddress', 'func_name'): pointer(IN,
                                                            LengthSourceKind.NULL_TERMINATED),
    ('clSVMFree', 'svm_pointer'): pointer(OUT, LengthSourceKind.OPAQUE),
}
ROLES = {('clCreateContext', RETURN): HandleRole.CREATE}
INFO_QUERIES = {'clGetContextInfo': {
    'CL_NAME_SIZE': InfoValue(kind=InfoValueKind.HANDLES, handle_type='cl_command_queue')}}


class LayerInterfaceTestCase(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.registry = build_test_registry(registry_xml=REGISTRY_WITH_CAPTURE_XML)
        cls.selection = select_test_commands(cls.registry)
        cls.capture = capture_test_commands(cls.registry, cls.selection,
                                            pointer_params=POINTER_PARAMS, roles=ROLES,
                                            info_queries=INFO_QUERIES)

    def members(self, name: str) -> list[tuple[str, str, str | None]]:
        members = command_members(self.registry.command(name), self.capture[name])
        return [(member.name, member.type, member.initializer) for member in members]

    def constructor(self, name: str) -> list[str]:
        params = constructor_params(self.registry.command(name), self.capture[name])
        return [param.name for param in params]


class CommandMembersTest(LayerInterfaceTestCase):
    def test_values_handles_and_the_return_value(self):
        self.assertEqual(self.members('clReleaseContext'),
                         [('m_context', 'HandleArgument<cl_context>', 'context'),
                          ('m_Return', 'Argument<cl_int>', None)])
        self.assertEqual(self.members('clUnloadCompiler'),
                         [('m_Return', 'Argument<cl_int>', None)])

    def test_created_object_and_pointers_that_are_not_read_through(self):
        self.assertEqual(self.members('clCreateContext'), [
            ('m_properties', 'ArrayArgument<cl_uint>', 'properties, ZeroTerminatedList'),
            ('m_pfn_notify', 'PointerArgument', 'reinterpret_cast<uintptr_t>(pfn_notify)'),
            ('m_user_data', 'PointerArgument', 'reinterpret_cast<uintptr_t>(user_data)'),
            ('m_errcode_ret', 'ArrayArgument<cl_int>', None),
            ('m_Return', 'HandleArgument<cl_context>', None)])

    def test_buffer_wait_list_and_event(self):
        self.assertEqual(self.members('clEnqueueWriteBuffer')[2:], [
            ('m_size', 'Argument<uint64_t>', 'size'),
            ('m_ptr', 'ArrayArgument<uint8_t>',
             '(buffer != nullptr) ? static_cast<const uint8_t*>(ptr) : nullptr, size'),
            ('m_num_events_in_wait_list', 'Argument<cl_uint>', 'num_events_in_wait_list'),
            ('m_event_wait_list', 'HandleArrayArgument<cl_event>',
             'event_wait_list, num_events_in_wait_list'),
            ('m_event', 'HandleArrayArgument<cl_event>', None),
            ('m_Return', 'Argument<cl_int>', None)])

    def test_custom_argument_and_string(self):
        self.assertEqual(self.members('clEnqueueSVMFree')[1],
                         ('m_svm_pointers', 'PointerArrayArgument',
                          'svm_pointers, num_svm_pointers'))
        self.assertNotIn('m_num_svm_pointers',
                         [name for name, _, _ in self.members('clEnqueueSVMFree')])

    def test_information_query(self):
        self.assertEqual(self.members('clGetContextInfo')[3:5],
                         [('m_param_value', 'InfoQueryArgument', None),
                          ('m_param_value_size_ret', 'ArrayArgument<uint64_t>', None)])

    def test_memory_the_command_fills_later_is_held_by_its_address(self):
        self.assertEqual(self.members('clSVMFree')[1],
                         ('m_svm_pointer', 'PointerArgument',
                          'reinterpret_cast<uintptr_t>(svm_pointer)'))


class ConstructorParamsTest(LayerInterfaceTestCase):
    def test_constructor_takes_what_the_command_reads(self):
        self.assertEqual(self.constructor('clReleaseContext'), ['context'])
        self.assertEqual(self.constructor('clUnloadCompiler'), [])
        self.assertEqual(self.constructor('clCreateContext'),
                         ['properties', 'pfn_notify', 'user_data'])
        self.assertEqual(self.constructor('clGetContextInfo'),
                         ['context', 'param_name', 'param_value_size'])
        self.assertEqual(self.constructor('clSVMFree'), ['context', 'svm_pointer'])

    def test_constructor_takes_the_parameters_a_copy_depends_on(self):
        self.assertEqual(self.constructor('clEnqueueWriteBuffer'),
                         ['command_queue', 'buffer', 'size', 'ptr', 'num_events_in_wait_list',
                          'event_wait_list'])
        self.assertEqual(self.constructor('clEnqueueSVMFree'),
                         ['command_queue', 'num_svm_pointers', 'svm_pointers', 'pfn_free_func',
                          'user_data'])


class ErrorCodeTest(LayerInterfaceTestCase):
    def error_code(self, name: str) -> str | None:
        return error_code(self.registry.command(name), self.capture[name])

    def test_error_code_is_the_return_value_or_what_the_command_wrote(self):
        self.assertEqual(self.error_code('clReleaseContext'), 'm_Return.Value')
        self.assertEqual(self.error_code('clCreateContext'),
                         'm_errcode_ret.HasValue && !m_errcode_ret.Data.empty() '
                         '? std::optional<cl_int>(m_errcode_ret.Data[0]) : std::nullopt')

    def test_command_that_reports_no_error_has_no_error_code(self):
        self.assertIsNone(self.error_code('clGetExtensionFunctionAddress'))


class GeneratedFilesTest(LayerInterfaceTestCase):
    @classmethod
    def setUpClass(cls):
        super().setUpClass()
        cls.directory = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.directory.cleanup)
        enabled = [c for c in cls.selection.intercepted if c.enabled]
        command_ids = {f'ID_{c.name.upper()}': 0x100500 + i for i, c in enumerate(enabled)}
        output = Path(cls.directory.name)
        generate_layer_interface_files(cls.selection.intercepted, cls.capture, command_ids, {},
                                       output, output / 'commandCodersTestAuto.cpp')
        cls.enabled = [c.name for c in enabled]
        cls.files = {path.name: path.read_text()
                     for path in Path(cls.directory.name).rglob('*Auto.*')}

    def test_files(self):
        self.assertEqual(set(self.files), {
            'commandIdsAuto.h', 'commandIndexAuto.h', 'commandsAuto.h', 'commandCodersAuto.h',
            'commandCodersAuto.cpp', 'commandSerializersAuto.h',
            'commandSerializersAuto.cpp', 'layerAuto.h', 'commandCodersTestAuto.cpp'})

    def test_coder_tests_are_optional(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)
            generate_layer_interface_files([], {}, {}, {}, output)
            self.assertFalse(list(output.rglob('commandCodersTestAuto.cpp')))

    def test_only_enabled_commands_have_a_class(self):
        self.assertIn('clEnqueueWriteBuffer', self.enabled)
        self.assertNotIn('clCreateImage', self.enabled)
        for name, text in self.files.items():
            if name in ('commandIdsAuto.h', 'commandIndexAuto.h'):
                continue
            for command in self.enabled:
                self.assertIn(f'{command}Command', text, name)
            self.assertNotIn('clCreateImage', text, name)
            self.assertNotIn('clGetDeviceIDsFromD3D10KHR', text, name)

    def test_command_class(self):
        self.assertIn("""class clCreateContextCommand : public Command {
public:
  clCreateContextCommand() : Command(CommandId::ID_CLCREATECONTEXT) {}
  clCreateContextCommand(uint32_t threadId, const cl_uint* properties, \
void (CL_CALLBACK* pfn_notify)(const char* errinfo, const void* private_info, size_t cb, \
void* user_data), void* user_data)
      : Command(CommandId::ID_CLCREATECONTEXT, threadId),
        m_properties(properties, ZeroTerminatedList),
        m_pfn_notify(reinterpret_cast<uintptr_t>(pfn_notify)),
        m_user_data(reinterpret_cast<uintptr_t>(user_data)) {}

  const char* GetName() const override {
    return "clCreateContext";
  }

  std::optional<cl_int> GetErrorCode() const override {
    return m_errcode_ret.HasValue && !m_errcode_ret.Data.empty() \
? std::optional<cl_int>(m_errcode_ret.Data[0]) : std::nullopt;
  }

  ArrayArgument<cl_uint> m_properties;
  PointerArgument m_pfn_notify;
  PointerArgument m_user_data;
  ArrayArgument<cl_int> m_errcode_ret;
  HandleArgument<cl_context> m_Return;
};
""", self.files['commandsAuto.h'])

    def test_constructor_of_a_command_without_parameters_is_explicit(self):
        self.assertIn('  explicit clUnloadCompilerCommand(uint32_t threadId)\n'
                      '      : Command(CommandId::ID_CLUNLOADCOMPILER, threadId) {}\n',
                      self.files['commandsAuto.h'])

    def test_coders_take_the_members_in_one_order(self):
        text = self.files['commandCodersAuto.cpp']
        self.assertIn("""uint64_t GetSize(const clReleaseContextCommand& command) {
  return GetSize(command.m_Key) + GetSize(command.m_ThreadId) +
         GetSize(command.m_context) +
         GetSize(command.m_Return);
}

void Encode(const clReleaseContextCommand& command, char* dest) {
  uint64_t offset = 0;
  Encode(dest, offset, command.m_Key);
  Encode(dest, offset, command.m_ThreadId);
  Encode(dest, offset, command.m_context);
  Encode(dest, offset, command.m_Return);
}

void Decode(const char* src, clReleaseContextCommand& command) {
  uint64_t offset = 0;
  Decode(src, offset, command.m_Key);
  Decode(src, offset, command.m_ThreadId);
  Decode(src, offset, command.m_context);
  Decode(src, offset, command.m_Return);
}
""", text)
        for command in self.enabled:
            self.assertIn(f'void Decode(const char* src, {command}Command& command);',
                          self.files['commandCodersAuto.h'])

    def test_serializer_has_the_identifier_of_its_command(self):
        self.assertIn("""\
class clUnloadCompilerCommandSerializer : public stream::CommandSerializer {
public:
  explicit clUnloadCompilerCommandSerializer(const clUnloadCompilerCommand& command);

  unsigned Id() const override {
    return static_cast<unsigned>(CommandId::ID_CLUNLOADCOMPILER);
  }
};
""", self.files['commandSerializersAuto.h'])

    def test_layer_has_a_pair_of_hooks_for_each_command(self):
        text = self.files['layerAuto.h']
        for command in self.enabled:
            self.assertIn(f'  virtual void Pre({command}Command& command) {{', text)
            self.assertIn(f'  virtual void Post({command}Command& command) {{', text)
        # And for the marker of a command that is not enabled, that of where a blocking call
        # returned, what the host wrote to unified shared memory, and the events of the commands
        # that may write it.
        for marker in ('UnsupportedCommand', 'BlockingCallReturnedCommand',
                       'UsmMemoryUpdateCommand', 'UsmWriterEventCommand',
                       'BufferContentsCommand'):
            self.assertIn(f'  virtual void Pre({marker}& command) {{', text)
            self.assertIn(f'  virtual void Post({marker}& command) {{', text)

    def test_enabled_commands_are_indexed_in_the_order_of_their_names(self):
        text = self.files['commandIndexAuto.h']
        names = sorted(self.enabled)
        self.assertIn(f'inline constexpr std::size_t COMMAND_INDEX_COUNT = {len(names)};', text)
        for index, command in enumerate(names):
            self.assertIn(f'  case CommandId::ID_{command.upper()}:\n    return {index};\n',
                          text)
        self.assertIn('  default:\n    return COMMAND_INDEX_COUNT;\n', text)
        self.assertIn('COMMAND_NAMES = {\n' + ''.join(f'    "{name}",\n' for name in names)
                      + '};\n', text)
        self.assertNotIn('clCreateImage', text)

    def test_round_trip_test_covers_every_member_of_every_command(self):
        text = self.files['commandCodersTestAuto.cpp']
        self.assertEqual(text.count('  ++count;\n'), len(self.enabled))
        for command in self.enabled:
            members = command_members(self.registry.command(command), self.capture[command])
            for member in members:
                self.assertIn(f'  test.Check("{command}", "{member.name}", '
                              f'Equal(command.{member.name}, decoded.{member.name}));', text)


class HandleTypeIndexTest(LayerInterfaceTestCase):
    def test_handle_types_are_those_of_the_registry_in_its_order(self):
        self.assertEqual(handle_types(self.registry),
                         ['cl_context', 'cl_mem', 'cl_command_queue', 'cl_event'])

    def test_another_name_of_a_handle_type_is_not_a_type_of_its_own(self):
        registry = build_test_registry(registry_xml=REGISTRY_WITH_CAPTURE_XML.replace(
            '        <type category="define">typedef struct _cl_icd_dispatch',
            '        <type category="define">typedef <type>cl_mem</type> <name>cl_pipe</name>;'
            '</type>\n        <type category="define">typedef struct _cl_icd_dispatch'))
        self.assertEqual(handle_types(registry), handle_types(self.registry))

    def test_header_numbers_every_handle_type_once(self):
        with tempfile.TemporaryDirectory() as directory:
            generate_handle_type_index(self.registry, Path(directory))
            text = (Path(directory) / 'common' / 'layer_interface'
                    / 'handleTypeIndexAuto.h').read_text()
        self.assertIn('// FILE AUTO-GENERATED BY THE GITS CODE GENERATOR.', text)
        self.assertIn('inline constexpr std::size_t HANDLE_TYPE_COUNT = 4;', text)
        for index, name in enumerate(handle_types(self.registry)):
            self.assertIn(f'template <>\nconstexpr std::size_t HandleTypeIndex<{name}>() {{\n'
                          f'  return {index};\n}}\n', text)
        self.assertEqual(text.count('template <>'), 4)


if __name__ == '__main__':
    unittest.main()

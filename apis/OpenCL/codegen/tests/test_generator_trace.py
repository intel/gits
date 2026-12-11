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

from test_generator_layer_interface import LayerInterfaceTestCase

from generator_layer_interface import command_members
from generator_trace import (ERROR_CODES, EnumNames, cpp_number, enum_names, enum_number,
                             generate_trace_files, member_names, print_statement)
from intermediates import EnumValue


class PrintStatementsTest(LayerInterfaceTestCase):
    def statements(self, name: str) -> list[str]:
        command = self.registry.command(name)
        names = enum_names(self.registry)
        return [print_statement(member, member_names(member, command, names))
                for member in command_members(command, self.capture[name])]

    def test_arguments_in_the_order_of_the_members_then_the_return_value(self):
        self.assertEqual(self.statements('clReleaseContext'),
                         ['printer.Add(command.m_context);',
                          'printer.ResultEnum(command.m_Return, ERROR_CODE_NAMES);'])

    def test_value_of_a_pointer_is_told_from_a_number(self):
        self.assertEqual(self.statements('clCreateContext'),
                         ['printer.Add(command.m_properties);',
                          'printer.AddPointer(command.m_pfn_notify);',
                          'printer.AddPointer(command.m_user_data);',
                          'printer.AddEnum(command.m_errcode_ret, ERROR_CODE_NAMES);',
                          'printer.Result(command.m_Return);'])

    def test_command_without_arguments(self):
        self.assertEqual(self.statements('clUnloadCompiler'),
                         ['printer.ResultEnum(command.m_Return, ERROR_CODE_NAMES);'])

    def test_flags_and_enumerants_are_printed_by_their_names(self):
        member = command_members(self.registry.command('clReleaseContext'),
                                 self.capture['clReleaseContext'])[0]
        flags = EnumNames(constant='CL_MEM_FLAGS_NAMES', bitmask=True, values=((1, 'A'),))
        self.assertEqual(print_statement(member, flags),
                         'printer.AddFlags(command.m_context, CL_MEM_FLAGS_NAMES);')
        enumerants = EnumNames(constant='CL_BOOL_NAMES', bitmask=False, values=((0, 'B'),))
        self.assertEqual(print_statement(member, enumerants),
                         'printer.AddEnum(command.m_context, CL_BOOL_NAMES);')


class EnumNamesTest(LayerInterfaceTestCase):
    def test_error_codes_and_types_the_registry_names_values_of(self):
        names = enum_names(self.registry)
        self.assertEqual(names[ERROR_CODES], EnumNames(
            constant='ERROR_CODE_NAMES', bitmask=False,
            values=((0, 'CL_SUCCESS'), (-34, 'CL_INVALID_CONTEXT'),
                    (-36, 'CL_INVALID_COMMAND_QUEUE'), (-59, 'CL_INVALID_OPERATION'))))
        self.assertEqual(names['cl_mem_flags'], EnumNames(
            constant='CL_MEM_FLAGS_NAMES', bitmask=True,
            values=((1, 'CL_MEM_READ_WRITE'), (8, 'CL_MEM_USE_HOST_PTR'))))

    def test_a_require_names_values_only_of_a_type_the_registry_has(self):
        self.assertNotIn('cl_device_info', self.registry.types)
        self.assertNotIn('cl_device_info', enum_names(self.registry))

    def test_number_of_an_enumerant(self):
        self.assertEqual(enum_number(EnumValue(name='A', bitpos=33)), 1 << 33)
        self.assertEqual(enum_number(EnumValue(name='A', value='0x1000')), 0x1000)
        self.assertEqual(enum_number(EnumValue(name='A', value='-30')), -30)
        self.assertEqual(enum_number(EnumValue(name='A', value='(4u)')), 4)
        self.assertIsNone(enum_number(EnumValue(name='A', value='SIZE_MAX')))
        self.assertIsNone(enum_number(EnumValue(name='A', value='((cl_bitfield)1 << 2)')))

    def test_number_as_a_literal(self):
        self.assertEqual(cpp_number(-30), '-30')
        self.assertEqual(cpp_number(0xFFFFFFFF), '4294967295LL')
        self.assertEqual(cpp_number(1 << 62), f'{1 << 62}LL')
        self.assertEqual(cpp_number(1 << 63), 'INT64_MIN')


class GeneratedFilesTest(LayerInterfaceTestCase):
    @classmethod
    def setUpClass(cls):
        super().setUpClass()
        cls.directory = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.directory.cleanup)
        cls.commands = cls.selection.intercepted
        generate_trace_files(cls.registry, cls.commands, cls.capture, Path(cls.directory.name))
        cls.files = {path.relative_to(cls.directory.name).as_posix(): path.read_text()
                     for path in Path(cls.directory.name).rglob('*Auto.*')}
        cls.enabled = [c.name for c in cls.commands if c.enabled]

    def test_files(self):
        self.assertEqual(set(self.files), {'layers/trace/traceLayerAuto.h',
                                           'layers/trace/traceLayerAuto.cpp'})
        for text in self.files.values():
            self.assertIn('// FILE AUTO-GENERATED BY THE GITS CODE GENERATOR.', text)
            for opening, closing in ('()', '{}', '[]'):
                self.assertEqual(text.count(opening), text.count(closing))

    def test_layer_overrides_both_hooks_of_every_enabled_command(self):
        header = self.files['layers/trace/traceLayerAuto.h']
        source = self.files['layers/trace/traceLayerAuto.cpp']
        for command in self.commands:
            for hook in ('Pre', 'Post'):
                self.assertEqual(
                    f'  void {hook}({command.name}Command& command) override;\n' in header,
                    command.enabled)
                self.assertEqual(
                    f'void TraceLayer::{hook}({command.name}Command& command) {{\n' in source,
                    command.enabled)
        self.assertTrue(self.enabled)

    def test_layer_declares_the_hooks_of_the_markers(self):
        header = self.files['layers/trace/traceLayerAuto.h']
        for marker in ('UnsupportedCommand', 'BlockingCallReturnedCommand',
                       'UsmMemoryUpdateCommand', 'UsmWriterEventCommand',
                       'BufferContentsCommand'):
            self.assertIn(f'  void Pre({marker}& command) override;\n', header)
            self.assertIn(f'  void Post({marker}& command) override;\n', header)

    def test_printer_of_a_command(self):
        self.assertIn("""\
void PrintclReleaseContext(FastOStream& stream,
                      std::mutex& mutex,
                      bool flush,
                      const clReleaseContextCommand& command) {
  CommandPrinter printer(stream, mutex, command, "clReleaseContext");
  printer.Add(command.m_context);
  printer.ResultEnum(command.m_Return, ERROR_CODE_NAMES);
  printer.Finish(flush);
}
""", self.files['layers/trace/traceLayerAuto.cpp'])

    def test_tables_of_the_names_the_printers_use(self):
        self.assertIn("""\
constexpr EnumName ERROR_CODE_NAMES[] = {
    {0, "CL_SUCCESS"},
    {-34, "CL_INVALID_CONTEXT"},
    {-36, "CL_INVALID_COMMAND_QUEUE"},
    {-59, "CL_INVALID_OPERATION"},
};
""", self.files['layers/trace/traceLayerAuto.cpp'])
        self.assertEqual(self.files['layers/trace/traceLayerAuto.cpp'].count('constexpr EnumName'),
                         1)

    def test_hooks_print_to_their_own_files(self):
        self.assertIn("""\
void TraceLayer::Pre(clReleaseContextCommand& command) {
  PrintclReleaseContext(m_PreStream, m_Mutex, m_Flush, command);
}

void TraceLayer::Post(clReleaseContextCommand& command) {
  PrintclReleaseContext(m_PostStream, m_Mutex, m_Flush, command);
}
""", self.files['layers/trace/traceLayerAuto.cpp'])


if __name__ == '__main__':
    unittest.main()

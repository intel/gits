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
from generator_trace import (ERROR_CODES, EnumNames, InfoResultNames, InfoResultTable,
                             PropertyListNames, PropertyValueNames, cpp_number, enum_names,
                             enum_number, generate_trace_files, info_result_tables,
                             info_statement, member_names, print_statement,
                             property_list_names, property_list_statement, query_constant)
from intermediates import EnumValue
from trace_metadata import (InfoResult, PropertyList, PropertyValue, TraceMetadataError,
                            check_trace_metadata)

NAMED_AS: dict[str, str] = {}
PROPERTY_LISTS = {'cl_uint': PropertyList(properties={
    'CL_MEM_USE_HOST_PTR': PropertyValue(type='cl_mem_flags'),
    'CL_INVALID_CONTEXT': PropertyValue(list_end='CL_SUCCESS'),
    'CL_INVALID_OPERATION': PropertyValue()})}
INFO_RESULTS = {'clGetContextInfo': {
    'CL_NAME_SIZE': InfoResult(type='cl_mem_flags'),
    'CL_INVALID_CONTEXT': InfoResult(property_list='cl_uint'),
    'CL_INVALID_COMMAND_QUEUE': InfoResult(image_format=True)}}


class PrintStatementsTest(LayerInterfaceTestCase):
    def statements(self, name: str) -> list[str]:
        command = self.registry.command(name)
        names = enum_names(self.registry)
        return [print_statement(member, member_names(member, command, names))
                for member in command_members(command, self.capture[name])]

    def named_statements(self, name: str) -> list[str]:
        command = self.registry.command(name)
        names = enum_names(self.registry)
        lists = property_list_names(self.registry, names, PROPERTY_LISTS)
        table = info_result_tables(self.registry, names, lists, INFO_RESULTS).get(name)
        members = command_members(command, self.capture[name])
        return [property_list_statement(member, command, lists) or
                info_statement(member, members, table) or
                print_statement(member, member_names(member, command, names))
                for member in members]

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

    def test_property_list_is_printed_by_the_names_of_its_type(self):
        self.assertEqual(self.named_statements('clCreateContext')[0],
                         'printer.AddProperties(command.m_properties, CL_UINT_LIST);')
        self.assertEqual(self.named_statements('clReleaseContext'),
                         self.statements('clReleaseContext'))

    def test_value_of_a_query_is_printed_by_the_names_of_the_results(self):
        statements = self.named_statements('clGetContextInfo')
        self.assertIn('printer.AddInfo(command.m_param_value, command.m_param_name, '
                      'CL_GET_CONTEXT_INFO_RESULTS);', statements)
        self.assertEqual(len(statements), len(self.statements('clGetContextInfo')))


class TraceTablesTest(LayerInterfaceTestCase):
    def test_property_list_names_the_listed_properties_then_those_of_its_type(self):
        names = enum_names(self.registry)
        names['cl_uint'] = EnumNames(constant='CL_UINT_NAMES', bitmask=False,
                                     values=((8, 'CL_OTHER'), (-59, 'CL_OTHER_NAME')))
        self.assertEqual(property_list_names(self.registry, names, PROPERTY_LISTS)['cl_uint'],
                         PropertyListNames(
                             constant='CL_UINT_LIST',
                             names=((8, 'CL_MEM_USE_HOST_PTR'), (-34, 'CL_INVALID_CONTEXT'),
                                    (-59, 'CL_INVALID_OPERATION')),
                             values=(PropertyValueNames(number=8, names='CL_MEM_FLAGS_NAMES',
                                                        flags=True, list_end=None),
                                     PropertyValueNames(number=-34, names=None, flags=False,
                                                        list_end=(0, 'CL_SUCCESS')))))

    def test_results_of_a_query_command(self):
        names = enum_names(self.registry)
        lists = property_list_names(self.registry, names, PROPERTY_LISTS)
        self.assertEqual(
            info_result_tables(self.registry, names, lists, INFO_RESULTS),
            {'clGetContextInfo': InfoResultTable(constant='CL_GET_CONTEXT_INFO_RESULTS', results=(
                InfoResultNames(number=64, kind='Flags', names='CL_MEM_FLAGS_NAMES',
                                property_list=None, element_type='cl_mem_flags'),
                InfoResultNames(number=-34, kind='PropertyList', names=None,
                                property_list='CL_UINT_LIST', element_type='cl_uint'),
                InfoResultNames(number=-36, kind='ImageFormat', names=None,
                                property_list=None, element_type='cl_image_format')))})

    def test_constant_of_the_results_of_a_query_command(self):
        self.assertEqual(query_constant('clGetDeviceInfo'), 'CL_GET_DEVICE_INFO_RESULTS')
        self.assertEqual(query_constant('clGetMemAllocInfoINTEL'),
                         'CL_GET_MEM_ALLOC_INFO_INTEL_RESULTS')


class TraceMetadataTest(LayerInterfaceTestCase):
    def check(self, property_lists=None, info_results=None, named_as=None):
        check_trace_metadata(self.registry, set(enum_names(self.registry)),
                             {'CL_SUCCESS': 0, 'CL_NAME_SIZE': 64, 'CL_INVALID_CONTEXT': -34,
                              'CL_INVALID_COMMAND_QUEUE': -36, 'CL_INVALID_OPERATION': -59,
                              'CL_MEM_USE_HOST_PTR': 8},
                             property_lists or {}, info_results or {}, named_as or {})

    def test_metadata_of_the_registry(self):
        self.check(PROPERTY_LISTS, INFO_RESULTS, NAMED_AS)

    def test_type_named_as_another(self):
        with self.assertRaisesRegex(TraceMetadataError, 'cl_unknown is not a type'):
            self.check(named_as={'cl_unknown': 'cl_mem_flags'})
        with self.assertRaisesRegex(TraceMetadataError, 'names the values of cl_mem_flags'):
            self.check(named_as={'cl_mem_flags': 'cl_mem_flags'})
        with self.assertRaisesRegex(TraceMetadataError, 'names no values of cl_uint'):
            self.check(named_as={'cl_mem_object_type': 'cl_uint'})
        self.check({'cl_uint': PropertyList(properties={
            'CL_SUCCESS': PropertyValue(type='cl_mem_object_type')})},
            named_as={'cl_mem_object_type': 'cl_mem_flags'})

    def test_constant_that_is_not_a_number(self):
        with self.assertRaisesRegex(TraceMetadataError, 'CL_UNKNOWN is not a number'):
            self.check({'cl_uint': PropertyList(properties={'CL_UNKNOWN': PropertyValue()})})
        with self.assertRaisesRegex(TraceMetadataError, 'CL_UNKNOWN is not a number'):
            self.check({'cl_uint': PropertyList(properties={
                'CL_SUCCESS': PropertyValue(list_end='CL_UNKNOWN')})})

    def test_type_without_names(self):
        with self.assertRaisesRegex(TraceMetadataError, 'names no values of cl_uint'):
            self.check({'cl_uint': PropertyList(properties={
                'CL_SUCCESS': PropertyValue(type='cl_uint')})})
        with self.assertRaisesRegex(TraceMetadataError, 'cl_unknown is not a type'):
            self.check({'cl_unknown': PropertyList()})

    def test_query_command_and_result(self):
        with self.assertRaisesRegex(TraceMetadataError, 'clUnknown is not a command'):
            self.check(info_results={'clUnknown': {}})
        with self.assertRaisesRegex(TraceMetadataError, 'must be of one of'):
            self.check(info_results={'clGetContextInfo': {'CL_SUCCESS': InfoResult()}})
        with self.assertRaisesRegex(TraceMetadataError, 'cl_mem_flags is not a property list'):
            self.check(info_results={'clGetContextInfo': {
                'CL_SUCCESS': InfoResult(property_list='cl_mem_flags')}})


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
        self.assertEqual(enum_number(EnumValue(name='A', value='((cl_type)0)')), 0)
        self.assertEqual(enum_number(EnumValue(name='A', value='((cl_type)0 - 1)')), -1)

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
        generate_trace_files(cls.registry, cls.commands, cls.capture, Path(cls.directory.name),
                             PROPERTY_LISTS, INFO_RESULTS, NAMED_AS)
        cls.files = {path.relative_to(cls.directory.name).as_posix(): path.read_text()
                     for path in Path(cls.directory.name).rglob('*Auto.*')}
        cls.enabled = [c.name for c in cls.commands if c.enabled]

    def test_files(self):
        self.assertEqual(set(self.files), {'layers/trace/traceLayerAuto.h',
                                           'layers/trace/traceLayerAuto.cpp',
                                           'layers/trace/printEnumsAuto.h'})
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

    def test_tables_of_the_names(self):
        header = self.files['layers/trace/printEnumsAuto.h']
        self.assertIn("""\
inline constexpr EnumName ERROR_CODE_NAMES[] = {
    {0, "CL_SUCCESS"},
    {-34, "CL_INVALID_CONTEXT"},
    {-36, "CL_INVALID_COMMAND_QUEUE"},
    {-59, "CL_INVALID_OPERATION"},
};
""", header)
        self.assertEqual(header.count('inline constexpr EnumName CL_MEM_FLAGS_NAMES[]'), 1)
        self.assertNotIn('constexpr EnumName', self.files['layers/trace/traceLayerAuto.cpp'])

    def test_type_named_as_another_shares_its_table(self):
        with tempfile.TemporaryDirectory() as directory:
            generate_trace_files(self.registry, self.commands, self.capture, Path(directory), {},
                                 {}, {'cl_uint': 'cl_mem_flags'})
            trace = Path(directory) / 'layers' / 'trace'
            header = (trace / 'printEnumsAuto.h').read_text()
            source = (trace / 'traceLayerAuto.cpp').read_text()
        self.assertIn('printer.AddFlags(command.m_param_name, CL_MEM_FLAGS_NAMES);', source)
        self.assertEqual(header.count('inline constexpr EnumName CL_MEM_FLAGS_NAMES[]'), 1)
        self.assertNotIn('CL_UINT_NAMES', header)


    def test_tables_of_a_property_list(self):
        self.assertIn("""\
inline constexpr EnumName CL_UINT_LIST_NAMES[] = {
    {8, "CL_MEM_USE_HOST_PTR"},
    {-34, "CL_INVALID_CONTEXT"},
    {-59, "CL_INVALID_OPERATION"},
};

inline constexpr PropertyNames CL_UINT_LIST_VALUES[] = {
    {8, CL_MEM_FLAGS_NAMES, true, false, 0, nullptr},
    {-34, {}, false, true, 0, "CL_SUCCESS"},
};

inline constexpr PropertyListNames CL_UINT_LIST{CL_UINT_LIST_NAMES, CL_UINT_LIST_VALUES};
""", self.files['layers/trace/printEnumsAuto.h'])

    def test_table_of_the_results_of_a_query_command(self):
        self.assertIn("""\
inline constexpr InfoResultNames CL_GET_CONTEXT_INFO_RESULTS[] = {
    {64, InfoResultKind::Flags, CL_MEM_FLAGS_NAMES, nullptr, sizeof(cl_mem_flags), \
std::is_signed_v<cl_mem_flags>},
    {-34, InfoResultKind::PropertyList, {}, &CL_UINT_LIST, sizeof(cl_uint), \
std::is_signed_v<cl_uint>},
    {-36, InfoResultKind::ImageFormat, {}, nullptr, sizeof(cl_image_format), false},
};
""", self.files['layers/trace/printEnumsAuto.h'])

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

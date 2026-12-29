# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Checks of what the trace layer generates, against the specification metadata of the Level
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
from generator_trace import (  # noqa: E402
    command_statements,
    enum_tables,
    generate_trace_files,
    names_constant,
    structure_printers,
)
from intermediates_creator import load_registry  # noqa: E402
from test_real_specification import INPUT_JSON_PATH  # noqa: E402


@unittest.skipUnless(INPUT_JSON_PATH.is_file(), f'{INPUT_JSON_PATH} has not been fetched')
class TraceTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.registry = load_registry(INPUT_JSON_PATH)
        cls.capture, cls.structs = resolve_command_support(cls.registry)
        cls.printers = {p.name: p for p in structure_printers(cls.registry, cls.structs)}
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)
            generate_trace_files(cls.registry, cls.capture, cls.structs, output)
            trace_dir = output / 'layers' / 'trace'
            cls.layer = (trace_dir / 'traceLayerAuto.cpp').read_text(encoding='utf-8')
            cls.enums = (trace_dir / 'printEnumsAuto.h').read_text(encoding='utf-8')
            cls.structures = (trace_dir / 'printStructuresAuto.cpp').read_text(
                encoding='utf-8')

    def statements(self, command_name):
        return command_statements(self.registry, self.registry.command(command_name),
                                  self.capture[command_name])

    def test_every_enumeration_has_a_table(self):
        tables = {table.name: table for table in enum_tables(self.registry)}
        self.assertEqual(set(tables), set(self.registry.enums))
        self.assertTrue(tables['ze_device_mem_alloc_flags_t'].flags)
        self.assertFalse(tables['ze_result_t'].flags)
        self.assertEqual(names_constant('ze_result_t'), 'ZE_RESULT_NAMES')
        self.assertIn('    {static_cast<int64_t>(ZE_RESULT_SUCCESS), "ZE_RESULT_SUCCESS"},\n',
                      self.enums)

    def test_every_enabled_command_is_traced(self):
        enabled = {command.name for command in self.registry.commands if command.enabled}
        self.assertEqual(set(re.findall(r'^void TraceLayer::Pre\((\w+)Command&', self.layer,
                                        re.MULTILINE)), enabled)
        self.assertEqual(set(re.findall(r'^void TraceLayer::Post\((\w+)Command&', self.layer,
                                        re.MULTILINE)), enabled)

    def test_arguments_in_order_then_the_result(self):
        self.assertEqual(self.statements('zeMemAllocDevice'), [
            'PrintArgument(printer.Next(), command.m_hContext);',
            'PrintArgument(printer.Next(), command.m_device_desc);',
            'PrintArgument(printer.Next(), command.m_size);',
            'PrintArgument(printer.Next(), command.m_alignment);',
            'PrintArgument(printer.Next(), command.m_hDevice);',
            'PrintArgument(printer.Next(), command.m_pptr);',
            'PrintArgument(printer.Result(), command.m_Return);',
        ])

    def test_flags_by_the_names_of_their_bits(self):
        self.assertIn('PrintFlags(printer.Next(), command.m_flags, ZE_INIT_FLAGS_NAMES);',
                      self.statements('zeInit'))
        self.assertIn('PrintFlags(printer.Next(), command.m_pFlags, '
                      'ZE_COMMAND_QUEUE_FLAGS_NAMES);', self.statements('zeCommandQueueGetFlags'))
        self.assertIn(('flags', 'PrintFlags(stream, arg.m_flags, '
                                'ZE_DEVICE_MEM_ALLOC_FLAGS_NAMES);'),
                      self.printers['ze_device_mem_alloc_desc_t'].members)

    def test_bytes_and_pointers(self):
        members = dict(self.printers['ze_module_desc_t'].members)
        self.assertEqual(members['pInputModule'], 'PrintBytes(stream, arg.m_pInputModule);')
        self.assertEqual(members['pNext'], 'PrintArgument(stream, arg.m_pNext);')
        self.assertIn('PrintPointer(printer.Next(), command.m_ppFunctionAddress.Value);',
                      self.statements('zeDriverGetExtensionFunctionAddress'))

    def test_every_captured_structure_member_by_member(self):
        self.assertEqual(set(self.printers),
                         {name for name, capture in self.structs.items() if capture.enabled})
        self.assertEqual([member for member, _ in self.printers['ze_module_desc_t'].members],
                         ['stype', 'pNext', 'format', 'inputSize', 'pInputModule',
                          'pBuildFlags', 'pConstants'])
        self.assertIn('  stream << "{stype=";\n  PrintArgument(stream, arg.m_stype);\n',
                      self.structures)

    def test_structures_held_as_bytes_are_printed_from_the_c_structure(self):
        printer = self.printers['ze_group_count_t']
        self.assertTrue(printer.plain)
        self.assertEqual(printer.members[0],
                         ('groupCountX', 'PrintValue(stream, value.groupCountX);'))
        self.assertIn('void PrintArgument(FastOStream& stream, '
                      'const Structure<ze_group_count_t>& arg) {\n'
                      '  PrintValue(stream, arg.m_Value);\n}', self.structures)
        self.assertTrue(self.printers['zet_value_t'].union)
        self.assertEqual(self.printers['zet_value_t'].members, ())

    def test_chains_print_every_captured_structure_type(self):
        cases = set(re.findall(r'^  case (\w+):$', self.structures, re.MULTILINE))
        for enumeration in structure_types(self.registry, self.structs):
            with self.subTest(enumeration.name):
                self.assertLessEqual({value for value, _ in enumeration.captured}, cases)
                self.assertFalse({value for value, _ in enumeration.refused} & cases)


if __name__ == '__main__':
    unittest.main()

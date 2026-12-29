# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

import json
import sys
import tempfile
import unittest
from pathlib import Path

CODEGEN_DIR = Path(__file__).resolve().parents[4] / 'apis' / 'OpenCL' / 'codegen'
sys.path.insert(0, str(CODEGEN_DIR))

from command_ids import (
    CL_RANGE,
    ID_CL_BEGIN,
    ID_CL_END,
    ID_CL_SUPPLEMENTARY_BEGIN,
    ID_META_BEGIN,
    SUPPLEMENTARY_RANGE,
    CommandIdError,
    IdRange,
    allocate_command_ids,
    build_command_ids,
)
from generator import COMMAND_IDS_PATH
from generator_layer_interface import generate_layer_interface_files
from intermediates import Command, ReturnValue

FURTHER_REGISTRY = 'further_test.xml'


def command(name: str, *, enabled: bool = True, supplementary: str | None = None) -> Command:
    return Command(name=name, return_value=ReturnValue(type='void', base_type='void'),
                   params=[], enabled=enabled, supplementary=supplementary)


class CommandIdsTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.path = Path(self.directory.name) / 'command_ids.json'
        self.supplementary_path = Path(self.directory.name) / 'supplementary_command_ids.json'
        self.write(self.path, {})
        self.write(self.supplementary_path, {})

    def write(self, path: Path, command_ids: dict[str, int], count: int | None = None) -> None:
        path.write_text(json.dumps({
            'command_count': len(command_ids) if count is None else count,
            'command_ids': command_ids,
        }), encoding='utf-8')

    def read(self, path: Path) -> dict[str, object]:
        return json.loads(path.read_text(encoding='utf-8'))

    def test_ranges_lie_in_the_block_of_the_api(self):
        self.assertEqual(ID_META_BEGIN, 0x100000)
        self.assertEqual((CL_RANGE.begin, CL_RANGE.end), (0x100500, 0x104500))
        self.assertEqual((SUPPLEMENTARY_RANGE.begin, SUPPLEMENTARY_RANGE.end),
                         (0x104500, 0x110000))
        self.assertEqual(ID_CL_END // 0x10000 - 1, ID_META_BEGIN // 0x10000)

    def test_disabled_commands_get_no_identifier(self):
        command_ids = build_command_ids([command('clFinish', enabled=False)], self.path, CL_RANGE)
        self.assertEqual(command_ids, {})
        self.assertEqual(self.read(self.path), {'command_count': 0, 'command_ids': {}})

    def test_identifiers_are_given_in_sequence(self):
        command_ids = build_command_ids([command('clFlush'), command('clFinish')], self.path,
                                        CL_RANGE)
        self.assertEqual(command_ids,
                         {'ID_CLFLUSH': ID_CL_BEGIN, 'ID_CLFINISH': ID_CL_BEGIN + 1})
        self.assertEqual(self.read(self.path),
                         {'command_count': 2, 'command_ids': command_ids})

    def test_identifiers_survive_reordered_and_disabled_commands(self):
        build_command_ids([command('clFlush'), command('clFinish')], self.path, CL_RANGE)
        command_ids = build_command_ids(
            [command('clRetainEvent'), command('clFinish'), command('clFlush', enabled=False)],
            self.path, CL_RANGE)
        self.assertEqual(command_ids, {
            'ID_CLFLUSH': ID_CL_BEGIN,
            'ID_CLFINISH': ID_CL_BEGIN + 1,
            'ID_CLRETAINEVENT': ID_CL_BEGIN + 2,
        })

    def test_unchanged_table_is_not_rewritten(self):
        build_command_ids([command('clFlush')], self.path, CL_RANGE)
        text = self.path.read_text(encoding='utf-8') + '\n\n'
        self.path.write_text(text, encoding='utf-8')
        build_command_ids([command('clFlush')], self.path, CL_RANGE)
        self.assertEqual(self.path.read_text(encoding='utf-8'), text)

    def test_table_with_a_gap_is_rejected(self):
        self.write(self.path, {'ID_CLFLUSH': ID_CL_BEGIN, 'ID_CLFINISH': ID_CL_BEGIN + 2})
        with self.assertRaisesRegex(CommandIdError, 'only ever appended'):
            build_command_ids([], self.path, CL_RANGE)

    def test_table_with_a_repeated_identifier_is_rejected(self):
        self.write(self.path, {'ID_CLFLUSH': ID_CL_BEGIN, 'ID_CLFINISH': ID_CL_BEGIN})
        with self.assertRaisesRegex(CommandIdError, 'only ever appended'):
            build_command_ids([], self.path, CL_RANGE)

    def test_table_starting_outside_its_range_is_rejected(self):
        self.write(self.path, {'ID_CLFLUSH': ID_CL_SUPPLEMENTARY_BEGIN})
        with self.assertRaisesRegex(CommandIdError, 'only ever appended'):
            build_command_ids([], self.path, CL_RANGE)

    def test_table_with_a_wrong_count_is_rejected(self):
        self.write(self.path, {'ID_CLFLUSH': ID_CL_BEGIN}, count=2)
        with self.assertRaisesRegex(CommandIdError, 'only ever appended'):
            build_command_ids([], self.path, CL_RANGE)

    def test_table_of_another_structure_is_rejected(self):
        for text in ('[]', '{"command_ids": {}}', '{"command_count": "0", "command_ids": {}}',
                     '{"command_count": 0, "command_ids": {"ID_CLFLUSH": "1"}}', 'not json'):
            with self.subTest(text=text):
                self.path.write_text(text, encoding='utf-8')
                with self.assertRaises(CommandIdError):
                    build_command_ids([], self.path, CL_RANGE)

    def test_missing_table_is_rejected(self):
        with self.assertRaisesRegex(CommandIdError, 'cannot be read'):
            build_command_ids([], Path(self.directory.name) / 'absent.json', CL_RANGE)

    def test_full_range_is_rejected(self):
        small = IdRange(ID_CL_BEGIN, ID_CL_BEGIN + 1)
        with self.assertRaisesRegex(CommandIdError, 'No identifier is left for ID_CLFINISH'):
            build_command_ids([command('clFlush'), command('clFinish')], self.path, small)

    def test_commands_of_one_name_are_rejected(self):
        with self.assertRaisesRegex(CommandIdError, 'same identifier name'):
            build_command_ids([command('clFlush'), command('clFlush')], self.path, CL_RANGE)

    def test_commands_of_further_registries_use_their_own_table(self):
        commands = [command('clFlush'),
                    command('clExtraTEST', supplementary=FURTHER_REGISTRY),
                    command('clFinish', supplementary='supplementary_cl.xml')]
        command_ids, supplementary_command_ids = allocate_command_ids(
            commands, frozenset({FURTHER_REGISTRY}), self.path, self.supplementary_path)
        self.assertEqual(command_ids,
                         {'ID_CLFLUSH': ID_CL_BEGIN, 'ID_CLFINISH': ID_CL_BEGIN + 1})
        self.assertEqual(supplementary_command_ids,
                         {'ID_CLEXTRATEST': ID_CL_SUPPLEMENTARY_BEGIN})
        self.assertEqual(self.read(self.supplementary_path),
                         {'command_count': 1, 'command_ids': supplementary_command_ids})

    def test_enabled_command_of_a_further_registry_needs_a_table(self):
        commands = [command('clExtraTEST', supplementary=FURTHER_REGISTRY)]
        with self.assertRaisesRegex(CommandIdError, 'No allocation table.*clExtraTEST'):
            allocate_command_ids(commands, frozenset({FURTHER_REGISTRY}), self.path, None)

    def test_disabled_commands_of_a_further_registry_need_no_table(self):
        commands = [command('clFlush'),
                    command('clExtraTEST', enabled=False, supplementary=FURTHER_REGISTRY)]
        self.assertEqual(
            allocate_command_ids(commands, frozenset({FURTHER_REGISTRY}), self.path, None),
            ({'ID_CLFLUSH': ID_CL_BEGIN}, {}))

    def test_name_with_an_identifier_in_both_tables_is_rejected(self):
        self.write(self.supplementary_path, {'ID_CLEXTRATEST': ID_CL_SUPPLEMENTARY_BEGIN})
        with self.assertRaisesRegex(CommandIdError, 'both allocation tables: ID_CLEXTRATEST'):
            allocate_command_ids([command('clExtraTEST')], frozenset({FURTHER_REGISTRY}),
                                 self.path, self.supplementary_path)


class GeneratedCommandIdsTest(unittest.TestCase):
    def generate(self, command_ids: dict[str, int],
                 supplementary_command_ids: dict[str, int]) -> str:
        with tempfile.TemporaryDirectory() as directory:
            generate_layer_interface_files([], {}, command_ids, supplementary_command_ids,
                                           Path(directory))
            return (Path(directory) / 'common' / 'layer_interface'
                    / 'commandIdsAuto.h').read_text()

    def test_header_lists_the_identifiers(self):
        text = self.generate({'ID_CLFLUSH': ID_CL_BEGIN, 'ID_CLFINISH': ID_CL_BEGIN + 1},
                             {'ID_CLEXTRATEST': ID_CL_SUPPLEMENTARY_BEGIN})
        self.assertIn('FILE AUTO-GENERATED', text)
        self.assertIn('  ID_META_BEGIN = 0x100000,\n', text)
        self.assertIn('  ID_META_UNSUPPORTED_COMMAND = 0x100001,\n', text)
        self.assertIn('  ID_META_BLOCKING_CALL_RETURNED = 0x100002,\n', text)
        self.assertIn('  ID_META_USM_MEMORY_UPDATE = 0x100003,\n', text)
        self.assertIn('  ID_META_USM_WRITER_EVENT = 0x100004,\n', text)
        self.assertIn('  ID_META_BUFFER_CONTENTS = 0x100005,\n', text)
        self.assertIn('  ID_CL_BEGIN = 0x100500,\n  ID_CLFLUSH = 0x100500,\n'
                      '  ID_CLFINISH = 0x100501,\n', text)
        self.assertIn('  ID_CL_SUPPLEMENTARY_BEGIN = 0x104500,\n  ID_CLEXTRATEST = 0x104500,\n',
                      text)

    def test_header_without_supplementary_identifiers_has_no_second_range(self):
        text = self.generate({'ID_CLFLUSH': ID_CL_BEGIN}, {})
        self.assertNotIn('SUPPLEMENTARY', text)
        self.assertEqual(text.count('{'), text.count('}'))


class AllocationTableTest(unittest.TestCase):
    def test_table_of_the_repository_is_valid(self):
        command_ids = build_command_ids([], COMMAND_IDS_PATH, CL_RANGE)
        for name in command_ids:
            self.assertRegex(name, r'^ID_CL\w+$')


if __name__ == '__main__':
    unittest.main()

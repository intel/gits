# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Checks of what the player generates, against the specification metadata of the Level
# Zero loader.

import re
import sys
import tempfile
import unittest
from pathlib import Path

CODEGEN_DIR = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(CODEGEN_DIR))

from command_support import resolve_command_support  # noqa: E402
from generator_layer_interface import structure_types  # noqa: E402
from generator_player import generate_player_files, replay_structures  # noqa: E402
from intermediates_creator import load_registry  # noqa: E402
from test_real_specification import INPUT_JSON_PATH  # noqa: E402


@unittest.skipUnless(INPUT_JSON_PATH.is_file(), f'{INPUT_JSON_PATH} has not been fetched')
class ReplayStructuresTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.registry = load_registry(INPUT_JSON_PATH)
        _, cls.structs = resolve_command_support(cls.registry)
        cls.structures = {s.name: s for s in replay_structures(cls.registry, cls.structs)}
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)
            generate_player_files(cls.registry, cls.structs, output)
            cls.source = (output / 'player' / 'replayStructuresAuto.cpp').read_text(
                encoding='utf-8')

    def test_every_captured_structure(self):
        self.assertEqual(set(self.structures),
                         {name for name, capture in self.structs.items() if capture.enabled})

    def test_members_are_set_one_by_one(self):
        self.assertEqual(self.structures['ze_module_desc_t'].members,
                         ('stype', 'pNext', 'format', 'inputSize', 'pInputModule',
                          'pBuildFlags', 'pConstants'))
        self.assertIn('  ResolveMember(resolver, structure.pInputModule, arg.m_pInputModule);\n',
                      self.source)

    def test_structures_held_as_bytes_are_copied_whole(self):
        self.assertTrue(self.structures['ze_group_count_t'].plain)
        self.assertRegex(self.source, r'const Structure<ze_group_count_t>& arg,\s*'
                                      r'ze_group_count_t& structure\) \{\n'
                                      r'  structure = arg.m_Value;')

    def test_chains_hold_every_captured_structure_type(self):
        cases = set(re.findall(r'^  case (\w+): \{$', self.source, re.MULTILINE))
        for enumeration in structure_types(self.registry, self.structs):
            with self.subTest(enumeration.name):
                self.assertLessEqual({value for value, _ in enumeration.captured}, cases)
                self.assertFalse({value for value, _ in enumeration.refused} & cases)


if __name__ == '__main__':
    unittest.main()

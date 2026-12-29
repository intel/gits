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
    REGISTRY_XML,
    SUPPLEMENTARY_NAME,
    SUPPLEMENTARY_XML,
    build_test_registry,
    parse_xml,
)

from generator_types import generate_types_files, type_declaration
from intermediates import Platform, TypeCategory
from intermediates_creator import RegistryError, build_registry, load_registry


def supplemented_with(old: str, new: str):
    """Merge the fixture with its supplementary registry, one piece of which is replaced."""
    assert old in SUPPLEMENTARY_XML, old
    return build_test_registry(supplementary_xml=SUPPLEMENTARY_XML.replace(old, new))


class MergeTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.plain = build_test_registry()
        cls.registry = build_test_registry(supplementary_xml=SUPPLEMENTARY_XML)

    def test_registry_without_supplement_has_nothing_marked(self):
        self.assertEqual(self.plain.supplementary, ())
        self.assertFalse(any(c.supplementary for c in self.plain.commands))
        self.assertFalse(any(t.supplementary for t in self.plain.types.values()))
        self.assertFalse(any(b.supplementary for b in self.plain.enum_blocks))
        self.assertFalse(any(e.supplementary for e in self.plain.extensions))

    def test_supplementary_content_follows_the_main_registry(self):
        self.assertEqual(self.registry.supplementary, (SUPPLEMENTARY_NAME,))
        names = [command.name for command in self.registry.commands]
        self.assertEqual(names[:len(self.plain.commands)],
                         [command.name for command in self.plain.commands])
        self.assertEqual(names[len(self.plain.commands):],
                         ['clEnqueueBarrierTEST', 'clWaitForQueuesTEST'])

    def test_supplementary_content_is_marked_with_its_file(self):
        marked_commands = {c.name for c in self.registry.commands if c.supplementary}
        self.assertEqual(marked_commands, {'clEnqueueBarrierTEST', 'clWaitForQueuesTEST'})
        marked_types = [t.name for t in self.registry.types.values() if t.supplementary]
        self.assertEqual(marked_types, ['cl_barrier_type_test', 'cl_barrier_data_test',
                                        'cl_token_test', 'cl_token_table_test',
                                        'cl_barrier_test'])
        self.assertEqual([b.name for b in self.registry.enum_blocks if b.supplementary],
                         ['cl_barrier_type_test'])
        self.assertEqual([e.name for e in self.registry.extensions if e.supplementary],
                         ['cl_test_barrier'])
        self.assertEqual(self.registry.command('clEnqueueBarrierTEST').supplementary,
                         SUPPLEMENTARY_NAME)
        self.assertIsNone(self.registry.command('clSVMFree').supplementary)

    def test_supplementary_commands_are_linked_like_any_other(self):
        command = self.registry.command('clEnqueueBarrierTEST')
        self.assertEqual(command.extensions, ('cl_test_barrier',))
        self.assertFalse(command.is_core)
        self.assertEqual(command.platform, Platform.ALL)
        self.assertEqual([param.type for param in command.params],
                         ['cl_command_queue', 'const cl_barrier_test*'])

    def test_supplementary_types_use_the_main_registry(self):
        self.assertEqual(self.registry.alias_chain('cl_barrier_type_test'),
                         ['cl_barrier_type_test', 'cl_uint', 'uint32_t'])
        self.assertTrue(self.registry.is_handle('cl_token_test'))

    def test_files_are_merged_from_disk(self):
        with tempfile.TemporaryDirectory() as directory:
            main = Path(directory) / 'cl.xml'
            extra = Path(directory) / 'extra.xml'
            main.write_text(REGISTRY_XML)
            extra.write_text(SUPPLEMENTARY_XML)
            registry = load_registry(main, [extra])
            self.assertEqual(registry.supplementary, ('extra.xml',))
            self.assertEqual(registry.command('clWaitForQueuesTEST').supplementary, 'extra.xml')
            with self.assertRaisesRegex(FileNotFoundError, 'missing.xml'):
                load_registry(main, [Path(directory) / 'missing.xml'])


class StrictMergeTest(unittest.TestCase):
    def test_command_of_the_main_registry_is_rejected(self):
        with self.assertRaisesRegex(
                RegistryError,
                f'{SUPPLEMENTARY_NAME}: command "clSVMFree" is already defined in cl.xml.*'
                f'remove the entry from {SUPPLEMENTARY_NAME}'):
            supplemented_with('<name>clEnqueueBarrierTEST</name>', '<name>clSVMFree</name>')

    def test_type_of_the_main_registry_is_rejected(self):
        with self.assertRaisesRegex(RegistryError,
                                    'type "cl_mem_flags" is already defined in cl.xml'):
            supplemented_with('<name>cl_barrier_type_test</name>', '<name>cl_mem_flags</name>')

    def test_struct_of_the_main_registry_is_rejected(self):
        with self.assertRaisesRegex(RegistryError,
                                    'type "cl_image_desc" is already defined in cl.xml'):
            supplemented_with('category="struct" name="cl_barrier_test"',
                              'category="struct" name="cl_image_desc"')

    def test_enum_of_the_main_registry_is_rejected(self):
        with self.assertRaisesRegex(RegistryError,
                                    'enum "CL_MEM_READ_WRITE" is already defined in cl.xml'):
            supplemented_with('name="CL_BARRIER_ACQUIRE_TEST"', 'name="CL_MEM_READ_WRITE"')

    def test_extension_of_the_main_registry_is_rejected(self):
        with self.assertRaisesRegex(RegistryError,
                                    'extension "cl_khr_fp64" is already defined in cl.xml'):
            supplemented_with('<extension name="cl_test_barrier"',
                              '<extension name="cl_khr_fp64"')

    def test_entry_of_another_supplementary_registry_is_rejected(self):
        roots = [('first.xml', parse_xml(SUPPLEMENTARY_XML)),
                 ('second.xml', parse_xml(SUPPLEMENTARY_XML))]
        with self.assertRaisesRegex(RegistryError,
                                    'second.xml: type "cl_barrier_type_test" is already '
                                    'defined in first.xml'):
            build_registry(parse_xml(), roots)

    def test_duplicate_within_the_supplementary_registry_is_rejected(self):
        with self.assertRaisesRegex(
                RegistryError,
                f'clWaitForQueuesTEST.*more than once in {SUPPLEMENTARY_NAME}'):
            supplemented_with('<name>clEnqueueBarrierTEST</name>',
                              '<name>clWaitForQueuesTEST</name>')

    def test_same_file_given_twice_is_rejected(self):
        roots = [(SUPPLEMENTARY_NAME, parse_xml(SUPPLEMENTARY_XML))] * 2
        with self.assertRaisesRegex(RegistryError, 'given more than once'):
            build_registry(parse_xml(), roots)

    def test_core_version_is_rejected(self):
        with self.assertRaisesRegex(RegistryError, 'core version "CL_VERSION_9_9"'):
            supplemented_with(
                '<extensions>',
                '<feature api="opencl" name="CL_VERSION_9_9" number="9.9"/><extensions>')

    def test_extension_requiring_a_main_registry_command_is_rejected(self):
        with self.assertRaisesRegex(RegistryError,
                                    'cl_test_barrier.*requires command "clSVMFree"'):
            supplemented_with('<command name="clWaitForQueuesTEST"/>',
                              '<command name="clWaitForQueuesTEST"/>'
                              '<command name="clSVMFree"/>')

    def test_command_without_an_extension_is_rejected(self):
        with self.assertRaisesRegex(RegistryError, 'clWaitForQueuesTEST.*not required by any'):
            supplemented_with('<command name="clWaitForQueuesTEST"/>', '')

    def test_undeclared_type_is_rejected(self):
        with self.assertRaisesRegex(RegistryError, 'clEnqueueBarrierTEST.*cl_missing_test'):
            supplemented_with('const <type>cl_barrier_test</type>*',
                              'const <type>cl_missing_test</type>*')

    def test_declaration_that_cannot_be_generated_is_rejected(self):
        for declaration in (
                '<type category="basetype" name="intptr_t"/>',
                '<type category="include" name="windows.h">#include &lt;windows.h&gt;</type>',
                '<type category="define">#define <name>CL_TEST</name> 1</type>'):
            with self.subTest(declaration=declaration), self.assertRaisesRegex(
                    RegistryError, f'{SUPPLEMENTARY_NAME}.*typedefs and structs only'):
                supplemented_with('<types>', '<types>' + declaration)

    def test_wrong_root_element_names_the_file(self):
        with self.assertRaisesRegex(RegistryError, f'{SUPPLEMENTARY_NAME}.*<registry>'):
            build_test_registry(supplementary_xml='<other/>')


class DeclarationsTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.registry = build_test_registry(supplementary_xml=SUPPLEMENTARY_XML)
        cls.directory = tempfile.TemporaryDirectory()
        generate_types_files(cls.registry, Path(cls.directory.name))
        cls.header = (Path(cls.directory.name)
                      / 'common/types/clSupplementaryAuto.h').read_text()

    @classmethod
    def tearDownClass(cls):
        cls.directory.cleanup()

    def declaration(self, name: str) -> list[str]:
        return type_declaration(self.registry.types[name])

    def test_typedefs(self):
        self.assertEqual(self.declaration('cl_barrier_type_test'),
                         ['typedef cl_uint cl_barrier_type_test;'])
        self.assertEqual(self.declaration('cl_barrier_data_test'),
                         ['typedef void* cl_barrier_data_test;'])
        self.assertEqual(self.declaration('cl_token_test'),
                         ['typedef struct _cl_token_test* cl_token_test;'])
        self.assertEqual(self.declaration('cl_token_table_test'),
                         ['typedef struct _cl_token_table_test cl_token_table_test;'])

    def test_struct(self):
        self.assertEqual(self.declaration('cl_barrier_test'), [
            'typedef struct _cl_barrier_test {',
            '  cl_barrier_data_test data;',
            '  cl_barrier_type_test type;',
            '} cl_barrier_test;',
        ])

    def test_types_without_a_declaration_are_rejected(self):
        for name, category in (('void', TypeCategory.BASE),
                               ('ID3D10Buffer', TypeCategory.EXTERNAL)):
            self.assertEqual(self.registry.types[name].category, category)
            with self.assertRaisesRegex(ValueError, name):
                self.declaration(name)

    def test_header_declares_supplementary_content_only(self):
        self.assertIn('// FILE AUTO-GENERATED BY THE GITS CODE GENERATOR.', self.header)
        self.assertIn(f'// Generated from: {SUPPLEMENTARY_NAME}.', self.header)
        self.assertIn('#pragma once', self.header)
        for name in ('cl_mem_flags', 'cl_image_desc', 'CL_MEM_READ_WRITE', 'clSVMFree'):
            self.assertNotIn(name, self.header)

    def test_header_declares_types_before_the_commands_using_them(self):
        struct = self.header.index('typedef struct _cl_barrier_test {')
        self.assertLess(self.header.index('typedef cl_uint cl_barrier_type_test;'), struct)
        self.assertLess(struct, self.header.index('clEnqueueBarrierTEST('))

    def test_header_defines_constants(self):
        self.assertIn('// Barrier types\n'
                      '#define CL_BARRIER_ACQUIRE_TEST 0x1\n'
                      '#define CL_BARRIER_FLUSH_TEST (1 << 2)\n', self.header)

    def test_header_declares_commands_with_c_linkage(self):
        declaration = ('extern CL_API_ENTRY cl_int CL_API_CALL clEnqueueBarrierTEST('
                       'cl_command_queue command_queue, const cl_barrier_test* barriers);\n')
        self.assertIn(declaration, self.header)
        self.assertLess(self.header.index('extern "C" {'), self.header.index(declaration))
        self.assertEqual(self.header.count('#ifdef __cplusplus'), 2)

    def test_header_without_a_supplement_declares_nothing(self):
        with tempfile.TemporaryDirectory() as directory:
            generate_types_files(build_test_registry(), Path(directory))
            header = (Path(directory) / 'common/types/clSupplementaryAuto.h').read_text()
        self.assertIn('// No supplementary registry was given to the generator.', header)
        self.assertNotIn('typedef', header)
        self.assertNotIn('#define', header)
        self.assertNotIn('CL_API_CALL', header)


if __name__ == '__main__':
    unittest.main()

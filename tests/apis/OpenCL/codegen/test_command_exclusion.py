# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

import unittest

from registry_fixture import (
    EXCLUDED_EXTENSIONS,
    REGISTRY_XML,
    build_test_registry,
    parse_xml,
    select_test_commands,
)

from command_exclusion import CommandExclusionError, select_commands
from intermediates_creator import build_registry


class CommandExclusionTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.registry = build_test_registry()
        cls.selection = select_test_commands(cls.registry)

    def test_commands_of_an_excluded_extension_are_left_out(self):
        self.assertEqual({name: [c.name for c in commands]
                          for name, commands in self.selection.excluded.items()},
                         {'cl_khr_egl_image': ['clCreateFromEGLImageKHR']})
        self.assertNotIn('clCreateFromEGLImageKHR',
                         [c.name for c in self.selection.intercepted])

    def test_exclusion_keeps_its_reason(self):
        self.assertEqual(self.selection.reasons, EXCLUDED_EXTENSIONS)

    def test_excluded_commands_stay_in_the_registry(self):
        command = self.registry.command('clCreateFromEGLImageKHR')
        self.assertEqual(command.extensions, ('cl_khr_egl_image',))
        self.assertIn(command, self.selection.excluded_commands)

    def test_intercepted_and_excluded_commands_add_up_to_the_registry(self):
        selected = self.selection.intercepted + self.selection.excluded_commands
        self.assertEqual(sorted(c.name for c in selected),
                         sorted(c.name for c in self.registry.commands))
        self.assertEqual([c.name for c in self.selection.intercepted],
                         [c.name for c in self.registry.commands
                          if c.name != 'clCreateFromEGLImageKHR'])

    def test_nothing_is_excluded_without_excluded_extensions(self):
        selection = select_commands(self.registry, {})
        self.assertEqual(selection.intercepted, self.registry.commands)
        self.assertEqual(selection.excluded_commands, [])

    def test_extension_without_commands_excludes_nothing(self):
        selection = select_commands(self.registry, {'cl_khr_fp64': 'Has no commands.'})
        self.assertEqual(selection.excluded, {'cl_khr_fp64': []})
        self.assertEqual(selection.intercepted, self.registry.commands)

    def test_unknown_extension_is_rejected(self):
        with self.assertRaisesRegex(CommandExclusionError, 'cl_khr_missing'):
            select_commands(self.registry, {'cl_khr_missing': 'Not in the registry.'})

    def test_command_shared_with_another_extension_is_rejected(self):
        shared = REGISTRY_XML.replace(
            '<enum name="CL_NAME_SIZE"/>',
            '<enum name="CL_NAME_SIZE"/><command name="clCreateFromEGLImageKHR"/>')
        registry = build_registry(parse_xml(shared))
        with self.assertRaisesRegex(CommandExclusionError,
                                    'clCreateFromEGLImageKHR.*cl_khr_egl_image.*cl_khr_fp64'):
            select_test_commands(registry)

    def test_command_shared_with_a_core_version_is_rejected(self):
        shared = REGISTRY_XML.replace(
            '<command name="clSVMAlloc"/>',
            '<command name="clSVMAlloc"/><command name="clCreateFromEGLImageKHR"/>')
        registry = build_registry(parse_xml(shared))
        with self.assertRaisesRegex(CommandExclusionError,
                                    'clCreateFromEGLImageKHR.*CL_VERSION_2_0'):
            select_test_commands(registry)


if __name__ == '__main__':
    unittest.main()

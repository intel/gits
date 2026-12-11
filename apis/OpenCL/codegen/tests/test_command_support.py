# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

import unittest

from registry_fixture import build_test_registry

from command_support import ENABLED_COMMANDS, CommandSupportError, apply_command_support


class CommandSupportTest(unittest.TestCase):
    def test_commands_are_disabled_unless_listed(self):
        registry = build_test_registry(frozenset({'clCreateImage', 'clSVMFree'}))
        enabled = {command.name for command in registry.commands if command.enabled}
        self.assertEqual(enabled, {'clCreateImage', 'clSVMFree'})

    def test_applying_again_replaces_the_previous_selection(self):
        registry = build_test_registry(frozenset({'clCreateImage'}))
        apply_command_support(registry, frozenset({'clSVMFree'}))
        enabled = [command.name for command in registry.commands if command.enabled]
        self.assertEqual(enabled, ['clSVMFree'])

    def test_name_missing_from_the_registry_is_rejected(self):
        registry = build_test_registry()
        with self.assertRaisesRegex(CommandSupportError, 'clDoesNotExist'):
            apply_command_support(registry, frozenset({'clCreateImage', 'clDoesNotExist'}))

    def test_enabled_commands_is_a_set_of_names(self):
        self.assertIsInstance(ENABLED_COMMANDS, frozenset)
        for name in ENABLED_COMMANDS:
            self.assertRegex(name, r'^cl[A-Z]\w+$')


if __name__ == '__main__':
    unittest.main()

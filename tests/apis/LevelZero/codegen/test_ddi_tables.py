# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

import unittest
from dataclasses import replace

from spec_fixture import build_test_registry

from ddi_tables import ddi_tables


class DdiTablesTest(unittest.TestCase):
    def setUp(self):
        self.registry = build_test_registry()

    def tables(self, commands=None):
        return {(t.namespace, t.name): t for t in ddi_tables(commands or self.registry.commands)}

    def test_one_table_per_class(self):
        self.assertEqual(list(self.tables()), [
            ('ze', 'Device'), ('ze', 'Module'), ('ze', 'Mem'), ('ze', 'Driver'),
            ('ze', 'Global'), ('zet', 'Context')])

    def test_names_of_the_table(self):
        table = self.tables()[('zet', 'Context')]
        self.assertEqual((table.type, table.export),
                         ('zet_context_dditable_t', 'zetGetContextProcAddrTable'))
        self.assertEqual([e.member for e in table.entries], ['pfnActivateMetricGroups'])
        global_table = self.tables()[('ze', 'Global')]
        self.assertEqual((global_table.type, global_table.export),
                         ('ze_global_dditable_t', 'zeGetGlobalProcAddrTable'))
        self.assertEqual([e.member for e in global_table.entries], ['pfnInit'])

    def test_experimental_commands_have_a_table_of_their_own(self):
        commands = list(self.registry.commands)
        destroy = self.registry.command('zeModuleDestroy')
        commands[commands.index(destroy)] = replace(destroy, name='zeModuleDestroyExp2')
        tables = self.tables(commands)
        self.assertEqual([e.member for e in tables[('ze', 'ModuleExp')].entries],
                         ['pfnDestroyExp2'])
        self.assertEqual(tables[('ze', 'ModuleExp')].type, 'ze_module_exp_dditable_t')
        self.assertNotIn('pfnDestroyExp2',
                         [e.member for e in tables[('ze', 'Module')].entries])

    def test_acronyms_in_type_names(self):
        commands = [replace(self.registry.command('zeModuleDestroy'),
                            name='zeRTASBuilderDestroyExp', class_name='zeRTASBuilder')]
        table = ddi_tables(commands)[0]
        self.assertEqual((table.name, table.type, table.export),
                         ('RTASBuilderExp', 'ze_rtas_builder_exp_dditable_t',
                          'zeGetRTASBuilderExpProcAddrTable'))

    def test_entries_by_version(self):
        commands = list(self.registry.commands)
        for name, version in (('zeModuleGetKernelNames', '1.10'),
                              ('zeModuleGetFunctionPointer', '1.2')):
            command = self.registry.command(name)
            commands[commands.index(command)] = replace(command, version=version)
        groups = self.tables(commands)[('ze', 'Module')].entries_by_version()
        self.assertEqual([(version, [e.member for e in entries]) for version, entries in groups],
                         [((1, 0), ['pfnCreate', 'pfnDestroy', 'pfnGetNativeBinary']),
                          ((1, 2), ['pfnGetFunctionPointer']),
                          ((1, 10), ['pfnGetKernelNames'])])


if __name__ == '__main__':
    unittest.main()

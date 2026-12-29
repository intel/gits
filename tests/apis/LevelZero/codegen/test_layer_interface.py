# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Checks of the command identifiers and of how the generated command and structure classes
# copy each argument, against the specification metadata of the Level Zero loader.

import json
import shutil
import stat
import sys
import tempfile
import unittest
from dataclasses import replace
from pathlib import Path

CODEGEN_DIR = Path(__file__).resolve().parents[4] / 'apis' / 'LevelZero' / 'codegen'
sys.path.insert(0, str(CODEGEN_DIR))

from command_ids import (  # noqa: E402
    ID_LEVELZERO_BEGIN,
    CommandIdError,
    allocate_command_ids,
)
from command_support import resolve_command_support  # noqa: E402
from generator_helpers import enabled_commands  # noqa: E402
from generator_layer_interface import (  # noqa: E402
    command_id_name,
    command_members,
    constructor_params,
    generate_layer_interface_files,
    structure_classes,
    structure_types,
    written_params,
)
from intermediates import Command  # noqa: E402
from intermediates_creator import load_registry  # noqa: E402
from test_real_specification import INPUT_JSON_PATH  # noqa: E402


def _command(name: str, enabled: bool = True) -> Command:
    return Command(name=name, namespace='ze', class_name='ze', return_type='ze_result_t',
                   params=[], enabled=enabled)


class CommandIdsTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.path = Path(self.directory.name) / 'command_ids.json'

    def tearDown(self):
        self.directory.cleanup()

    def write(self, table) -> None:
        self.path.write_text(json.dumps(table), encoding='utf-8')

    def test_enabled_commands_are_appended_and_keep_their_numbers(self):
        self.write({'command_count': 0, 'command_ids': {}})
        first = allocate_command_ids([_command('zeInit'), _command('zeDriverGet', False)],
                                     self.path, assign=True)
        self.assertEqual(first, {'ID_ZEINIT': ID_LEVELZERO_BEGIN})
        second = allocate_command_ids([_command('zeDriverGet'), _command('zeInit')], self.path,
                                      assign=True)
        self.assertEqual(second, {'ID_ZEINIT': ID_LEVELZERO_BEGIN,
                                  'ID_ZEDRIVERGET': ID_LEVELZERO_BEGIN + 1})
        self.assertEqual(json.loads(self.path.read_text(encoding='utf-8'))['command_count'], 2)

    def test_numbers_of_commands_no_longer_enabled_stay_taken(self):
        self.write({'command_count': 1, 'command_ids': {'ID_ZEINIT': ID_LEVELZERO_BEGIN}})
        self.assertEqual(allocate_command_ids([_command('zeDriverGet')], self.path, assign=True),
                         {'ID_ZEINIT': ID_LEVELZERO_BEGIN,
                          'ID_ZEDRIVERGET': ID_LEVELZERO_BEGIN + 1})

    def test_a_table_that_cannot_be_updated_is_reported(self):
        self.write({'command_count': 0, 'command_ids': {}})
        self.path.chmod(stat.S_IREAD)
        try:
            # Nothing needs updating, so a table in a read-only tree is fine.
            self.assertEqual(allocate_command_ids([], self.path), {})
            with self.assertRaisesRegex(CommandIdError, 'cannot be updated'):
                allocate_command_ids([_command('zeInit')], self.path, assign=True)
        finally:
            self.path.chmod(stat.S_IREAD | stat.S_IWRITE)

    def test_a_command_without_a_number_fails_unless_numbers_are_assigned(self):
        self.write({'command_count': 0, 'command_ids': {}})
        with self.assertRaisesRegex(CommandIdError, 'ID_ZEINIT.*--assign-command-ids'):
            allocate_command_ids([_command('zeInit')], self.path)
        self.assertEqual(json.loads(self.path.read_text(encoding='utf-8')),
                         {'command_count': 0, 'command_ids': {}})

    def test_invalid_tables_are_refused(self):
        for table in ({'command_ids': {}},
                      {'command_count': 1, 'command_ids': {'ID_ZEINIT': ID_LEVELZERO_BEGIN + 1}},
                      {'command_count': -1, 'command_ids': {}}):
            with self.subTest(table):
                self.write(table)
                with self.assertRaises(CommandIdError):
                    allocate_command_ids([], self.path)


@unittest.skipUnless(INPUT_JSON_PATH.is_file(), f'{INPUT_JSON_PATH} has not been fetched')
class LayerInterfaceTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.registry = load_registry(INPUT_JSON_PATH)
        cls.capture, cls.structs = resolve_command_support(cls.registry)
        cls.structures = {s.name: s for s in structure_classes(cls.registry, cls.structs)}

    def members(self, command: str):
        cmd = self.registry.command(command)
        return {m.name: m for m in command_members(self.registry, cmd, self.capture[command])}

    def test_handles_the_command_returns_are_only_present_before_the_call(self):
        members = self.members('zeDeviceGet')
        self.assertEqual(members['m_pCount'].initializer, 'pCount, 1')
        self.assertEqual(members['m_phDevices'].initializer, 'Presence, phDevices')
        self.assertEqual(members['m_phDevices'].written,
                         'phDevices, (pCount ? static_cast<size_t>(*pCount) : 0)')
        self.assertIsNone(members['m_Return'].initializer)

    def test_structures_the_command_fills_copy_what_it_reads_before_the_call(self):
        members = self.members('zeDeviceGetProperties')
        self.assertEqual(members['m_pDeviceProperties'].initializer,
                         'pDeviceProperties, 1, CaptureScope::Read')
        self.assertEqual(members['m_pDeviceProperties'].written,
                         'pDeviceProperties, 1, CaptureScope::All')
        core = next(m for m in self.structures['zes_device_properties_t'].members
                    if m.name == 'm_core')
        self.assertTrue(core.written_only)

    def test_output_pointers_capture_presence_before_the_call(self):
        for command, param in (('zeMemAllocDevice', 'pptr'), ('zeMemGetAddressRange', 'pBase'),
                               ('zeModuleGetGlobalPointer', 'pptr'),
                               ('zeModuleGetFunctionPointer', 'pfnFunction'),
                               ('zeDriverGetExtensionFunctionAddress', 'ppFunctionAddress'),
                               ('zesDriverGetExtensionFunctionAddress', 'ppFunctionAddress')):
            with self.subTest(command):
                output = self.members(command)[f'm_{param}']
                self.assertEqual((output.type, output.initializer, output.written),
                                 ('OutputPointerArgument', f'Presence, {param}', param))

    def test_texts_the_driver_owns(self):
        names = self.members('zeModuleGetKernelNames')['m_pNames']
        self.assertEqual((names.type, names.initializer),
                         ('StringArrayArgument', 'Presence, pNames'))
        source = self.members('zeKernelGetSourceAttributes')['m_pString']
        self.assertEqual(source.initializer, 'Presence, (pString ? *pString : nullptr)')

    def test_parameters_of_the_constructor_and_of_capture_written(self):
        cmd = self.registry.command('zeMemAllocDevice')
        members = command_members(self.registry, cmd, self.capture[cmd.name])
        self.assertEqual([p.name for p in constructor_params(cmd, members)],
                         ['hContext', 'device_desc', 'size', 'alignment', 'hDevice', 'pptr'])
        self.assertEqual([p.name for p in written_params(cmd, members)], ['pptr'])

    def test_chains_use_the_structure_types_of_their_namespace(self):
        pnext = next(m for m in self.structures['zes_device_properties_t'].members
                     if m.name == 'm_pNext')
        self.assertEqual(pnext.type, 'ChainArgument<zes_structure_type_t>')
        self.assertEqual(self.members('zeDeviceGetRuntimeRequirements')['m_pObjDesc'].type,
                         'ChainArgument<ze_structure_type_t>')

    def test_structures_follow_those_they_hold(self):
        order = list(self.structures)
        self.assertLess(order.index('ze_device_uuid_t'), order.index('ze_device_properties_t'))
        self.assertLess(order.index('ze_device_properties_t'),
                        order.index('zes_device_properties_t'))
        self.assertTrue(self.structures['ze_group_count_t'].plain)

    def test_structure_types_of_structures_that_are_not_captured_are_refused(self):
        types = {t.name: t for t in structure_types(self.registry, self.structs)}
        self.assertEqual(set(types),
                         {'ze_structure_type_t', 'zet_structure_type_t', 'zes_structure_type_t'})
        self.assertIn(('ZE_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMPORT_FD',
                       'ze_external_memory_import_fd_t'),
                      types['ze_structure_type_t'].refused)
        self.assertIn(('ZE_STRUCTURE_TYPE_EXTERNAL_MEMMAP_SYSMEM_EXT_DESC',
                       'ze_external_memmap_sysmem_ext_desc_t'),
                      types['ze_structure_type_t'].refused)
        self.assertIn(('ZE_STRUCTURE_TYPE_DEVICE_PROPERTIES', 'ze_device_properties_t'),
                      types['ze_structure_type_t'].captured)

    def test_structures_held_as_bytes_have_no_numbers_as_wide_as_a_pointer(self):
        structs = dict(self.structs)
        name = 'ze_group_count_t'
        struct = self.registry.structs[name]
        widened = replace(struct, members=(replace(struct.members[0], type='size_t',
                                                   base_type='size_t'),) + struct.members[1:])
        registry = replace(self.registry, structs={**self.registry.structs, name: widened})
        with self.assertRaisesRegex(ValueError, 'groupCountX depends on the process'):
            structure_classes(registry, structs)

    def test_enabled_commands_are_numbered_from_zero(self):
        enabled = enabled_commands(self.registry.commands)
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)
            table = output / 'command_ids.json'
            shutil.copyfile(CODEGEN_DIR / 'command_ids.json', table)
            command_ids = allocate_command_ids(self.registry.commands, table)
            generate_layer_interface_files(self.registry, self.capture, self.structs,
                                           command_ids, output)
            header = (output / 'common' / 'layer_interface' / 'commandIndexAuto.h').read_text(
                encoding='utf-8')
        self.assertIn(f'COMMAND_INDEX_COUNT = {len(enabled)};', header)
        for index, command in enumerate(enabled):
            with self.subTest(command.name):
                self.assertIn(f'  case CommandId::{command_id_name(command)}:\n'
                              f'    return {index};\n', header)
                self.assertIn(f'    "{command.name}",\n', header)
        self.assertNotIn('ID_META_', header)


if __name__ == '__main__':
    unittest.main()

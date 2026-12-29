# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

import unittest

from spec_fixture import build_test_registry

from annotation_overrides import Override, OverrideError, OverrideKind
from command_support import (
    RETURN,
    ArgumentKind,
    HandleRole,
    Length,
    LengthKind,
    Unsupported,
    not_enabled_by_reason,
    resolve_command_support,
)
from intermediates import Direction, Range

PARAM_OVERRIDES = {
    ('zeMemFill', 'ptr'): Override(kind=OverrideKind.MEMORY, length='size'),
    ('zeMemFill', 'pattern'): Override(kind=OverrideKind.BYTES, length='pattern_size'),
    ('zeModuleGetNativeBinary', 'pModuleNativeBinary'):
        Override(kind=OverrideKind.BYTES, length='pSize', length_is_pointer=True),
    ('zeModuleGetFunctionPointer', 'pfnFunction'): Override(kind=OverrideKind.OPAQUE),
    ('zeMemMisspelled', 'pValues'):
        Override(range=Range(begin='0', end='pCount', end_is_pointer=True)),
}
MEMBER_OVERRIDES = {
    ('ze_module_desc_t', 'pInputModule'): Override(kind=OverrideKind.BYTES, length='inputSize'),
}


def resolve(param_overrides=None, member_overrides=None):
    registry = build_test_registry()
    commands, structs = resolve_command_support(
        registry, param_overrides={} if param_overrides is None else param_overrides,
        member_overrides={} if member_overrides is None else member_overrides)
    return registry, commands, structs


class AnnotationsOnlyTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.registry, cls.commands, cls.structs = resolve()

    def argument(self, command: str, name: str):
        return next(a for a in self.commands[command].arguments if a.name == name)

    def test_commands_enabled_from_annotations(self):
        for name in ('zeDeviceGet', 'zeDeviceGetProperties', 'zeDeviceCanAccessPeer',
                     'zeModuleDestroy', 'zeModuleGetKernelNames', 'zeMemEnqueue',
                     'zeDriverGetDefaultContext', 'zeInit', 'zetContextActivateMetricGroups'):
            with self.subTest(name):
                self.assertTrue(self.commands[name].enabled, self.commands[name].unsupported)
                self.assertTrue(self.registry.command(name).enabled)

    def test_array_with_range(self):
        argument = self.argument('zeDeviceGet', 'phDevices')
        self.assertEqual(argument.kind, ArgumentKind.HANDLE_ARRAY)
        self.assertEqual(argument.length,
                         Length(kind=LengthKind.RANGE, count='pCount', count_is_pointer=True))
        self.assertTrue(argument.optional)
        self.assertEqual(argument.direction, Direction.IN_OUT)
        count = self.argument('zeDeviceGet', 'pCount')
        self.assertEqual((count.kind, count.type, count.length.kind),
                         (ArgumentKind.ARRAY, 'uint32_t', LengthKind.SINGLE))

    def test_range_written_in_backticks(self):
        self.assertEqual(self.argument('zeMemEnqueue', 'pValues').length,
                         Length(kind=LengthKind.RANGE, count='numValues'))

    def test_handle_roles(self):
        self.assertEqual(self.argument('zeDeviceGet', 'phDevices').role, HandleRole.GET)
        self.assertEqual(self.argument('zeDeviceGet', 'hContext').role, HandleRole.USE)
        self.assertEqual(self.argument('zeModuleCreate', 'phModule').role, HandleRole.CREATE)
        self.assertEqual(self.argument('zeModuleDestroy', 'hModule').role, HandleRole.RELEASE)
        self.assertEqual(self.commands['zeDriverGetDefaultContext'].return_value.role,
                         HandleRole.GET)

    def test_aliased_handle(self):
        argument = self.argument('zetContextActivateMetricGroups', 'hContext')
        self.assertEqual((argument.kind, argument.type),
                         (ArgumentKind.HANDLE, 'zet_context_handle_t'))

    def test_typedef_of_a_byte_is_a_number(self):
        argument = self.argument('zeDeviceCanAccessPeer', 'value')
        self.assertEqual((argument.kind, argument.type), (ArgumentKind.ARRAY, 'uint8_t'))

    def test_extendable_structure(self):
        argument = self.argument('zeDeviceGetProperties', 'pDeviceProperties')
        self.assertEqual((argument.kind, argument.type),
                         (ArgumentKind.STRUCT_ARRAY, 'ze_device_properties_t'))
        members = {m.name: m for m in self.structs['ze_device_properties_t'].members}
        self.assertEqual(members['pNext'].kind, ArgumentKind.CHAIN)
        self.assertEqual((members['flags'].kind, members['flags'].type),
                         (ArgumentKind.VALUE, 'ze_device_property_flags_t'))
        self.assertEqual(members['name'].length, Length(kind=LengthKind.FIXED,
                                                        count='ZE_MAX_NAME'))
        self.assertFalse(self.structs['ze_device_properties_t'].is_plain)

    def test_texts(self):
        build_flags = {m.name: m for m in self.structs['ze_module_desc_t'].members}['pBuildFlags']
        self.assertEqual((build_flags.kind, build_flags.length.kind),
                         (ArgumentKind.STRING, LengthKind.NULL_TERMINATED))
        names = self.argument('zeModuleGetKernelNames', 'pNames')
        self.assertEqual((names.kind, names.length.count),
                         (ArgumentKind.STRING_ARRAY, 'pCount'))

    def test_plain_union(self):
        self.assertTrue(self.structs['ze_numbers_t'].is_plain)
        self.assertTrue(self.structs['ze_value_t'].enabled)
        self.assertTrue(self.structs['ze_value_t'].is_plain)

    def test_return_values(self):
        self.assertEqual(self.commands['zeInit'].return_value.name, RETURN)
        self.assertEqual(self.commands['zeInit'].return_value.type, 'ze_result_t')

    def test_bytes_without_length_are_not_captured(self):
        self.assertEqual(self.commands['zeModuleGetNativeBinary'].unsupported,
                         ((Unsupported.POINTER, 'pModuleNativeBinary'),))
        self.assertEqual(self.commands['zeMemFill'].unsupported,
                         ((Unsupported.POINTER, 'ptr'), (Unsupported.POINTER, 'pattern')))
        self.assertEqual(self.commands['zeModuleGetFunctionPointer'].unsupported,
                         ((Unsupported.POINTER, 'pfnFunction'),))

    def test_structure_member_gaps_reach_the_command(self):
        self.assertEqual(self.structs['ze_module_desc_t'].unsupported,
                         ((Unsupported.POINTER, 'pInputModule'),))
        self.assertEqual(self.commands['zeModuleCreate'].unsupported,
                         ((Unsupported.STRUCT, 'desc: ze_module_desc_t::pInputModule'),))
        self.assertFalse(self.registry.command('zeModuleCreate').enabled)

    def test_union_that_is_not_plain(self):
        self.assertEqual(self.commands['zeMemGetPointerValue'].unsupported,
                         ((Unsupported.STRUCT, 'pValue: ze_pointer_value_t::ptr'),))

    def test_unknown_annotation_and_type(self):
        self.assertEqual(self.commands['zeMemMisspelled'].unsupported,
                         ((Unsupported.ANNOTATION, 'pValues'),))
        self.assertEqual(self.commands['zeMemSetCallback'].unsupported,
                         ((Unsupported.TYPE, 'pfnCallback'),))

    def test_not_enabled_by_reason(self):
        self.assertEqual(not_enabled_by_reason(self.commands), {
            Unsupported.ANNOTATION: ['zeMemMisspelled'],
            Unsupported.POINTER: ['zeModuleGetNativeBinary', 'zeModuleGetFunctionPointer',
                                  'zeMemFill'],
            Unsupported.STRUCT: ['zeModuleCreate', 'zeMemGetPointerValue'],
            Unsupported.TYPE: ['zeMemSetCallback'],
        })


class OverridesTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.registry, cls.commands, cls.structs = resolve(PARAM_OVERRIDES, MEMBER_OVERRIDES)

    def argument(self, command: str, name: str):
        return next(a for a in self.commands[command].arguments if a.name == name)

    def test_overrides_enable_commands(self):
        for name in ('zeMemFill', 'zeModuleGetNativeBinary', 'zeModuleGetFunctionPointer',
                     'zeMemMisspelled', 'zeModuleCreate'):
            with self.subTest(name):
                self.assertTrue(self.commands[name].enabled, self.commands[name].unsupported)

    def test_memory(self):
        argument = self.argument('zeMemFill', 'ptr')
        self.assertEqual((argument.kind, argument.length),
                         (ArgumentKind.MEMORY, Length(kind=LengthKind.RANGE, count='size')))
        self.assertFalse(argument.release)

    def test_bytes(self):
        self.assertEqual(self.argument('zeModuleGetNativeBinary', 'pModuleNativeBinary').length,
                         Length(kind=LengthKind.RANGE, count='pSize', count_is_pointer=True))
        members = {m.name: m for m in self.structs['ze_module_desc_t'].members}
        self.assertEqual((members['pInputModule'].kind, members['pInputModule'].length.count),
                         (ArgumentKind.BYTES, 'inputSize'))

    def test_opaque_and_range(self):
        self.assertEqual(self.argument('zeModuleGetFunctionPointer', 'pfnFunction').kind,
                         ArgumentKind.OPAQUE)
        self.assertEqual(self.argument('zeMemMisspelled', 'pValues').length.count, 'pCount')


class OverrideCheckTest(unittest.TestCase):
    def assert_refused(self, param_overrides, message, member_overrides=None):
        with self.assertRaisesRegex(OverrideError, message):
            resolve(param_overrides, member_overrides)

    def test_unknown_names(self):
        self.assert_refused({('zeGone', 'x'): Override(release=True)}, 'no such command')
        self.assert_refused({('zeModuleDestroy', 'x'): Override(release=True)},
                            'no such member or parameter')
        self.assert_refused({}, 'no such structure',
                            {('ze_gone_t', 'x'): Override(kind=OverrideKind.OPAQUE)})

    def test_stale_overrides(self):
        self.assert_refused({('zeDeviceGet', 'phDevices'):
                             Override(range=Range(begin='0', end='pCount'))}, 'range by now')
        self.assert_refused({('zeModuleDestroy', 'hModule'): Override(release=True)},
                            r'\[release\] by now')

    def test_ill_formed_overrides(self):
        self.assert_refused({('zeMemFill', 'ptr'):
                             Override(kind=OverrideKind.MEMORY, length='gone')}, 'no sibling')
        self.assert_refused({('zeMemFill', 'size'): Override(kind=OverrideKind.MEMORY)},
                            'not a pointer')
        self.assert_refused({('zeMemFill', 'ptr'): Override(kind=OverrideKind.CUSTOM)},
                            'argument class')
        self.assert_refused({('zeMemFill', 'ptr'):
                             Override(kind=OverrideKind.MEMORY, argument='X')}, 'argument class')
        self.assert_refused({('zeMemFill', 'pattern'): Override(kind=OverrideKind.BYTES)},
                            'needs a length')


if __name__ == '__main__':
    unittest.main()

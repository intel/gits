# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

import copy
import unittest

from spec_fixture import CORE_OBJECTS, build_test_registry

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

    def test_process_local_values_are_not_captured(self):
        _, commands, _ = resolve({**PARAM_OVERRIDES,
                                  ('zeMemFill', 'size'): Override(process_local=True)},
                                 MEMBER_OVERRIDES)
        self.assertEqual(commands['zeMemFill'].unsupported, ((Unsupported.PROCESS, 'size'),))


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
                            'needs either a length or a size')
        self.assert_refused({('zeMemFill', 'ptr'):
                             Override(kind=OverrideKind.MEMORY, length='size', indirect=True)},
                            'only a bytes or text override is indirect')
        self.assert_refused({('zeMemFill', 'pattern'):
                             Override(kind=OverrideKind.BYTES, length='pattern_size',
                                      size='ZE_MAX_NAME')}, 'either a length or a size')
        self.assert_refused({('zeMemFill', 'pattern'):
                             Override(kind=OverrideKind.BYTES, size='ZE_GONE')},
                            'no constant "ZE_GONE"')
        self.assert_refused({('zeMemFill', 'ptr'):
                             Override(kind=OverrideKind.MEMORY, size='ZE_MAX_NAME')},
                            'only a bytes or text override has a size')
        self.assert_refused({('zeMemFill', 'ptr'):
                             Override(kind=OverrideKind.MEMORY, process_local=True)},
                            'not captured has no other override')


# Commands with an array of addresses, each with its own length, with text written to a
# buffer the application passes a pointer to or of a constant size, and with text and a
# structure declared as bytes.
ARRAY_OBJECTS = [
    {'type': 'function', 'class': '$xMem', 'name': 'RangesBarrier', 'return_type': 'ze_result_t',
     'version': '1.0', 'params': [
         {'type': 'uint32_t', 'name': 'numRanges', 'desc': '[in] count'},
         {'type': 'const size_t*', 'name': 'pRangeSizes',
          'desc': '[in][range(0, numRanges)] sizes'},
         {'type': 'const void**', 'name': 'pRanges', 'desc': '[in][range(0, numRanges)] ranges'},
     ]},
    {'type': 'function', 'class': '$xMem', 'name': 'GetText', 'return_type': 'ze_result_t',
     'version': '1.0', 'params': [
         {'type': 'uint32_t*', 'name': 'pSize', 'desc': '[in,out] size'},
         {'type': 'char**', 'name': 'pString', 'desc': '[in,out][optional] text'},
     ]},
    {'type': 'function', 'class': '$xMem', 'name': 'GetName', 'return_type': 'ze_result_t',
     'version': '1.0', 'params': [
         {'type': 'char*', 'name': 'pName', 'desc': '[in,out] name'},
     ]},
    {'type': 'function', 'class': '$xMem', 'name': 'Describe', 'return_type': 'ze_result_t',
     'version': '1.0', 'params': [
         {'type': 'const void*', 'name': 'pElement', 'desc': '[in] element'},
         {'type': 'const void*', 'name': 'pObjDesc', 'desc': '[in] described object'},
         {'type': 'void*', 'name': 'pResult', 'desc': '[out] result'},
     ]},
]

ARRAY_OVERRIDES = {
    ('zeMemRangesBarrier', 'pRanges'):
        Override(kind=OverrideKind.MEMORY_ARRAY, length='pRangeSizes'),
    ('zeMemGetText', 'pString'):
        Override(kind=OverrideKind.TEXT, length='pSize', length_is_pointer=True, indirect=True),
    ('zeMemGetName', 'pName'): Override(kind=OverrideKind.TEXT, size='ZE_MAX_NAME'),
    ('zeMemDescribe', 'pElement'): Override(kind=OverrideKind.STRING),
    ('zeMemDescribe', 'pObjDesc'): Override(kind=OverrideKind.CHAIN),
    ('zeMemDescribe', 'pResult'): Override(kind=OverrideKind.OPAQUE),
}


class ArrayOverridesTest(unittest.TestCase):
    def resolve(self, param_overrides):
        registry = build_test_registry(copy.deepcopy(CORE_OBJECTS) + ARRAY_OBJECTS)
        commands, _ = resolve_command_support(registry, param_overrides=param_overrides,
                                              member_overrides={})
        return commands

    def argument(self, commands, command: str, name: str):
        return next(a for a in commands[command].arguments if a.name == name)

    def test_not_captured_without_overrides(self):
        commands = self.resolve({})
        self.assertEqual(commands['zeMemRangesBarrier'].unsupported,
                         ((Unsupported.TYPE, 'pRanges'),))
        self.assertEqual(commands['zeMemGetText'].unsupported,
                         ((Unsupported.POINTER, 'pString'),))
        self.assertEqual(commands['zeMemGetName'].unsupported,
                         ((Unsupported.POINTER, 'pName'),))
        self.assertEqual(commands['zeMemDescribe'].unsupported,
                         ((Unsupported.POINTER, 'pElement'), (Unsupported.POINTER, 'pObjDesc'),
                          (Unsupported.POINTER, 'pResult')))

    def test_memory_array(self):
        commands = self.resolve(ARRAY_OVERRIDES)
        self.assertTrue(commands['zeMemRangesBarrier'].enabled)
        argument = self.argument(commands, 'zeMemRangesBarrier', 'pRanges')
        self.assertEqual((argument.kind, argument.length, argument.element_lengths),
                         (ArgumentKind.MEMORY_ARRAY,
                          Length(kind=LengthKind.RANGE, count='numRanges'), 'pRangeSizes'))

    def test_indirect_text(self):
        commands = self.resolve(ARRAY_OVERRIDES)
        self.assertTrue(commands['zeMemGetText'].enabled)
        argument = self.argument(commands, 'zeMemGetText', 'pString')
        self.assertEqual((argument.kind, argument.type, argument.indirect, argument.length),
                         (ArgumentKind.ARRAY, 'char', True,
                          Length(kind=LengthKind.RANGE, count='pSize', count_is_pointer=True)))
        self.assertTrue(argument.optional)

    def test_text_of_a_constant_size(self):
        commands = self.resolve(ARRAY_OVERRIDES)
        self.assertTrue(commands['zeMemGetName'].enabled)
        argument = self.argument(commands, 'zeMemGetName', 'pName')
        self.assertEqual((argument.kind, argument.type, argument.length),
                         (ArgumentKind.ARRAY, 'char',
                          Length(kind=LengthKind.FIXED, count='ZE_MAX_NAME')))

    def test_text_and_structure_declared_as_bytes(self):
        commands = self.resolve(ARRAY_OVERRIDES)
        self.assertTrue(commands['zeMemDescribe'].enabled)
        element = self.argument(commands, 'zeMemDescribe', 'pElement')
        self.assertEqual((element.kind, element.length.kind),
                         (ArgumentKind.STRING, LengthKind.NULL_TERMINATED))
        self.assertEqual(self.argument(commands, 'zeMemDescribe', 'pObjDesc').kind,
                         ArgumentKind.CHAIN)

    def test_string_and_chain_must_fit(self):
        with self.assertRaisesRegex(ValueError, 'that the command does not only read'):
            self.resolve({('zeMemDescribe', 'pResult'): Override(kind=OverrideKind.STRING)})
        with self.assertRaisesRegex(ValueError, 'not of a pointer to void'):
            self.resolve({('zeMemGetName', 'pName'): Override(kind=OverrideKind.CHAIN)})

    def test_lengths_must_be_an_array_with_the_same_range(self):
        with self.assertRaisesRegex(ValueError, '"numRanges" is not an array of numbers'):
            self.resolve({('zeMemRangesBarrier', 'pRanges'):
                          Override(kind=OverrideKind.MEMORY_ARRAY, length='numRanges')})

    def test_pointer_depth_must_fit(self):
        with self.assertRaisesRegex(ValueError, 'needs a pointer depth of 1'):
            self.resolve({('zeMemGetText', 'pString'):
                          Override(kind=OverrideKind.TEXT, length='pSize',
                                   length_is_pointer=True)})
        with self.assertRaisesRegex(ValueError, 'not of an array of addresses'):
            self.resolve({('zeMemRangesBarrier', 'pRangeSizes'):
                          Override(kind=OverrideKind.MEMORY_ARRAY, length='pRangeSizes')})


if __name__ == '__main__':
    unittest.main()

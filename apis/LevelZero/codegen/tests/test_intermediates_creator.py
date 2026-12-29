# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

import copy
import unittest

from spec_fixture import CORE_OBJECTS, TAGS, build_test_registry, make_spec

from intermediates import Direction, Range
from intermediates_creator import (
    SpecificationError,
    TagResolver,
    build_registry,
    parse_annotations,
    parse_type,
)


class TagResolverTest(unittest.TestCase):
    def test_lower_and_upper_case_tags(self):
        resolve = TagResolver(TAGS)
        self.assertEqual(resolve('$xCommandListAppendMemoryCopy'),
                         'zeCommandListAppendMemoryCopy')
        self.assertEqual(resolve('$X_STRUCTURE_TYPE_MODULE_DESC'), 'ZE_STRUCTURE_TYPE_MODULE_DESC')
        self.assertEqual(resolve('$t_metric_handle_t'), 'zet_metric_handle_t')
        self.assertEqual(resolve('$S_STRUCTURE_TYPE_PCI_PROPERTIES'),
                         'ZES_STRUCTURE_TYPE_PCI_PROPERTIES')

    def test_longer_tag_wins_and_quotes_are_dropped(self):
        self.assertEqual(TagResolver(TAGS)('Intel $OneApi Level-Zero'),
                         'Intel oneAPI Level-Zero')


class ParseTypeTest(unittest.TestCase):
    def test_pointers_and_const(self):
        self.assertEqual(parse_type('const void *'), ('const void*', 'void', 1, True))
        self.assertEqual(parse_type('ze_event_handle_t*'),
                         ('ze_event_handle_t*', 'ze_event_handle_t', 1, False))
        self.assertEqual(parse_type('void **'), ('void**', 'void', 2, False))
        self.assertEqual(parse_type('unsigned int'), ('unsigned int', 'unsigned int', 0, False))

    def test_const_pointer_is_refused(self):
        with self.assertRaises(SpecificationError):
            parse_type('void* const*')


class ParseAnnotationsTest(unittest.TestCase):
    def test_direction_flags_and_text(self):
        annotations, text = parse_annotations('[in][optional][release] handle of the context')
        self.assertEqual(annotations.direction, Direction.IN)
        self.assertTrue(annotations.optional)
        self.assertTrue(annotations.release)
        self.assertEqual(text, 'handle of the context')

    def test_in_out_written_either_way(self):
        self.assertEqual(parse_annotations('[in,out] x')[0].direction, Direction.IN_OUT)
        self.assertEqual(parse_annotations('[in][out] x')[0].direction, Direction.IN_OUT)
        with self.assertRaises(SpecificationError):
            parse_annotations('[in][in] x')

    def test_ranges(self):
        self.assertEqual(parse_annotations('[in][range(0, numWaitEvents)] x')[0].range,
                         Range(begin='0', end='numWaitEvents'))
        self.assertEqual(parse_annotations('[in,out][range(0, *pCount)] x')[0].range,
                         Range(begin='0', end='pCount', end_is_pointer=True))
        self.assertEqual(parse_annotations('[in][range(0, `numGeometries`)] x')[0].range,
                         Range(begin='0', end='numGeometries'))

    def test_value_range_is_no_array_range(self):
        annotations = parse_annotations('[in][range(0.0, 1.0)] red')[0]
        self.assertIsNone(annotations.range)
        self.assertEqual(annotations.unknown, ())

    def test_unknown_tags_are_kept(self):
        self.assertEqual(parse_annotations('[in,out][*pCount] x')[0].unknown, ('*pCount',))

    def test_description_without_annotations(self):
        annotations, text = parse_annotations('just text')
        self.assertIsNone(annotations.direction)
        self.assertEqual(text, 'just text')


class BuildRegistryTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.registry = build_test_registry()

    def test_function_names_join_class_and_name(self):
        names = [command.name for command in self.registry.commands]
        self.assertIn('zeDeviceGet', names)
        self.assertIn('zeInit', names)
        self.assertIn('zetContextActivateMetricGroups', names)
        self.assertEqual(self.registry.command('zetContextActivateMetricGroups').namespace, 'zet')

    def test_parameters_are_parsed(self):
        param = self.registry.command('zeDeviceGet').param('phDevices')
        self.assertEqual(param.type, 'ze_device_handle_t*')
        self.assertEqual(param.base_type, 'ze_device_handle_t')
        self.assertEqual(param.pointer_depth, 1)
        self.assertEqual(param.annotations.range,
                         Range(begin='0', end='pCount', end_is_pointer=True))
        self.assertEqual(param.declaration, 'ze_device_handle_t* phDevices')

    def test_member_arrays(self):
        member = self.registry.structs['ze_device_properties_t'].member('name')
        self.assertEqual((member.name, member.array_size), ('name', 'ZE_MAX_NAME'))
        self.assertEqual(member.declaration, 'char name[ZE_MAX_NAME]')

    def test_structure_types_come_from_the_enumeration(self):
        structs = self.registry.structs
        self.assertEqual(structs['ze_module_desc_t'].stypes, ('ZE_STRUCTURE_TYPE_MODULE_DESC',))
        self.assertEqual(structs['ze_renamed_ext_desc_t'].stype,
                         'ZE_STRUCTURE_TYPE_RENAMED_EXT_DESC')
        self.assertEqual(structs['ze_base_desc_t'].stypes, ())
        self.assertTrue(structs['ze_module_desc_t'].is_extendable)
        self.assertFalse(structs['ze_numbers_t'].is_extendable)

    def test_value_stype_is_initialized_with_comes_first(self):
        self.assertEqual(self.registry.structs['ze_device_properties_t'].stypes,
                         ('ZE_STRUCTURE_TYPE_DEVICE_PROPERTIES',
                          'ZE_STRUCTURE_TYPE_DEVICE_PROPERTIES_1_2'))
        types = self.registry.structure_types()
        self.assertIs(types['ZE_STRUCTURE_TYPE_DEVICE_PROPERTIES_1_2'],
                      self.registry.structs['ze_device_properties_t'])

    def test_aliases_and_typedefs_resolve(self):
        self.assertEqual(self.registry.resolve('zet_context_handle_t'), 'ze_context_handle_t')
        self.assertTrue(self.registry.is_handle('zet_context_handle_t'))
        self.assertEqual(self.registry.resolve('ze_bool_t'), 'uint8_t')

    def test_macros_may_repeat(self):
        self.assertEqual([macro.condition for macro in self.registry.macros
                          if macro.name == 'ZE_APICALL'], ['defined(_WIN32)', None])

    def test_deprecation_and_fail_value(self):
        self.assertEqual(self.registry.command('zeInit').deprecated.use, 'zeInitDrivers')
        command = self.registry.command('zeDriverGetDefaultContext')
        self.assertEqual((command.return_type, command.fail_value),
                         ('ze_context_handle_t', 'nullptr'))
        self.assertFalse(command.returns_result)

    def test_classes_and_environment_variables_are_ignored(self):
        self.assertNotIn('zeContext', self.registry.structs)


class BuildRegistryErrorTest(unittest.TestCase):
    def objects(self) -> list:
        return copy.deepcopy(CORE_OBJECTS)

    def test_structure_without_structure_type(self):
        objects = self.objects()
        objects.append({'type': 'struct', 'name': '$x_orphan_desc_t', 'desc': 'orphan',
                        'members': [{'type': '$x_structure_type_t', 'name': 'stype',
                                     'desc': '[in] stype'}]})
        with self.assertRaisesRegex(SpecificationError, 'ze_orphan_desc_t'):
            build_test_registry(objects)

    def test_structure_type_naming_no_structure(self):
        objects = self.objects()
        enum = next(o for o in objects if o.get('name') == '$x_structure_type_t')
        enum['etors'].append({'name': '$X_STRUCTURE_TYPE_GONE', 'value': '0x9',
                              'desc': '$x_gone_t'})
        with self.assertRaisesRegex(SpecificationError, 'ze_gone_t'):
            build_test_registry(objects)

    def test_duplicate_definitions(self):
        objects = self.objects()
        objects.append(copy.deepcopy(objects[5]))
        with self.assertRaisesRegex(SpecificationError, 'defined twice'):
            build_test_registry(objects)

    def test_unknown_object_type(self):
        with self.assertRaisesRegex(SpecificationError, 'Unknown object type'):
            build_test_registry([*self.objects(), {'type': 'template', 'name': 'x'}])

    def test_namespaces_with_different_tags(self):
        spec = make_spec()
        spec['configs'][1]['tags'] = {**TAGS, '$x': 'zz'}
        with self.assertRaisesRegex(SpecificationError, 'different tags'):
            build_registry(spec)


if __name__ == '__main__':
    unittest.main()

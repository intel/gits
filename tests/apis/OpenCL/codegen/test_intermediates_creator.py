# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

import unittest

from registry_fixture import (
    REGISTRY_XML,
    SUPPLEMENTARY_WITH_TOKENS_XML,
    build_test_registry,
    parse_xml,
)

from intermediates import Platform, TypeCategory
from intermediates_creator import RegistryError, build_registry, normalize_declaration


def registry_with(old: str, new: str):
    """Build a registry from the fixture with one piece of its XML replaced."""
    assert old in REGISTRY_XML, old
    return build_registry(parse_xml(REGISTRY_XML.replace(old, new)))


class NormalizeDeclarationTest(unittest.TestCase):
    def test_pointer_stars_attach_to_the_type(self):
        self.assertEqual(normalize_declaration('const  char **  names'), 'const char** names')
        self.assertEqual(normalize_declaration('void *user_data'), 'void* user_data')

    def test_array_and_parameter_list_spacing(self):
        self.assertEqual(normalize_declaration('void * svm_pointers [] , void *user_data'),
                         'void* svm_pointers[], void* user_data')


class TypesTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.registry = build_test_registry()

    def test_headers_are_not_types(self):
        self.assertEqual(self.registry.headers, ('stdint', 'd3d10.h', 'va/va.h'))
        self.assertNotIn('d3d10.h', self.registry.types)

    def test_categories(self):
        categories = {name: declared.category for name, declared in self.registry.types.items()}
        self.assertEqual(categories['void'], TypeCategory.BASE)
        self.assertEqual(categories['ID3D10Buffer'], TypeCategory.EXTERNAL)
        self.assertEqual(categories['cl_mem_flags'], TypeCategory.ALIAS)
        self.assertEqual(categories['cl_mem'], TypeCategory.HANDLE)
        self.assertEqual(categories['cl_icd_dispatch'], TypeCategory.OPAQUE_STRUCT)
        self.assertEqual(categories['cl_image_desc'], TypeCategory.STRUCT)

    def test_handle_keeps_its_struct_tag(self):
        self.assertEqual(self.registry.types['cl_command_queue'].struct_tag, '_cl_command_queue')

    def test_alias_chain_and_derived_queries(self):
        self.assertEqual(self.registry.alias_chain('cl_mem_flags'),
                         ['cl_mem_flags', 'cl_bitfield', 'cl_ulong', 'uint64_t'])
        self.assertTrue(self.registry.is_bitfield('cl_mem_flags'))
        self.assertFalse(self.registry.is_bitfield('cl_bitfield'))
        self.assertFalse(self.registry.is_bitfield('cl_mem_object_type'))
        self.assertTrue(self.registry.is_handle('cl_mem'))
        self.assertFalse(self.registry.is_handle('cl_uint'))

    def test_pointer_alias(self):
        egl_image = self.registry.types['CLeglImageKHR']
        self.assertEqual((egl_image.alias_of, egl_image.alias_pointer_depth), ('void', 1))

    def test_macros_are_kept_apart_from_types(self):
        self.assertEqual(set(self.registry.macros), {'CL_MAKE_VERSION', 'CL_TAG'})
        self.assertNotIn('CL_TAG', self.registry.types)

    def test_struct_members(self):
        members = self.registry.types['cl_image_desc'].members
        self.assertEqual([m.name for m in members],
                         ['image_type', 'image_width', 'host_data', 'name', None])
        self.assertEqual((members[2].type, members[2].base_type), ('const void*', 'void'))
        self.assertEqual((members[3].type, members[3].array_size), ('char', 'CL_NAME_SIZE'))
        self.assertEqual(members[3].declaration, 'char name[CL_NAME_SIZE]')
        self.assertEqual(members[4].declaration, 'union { cl_mem buffer; cl_mem mem_object; }')


class EnumsTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.registry = build_test_registry()

    def test_blocks(self):
        blocks = {block.name: block for block in self.registry.enum_blocks}
        self.assertEqual(list(blocks), ['Constants', 'ErrorCodes.0', 'cl_mem_flags'])
        self.assertTrue(blocks['cl_mem_flags'].is_bitmask)
        self.assertFalse(blocks['ErrorCodes.0'].is_bitmask)
        self.assertEqual((blocks['ErrorCodes.0'].range_start, blocks['ErrorCodes.0'].range_end),
                         ('0', '-999'))

    def test_values_skip_unused_ranges(self):
        values = {value.name: value for value in self.registry.enum_values()}
        self.assertEqual(len(values), 7)
        self.assertEqual(values['CL_INVALID_OPERATION'].c_value, '-59')
        self.assertEqual(values['CL_INVALID_OPERATION'].comment, 'Unsupported operation')
        self.assertEqual(values['CL_MEM_USE_HOST_PTR'].bitpos, 3)
        self.assertEqual(values['CL_MEM_USE_HOST_PTR'].c_value, '(1 << 3)')

    def test_duplicate_enum_is_rejected(self):
        with self.assertRaisesRegex(RegistryError, 'CL_SUCCESS.*more than once'):
            registry_with('<enum value="64" name="CL_NAME_SIZE"/>',
                          '<enum value="64" name="CL_SUCCESS"/>')


class CommandsTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.registry = build_test_registry()

    def test_every_command_is_parsed_in_registry_order(self):
        self.assertEqual(len(self.registry.commands), 14)
        self.assertEqual(self.registry.commands[0].name, 'clCreateContext')
        self.assertEqual(self.registry.commands[-1].name, 'clCreateFromEGLImageKHR')

    def test_plain_and_pointer_parameters(self):
        command = self.registry.command('clCreateImage')
        by_name = {param.name: param for param in command.params}
        self.assertEqual(by_name['flags'].type, 'cl_mem_flags')
        self.assertFalse(by_name['flags'].is_pointer)
        desc = by_name['image_desc']
        self.assertEqual((desc.type, desc.base_type, desc.pointer_depth, desc.is_const),
                         ('const cl_image_desc*', 'cl_image_desc', 1, True))
        self.assertEqual(desc.declaration, 'const cl_image_desc* image_desc')
        names = by_name['names']
        self.assertEqual((names.type, names.pointer_depth), ('const char**', 2))
        self.assertFalse(by_name['errcode_ret'].is_const)

    def test_callback_parameter(self):
        callback = self.registry.command('clCreateContext').params[1]
        self.assertTrue(callback.is_callback)
        self.assertTrue(callback.is_pointer)
        self.assertEqual(callback.name, 'pfn_notify')
        self.assertEqual(callback.base_type, 'void')
        self.assertEqual(callback.callback_params,
                         'const char* errinfo, const void* private_info, size_t cb, '
                         'void* user_data')
        self.assertEqual(callback.type,
                         'void (CL_CALLBACK*)(const char* errinfo, const void* private_info, '
                         'size_t cb, void* user_data)')
        self.assertEqual(callback.declaration,
                         'void (CL_CALLBACK* pfn_notify)(const char* errinfo, '
                         'const void* private_info, size_t cb, void* user_data)')

    def test_array_parameter(self):
        command = self.registry.command('clEnqueueSVMFree')
        array = command.params[2]
        self.assertEqual((array.declaration, array.type), ('void* svm_pointers[]', 'void*[]'))
        self.assertEqual((array.pointer_depth, array.is_array), (2, True))
        self.assertEqual(command.params[3].callback_params,
                         'cl_command_queue queue, cl_uint num_svm_pointers, '
                         'void* svm_pointers[], void* user_data')

    def test_return_values(self):
        self.assertTrue(self.registry.command('clSVMFree').return_value.is_void)
        alloc = self.registry.command('clSVMAlloc').return_value
        self.assertEqual((alloc.type, alloc.base_type, alloc.pointer_depth), ('void*', 'void', 1))
        self.assertFalse(alloc.is_void)
        self.assertEqual(self.registry.command('clCreateImage').return_value.type, 'cl_mem')

    def test_command_without_parameters(self):
        self.assertEqual(self.registry.command('clUnloadCompiler').params, [])

    def test_version_annotations(self):
        deprecated = self.registry.command('clUnloadCompiler')
        self.assertEqual(deprecated.prefix, 'CL_API_PREFIX__VERSION_1_1_DEPRECATED')
        self.assertTrue(deprecated.deprecated)
        current = self.registry.command('clReleaseContext')
        self.assertEqual((current.prefix, current.suffix), (None, 'CL_API_SUFFIX__VERSION_1_0'))
        self.assertFalse(current.deprecated)

    def test_unknown_command_lookup(self):
        with self.assertRaises(KeyError):
            self.registry.command('clDoesNotExist')

    def test_unknown_parameter_type_is_rejected(self):
        with self.assertRaisesRegex(RegistryError, 'clCreateFromEGLImageKHR.*cl_undeclared'):
            registry_with('<param><type>CLeglImageKHR</type>',
                          '<param><type>cl_undeclared</type>')

    def test_unsupported_declarator_is_rejected(self):
        with self.assertRaisesRegex(RegistryError, 'svm_pointers.*unsupported declarator'):
            registry_with('<name>svm_pointers</name>[]', '<name>svm_pointers</name>[4]')

    def test_unsupported_qualifier_is_rejected(self):
        with self.assertRaisesRegex(RegistryError, 'image_desc.*unsupported qualifiers'):
            registry_with('<param>const <type>cl_image_desc</type>*',
                          '<param>volatile <type>cl_image_desc</type>*')

    def test_function_pointer_without_callback_convention_is_rejected(self):
        with self.assertRaisesRegex(RegistryError, 'pfn_free_func.*unsupported declaration'):
            registry_with('void (CL_CALLBACK*                         '
                          '<name>pfn_free_func</name>)',
                          'void (*<name>pfn_free_func</name>)')

    def test_supplementary_callback_may_lack_the_callback_convention(self):
        registry = build_test_registry(supplementary_xml=SUPPLEMENTARY_WITH_TOKENS_XML)
        callback = registry.command('clCreateTokenTEST').params[1]
        self.assertTrue(callback.is_callback)
        self.assertEqual((callback.name, callback.base_type), ('notify', 'void'))
        self.assertEqual(callback.callback_params, 'cl_barrier_type_test type, void* user_data')
        self.assertEqual(callback.type, 'void (*)(cl_barrier_type_test type, void* user_data)')
        self.assertEqual(callback.declaration,
                         'void (*notify)(cl_barrier_type_test type, void* user_data)')

    def test_duplicate_command_is_rejected(self):
        with self.assertRaisesRegex(RegistryError, 'clSVMFree.*more than once'):
            registry_with('<name>clSVMAlloc</name>', '<name>clSVMFree</name>')


class ProvenanceTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.registry = build_test_registry()

    def test_features_and_extensions(self):
        self.assertEqual([f.number for f in self.registry.features], ['1.0', '2.0'])
        self.assertEqual(self.registry.features[1].commands,
                         ('clGetExtensionFunctionAddressForPlatform', 'clEnqueueSVMFree',
                          'clSVMFree', 'clSVMAlloc'))
        extensions = {e.name: e for e in self.registry.extensions}
        self.assertEqual(len(extensions), 5)
        self.assertTrue(extensions['cl_khr_command_buffer_mutable_dispatch'].experimental)
        self.assertEqual(extensions['cl_khr_command_buffer_mutable_dispatch'].depends,
                         'cl_khr_command_buffer')
        self.assertEqual(extensions['cl_khr_egl_image'].promoted_to, 'CL_VERSION_9_9')
        self.assertEqual(extensions['cl_khr_fp64'].commands, ())

    def test_require_blocks_keep_their_comments_and_conditions(self):
        requires = self.registry.features[0].requires
        self.assertEqual(requires[0].types, ('cl_context',))
        self.assertEqual(requires[1].comment, 'cl_mem_flags')
        self.assertEqual(requires[1].enums, ('CL_MEM_READ_WRITE', 'CL_MEM_USE_HOST_PTR'))
        d3d10 = self.registry.extensions[0]
        self.assertEqual(d3d10.requires[1].condition, 'defined(_WIN32)')

    def test_core_command(self):
        command = self.registry.command('clSVMAlloc')
        self.assertTrue(command.is_core)
        self.assertEqual((command.feature, command.version), ('CL_VERSION_2_0', '2.0'))
        self.assertEqual(command.extensions, ())
        self.assertFalse(command.experimental)

    def test_extension_command(self):
        command = self.registry.command('clCreateFromEGLImageKHR')
        self.assertFalse(command.is_core)
        self.assertIsNone(command.version)
        self.assertEqual(command.extensions, ('cl_khr_egl_image',))
        self.assertFalse(command.experimental)
        self.assertTrue(self.registry.command('clUpdateMutableCommandsKHR').experimental)

    def test_platform_follows_external_headers(self):
        platforms = {command.name: command.platform for command in self.registry.commands}
        self.assertEqual(platforms['clCreateFromD3D10BufferKHR'], Platform.WINDOWS)
        self.assertEqual(platforms['clCreateFromVA_APIMediaSurfaceINTEL'], Platform.LINUX)
        self.assertEqual(platforms['clCreateFromEGLImageKHR'], Platform.ALL)
        self.assertEqual(platforms['clCreateImage'], Platform.ALL)

    def test_platform_is_inherited_from_the_extension(self):
        # Takes OpenCL types only, but belongs to an extension that needs <d3d10.h>.
        command = self.registry.command('clGetDeviceIDsFromD3D10KHR')
        self.assertEqual(command.platform, Platform.WINDOWS)

    def test_command_outside_any_version_or_extension_is_rejected(self):
        with self.assertRaisesRegex(RegistryError, 'clSVMAlloc.*not required by any'):
            registry_with('<command name="clSVMAlloc"/>', '')

    def test_undefined_required_command_is_rejected(self):
        with self.assertRaisesRegex(RegistryError, 'undefined command "clMissing"'):
            registry_with('<command name="clSVMAlloc"/>', '<command name="clMissing"/>')

    def test_command_in_two_core_versions_is_rejected(self):
        with self.assertRaisesRegex(RegistryError, 'clSVMFree.*both'):
            registry_with('<command name="clUnloadCompiler"/>',
                          '<command name="clUnloadCompiler"/><command name="clSVMFree"/>')

    def test_unknown_external_header_is_rejected(self):
        with self.assertRaisesRegex(RegistryError, 'no platform is known.*metal.h'):
            registry_with('name="ID3D10Buffer" requires="d3d10.h"',
                          'name="ID3D10Buffer" requires="metal.h"')

    def test_extension_not_supported_for_opencl_is_rejected(self):
        with self.assertRaisesRegex(RegistryError, 'cl_khr_fp64.*supported="disabled"'):
            registry_with('<extension name="cl_khr_fp64" revision="1.0.0" supported="opencl">',
                          '<extension name="cl_khr_fp64" revision="1.0.0" supported="disabled">')

    def test_unexpected_element_is_rejected(self):
        with self.assertRaisesRegex(RegistryError, 'unexpected <alias>'):
            registry_with('<command name="clSVMAlloc"/>',
                          '<command name="clSVMAlloc"/><alias name="clSVMAlloc"/>')

    def test_wrong_root_element_is_rejected(self):
        with self.assertRaisesRegex(RegistryError, '<registry>'):
            build_registry(parse_xml('<other/>'))


if __name__ == '__main__':
    unittest.main()

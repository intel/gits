# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

import unittest

from registry_fixture import (
    REGISTRY_WITH_CAPTURE_XML,
    build_test_registry,
    capture_test_commands,
    select_test_commands,
)

from command_support import (
    ArgumentKind,
    Unsupported,
    not_enabled_by_reason,
    resolve_command_support,
    stream_type,
)
from handle_metadata import RETURN, HandleMetadataError, HandleRole
from info_query_metadata import InfoQueryMetadataError, InfoValue, InfoValueKind
from pointer_metadata import (
    LengthSourceKind,
    PointerDirection,
    PointerMetadata,
    PointerMetadataError,
)


def pointer(direction: PointerDirection, kind: LengthSourceKind, **kwargs) -> PointerMetadata:
    return PointerMetadata(direction=direction, kind=kind, **kwargs)


IN, OUT = PointerDirection.IN, PointerDirection.OUT

CONTEXT_PROPERTIES = {
    ('clCreateContext', 'properties'): pointer(IN, LengthSourceKind.ZERO_TERMINATED_LIST),
}
CREATES_CONTEXT = {('clCreateContext', RETURN): HandleRole.CREATE}
WRITTEN_BUFFER = {
    ('clEnqueueWriteBuffer', 'ptr'): pointer(IN, LengthSourceKind.SIBLING_PARAM,
                                             length_param='size'),
}


class CommandSupportTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.registry = build_test_registry(registry_xml=REGISTRY_WITH_CAPTURE_XML)
        cls.selection = select_test_commands(cls.registry)

    def capture(self, **metadata):
        return capture_test_commands(self.registry, self.selection, **metadata)

    def enabled(self, **metadata) -> set[str]:
        self.capture(**metadata)
        return {command.name for command in self.registry.commands if command.enabled}

    def unsupported(self, name: str, **metadata) -> list[tuple[Unsupported, str]]:
        return list(self.capture(**metadata)[name].unsupported)

    def argument(self, command: str, name: str, **metadata):
        entry = self.capture(**metadata)[command]
        if name == RETURN:
            return entry.return_value
        return next(argument for argument in entry.arguments if argument.name == name)

    def test_command_whose_declaration_says_everything_is_enabled(self):
        self.assertEqual(self.enabled(), {'clReleaseContext', 'clUnloadCompiler'})

    def test_command_is_enabled_once_its_metadata_is_complete(self):
        self.assertNotIn('clCreateContext', self.enabled(pointer_params=CONTEXT_PROPERTIES))
        self.assertNotIn('clCreateContext', self.enabled(roles=CREATES_CONTEXT))
        self.assertIn('clCreateContext',
                      self.enabled(pointer_params=CONTEXT_PROPERTIES, roles=CREATES_CONTEXT))

    def test_resolving_again_replaces_the_previous_result(self):
        self.enabled(pointer_params=CONTEXT_PROPERTIES, roles=CREATES_CONTEXT)
        self.assertNotIn('clCreateContext', self.enabled())

    def test_command_that_is_not_intercepted_is_not_enabled(self):
        commands = [c for c in self.selection.intercepted if c.name != 'clUnloadCompiler']
        capture = resolve_command_support(self.registry, commands,
                                          supported_extensions=frozenset(),
                                          supported_commands=frozenset(), pointer_params={},
                                          roles={}, info_queries={}, gl_object_params={})
        self.assertNotIn('clUnloadCompiler', capture)
        self.assertFalse(self.registry.command('clUnloadCompiler').enabled)
        self.assertTrue(self.registry.command('clReleaseContext').enabled)

    def test_command_of_an_extension_needs_the_extension(self):
        name = 'clGetDeviceIDsFromD3D10KHR'
        self.assertEqual(self.unsupported(name),
                         [(Unsupported.EXTENSION, 'cl_khr_d3d10_sharing')])
        self.assertIn(name, self.enabled(
            supported_extensions=frozenset({'cl_khr_d3d10_sharing'})))

    def test_supported_extension_does_not_replace_metadata(self):
        self.assertEqual(
            self.unsupported('clCreateFromD3D10BufferKHR',
                             supported_extensions=frozenset({'cl_khr_d3d10_sharing'})),
            [(Unsupported.POINTER, 'resource'), (Unsupported.HANDLE, RETURN)])

    def test_unknown_supported_extension_is_rejected(self):
        with self.assertRaisesRegex(ValueError, 'cl_khr_unknown'):
            self.capture(supported_extensions=frozenset({'cl_khr_unknown'}))

    def test_supported_command_needs_no_extension(self):
        name = 'clGetDeviceIDsFromD3D10KHR'
        self.assertIn(name, self.enabled(supported_commands=frozenset({name})))
        # The other commands of its extension are not supported with it.
        self.assertEqual(
            self.unsupported('clCreateFromD3D10BufferKHR', supported_commands=frozenset({name}))[0],
            (Unsupported.EXTENSION, 'cl_khr_d3d10_sharing'))

    def test_unknown_supported_command_is_rejected(self):
        with self.assertRaisesRegex(ValueError, 'clUnknownTEST'):
            self.capture(supported_commands=frozenset({'clUnknownTEST'}))

    def test_what_a_command_lacks_is_named(self):
        self.assertEqual(self.unsupported('clSVMFree'), [(Unsupported.POINTER, 'svm_pointer')])
        self.assertEqual(self.unsupported('clSVMAlloc'), [(Unsupported.RETURN, 'void*')])
        self.assertEqual(self.unsupported('clCreateImage'),
                         [(Unsupported.POINTER, 'image_desc'), (Unsupported.POINTER, 'names'),
                          (Unsupported.HANDLE, RETURN)])

    def test_pointer_to_a_struct_is_not_captured(self):
        metadata = {('clCreateImage', 'image_desc'): pointer(IN, LengthSourceKind.SINGLE_ELEMENT)}
        self.assertIn((Unsupported.TYPE, 'image_desc'),
                      self.unsupported('clCreateImage', pointer_params=metadata))

    def test_pointer_to_pointers_is_not_captured_as_an_array(self):
        metadata = {('clCreateImage', 'names'): pointer(IN, LengthSourceKind.SINGLE_ELEMENT)}
        self.assertIn((Unsupported.TYPE, 'names'),
                      self.unsupported('clCreateImage', pointer_params=metadata))

    def test_memory_of_no_type_needs_its_length(self):
        metadata = {('clSVMFree', 'svm_pointer'): pointer(IN, LengthSourceKind.SINGLE_ELEMENT)}
        self.assertEqual(self.unsupported('clSVMFree', pointer_params=metadata),
                         [(Unsupported.TYPE, 'svm_pointer')])

    def test_values_and_handles(self):
        arguments = self.capture()['clReleaseContext']
        self.assertEqual([(a.name, a.kind, a.type, a.role) for a in arguments.arguments],
                         [('context', ArgumentKind.HANDLE, 'cl_context', HandleRole.RELEASE)])
        self.assertEqual(arguments.return_value.kind, ArgumentKind.VALUE)
        self.assertEqual(arguments.return_value.type, 'cl_int')
        self.assertIsNone(self.capture()['clSVMFree'].return_value)

    def test_arguments_of_a_created_object(self):
        metadata = {'pointer_params': CONTEXT_PROPERTIES, 'roles': CREATES_CONTEXT}
        entry = self.capture(**metadata)['clCreateContext']
        self.assertEqual([(a.name, a.kind, a.type) for a in entry.arguments],
                         [('properties', ArgumentKind.ARRAY, 'cl_uint'),
                          ('pfn_notify', ArgumentKind.POINTER, None),
                          ('user_data', ArgumentKind.POINTER, None),
                          ('errcode_ret', ArgumentKind.ARRAY, 'cl_int')])
        self.assertTrue(entry.arguments[3].pointer.written_on_failure)
        created = entry.return_value
        self.assertEqual((created.kind, created.type, created.role),
                         (ArgumentKind.HANDLE, 'cl_context', HandleRole.CREATE))

    def test_arguments_of_an_enqueued_command(self):
        entry = self.capture(pointer_params=WRITTEN_BUFFER)['clEnqueueWriteBuffer']
        self.assertTrue(entry.enabled)
        self.assertEqual(
            [(a.name, a.kind, a.type, a.role) for a in entry.arguments],
            [('command_queue', ArgumentKind.HANDLE, 'cl_command_queue', HandleRole.LOOKUP),
             ('buffer', ArgumentKind.HANDLE, 'cl_mem', HandleRole.LOOKUP),
             # A size_t is 64 bits wide in a stream.
             ('size', ArgumentKind.VALUE, 'uint64_t', None),
             ('ptr', ArgumentKind.ARRAY, 'uint8_t', None),
             ('num_events_in_wait_list', ArgumentKind.VALUE, 'cl_uint', None),
             ('event_wait_list', ArgumentKind.HANDLE_ARRAY, 'cl_event', HandleRole.LOOKUP),
             ('event', ArgumentKind.HANDLE_ARRAY, 'cl_event', HandleRole.CREATE)])

    def test_type_whose_width_depends_on_the_process_is_held_in_64_bits(self):
        self.assertEqual(stream_type('size_t', self.registry), 'uint64_t')
        self.assertEqual(stream_type('size_t', self.registry, 'const size_t'), 'uint64_t')
        self.assertEqual(stream_type('cl_mem_flags', self.registry), 'cl_mem_flags')
        self.assertEqual(stream_type('cl_uint', self.registry, 'const cl_uint'), 'const cl_uint')

    def test_custom_argument_consumes_the_parameters_it_captures(self):
        metadata = {('clEnqueueSVMFree', 'svm_pointers'): pointer(
            IN, LengthSourceKind.CUSTOM, argument='PointerArrayArgument',
            captured_with=('num_svm_pointers',), consumes=('num_svm_pointers',))}
        entry = self.capture(pointer_params=metadata)['clEnqueueSVMFree']
        self.assertTrue(entry.enabled)
        self.assertEqual([(a.name, a.kind, a.type) for a in entry.arguments],
                         [('command_queue', ArgumentKind.HANDLE, 'cl_command_queue'),
                          ('svm_pointers', ArgumentKind.CUSTOM, 'PointerArrayArgument'),
                          ('pfn_free_func', ArgumentKind.POINTER, None),
                          ('user_data', ArgumentKind.POINTER, None)])

    def test_query_command_is_enabled_once_its_values_are_described(self):
        self.assertEqual(self.unsupported('clGetContextInfo'),
                         [(Unsupported.POINTER, 'param_value'),
                          (Unsupported.POINTER, 'param_value_size_ret')])
        values = {'CL_NAME_SIZE': InfoValue(kind=InfoValueKind.HANDLES,
                                            handle_type='cl_command_queue')}
        entry = self.capture(info_queries={'clGetContextInfo': values})['clGetContextInfo']
        self.assertTrue(entry.enabled)
        self.assertEqual(entry.info_query, values)
        self.assertEqual([(a.name, a.kind, a.type) for a in entry.arguments[3:]],
                         [('param_value', ArgumentKind.INFO_QUERY, None),
                          ('param_value_size_ret', ArgumentKind.ARRAY, 'uint64_t')])
        self.assertIsNone(self.capture()['clReleaseContext'].info_query)

    def test_metadata_that_does_not_fit_the_registry_is_rejected(self):
        with self.assertRaisesRegex(PointerMetadataError, 'clDoesNotExist'):
            self.capture(pointer_params={
                ('clDoesNotExist', 'ptr'): pointer(IN, LengthSourceKind.NULL_TERMINATED)})
        with self.assertRaisesRegex(HandleMetadataError, 'clSVMAlloc does not return a handle'):
            self.capture(roles={('clSVMAlloc', RETURN): HandleRole.CREATE})
        with self.assertRaisesRegex(InfoQueryMetadataError, 'clReleaseContext'):
            self.capture(info_queries={'clReleaseContext': {}})

    def test_commands_are_counted_by_the_first_thing_they_lack(self):
        by_reason = not_enabled_by_reason(self.capture())
        self.assertEqual(list(by_reason), [Unsupported.EXTENSION, Unsupported.POINTER,
                                           Unsupported.RETURN])
        self.assertEqual(len(by_reason[Unsupported.EXTENSION]), 4)
        self.assertEqual(by_reason[Unsupported.RETURN], ['clSVMAlloc'])
        self.assertIn('clCreateImage', by_reason[Unsupported.POINTER])
        self.assertEqual(sum(len(names) for names in by_reason.values()) + 2,
                         len(self.selection.intercepted))


if __name__ == '__main__':
    unittest.main()

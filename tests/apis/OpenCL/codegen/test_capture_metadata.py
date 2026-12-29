# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

import unittest

from registry_fixture import REGISTRY_WITH_CAPTURE_XML, build_test_registry

from gl_object_metadata import (
    GlObject,
    GlObjectMetadataError,
    GlObjectParam,
    check_gl_object_metadata,
)
from handle_metadata import (
    RETURN,
    HandleMetadataError,
    HandleRole,
    check_handle_metadata,
    handle_roles,
)
from info_query_metadata import (
    InfoQueryMetadataError,
    InfoValue,
    InfoValueKind,
    check_info_query_metadata,
)
from pointer_metadata import (
    LengthSourceKind,
    PointerDirection,
    PointerMetadata,
    PointerMetadataError,
    check_pointer_metadata,
    consumed_params,
    pointer_metadata,
)

IN, OUT = PointerDirection.IN, PointerDirection.OUT


def pointer(direction: PointerDirection, kind: LengthSourceKind, **kwargs) -> PointerMetadata:
    return PointerMetadata(direction=direction, kind=kind, **kwargs)


class MetadataTestCase(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.registry = build_test_registry(registry_xml=REGISTRY_WITH_CAPTURE_XML)


class PointerRulesTest(MetadataTestCase):
    def resolve(self, name: str, queries: frozenset[str] = frozenset(), entries=None):
        return pointer_metadata(self.registry.command(name), queries, entries or {})

    def test_callback_and_the_data_passed_back_to_it(self):
        resolved = self.resolve('clCreateContext')
        self.assertEqual(resolved['pfn_notify'], pointer(IN, LengthSourceKind.CALLBACK))
        self.assertEqual(resolved['user_data'], pointer(IN, LengthSourceKind.OPAQUE))

    def test_pointer_that_only_resembles_callback_data_is_unresolved(self):
        self.assertNotIn('svm_pointer', self.resolve('clSVMFree'))

    def test_error_code_is_written_on_failure_too(self):
        self.assertEqual(self.resolve('clCreateContext')['errcode_ret'],
                         pointer(OUT, LengthSourceKind.SINGLE_ELEMENT, written_on_failure=True))

    def test_wait_list_and_event(self):
        resolved = self.resolve('clEnqueueWriteBuffer')
        self.assertEqual(resolved['event_wait_list'],
                         pointer(IN, LengthSourceKind.SIBLING_PARAM,
                                 length_param='num_events_in_wait_list'))
        self.assertEqual(resolved['event'], pointer(OUT, LengthSourceKind.SINGLE_ELEMENT))
        self.assertNotIn('ptr', resolved)

    def test_query_parameters_are_resolved_for_described_queries_only(self):
        self.assertEqual(self.resolve('clGetContextInfo'), {})
        resolved = self.resolve('clGetContextInfo', frozenset({'clGetContextInfo'}))
        self.assertEqual(resolved['param_value'],
                         pointer(OUT, LengthSourceKind.INFO_QUERY,
                                 length_param='param_value_size',
                                 count_param='param_value_size_ret'))
        self.assertEqual(resolved['param_value_size_ret'],
                         pointer(OUT, LengthSourceKind.SINGLE_ELEMENT))

    def test_entry_takes_precedence_over_a_rule(self):
        entry = pointer(OUT, LengthSourceKind.OPAQUE)
        resolved = self.resolve('clEnqueueWriteBuffer',
                                entries={('clEnqueueWriteBuffer', 'event'): entry})
        self.assertEqual(resolved['event'], entry)

    def test_consumed_parameters(self):
        entry = pointer(IN, LengthSourceKind.CUSTOM, argument='PointerArrayArgument',
                        captured_with=('num_svm_pointers', 'user_data'),
                        consumes=('num_svm_pointers',))
        resolved = self.resolve('clEnqueueSVMFree',
                                entries={('clEnqueueSVMFree', 'svm_pointers'): entry})
        self.assertEqual(consumed_params(resolved), frozenset({'num_svm_pointers'}))


class PointerEntriesTest(MetadataTestCase):
    def check(self, command: str, param: str, metadata: PointerMetadata) -> None:
        check_pointer_metadata(self.registry, {(command, param): metadata})

    def test_valid_entries_are_accepted(self):
        self.check('clEnqueueWriteBuffer', 'ptr',
                   pointer(IN, LengthSourceKind.SIBLING_PARAM, length_param='size',
                           condition='size > 0'))
        self.check('clGetContextInfo', 'param_value',
                   pointer(OUT, LengthSourceKind.SIBLING_PARAM, length_param='param_value_size',
                           count_param='param_value_size_ret'))
        self.check('clCreateContext', 'properties', pointer(IN, LengthSourceKind.CUSTOM,
                                                            argument='PropertiesArgument'))
        self.check('clEnqueueWriteBuffer', 'ptr', pointer(IN, LengthSourceKind.FIXED_COUNT,
                                                          count=3))
        self.check('clEnqueueWriteBuffer', 'ptr',
                   pointer(IN, LengthSourceKind.CUSTOM, argument='SvmOrHostPointerArgument',
                           bytes_read='size'))

    def test_unknown_command_or_parameter_is_rejected(self):
        with self.assertRaisesRegex(PointerMetadataError, 'clDoesNotExist is not a command'):
            self.check('clDoesNotExist', 'ptr', pointer(IN, LengthSourceKind.NULL_TERMINATED))
        with self.assertRaisesRegex(PointerMetadataError, "no parameter 'pointer'"):
            self.check('clSVMFree', 'pointer', pointer(IN, LengthSourceKind.OPAQUE))

    def test_a_returned_pointer_is_captured_as_its_value(self):
        self.check('clSVMAlloc', RETURN, pointer(OUT, LengthSourceKind.OPAQUE))
        with self.assertRaisesRegex(PointerMetadataError, 'does not return a pointer'):
            self.check('clEnqueueWriteBuffer', RETURN, pointer(OUT, LengthSourceKind.OPAQUE))
        with self.assertRaisesRegex(PointerMetadataError, 'as its value only'):
            self.check('clSVMAlloc', RETURN, pointer(OUT, LengthSourceKind.SINGLE_ELEMENT))

    def test_parameter_that_is_not_a_pointer_is_rejected(self):
        with self.assertRaisesRegex(PointerMetadataError, 'clSVMAlloc.size is not a pointer'):
            self.check('clSVMAlloc', 'size', pointer(IN, LengthSourceKind.OPAQUE))

    def test_writing_through_a_pointer_to_const_is_rejected(self):
        with self.assertRaisesRegex(PointerMetadataError, 'const data'):
            self.check('clEnqueueWriteBuffer', 'ptr', pointer(OUT, LengthSourceKind.OPAQUE))

    def test_length_must_be_another_parameter_passed_by_value(self):
        for length_param in (None, 'length', 'ptr', 'event'):
            with self.assertRaises(PointerMetadataError, msg=length_param):
                self.check('clEnqueueWriteBuffer', 'ptr',
                           pointer(IN, LengthSourceKind.SIBLING_PARAM,
                                   length_param=length_param))

    def test_count_of_a_written_array_is_reported_through_a_pointer(self):
        with self.assertRaises(PointerMetadataError):
            self.check('clGetContextInfo', 'param_value',
                       pointer(OUT, LengthSourceKind.SIBLING_PARAM,
                               length_param='param_value_size', count_param='param_value_size'))
        for count_param in (None, 'param_value_size'):
            with self.assertRaises(PointerMetadataError, msg=count_param):
                self.check('clGetContextInfo', 'param_value',
                           pointer(OUT, LengthSourceKind.INFO_QUERY,
                                   length_param='param_value_size', count_param=count_param))

    def test_array_written_whole_has_no_count(self):
        self.check('clGetContextInfo', 'param_value',
                   pointer(OUT, LengthSourceKind.SIBLING_PARAM, length_param='param_value_size'))

    def test_fields_of_another_kind_are_rejected(self):
        for metadata in (
                pointer(IN, LengthSourceKind.NULL_TERMINATED, length_param='size'),
                pointer(IN, LengthSourceKind.SIBLING_PARAM, length_param='size',
                        count_param='event'),
                pointer(IN, LengthSourceKind.NULL_TERMINATED, condition='size > 0'),
                pointer(IN, LengthSourceKind.NULL_TERMINATED, argument='TextArgument'),
                pointer(IN, LengthSourceKind.NULL_TERMINATED, handles=True),
                pointer(IN, LengthSourceKind.CUSTOM),
                pointer(IN, LengthSourceKind.NULL_TERMINATED, count=3),
                pointer(IN, LengthSourceKind.FIXED_COUNT),
                pointer(IN, LengthSourceKind.FIXED_COUNT, count=0),
                pointer(OUT, LengthSourceKind.FIXED_COUNT, count=3),
                pointer(IN, LengthSourceKind.FIXED_COUNT, count=3, length_param='size'),
                pointer(IN, LengthSourceKind.CUSTOM, argument='TextArgument',
                        captured_with=('length',)),
                pointer(IN, LengthSourceKind.CUSTOM, argument='TextArgument',
                        consumes=('size',)),
                pointer(IN, LengthSourceKind.CUSTOM, argument='TextArgument',
                        bytes_read='size'),
                pointer(IN, LengthSourceKind.CUSTOM, argument='SvmOrHostPointerArgument',
                        captured_with=('size',), bytes_read='size'),
                pointer(IN, LengthSourceKind.SIBLING_PARAM, length_param='size',
                        bytes_read='size')):
            with self.assertRaises(PointerMetadataError, msg=metadata):
                self.check('clEnqueueWriteBuffer', 'ptr', metadata)

    def test_origin_of_an_image_names_a_memory_object(self):
        self.check('clEnqueueWriteBuffer', 'ptr',
                   pointer(IN, LengthSourceKind.FIXED_COUNT, count=3, image='buffer'))
        for metadata in (
                pointer(IN, LengthSourceKind.FIXED_COUNT, count=3, image='size'),
                pointer(IN, LengthSourceKind.FIXED_COUNT, count=3, image='image'),
                pointer(IN, LengthSourceKind.FIXED_COUNT, count=16, image='buffer'),
                pointer(IN, LengthSourceKind.SIBLING_PARAM, length_param='size',
                        image='buffer')):
            with self.assertRaises(PointerMetadataError, msg=metadata):
                self.check('clEnqueueWriteBuffer', 'ptr', metadata)


class HandleRolesTest(MetadataTestCase):
    def resolve(self, name: str, roles=None):
        return handle_roles(self.registry.command(name), self.registry, roles or {})

    def test_handle_passed_by_value_is_used(self):
        self.assertEqual(self.resolve('clSVMAlloc'), {'context': HandleRole.LOOKUP})

    def test_reference_count_commands(self):
        self.assertEqual(self.resolve('clReleaseContext'), {'context': HandleRole.RELEASE})

    def test_handles_behind_pointers(self):
        self.assertEqual(self.resolve('clEnqueueWriteBuffer'),
                         {'command_queue': HandleRole.LOOKUP, 'buffer': HandleRole.LOOKUP,
                          'event_wait_list': HandleRole.LOOKUP, 'event': HandleRole.CREATE})

    def test_returned_handle_has_a_role_only_by_an_entry(self):
        self.assertNotIn(RETURN, self.resolve('clCreateImage'))
        roles = {('clCreateImage', RETURN): HandleRole.CREATE}
        self.assertEqual(self.resolve('clCreateImage', roles)[RETURN], HandleRole.CREATE)

    def test_entries_must_fit_the_registry(self):
        for key, role, message in (
                (('clDoesNotExist', RETURN), HandleRole.CREATE, 'not a command'),
                (('clSVMAlloc', RETURN), HandleRole.CREATE, 'does not return a handle'),
                (('clCreateImage', RETURN), HandleRole.LOOKUP, 'created or got'),
                (('clCreateImage', 'image'), HandleRole.LOOKUP, "no parameter 'image'"),
                (('clCreateImage', 'flags'), HandleRole.LOOKUP, 'neither a handle'),
                (('clCreateImage', 'context'), HandleRole.CREATE, 'handles it writes'),
                (('clEnqueueWriteBuffer', 'event'), HandleRole.LOOKUP, 'handles it writes'),
                (('clEnqueueWriteBuffer', 'event_wait_list'), HandleRole.RELEASE,
                 'passed by value'),
                (('clEnqueueWriteBuffer', 'event_wait_list'), HandleRole.PARENT, 'a parent'),
                (('clCreateImage', 'context'), HandleRole.PARENT, 'a parent')):
            with self.assertRaisesRegex(HandleMetadataError, message, msg=key):
                check_handle_metadata(self.registry, {key: role})
        check_handle_metadata(self.registry, {('clEnqueueWriteBuffer', 'event'): HandleRole.GET})

    def test_a_parent_is_taken_by_a_command_that_creates_an_object(self):
        check_handle_metadata(self.registry, {('clCreateImage', RETURN): HandleRole.CREATE,
                                              ('clCreateImage', 'context'): HandleRole.PARENT})


class InfoQueriesTest(MetadataTestCase):
    def check(self, queries) -> None:
        check_info_query_metadata(self.registry, queries)

    def test_valid_entries_are_accepted(self):
        self.check({'clGetContextInfo': {
            'CL_NAME_SIZE': InfoValue(kind=InfoValueKind.HANDLES, handle_type='cl_mem'),
            'CL_MEM_READ_WRITE': InfoValue(kind=InfoValueKind.POINTERS),
            'CL_MEM_USE_HOST_PTR': InfoValue(kind=InfoValueKind.CONTEXT_PROPERTIES)}})

    def test_entries_must_fit_the_registry(self):
        handles = InfoValue(kind=InfoValueKind.HANDLES, handle_type='cl_mem')
        for queries, message in (
                ({'clDoesNotExist': {}}, 'not a command'),
                ({'clReleaseContext': {}}, 'parameters of a query command'),
                ({'clGetContextInfo': {'CL_UNKNOWN': handles}}, 'not a constant'),
                ({'clGetContextInfo': {'CL_NAME_SIZE': InfoValue(kind=InfoValueKind.HANDLES)}},
                 'handle type'),
                ({'clGetContextInfo': {'CL_NAME_SIZE': InfoValue(
                    kind=InfoValueKind.HANDLES, handle_type='cl_uint')}}, 'handle type'),
                ({'clGetContextInfo': {'CL_NAME_SIZE': InfoValue(
                    kind=InfoValueKind.POINTERS, handle_type='cl_mem')}}, 'handle type')):
            with self.assertRaisesRegex(InfoQueryMetadataError, message, msg=queries):
                self.check(queries)

    def test_two_names_of_one_value_are_refused(self):
        constant = '<enum value="64" name="CL_NAME_SIZE"/>'
        registry = build_test_registry(registry_xml=REGISTRY_WITH_CAPTURE_XML.replace(
            constant, constant + '<enum value="0x40" name="CL_NAME_LENGTH"/>'))
        handles = InfoValue(kind=InfoValueKind.HANDLES, handle_type='cl_mem')
        check_info_query_metadata(registry, {'clGetContextInfo': {'CL_NAME_LENGTH': handles}})
        with self.assertRaisesRegex(InfoQueryMetadataError,
                                    'CL_NAME_LENGTH and CL_NAME_SIZE are two names'):
            check_info_query_metadata(registry, {'clGetContextInfo': {
                'CL_NAME_SIZE': handles, 'CL_NAME_LENGTH': handles}})


class GlObjectsTest(MetadataTestCase):
    def test_entries_must_fit_the_registry(self):
        buffer = GlObjectParam(kind=GlObject.BUFFER)
        for params, message in (
                ({('clDoesNotExist', 'bufobj'): buffer}, 'not a command'),
                ({('clReleaseContext', 'bufobj'): buffer}, "no parameter 'bufobj'"),
                ({('clReleaseContext', 'context'): buffer},
                 'an OpenGL buffer is a cl_GLuint, not a cl_context'),
                ({('clReleaseContext', 'context'): GlObjectParam(kind=GlObject.SYNC)},
                 'an OpenGL sync is a cl_GLsync')):
            with self.assertRaisesRegex(GlObjectMetadataError, message, msg=params):
                check_gl_object_metadata(self.registry, params)

    def test_no_entries_are_accepted(self):
        check_gl_object_metadata(self.registry, {})


if __name__ == '__main__':
    unittest.main()

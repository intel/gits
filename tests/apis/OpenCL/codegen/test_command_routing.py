# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

import unittest
from dataclasses import replace

from registry_fixture import (
    CUSTOM_DRIVER_KEYS,
    INVALID_OBJECT_ERRORS,
    LIBRARY_COMMANDS,
    NON_OPENCL_HANDLES,
    SUPPLEMENTARY_WITH_TOKENS_XML,
    SUPPLEMENTARY_XML,
    TOKEN_DISPATCH_CUSTOM_COMMANDS,
    build_test_registry,
    route_test_commands,
    select_test_commands,
)

from command_routing import (
    CommandRoutingError,
    ContextPropertiesPlatform,
    CustomRoute,
    DriverKey,
    FirstHandle,
    command_routes,
    is_opencl_object,
    object_parameter,
)
from intermediates import Parameter


class CommandRoutingTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.registry = build_test_registry(supplementary_xml=SUPPLEMENTARY_XML)
        cls.commands = select_test_commands(cls.registry).intercepted
        cls.routes = route_test_commands(cls.registry, select_test_commands(cls.registry))

    def routes_with(self, commands=None, custom_keys=CUSTOM_DRIVER_KEYS,
                    library_commands=LIBRARY_COMMANDS, errors=INVALID_OBJECT_ERRORS):
        return command_routes(self.commands if commands is None else commands, self.registry,
                              custom_keys, library_commands, errors, {}, NON_OPENCL_HANDLES)

    def test_every_intercepted_command_has_a_route(self):
        self.assertEqual(list(self.routes), [command.name for command in self.commands])

    def test_first_object_taken_by_value_selects_the_driver(self):
        self.assertEqual(self.routes['clSVMAlloc'],
                         DriverKey(expression='context', handle_type='cl_context',
                                   null_error='CL_INVALID_CONTEXT'))
        self.assertEqual(self.routes['clEnqueueSVMFree'],
                         DriverKey(expression='command_queue', handle_type='cl_command_queue',
                                   null_error='CL_INVALID_COMMAND_QUEUE'))
        self.assertEqual(self.routes['clEnqueueBarrierTEST'].expression, 'command_queue')

    def test_objects_behind_pointers_and_other_types_are_not_object_parameters(self):
        self.assertIsNone(object_parameter(self.registry.command('clWaitForQueuesTEST'),
                                           self.registry))
        self.assertIsNone(object_parameter(self.registry.command('clCreateContext'),
                                           self.registry))
        self.assertFalse(is_opencl_object(self.registry, 'cl_mem_flags'))
        self.assertFalse(is_opencl_object(self.registry, 'CLeglImageKHR'))
        self.assertTrue(is_opencl_object(self.registry, 'cl_mem'))

    def test_first_handle_rule(self):
        self.assertEqual(self.routes['clWaitForQueuesTEST'],
                         DriverKey(expression='FirstHandle(queues, num_queues)',
                                   handle_type='cl_command_queue',
                                   null_error='CL_INVALID_COMMAND_QUEUE', is_custom=True))

    def test_context_properties_rule(self):
        properties = Parameter(name='properties', declaration='const cl_context_properties* '
                               'properties', type='const cl_context_properties*',
                               base_type='cl_context_properties', pointer_depth=1, is_const=True)
        command = replace(self.registry.command('clCreateContext'), params=[properties])
        library = {name: reason for name, reason in LIBRARY_COMMANDS.items()
                   if name != 'clCreateContext'}
        routes = self.routes_with(
            commands=[command if c.name == command.name else c for c in self.commands],
            custom_keys=CUSTOM_DRIVER_KEYS | {
                'clCreateContext': ContextPropertiesPlatform(properties='properties')},
            library_commands=library,
            errors=INVALID_OBJECT_ERRORS | {'cl_platform_id': 'CL_INVALID_CONTEXT'})
        self.assertEqual(routes['clCreateContext'],
                         DriverKey(expression='PlatformOfContextProperties(properties)',
                                   handle_type='cl_platform_id',
                                   null_error='CL_INVALID_CONTEXT', is_custom=True))

    def test_library_commands_have_no_driver(self):
        for name in LIBRARY_COMMANDS:
            self.assertIsNone(self.routes[name], name)
        self.assertEqual(len([key for key in self.routes.values() if key is None]),
                         len(LIBRARY_COMMANDS))

    def test_command_without_an_object_needs_a_rule(self):
        library = {name: reason for name, reason in LIBRARY_COMMANDS.items()
                   if name != 'clUnloadCompiler'}
        with self.assertRaisesRegex(
                CommandRoutingError,
                'clUnloadCompiler: no parameter takes an OpenCL object.*CUSTOM_DRIVER_KEYS.*'
                'LIBRARY_COMMANDS'):
            self.routes_with(library_commands=library)
        with self.assertRaisesRegex(CommandRoutingError, 'clWaitForQueuesTEST'):
            self.routes_with(custom_keys={})

    def test_rule_for_a_command_with_an_object_parameter_is_rejected(self):
        with self.assertRaisesRegex(
                CommandRoutingError,
                'clSVMFree: listed in LIBRARY_COMMANDS although its parameter "context"'):
            self.routes_with(library_commands=LIBRARY_COMMANDS | {'clSVMFree': 'Wrong.'})
        with self.assertRaisesRegex(CommandRoutingError,
                                    'clSVMFree: listed in CUSTOM_DRIVER_KEYS'):
            self.routes_with(custom_keys=CUSTOM_DRIVER_KEYS | {
                'clSVMFree': FirstHandle(array='svm_pointer', count='context')})

    def test_command_with_two_rules_is_rejected(self):
        with self.assertRaisesRegex(CommandRoutingError,
                                    'clWaitForQueuesTEST: listed in both'):
            self.routes_with(library_commands=LIBRARY_COMMANDS | {
                'clWaitForQueuesTEST': 'Wrong.'})

    def test_rule_for_a_command_that_is_not_generated_is_rejected(self):
        with self.assertRaisesRegex(CommandRoutingError, 'not generated: clMissing'):
            self.routes_with(library_commands=LIBRARY_COMMANDS | {'clMissing': 'Gone.'})
        # An excluded command is not generated either.
        with self.assertRaisesRegex(CommandRoutingError, 'clCreateFromEGLImageKHR'):
            self.routes_with(library_commands=LIBRARY_COMMANDS | {
                'clCreateFromEGLImageKHR': 'Excluded.'})

    def test_first_handle_rule_is_checked_against_the_parameters(self):
        def rule(array: str, count: str):
            return {'clWaitForQueuesTEST': FirstHandle(array=array, count=count)}

        with self.assertRaisesRegex(CommandRoutingError, 'names parameter "devices"'):
            self.routes_with(custom_keys=rule('devices', 'num_queues'))
        with self.assertRaisesRegex(CommandRoutingError, '"num_queues".*not an array'):
            self.routes_with(custom_keys=rule('num_queues', 'num_queues'))
        with self.assertRaisesRegex(CommandRoutingError, '"errcode_ret".*not an array'):
            self.routes_with(custom_keys=rule('errcode_ret', 'num_queues'))
        with self.assertRaisesRegex(CommandRoutingError, '"queues".*not a count'):
            self.routes_with(custom_keys=rule('queues', 'queues'))

    def test_context_properties_rule_is_checked_against_the_parameter(self):
        with self.assertRaisesRegex(CommandRoutingError,
                                    '"queues".*not a context property list'):
            self.routes_with(custom_keys={
                'clWaitForQueuesTEST': ContextPropertiesPlatform(properties='queues')})

    def test_object_type_without_an_error_code_is_rejected(self):
        with self.assertRaisesRegex(
                CommandRoutingError,
                'no error code is known for an invalid "cl_context".*INVALID_OBJECT_ERRORS'):
            self.routes_with(errors={'cl_command_queue': 'CL_INVALID_COMMAND_QUEUE'})

    def test_error_code_missing_from_the_registry_is_rejected(self):
        with self.assertRaisesRegex(CommandRoutingError,
                                    'CL_INVALID_QUEUE is not defined'):
            self.routes_with(errors=INVALID_OBJECT_ERRORS | {
                'cl_command_queue': 'CL_INVALID_QUEUE'})


class CustomRouteTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.registry = build_test_registry(supplementary_xml=SUPPLEMENTARY_WITH_TOKENS_XML)
        cls.commands = select_test_commands(cls.registry).intercepted

    def routes_with(self, custom_keys=CUSTOM_DRIVER_KEYS, library_commands=LIBRARY_COMMANDS,
                    custom_commands=TOKEN_DISPATCH_CUSTOM_COMMANDS,
                    non_opencl_handles=NON_OPENCL_HANDLES):
        return command_routes(self.commands, self.registry, custom_keys, library_commands,
                              INVALID_OBJECT_ERRORS, custom_commands, non_opencl_handles)

    def test_handle_that_is_not_an_opencl_object_selects_no_driver(self):
        release = self.registry.command('clReleaseTokenTEST')
        self.assertTrue(self.registry.is_handle('cl_token_test'))
        self.assertFalse(is_opencl_object(self.registry, 'cl_token_test', NON_OPENCL_HANDLES))
        self.assertIsNone(object_parameter(release, self.registry, NON_OPENCL_HANDLES))
        self.assertEqual(object_parameter(release, self.registry, frozenset()).name, 'token')

    def test_listed_commands_get_a_custom_route(self):
        routes = self.routes_with()
        self.assertEqual(routes['clReleaseTokenTEST'], CustomRoute(reason='Takes a token only.'))
        self.assertEqual(routes['clCreateTokenTEST'], CustomRoute(reason='Returns a token.'))
        self.assertEqual([name for name, route in routes.items()
                          if isinstance(route, CustomRoute)], list(TOKEN_DISPATCH_CUSTOM_COMMANDS))
        self.assertEqual(routes['clSVMAlloc'].expression, 'context')

    def test_custom_route_may_replace_the_route_of_an_object_parameter(self):
        create = self.registry.command('clCreateTokenTEST')
        self.assertEqual(object_parameter(create, self.registry, NON_OPENCL_HANDLES).name,
                         'context')
        routes = self.routes_with(custom_commands={
            'clReleaseTokenTEST': TOKEN_DISPATCH_CUSTOM_COMMANDS['clReleaseTokenTEST']})
        self.assertEqual(routes['clCreateTokenTEST'],
                         DriverKey(expression='context', handle_type='cl_context',
                                   null_error='CL_INVALID_CONTEXT'))

    def test_command_taking_only_such_a_handle_needs_a_rule(self):
        with self.assertRaisesRegex(
                CommandRoutingError,
                'clReleaseTokenTEST: no parameter takes an OpenCL object.*'
                'DISPATCH_CUSTOM_COMMANDS'):
            self.routes_with(custom_commands={
                'clCreateTokenTEST': TOKEN_DISPATCH_CUSTOM_COMMANDS['clCreateTokenTEST']})

    def test_command_with_a_custom_route_and_another_rule_is_rejected(self):
        with self.assertRaisesRegex(
                CommandRoutingError,
                'clReleaseTokenTEST: listed in both LIBRARY_COMMANDS and DISPATCH_CUSTOM_COMMANDS'):
            self.routes_with(library_commands=LIBRARY_COMMANDS | {
                'clReleaseTokenTEST': 'Wrong.'})
        with self.assertRaisesRegex(
                CommandRoutingError,
                'clReleaseTokenTEST: listed in both CUSTOM_DRIVER_KEYS and '
                'DISPATCH_CUSTOM_COMMANDS'):
            self.routes_with(custom_keys=CUSTOM_DRIVER_KEYS | {
                'clReleaseTokenTEST': FirstHandle(array='token', count='token')})
        with self.assertRaisesRegex(
                CommandRoutingError,
                'clCreateTokenTEST: listed in both LIBRARY_COMMANDS and DISPATCH_CUSTOM_COMMANDS'):
            self.routes_with(library_commands=LIBRARY_COMMANDS | {
                'clCreateTokenTEST': 'Wrong.'})

    def test_custom_route_for_a_command_that_is_not_generated_is_rejected(self):
        with self.assertRaisesRegex(CommandRoutingError, 'not generated: clMissing'):
            self.routes_with(
                custom_commands=TOKEN_DISPATCH_CUSTOM_COMMANDS | {'clMissing': 'Gone.'})


if __name__ == '__main__':
    unittest.main()

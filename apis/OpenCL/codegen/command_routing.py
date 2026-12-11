# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# How a call reaches the real function of a command the real OpenCL library does not
# export.
#
# The real library, the ICD loader, exports the core API and a few Khronos extensions, and
# sends each call to the driver owning the objects passed in. Every other function exists
# only as the pointers drivers return from clGetExtensionFunctionAddress and
# clGetExtensionFunctionAddressForPlatform, and each driver returns its own function for
# a name. A call of such a command has to pick the function the way the loader picks a
# driver: by the ICD dispatch pointer every OpenCL object starts with (cl_khr_icd).
#
# This module states, for every command, which object that is. By default it is the first
# object the command takes by value. The registry cannot say more, so the commands
# without such a parameter are listed here, each with an explicit rule. A command whose
# driver no rule can find from its arguments alone is listed with the reason, and a
# hand-written function sends its calls.

from dataclasses import dataclass

from intermediates import Command, Parameter, Registry


@dataclass(frozen=True)
class FirstHandle:
    """Rule: the first object of an array parameter, as the ICD loader does it."""

    array: str  # Name of the array parameter.
    count: str  # Name of the parameter giving the number of its elements.


@dataclass(frozen=True)
class ContextPropertiesPlatform:
    """Rule: the platform that CL_CONTEXT_PLATFORM names in a context property list."""

    properties: str  # Name of the property list parameter.


# Commands that take the object selecting the driver in another way than by value.
CUSTOM_DRIVER_KEYS: dict[str, FirstHandle | ContextPropertiesPlatform] = {
    'clCancelCommandsIMG': FirstHandle(array='event_list', count='num_events_in_list'),
    'clCreateCommandBufferKHR': FirstHandle(array='queues', count='num_queues'),
    'clCreateContext': FirstHandle(array='devices', count='num_devices'),
    'clCreateContextFromType': ContextPropertiesPlatform(properties='properties'),
    'clGetGLContextInfoKHR': ContextPropertiesPlatform(properties='properties'),
    'clWaitForEvents': FirstHandle(array='event_list', count='num_events'),
}

_CONTEXT_LOGGING_REASON = ('A ready-made context error callback of the OpenCL library; it '
                           'receives no object.')

# Commands that belong to the OpenCL library as a whole instead of to one driver, each
# with the reason. They have a single real function, whichever platform it is requested
# for.
LIBRARY_COMMANDS: dict[str, str] = {
    'clGetExtensionFunctionAddress': 'Names no platform.',
    'clGetICDLoaderInfoOCLICD': 'Describes the ICD loader itself.',
    'clGetPlatformIDs': 'Lists the platforms of all drivers.',
    'clLogMessagesToStderrAPPLE': _CONTEXT_LOGGING_REASON,
    'clLogMessagesToStdoutAPPLE': _CONTEXT_LOGGING_REASON,
    'clLogMessagesToSystemLogAPPLE': _CONTEXT_LOGGING_REASON,
    'clUnloadCompiler': 'Takes no arguments and addresses every driver.',
}

# Types the registries declare like object handles that are not OpenCL objects, and so do
# not start with an ICD dispatch pointer.
NON_OPENCL_HANDLES: frozenset[str] = frozenset({
    'cl_GLsync',  # OpenGL sync object.
    'cl_tracing_handle',  # Tracing session of a driver; see DISPATCH_CUSTOM_COMMANDS.
})

_TRACING_HANDLE_REASON = ('Takes a tracing handle only, which holds no ICD dispatch pointer. '
                          'Its driver is that of the device the handle was created for.')

# Commands whose calls a hand-written function sends to the driver, each with the reason
# the generated route cannot. The functions are defined in
# common/dispatch/clDispatchCustom.cpp.
DISPATCH_CUSTOM_COMMANDS: dict[str, str] = {
    'clCreateTracingHandleINTEL': 'Returns a tracing handle, whose device has to be '
                                  'remembered for the commands that take the handle only.',
    'clDestroyTracingHandleINTEL': _TRACING_HANDLE_REASON,
    'clDisableTracingINTEL': _TRACING_HANDLE_REASON,
    'clEnableTracingINTEL': _TRACING_HANDLE_REASON,
    'clGetTracingStateINTEL': _TRACING_HANDLE_REASON,
    'clSetTracingPointINTEL': _TRACING_HANDLE_REASON,
}

# Error a command reports for an invalid object of each type. A null object selects no
# driver, so the call fails with this error, as it does in the ICD loader.
INVALID_OBJECT_ERRORS: dict[str, str] = {
    'cl_accelerator_intel': 'CL_INVALID_ACCELERATOR_INTEL',
    'cl_command_buffer_khr': 'CL_INVALID_COMMAND_BUFFER_KHR',
    'cl_command_queue': 'CL_INVALID_COMMAND_QUEUE',
    'cl_context': 'CL_INVALID_CONTEXT',
    'cl_device_id': 'CL_INVALID_DEVICE',
    'cl_event': 'CL_INVALID_EVENT',
    'cl_kernel': 'CL_INVALID_KERNEL',
    'cl_mem': 'CL_INVALID_MEM_OBJECT',
    'cl_mutable_command_khr': 'CL_INVALID_MUTABLE_COMMAND_KHR',
    'cl_platform_id': 'CL_INVALID_PLATFORM',
    'cl_program': 'CL_INVALID_PROGRAM',
    'cl_sampler': 'CL_INVALID_SAMPLER',
    'cl_semaphore_khr': 'CL_INVALID_SEMAPHORE_KHR',
}

_CONTEXT_PROPERTIES_TYPE = 'const cl_context_properties*'
_PLATFORM_TYPE = 'cl_platform_id'


class CommandRoutingError(Exception):
    """The routing rules disagree with the registry."""


@dataclass(frozen=True)
class DriverKey:
    """Object whose driver receives the calls of a command."""

    expression: str  # C++ expression yielding the object from the command's parameters.
    handle_type: str  # Registry type of the object.
    null_error: str  # Error code the command reports when the object is null.
    is_custom: bool = False  # Whether a rule in CUSTOM_DRIVER_KEYS selects the object.


@dataclass(frozen=True)
class CustomRoute:
    """Hand-written function that sends the calls of a command to a driver."""

    reason: str  # Why the generated route cannot.


def is_opencl_object(registry: Registry, type_name: str,
                     non_opencl_handles: frozenset[str] = NON_OPENCL_HANDLES) -> bool:
    """Whether a value of the type is an OpenCL object, which starts with a dispatch pointer."""
    return registry.is_handle(type_name) and type_name not in non_opencl_handles


def object_parameter(command: Command, registry: Registry,
                     non_opencl_handles: frozenset[str] = NON_OPENCL_HANDLES,
                     ) -> Parameter | None:
    """Return the first parameter through which `command` takes an OpenCL object by value."""
    for param in command.params:
        if (param.pointer_depth == 0 and not param.is_callback
                and is_opencl_object(registry, param.base_type, non_opencl_handles)):
            return param
    return None


def _parameter(command: Command, name: str) -> Parameter:
    param = command.param(name)
    if param is not None:
        return param
    raise CommandRoutingError(f'{command.name}: the routing rule names parameter "{name}", '
                              f'which the command does not have')


def _custom_key(command: Command, rule: FirstHandle | ContextPropertiesPlatform,
                registry: Registry, non_opencl_handles: frozenset[str]) -> tuple[str, str]:
    """Return the C++ expression and the object type a custom rule stands for."""
    if isinstance(rule, ContextPropertiesPlatform):
        properties = _parameter(command, rule.properties)
        if properties.type != _CONTEXT_PROPERTIES_TYPE:
            raise CommandRoutingError(
                f'{command.name}: parameter "{properties.name}" is a "{properties.type}", '
                f'not a context property list')
        return f'PlatformOfContextProperties({properties.name})', _PLATFORM_TYPE

    array = _parameter(command, rule.array)
    count = _parameter(command, rule.count)
    if array.pointer_depth != 1 or not is_opencl_object(registry, array.base_type,
                                                        non_opencl_handles):
        raise CommandRoutingError(
            f'{command.name}: parameter "{array.name}" is a "{array.type}", not an array of '
            f'OpenCL objects')
    if count.is_pointer:
        raise CommandRoutingError(
            f'{command.name}: parameter "{count.name}" is a "{count.type}", not a count')
    return f'FirstHandle({array.name}, {count.name})', array.base_type


def command_routes(
    commands: list[Command],
    registry: Registry,
    custom_keys: dict[str, FirstHandle | ContextPropertiesPlatform] = CUSTOM_DRIVER_KEYS,
    library_commands: dict[str, str] = LIBRARY_COMMANDS,
    invalid_object_errors: dict[str, str] = INVALID_OBJECT_ERRORS,
    custom_commands: dict[str, str] = DISPATCH_CUSTOM_COMMANDS,
    non_opencl_handles: frozenset[str] = NON_OPENCL_HANDLES,
) -> dict[str, DriverKey | CustomRoute | None]:
    """Return, for each of `commands`, how a call finds the driver to call.

    The value is the object selecting the driver, a CustomRoute for a command with a
    hand-written route, or None for a command of the OpenCL library as a whole. Every
    command must be covered by exactly one of: an object parameter, a custom rule, the
    library list, the list of custom routes. A custom route may have an object parameter
    as well: it replaces the generated route for a reason of its own.
    """
    names = {command.name for command in commands}
    stale = sorted((set(custom_keys) | set(library_commands) | set(custom_commands)) - names)
    if stale:
        raise CommandRoutingError(
            f'Routing rules exist for commands that are not generated: {", ".join(stale)}')
    known_errors = {value.name for value in registry.enum_values()}

    routes: dict[str, DriverKey | CustomRoute | None] = {}
    for command in commands:
        name = command.name
        param = object_parameter(command, registry, non_opencl_handles)
        rules = [title for title, rule_set in (('CUSTOM_DRIVER_KEYS', custom_keys),
                                              ('LIBRARY_COMMANDS', library_commands),
                                              ('DISPATCH_CUSTOM_COMMANDS', custom_commands))
                 if name in rule_set]
        if param is not None and rules and name not in custom_commands:
            raise CommandRoutingError(
                f'{name}: listed in {rules[0]} although its parameter "{param.name}" '
                f'already selects the driver; remove the rule')
        if len(rules) > 1:
            raise CommandRoutingError(f'{name}: listed in both {" and ".join(rules)}')
        if param is None and not rules:
            raise CommandRoutingError(
                f'{name}: no parameter takes an OpenCL object by value, so nothing tells '
                f'which driver a call is for. Add a rule to CUSTOM_DRIVER_KEYS, list the '
                f'command in LIBRARY_COMMANDS if it does not belong to one driver, or in '
                f'DISPATCH_CUSTOM_COMMANDS if only a hand-written function can find its driver.')
        if name in custom_commands:
            routes[name] = CustomRoute(reason=custom_commands[name])
            continue
        if name in library_commands:
            routes[name] = None
            continue

        if param is not None:
            expression, handle_type = param.name, param.base_type
        else:
            expression, handle_type = _custom_key(command, custom_keys[name], registry,
                                                  non_opencl_handles)
        null_error = invalid_object_errors.get(handle_type)
        if null_error is None:
            raise CommandRoutingError(
                f'{name}: no error code is known for an invalid "{handle_type}"; add it to '
                f'INVALID_OBJECT_ERRORS')
        if null_error not in known_errors:
            raise CommandRoutingError(
                f'{name}: error code {null_error} is not defined by the OpenCL registry')
        routes[name] = DriverKey(expression=expression, handle_type=handle_type,
                                 null_error=null_error, is_custom=param is None)
    return routes

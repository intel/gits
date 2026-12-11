# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Generates the dispatch table through which GITS calls the real OpenCL library.

from pathlib import Path

from command_routing import CustomRoute, DriverKey
from generator_helpers import mako_write
from intermediates import Command, Registry

# Parameter through which commands that return an object or a pointer report their error
# code. The registry does not mark it; the name is uniform across the API.
ERROR_CODE_PARAM = 'errcode_ret'
ERROR_CODE_PARAM_TYPE = 'cl_int*'

# Error reported for a command the real library does not provide. The Khronos ICD loader
# reports the same one for a command the selected driver does not implement.
UNAVAILABLE_COMMAND_ERROR = 'CL_INVALID_OPERATION'

# Local variables of the generated resolve-thunks and driver routes, by the name templates
# refer to them.
THUNK_LOCAL_NAMES: dict[str, str] = {
    'driver_lookup': 'driverLookup',
    'real_function': 'realFunction',
    'resolve_thunk': 'resolveThunk',
}


def failure_statements(command: Command, registry: Registry, error: str) -> list[str]:
    """Return the C++ statements that make `command` fail with the C++ expression `error`.

    The shape follows from the return type: an error code is returned directly, while an
    object or pointer is returned as null with the error stored through `errcode_ret` when
    the command has that parameter.
    """
    return_value = command.return_value
    if return_value.is_void:
        return ['return;']
    if return_value.type == 'cl_int':
        return [f'return {error};']
    if return_value.pointer_depth == 0 and not registry.is_handle(return_value.base_type):
        raise ValueError(
            f'{command.name}: cannot tell how a "{return_value.type}" return value reports '
            f'failure')

    statements = []
    for param in command.params:
        if param.name == ERROR_CODE_PARAM:
            if param.type != ERROR_CODE_PARAM_TYPE:
                raise ValueError(f'{command.name}: {ERROR_CODE_PARAM} has unexpected type '
                                 f'"{param.type}"')
            statements += [
                f'if ({ERROR_CODE_PARAM} != nullptr) {{',
                f'  *{ERROR_CODE_PARAM} = {error};',
                '}',
            ]
    if not statements:
        # A differently named error parameter would be left unset without anyone noticing.
        for param in command.params:
            if param.type == ERROR_CODE_PARAM_TYPE:
                raise ValueError(
                    f'{command.name}: returns "{return_value.type}" and takes '
                    f'"{param.declaration}"; a parameter reporting the error code must be '
                    f'named {ERROR_CODE_PARAM}')
    statements.append('return nullptr;')
    return statements


def unavailable_command_statements(command: Command, registry: Registry) -> list[str]:
    """Return the C++ statements that make `command` fail as an unavailable command."""
    return failure_statements(command, registry, UNAVAILABLE_COMMAND_ERROR)


def unroutable_call_statements(command: Command, registry: Registry) -> list[str]:
    """Return the C++ statements that fail a call of `command` no driver function was found
    for, with the error the lookup reports."""
    return failure_statements(command, registry, f'{THUNK_LOCAL_NAMES["driver_lookup"]}.Error')


def check_thunk_local_names(commands: list[Command]) -> None:
    """Make sure no command parameter shadows a local variable of the generated functions."""
    for command in commands:
        for param in command.params:
            if param.name in THUNK_LOCAL_NAMES.values():
                raise ValueError(f'{command.name}: parameter "{param.name}" has the name of a '
                                 f'local variable of the generated dispatch functions')


def custom_route_arguments(command: Command) -> str:
    """Return the arguments with which the generated route of `command` calls the
    hand-written one: the functions drivers returned for the command, then the command's
    own arguments."""
    return ', '.join([f'g_DriverFunctions.{command.name}',
                      *(param.name for param in command.params)])


def custom_route_parameters(command: Command) -> str:
    """Return the parameter list of the hand-written route of `command`."""
    return ', '.join(['DriverFunctions& functions',
                      *(param.declaration for param in command.params)])


def generate_dispatch_files(registry: Registry, commands: list[Command],
                            routes: dict[str, DriverKey | CustomRoute | None],
                            output_dir: Path) -> None:
    """Generate the dispatch table covering `commands`.

    `routes` gives, per command, the object selecting the driver to call, a CustomRoute
    for a command with a hand-written route, or None for a command of the OpenCL library
    as a whole (see command_routing.py).
    """
    check_thunk_local_names(commands)
    unavailable_statements = {}
    unroutable_statements = {}
    custom_routes = {}
    for command in commands:
        route = routes[command.name]
        if route is None:
            unavailable_statements[command.name] = unavailable_command_statements(
                command, registry)
        elif isinstance(route, CustomRoute):
            custom_routes[command.name] = route
        else:
            unroutable_statements[command.name] = unroutable_call_statements(command, registry)
    for extension in ('h', 'cpp'):
        mako_write(f'clDispatchAuto.{extension}.mako',
                   output_dir / 'common' / 'dispatch' / f'clDispatchAuto.{extension}',
                   commands=commands,
                   routes=routes,
                   custom_routes=custom_routes,
                   custom_route_arguments=custom_route_arguments,
                   custom_route_parameters=custom_route_parameters,
                   unavailable_statements=unavailable_statements,
                   unroutable_statements=unroutable_statements,
                   unavailable_error=UNAVAILABLE_COMMAND_ERROR,
                   **THUNK_LOCAL_NAMES)

# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# What the OpenCL commands do with the objects they take and return.
#
# A stream identifies an object by a key instead of its handle, which differs from run to
# run. Whether a command creates the object behind a handle, returns one that exists
# already, or only looks it up decides how the handle gets its key, and whether a command
# retains or releases an object decides when the handle loses it. cl.xml does not say.
# This module states it: by a rule where the declaration of a parameter leaves no doubt, by
# an entry of HANDLE_ROLES otherwise. An entry takes precedence over the rules. A handle
# with neither is unresolved, and its command is not captured (see command_support.py).

import re

from intermediates import Command, Parameter, Registry, StrEnum

# Stands for the return value of a command where a parameter name is expected.
RETURN = 'return'


class HandleRole(StrEnum):
    """What a command does with the object behind a handle."""

    LOOKUP = 'lookup'  # Takes an existing object.
    CREATE = 'create'  # Returns a new object.
    GET = 'get'  # Returns an object that exists already and may have been returned before.
    # Takes an existing object and increments its reference count.
    RETAIN = 'retain'
    # Takes an existing object and decrements its reference count. The object ceases to
    # exist for the application with its last reference.
    RELEASE = 'release'
    # Takes an existing object, to which the object the command creates holds a reference
    # until its own last reference is released.
    PARENT = 'parent'


class HandleMetadataError(Exception):
    """HANDLE_ROLES disagrees with the registry."""


# Handle roles by (command, parameter), RETURN standing for the return value.
HANDLE_ROLES: dict[tuple[str, str], HandleRole] = {
    ('clGetPlatformIDs', 'platforms'): HandleRole.GET,
    ('clGetDeviceIDs', 'devices'): HandleRole.GET,
    # A sub-device is counted, retained and released as other objects; a device of a platform
    # is not.
    ('clCreateSubDevices', 'out_devices'): HandleRole.CREATE,
    ('clCreateSubDevicesEXT', 'out_devices'): HandleRole.CREATE,
    ('clCreateContext', RETURN): HandleRole.CREATE,
    ('clCreateContextFromType', RETURN): HandleRole.CREATE,
    ('clCreateCommandQueue', RETURN): HandleRole.CREATE,
    ('clCreateCommandQueueWithProperties', RETURN): HandleRole.CREATE,
    ('clCreateCommandQueueWithPropertiesKHR', RETURN): HandleRole.CREATE,
    ('clCreateBuffer', RETURN): HandleRole.CREATE,
    ('clCreateSubBuffer', RETURN): HandleRole.CREATE,
    # The driver keeps the buffer as long as one of its sub-buffers exists.
    ('clCreateSubBuffer', 'buffer'): HandleRole.PARENT,
    ('clCreateImage', RETURN): HandleRole.CREATE,
    ('clCreateImageWithProperties', RETURN): HandleRole.CREATE,
    ('clCreateImage2D', RETURN): HandleRole.CREATE,
    ('clCreateImage3D', RETURN): HandleRole.CREATE,
    ('clCreateSampler', RETURN): HandleRole.CREATE,
    ('clCreateProgramWithSource', RETURN): HandleRole.CREATE,
    ('clCreateProgramWithBinary', RETURN): HandleRole.CREATE,
    ('clCreateKernel', RETURN): HandleRole.CREATE,
    ('clCloneKernel', RETURN): HandleRole.CREATE,
    ('clCreateKernelsInProgram', 'kernels'): HandleRole.CREATE,
    ('clCreateSamplerWithProperties', RETURN): HandleRole.CREATE,
    ('clCreateBufferWithProperties', RETURN): HandleRole.CREATE,
    ('clCreateBufferWithPropertiesINTEL', RETURN): HandleRole.CREATE,
    ('clCreateImageWithPropertiesINTEL', RETURN): HandleRole.CREATE,
    ('clCreatePipe', RETURN): HandleRole.CREATE,
    ('clCreateProgramWithIL', RETURN): HandleRole.CREATE,
    ('clCreateProgramWithILKHR', RETURN): HandleRole.CREATE,
    ('clCreateProgramWithBuiltInKernels', RETURN): HandleRole.CREATE,
    ('clLinkProgram', RETURN): HandleRole.CREATE,
    ('clCreateUserEvent', RETURN): HandleRole.CREATE,
    # Memory objects and events of objects of OpenGL (cl_khr_gl_sharing, cl_khr_gl_event).
    ('clCreateFromGLBuffer', RETURN): HandleRole.CREATE,
    ('clCreateFromGLTexture', RETURN): HandleRole.CREATE,
    ('clCreateFromGLTexture2D', RETURN): HandleRole.CREATE,
    ('clCreateFromGLTexture3D', RETURN): HandleRole.CREATE,
    ('clCreateFromGLRenderbuffer', RETURN): HandleRole.CREATE,
    ('clCreateEventFromGLsyncKHR', RETURN): HandleRole.CREATE,
    # Semaphores (cl_khr_semaphore), which Vulkan may share with OpenCL.
    ('clCreateSemaphoreWithPropertiesKHR', RETURN): HandleRole.CREATE,
}

_REFERENCE_COUNT_COMMAND = re.compile(r'^cl(Retain|Release)[A-Z]')


def is_handle_param(param: Parameter, registry: Registry) -> bool:
    """Whether `param` is a handle or points to handles."""
    return (not param.is_callback and param.pointer_depth <= 1
            and registry.is_handle(param.base_type))


def _rule(command: Command, param: Parameter) -> HandleRole | None:
    """Role of a handle parameter whose declaration leaves no doubt, or None."""
    if param.pointer_depth == 0:
        match = _REFERENCE_COUNT_COMMAND.match(command.name)
        if match and len(command.params) == 1:
            return HandleRole.RETAIN if match.group(1) == 'Retain' else HandleRole.RELEASE
        return HandleRole.LOOKUP
    if param.is_const:
        return HandleRole.LOOKUP
    # The event of the command a call enqueues (see pointer_metadata.py).
    if param.name == 'event' and param.type == 'cl_event*':
        return HandleRole.CREATE
    return None


def handle_roles(command: Command, registry: Registry,
                 roles: dict[tuple[str, str], HandleRole] | None = None,
                 ) -> dict[str, HandleRole]:
    """Roles of the handles of `command` that have one, by parameter name or RETURN."""
    if roles is None:
        roles = HANDLE_ROLES
    resolved = {}
    for param in command.params:
        if not is_handle_param(param, registry):
            continue
        role = roles.get((command.name, param.name))
        if role is None:
            role = _rule(command, param)
        if role is not None:
            resolved[param.name] = role
    if (command.name, RETURN) in roles:
        resolved[RETURN] = roles[(command.name, RETURN)]
    return resolved


def check_handle_metadata(registry: Registry,
                          roles: dict[tuple[str, str], HandleRole] | None = None) -> None:
    """Raise HandleMetadataError if an entry does not fit the command it is for."""
    if roles is None:
        roles = HANDLE_ROLES
    commands = {command.name: command for command in registry.commands}
    for (command_name, param_name), role in roles.items():
        command = commands.get(command_name)
        if command is None:
            raise HandleMetadataError(f'{command_name} is not a command of the registry')
        where = f'{command_name}.{param_name}'
        if param_name == RETURN:
            value = command.return_value
            if value.pointer_depth or not registry.is_handle(value.base_type):
                raise HandleMetadataError(f'{command_name} does not return a handle')
            if role not in (HandleRole.CREATE, HandleRole.GET):
                raise HandleMetadataError(f'{where}: a returned handle is created or got')
            continue
        param = command.param(param_name)
        if param is None:
            raise HandleMetadataError(f'{command_name} has no parameter {param_name!r}')
        if not is_handle_param(param, registry):
            raise HandleMetadataError(f'{where} is neither a handle nor a pointer to handles')
        written = param.pointer_depth == 1 and not param.is_const
        if (role in (HandleRole.CREATE, HandleRole.GET)) != written:
            raise HandleMetadataError(
                f'{where}: a command creates or gets the handles it writes, and only those')
        if role in (HandleRole.RETAIN, HandleRole.RELEASE) and param.pointer_depth:
            raise HandleMetadataError(f'{where}: only a handle passed by value is retained or '
                                      f'released')
        if role == HandleRole.PARENT and (
                param.pointer_depth or roles.get((command_name, RETURN)) != HandleRole.CREATE):
            raise HandleMetadataError(f'{where}: a parent is a handle passed by value to a '
                                      f'command that returns the object it creates')

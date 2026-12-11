# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Per-command capture support.
#
# The recorder has a wrapper for every intercepted command and forwards every call.
# Capturing a command into a stream needs more than its C signature: how long each buffer
# is, which pointers are outputs, how property lists end, which arguments are object handles
# and what the command does with the objects. cl.xml carries none of that. The metadata
# modules state it (pointer_metadata.py, handle_metadata.py, info_query_metadata.py,
# gl_object_metadata.py), and this module derives from them which commands are captured: a
# command is enabled once all of its parameters and its return value are described. Nothing
# lists the enabled commands by name.
#
# To enable a command, add the metadata it lacks; the summary of the generator says for
# every command that is not enabled what that is. A command of an extension also needs its
# extension in SUPPORTED_EXTENSIONS, or, if it is in a group of the supplementary registry
# that no driver reports, its name in SUPPORTED_COMMANDS.

from dataclasses import dataclass

from gl_object_metadata import GL_OBJECT_PARAMS, GlObjectParam, check_gl_object_metadata
from handle_metadata import RETURN, HandleRole, check_handle_metadata, handle_roles
from info_query_metadata import INFO_QUERIES, InfoValue, check_info_query_metadata
from intermediates import Command, Registry, StrEnum, TypeCategory
from pointer_metadata import (
    POINTER_PARAMS,
    LengthSourceKind,
    PointerMetadata,
    check_pointer_metadata,
    consumed_params,
    pointer_metadata,
)

# Extensions whose commands are captured, given the metadata. A core command needs no
# entry. The player reaches the commands of an extension through the lookup of each that
# the stream holds, as the application did.
SUPPORTED_EXTENSIONS: frozenset[str] = frozenset({
    'cl_ext_device_fission',
    'cl_intel_create_buffer_with_properties',
    'cl_intel_unified_shared_memory',
    'cl_khr_create_command_queue',
    'cl_khr_external_memory',
    'cl_khr_external_semaphore',
    'cl_khr_gl_event',
    'cl_khr_gl_sharing',
    'cl_khr_il_program',
    'cl_khr_semaphore',
    'cl_khr_subgroups',
    'cl_khr_suggested_local_work_size',
})

# Commands captured, given the metadata, of a group of entry points that is not an extension a
# driver reports, such as Commands.intel_unregistered of supplementary_cl.xml: the other
# commands of such a group need not be supported with them.
SUPPORTED_COMMANDS: frozenset[str] = frozenset({
    'clCreateImageWithPropertiesINTEL',
})


# Structs of numbers without padding, of which a stream holds an array as it is: the elements
# of what a query writes.
STRUCT_ARRAY_TYPES: frozenset[str] = frozenset({'cl_image_format'})

# The types whose width depends on the process, by the type a stream holds them in. A
# stream holds a number of such a type, or of a type declared from one, in 64 bits.
STREAM_TYPES: dict[str, str] = {'size_t': 'uint64_t', 'uintptr_t': 'uint64_t',
                                'intptr_t': 'int64_t'}


class ArgumentKind(StrEnum):
    """How a parameter or a return value is captured."""

    VALUE = 'value'  # A number, as it is.
    HANDLE = 'handle'  # An object, by its key.
    ARRAY = 'array'  # The numbers or bytes a pointer points to.
    HANDLE_ARRAY = 'handle_array'  # The objects a pointer points to, by their keys.
    INFO_QUERY = 'info_query'  # The value of an information query.
    # The value of a pointer the command does not read through, or reads through only
    # after it returned.
    POINTER = 'pointer'
    CUSTOM = 'custom'  # By a hand-written argument class.
    # An object of OpenGL, by the key the OpenGL backend gave it (see gl_object_metadata.py).
    GL_OBJECT = 'gl_object'


class Unsupported(StrEnum):
    """Why a command is not captured. The values complete 'N commands ...'."""

    EXTENSION = 'of extensions that are not supported'
    POINTER = 'with a pointer parameter that has no metadata'
    TYPE = 'with a parameter of a type that is not captured'
    HANDLE = 'with an object parameter whose role is not stated'
    RETURN = 'with a return value that is not captured'


@dataclass(frozen=True, kw_only=True)
class CapturedArgument:
    """How one parameter, or the return value, of a captured command is captured."""

    name: str  # Parameter name, or RETURN.
    kind: ArgumentKind
    # VALUE: the type a stream holds the number in (see stream_type). HANDLE: the C type.
    # ARRAY: the type a stream holds an element in, uint8_t for what is declared void.
    # HANDLE_ARRAY: the C type of an element. CUSTOM: the argument class. GL_OBJECT: the C
    # type.
    type: str | None = None
    pointer: PointerMetadata | None = None  # Pointer parameters only.
    role: HandleRole | None = None  # HANDLE, HANDLE_ARRAY only.
    gl_object: GlObjectParam | None = None  # GL_OBJECT only.


@dataclass(frozen=True, kw_only=True)
class CommandCapture:
    """How a command is captured, or why it is not."""

    arguments: tuple[CapturedArgument, ...] = ()  # In parameter order.
    return_value: CapturedArgument | None = None
    # A query command: its values that are not plain data, by property name.
    info_query: dict[str, InfoValue] | None = None
    # What keeps the command from being captured, with the parameter each is about.
    unsupported: tuple[tuple[Unsupported, str], ...] = ()

    @property
    def enabled(self) -> bool:
        return not self.unsupported


def success_condition(return_value: CapturedArgument | None) -> str | None:
    """The C++ condition under which a command whose return value is captured as
    `return_value` succeeded, or None if its return value does not report failure."""
    if return_value is None:
        return None
    if return_value.kind == ArgumentKind.HANDLE:
        return 'command.m_Return.Value != nullptr'
    if return_value.kind == ArgumentKind.POINTER:
        return 'command.m_Return.Value != 0'
    if return_value.type == 'cl_int':
        return 'command.m_Return.Value == CL_SUCCESS'
    return None


def _is_number(type_name: str, registry: Registry) -> bool:
    """Whether a value of the type is a number of a fixed size."""
    chain = registry.alias_chain(type_name)
    declared = [registry.types.get(name) for name in chain]
    if any(entry is None or entry.alias_pointer_depth for entry in declared):
        return False
    return declared[-1].category == TypeCategory.BASE and declared[-1].name != 'void'


def stream_type(base_type: str, registry: Registry, declared_type: str | None = None) -> str:
    """The type a stream holds a number in whose declaration is built on the registry type
    `base_type`: `declared_type`, by default `base_type`, unless the width of `base_type`
    depends on the process (see STREAM_TYPES)."""
    return STREAM_TYPES.get(registry.alias_chain(base_type)[-1], declared_type or base_type)


def _capture(command: Command, registry: Registry, supported_extensions: frozenset[str],
             supported_commands: frozenset[str],
             pointer_params: dict[tuple[str, str], PointerMetadata] | None,
             roles: dict[tuple[str, str], HandleRole] | None,
             info_queries: dict[str, dict[str, InfoValue]],
             gl_object_params: dict[tuple[str, str], GlObjectParam]) -> CommandCapture:
    unsupported: list[tuple[Unsupported, str]] = []
    if (not command.is_core and command.name not in supported_commands
            and not supported_extensions.intersection(command.extensions)):
        unsupported.append((Unsupported.EXTENSION, ', '.join(command.extensions)))

    pointers = pointer_metadata(command, frozenset(info_queries), pointer_params)
    handles = handle_roles(command, registry, roles)
    consumed = consumed_params(pointers)
    arguments = []
    for param in command.params:
        if param.name in consumed:
            continue
        kind, type_name, role = None, None, None
        metadata = pointers.get(param.name)
        gl_object = gl_object_params.get((command.name, param.name))
        if gl_object is not None:
            kind, type_name = ArgumentKind.GL_OBJECT, param.type
        elif not param.is_pointer:
            if registry.is_handle(param.base_type):
                kind, type_name, role = ArgumentKind.HANDLE, param.type, handles[param.name]
            elif _is_number(param.base_type, registry):
                kind = ArgumentKind.VALUE
                type_name = stream_type(param.base_type, registry, param.type)
            else:
                unsupported.append((Unsupported.TYPE, param.name))
        elif metadata is None:
            unsupported.append((Unsupported.POINTER, param.name))
        elif metadata.kind in (LengthSourceKind.OPAQUE, LengthSourceKind.CALLBACK):
            kind = ArgumentKind.POINTER
        elif metadata.kind == LengthSourceKind.INFO_QUERY:
            kind = ArgumentKind.INFO_QUERY
        elif metadata.kind == LengthSourceKind.CUSTOM:
            kind, type_name = ArgumentKind.CUSTOM, metadata.argument
        elif param.pointer_depth != 1:
            unsupported.append((Unsupported.TYPE, param.name))
        elif registry.is_handle(param.base_type):
            role = handles.get(param.name)
            if role is None:
                unsupported.append((Unsupported.HANDLE, param.name))
            elif metadata.kind not in (LengthSourceKind.SIBLING_PARAM,
                                       LengthSourceKind.SINGLE_ELEMENT):
                unsupported.append((Unsupported.TYPE, param.name))
            else:
                kind, type_name = ArgumentKind.HANDLE_ARRAY, param.base_type
        elif _is_number(param.base_type, registry):
            kind, type_name = ArgumentKind.ARRAY, stream_type(param.base_type, registry)
        elif param.base_type in STRUCT_ARRAY_TYPES:
            kind, type_name = ArgumentKind.ARRAY, param.base_type
        elif param.base_type == 'void' and metadata.kind in (LengthSourceKind.SIBLING_PARAM,
                                                             LengthSourceKind.FIXED_COUNT):
            kind, type_name = ArgumentKind.ARRAY, 'uint8_t'
        else:
            unsupported.append((Unsupported.TYPE, param.name))
        if kind is not None:
            arguments.append(CapturedArgument(name=param.name, kind=kind, type=type_name,
                                              pointer=metadata, role=role,
                                              gl_object=gl_object))

    value = command.return_value
    return_value = None
    returned_pointer = (POINTER_PARAMS if pointer_params is None
                        else pointer_params).get((command.name, RETURN))
    if value.is_void:
        pass
    elif value.pointer_depth and returned_pointer is not None:
        return_value = CapturedArgument(name=RETURN, kind=ArgumentKind.POINTER,
                                        pointer=returned_pointer)
    elif value.pointer_depth:
        unsupported.append((Unsupported.RETURN, value.type))
    elif registry.is_handle(value.base_type):
        if RETURN in handles:
            return_value = CapturedArgument(name=RETURN, kind=ArgumentKind.HANDLE,
                                            type=value.type, role=handles[RETURN])
        else:
            unsupported.append((Unsupported.HANDLE, RETURN))
    elif _is_number(value.base_type, registry):
        return_value = CapturedArgument(name=RETURN, kind=ArgumentKind.VALUE,
                                        type=stream_type(value.base_type, registry,
                                                         value.type))
    else:
        unsupported.append((Unsupported.RETURN, value.type))

    return CommandCapture(arguments=tuple(arguments), return_value=return_value,
                          info_query=info_queries.get(command.name),
                          unsupported=tuple(unsupported))


def resolve_command_support(
    registry: Registry, commands: list[Command], *,
    supported_extensions: frozenset[str] = SUPPORTED_EXTENSIONS,
    supported_commands: frozenset[str] = SUPPORTED_COMMANDS,
    pointer_params: dict[tuple[str, str], PointerMetadata] | None = None,
    roles: dict[tuple[str, str], HandleRole] | None = None,
    info_queries: dict[str, dict[str, InfoValue]] | None = None,
    gl_object_params: dict[tuple[str, str], GlObjectParam] | None = None,
) -> dict[str, CommandCapture]:
    """Derive how each of the intercepted `commands` is captured and set Command.enabled
    across the registry accordingly.

    The metadata tables default to those of the metadata modules. Raises the error of the
    module whose table does not fit the registry.
    """
    if info_queries is None:
        info_queries = INFO_QUERIES
    if gl_object_params is None:
        gl_object_params = GL_OBJECT_PARAMS
    check_pointer_metadata(registry, pointer_params)
    check_handle_metadata(registry, roles)
    check_info_query_metadata(registry, info_queries)
    check_gl_object_metadata(registry, gl_object_params)
    unknown = sorted(supported_extensions - {e.name for e in registry.extensions})
    if unknown:
        raise ValueError(f'Supported extensions the OpenCL registry does not define: '
                         f'{", ".join(unknown)}')
    unknown = sorted(supported_commands - {c.name for c in registry.commands})
    if unknown:
        raise ValueError(f'Supported commands the OpenCL registry does not define: '
                         f'{", ".join(unknown)}')
    capture = {command.name: _capture(command, registry, supported_extensions,
                                      supported_commands, pointer_params, roles, info_queries,
                                      gl_object_params)
               for command in commands}
    for command in registry.commands:
        command.enabled = command.name in capture and capture[command.name].enabled
    return capture


def not_enabled_by_reason(capture: dict[str, CommandCapture]) -> dict[Unsupported, list[str]]:
    """Names of the commands that are not captured, by the first thing each one lacks in
    the order of Unsupported."""
    order = list(Unsupported)
    by_reason: dict[Unsupported, list[str]] = {}
    for name, entry in capture.items():
        if not entry.enabled:
            reason = min((reason for reason, _ in entry.unsupported), key=order.index)
            by_reason.setdefault(reason, []).append(name)
    return {reason: by_reason[reason] for reason in order if reason in by_reason}

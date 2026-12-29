# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Generates common/layer_interface: what the recorder, and later the player, share about
# the commands of a stream. These are the command identifiers and, for every command
# enabled for capture, its index among those commands, its command class, the coders that
# lay it out in a stream, its serializer and its hooks in a layer.

import re
from dataclasses import dataclass
from pathlib import Path

from command_ids import (
    ID_CL_BEGIN,
    ID_CL_SUPPLEMENTARY_BEGIN,
    ID_META_BEGIN,
    ID_META_BLOCKING_CALL_RETURNED,
    ID_META_BUFFER_CONTENTS,
    ID_META_UNSUPPORTED_COMMAND,
    ID_META_USM_MEMORY_UPDATE,
    ID_META_USM_WRITER_EVENT,
    command_id_name,
)
from command_support import ArgumentKind, CapturedArgument, CommandCapture
from generator_helpers import enabled_commands, mako_write
from handle_metadata import RETURN
from intermediates import Command, Parameter, Registry, TypeCategory
from pointer_metadata import LengthSourceKind, PointerDirection


@dataclass(frozen=True, kw_only=True)
class Member:
    """Member of a command class holding one argument of the command."""

    name: str  # 'm_context', 'm_Return'.
    type: str  # 'HandleArgument<cl_context>'.
    # Arguments its constructor gets from the parameters of the command, or None for a
    # member that is filled after the driver returned.
    initializer: str | None
    argument: CapturedArgument


_MEMBER_TEMPLATES = {
    ArgumentKind.VALUE: 'Argument<{}>',
    ArgumentKind.HANDLE: 'HandleArgument<{}>',
    ArgumentKind.ARRAY: 'ArrayArgument<{}>',
    ArgumentKind.HANDLE_ARRAY: 'HandleArrayArgument<{}>',
    ArgumentKind.INFO_QUERY: 'InfoQueryArgument',
    ArgumentKind.POINTER: 'PointerArgument',
    ArgumentKind.CUSTOM: '{}',
    ArgumentKind.GL_OBJECT: 'GlObjectArgument<{}>',
}


def member_name(argument_name: str) -> str:
    """Name of the member for the parameter `argument_name`, or for RETURN."""
    return 'm_Return' if argument_name == RETURN else f'm_{argument_name}'


def _initializer(argument: CapturedArgument, param: Parameter) -> str | None:
    name, metadata = argument.name, argument.pointer
    if argument.kind in (ArgumentKind.VALUE, ArgumentKind.HANDLE, ArgumentKind.GL_OBJECT):
        return name
    if argument.kind == ArgumentKind.POINTER:
        return f'reinterpret_cast<uintptr_t>({name})'
    if argument.kind == ArgumentKind.CUSTOM:
        return ', '.join([name, *metadata.captured_with])
    if argument.kind == ArgumentKind.INFO_QUERY or metadata.direction == PointerDirection.OUT:
        return None
    pointer = name
    if param.base_type == 'void':
        pointer = f'static_cast<const {argument.type}*>({name})'
    if metadata.condition is not None:
        pointer = f'({metadata.condition}) ? {pointer} : nullptr'
    length = {
        LengthSourceKind.SIBLING_PARAM: metadata.length_param,
        LengthSourceKind.SINGLE_ELEMENT: '1',
        LengthSourceKind.FIXED_COUNT: str(metadata.count),
        LengthSourceKind.NULL_TERMINATED: 'NullTerminated',
        LengthSourceKind.ZERO_TERMINATED_LIST: 'ZeroTerminatedList',
    }[metadata.kind]
    return f'{pointer}, {length}'


def command_members(command: Command, capture: CommandCapture) -> list[Member]:
    """Members of the class of an enabled `command`: its arguments in parameter order,
    then its return value."""
    def member(argument: CapturedArgument, initializer: str | None) -> Member:
        return Member(name=member_name(argument.name),
                      type=_MEMBER_TEMPLATES[argument.kind].format(argument.type),
                      initializer=initializer, argument=argument)

    members = [member(argument, _initializer(argument, command.param(argument.name)))
               for argument in capture.arguments]
    if capture.return_value is not None:
        members.append(member(capture.return_value, None))
    return members


def constructor_params(command: Command, capture: CommandCapture) -> list[Parameter]:
    """Parameters of `command` the constructor of its class takes: those it reads when the
    command is called. What the command writes is captured after the driver returned."""
    needed = set()
    for member in command_members(command, capture):
        if member.initializer is not None:
            needed.update(re.findall(r'[A-Za-z_]\w*', member.initializer))
    return [param for param in command.params if param.name in needed]


def error_code(command: Command, capture: CommandCapture) -> str | None:
    """The expression of the class of an enabled `command` for the error code the command
    returned or wrote through errcode_ret (Command::GetErrorCode), or None if it reports
    none."""
    if command.return_value.type == 'cl_int' and capture.return_value is not None:
        return f'{member_name(RETURN)}.Value'
    if any(argument.name == 'errcode_ret' and argument.kind == ArgumentKind.ARRAY
           for argument in capture.arguments):
        member = member_name('errcode_ret')
        return (f'{member}.HasValue && !{member}.Data.empty() '
                f'? std::optional<cl_int>({member}.Data[0]) : std::nullopt')
    return None


def handle_types(registry: Registry) -> list[str]:
    """Return the names of the handle types of `registry`, in its order. A type that is
    another name of a handle type is not one of its own."""
    return [declared.name for declared in registry.types.values()
            if declared.category == TypeCategory.HANDLE and declared.alias_of is None]


def generate_handle_type_index(registry: Registry, output_dir: Path) -> None:
    """Generate the header that numbers the handle types."""
    mako_write('handleTypeIndexAuto.h.mako',
               output_dir / 'common' / 'layer_interface' / 'handleTypeIndexAuto.h',
               handle_types=handle_types(registry))


def generate_layer_interface_files(commands: list[Command], capture: dict[str, CommandCapture],
                                   command_ids: dict[str, int],
                                   supplementary_command_ids: dict[str, int],
                                   output_dir: Path,
                                   coder_tests: Path | None = None) -> None:
    """Generate the files of common/layer_interface.

    `capture` says how the intercepted `commands` are captured (see command_support.py).
    `command_ids` and `supplementary_command_ids` are the identifiers of the two
    allocation tables (see command_ids.py).
    """
    layer_interface_dir = output_dir / 'common' / 'layer_interface'
    mako_write('commandIdsAuto.h.mako', layer_interface_dir / 'commandIdsAuto.h',
               command_ids=command_ids,
               supplementary_command_ids=supplementary_command_ids,
               id_meta_begin=ID_META_BEGIN,
               id_meta_unsupported_command=ID_META_UNSUPPORTED_COMMAND,
               id_meta_blocking_call_returned=ID_META_BLOCKING_CALL_RETURNED,
               id_meta_usm_memory_update=ID_META_USM_MEMORY_UPDATE,
               id_meta_usm_writer_event=ID_META_USM_WRITER_EVENT,
               id_meta_buffer_contents=ID_META_BUFFER_CONTENTS,
               id_cl_begin=ID_CL_BEGIN,
               id_cl_supplementary_begin=ID_CL_SUPPLEMENTARY_BEGIN)
    enabled = enabled_commands(commands)
    mako_write('commandIndexAuto.h.mako', layer_interface_dir / 'commandIndexAuto.h',
               commands=sorted(enabled, key=lambda command: command.name),
               command_id_name=command_id_name)
    objects = {
        'commands': enabled,
        'members': {command.name: command_members(command, capture[command.name])
                    for command in enabled},
        'constructor_params': {
            command.name: constructor_params(command, capture[command.name])
            for command in enabled},
        'error_codes': {command.name: error_code(command, capture[command.name])
                        for command in enabled},
        'command_id_name': command_id_name,
    }
    for name in ('commandsAuto.h', 'commandCodersAuto.h', 'commandCodersAuto.cpp',
                 'commandSerializersAuto.h', 'commandSerializersAuto.cpp', 'layerAuto.h'):
        mako_write(f'{name}.mako', layer_interface_dir / name, **objects)
    if coder_tests is not None:
        mako_write('commandCodersTestAuto.cpp.mako', coder_tests, **objects)

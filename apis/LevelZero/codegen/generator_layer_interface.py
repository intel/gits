# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Generates common/layer_interface: what the recorder, and later the player, share about
# the commands of a stream. These are the command identifiers, a class for every structure
# that is captured with the coders that lay it out in a stream, and for every command
# enabled for capture its command class, its coders, its serializer and its hooks in a
# layer.
#
# A command object copies what the command reads when it is constructed, before the driver
# is called, and what the command wrote after the call succeeded (CaptureWritten). Before
# the call, a pointer the command only writes through is recorded by whether it is null,
# and so is one whose elements hold nothing the command reads although it is [in,out]:
# handles the command returns, buffers it fills, pointers to texts the driver owns. Of a
# structure the command reads and writes, only the members it reads are copied then.

import re
from collections.abc import Callable
from dataclasses import dataclass
from pathlib import Path

from command_ids import (
    ID_LEVELZERO_BEGIN,
    ID_META_BEGIN,
    ID_META_BLOCKING_CALL_RETURNED,
    ID_META_MEMORY_UPDATE,
    ID_META_UNSUPPORTED_COMMAND,
    command_id_name,
)
from command_support import (
    RETURN,
    ArgumentKind,
    CapturedArgument,
    CommandCapture,
    LengthKind,
    StructCapture,
)
from generator_helpers import enabled_commands, mako_write
from intermediates import Command, Declaration, Direction, Registry, Struct

# The commands GITS adds to a stream, written by hand in commandsCustom.h, each with a
# serializer named after it. Every layer gets hooks for them.
CUSTOM_COMMANDS: tuple[str, ...] = ('UnsupportedCommand', 'MemoryUpdateCommand',
                                    'BlockingCallReturnedCommand')

# The hand-written argument classes (customArguments.h, arguments.h), with the siblings
# their constructors take after the parameter or the member, before the capture scope.
CUSTOM_ARGUMENT_SIBLINGS: dict[str, tuple[str, ...]] = {
    'ExternalHandleArgument': ('name',),
    'ExternalNameArgument': (),
    'ExportedHandleArgument': (),
    'KernelArgumentValue': ('argSize',),
    'KernelTimestampsResultsArgument': ('pCount',),
    'ModuleConstantsArgument': ('format', 'inputSize', 'pInputModule'),
    'ModuleInputsArgument': ('count', 'inputSizes'),
    'ModuleProgramConstantsArgument': ('count', 'inputSizes', 'pInputModules'),
}

# The hand-written argument classes that may hold objects or Windows handles, which
# VisitHandles walks.
CUSTOM_ARGUMENTS_HOLDING_HANDLES = frozenset(
    {'ExportedHandleArgument', 'ExternalHandleArgument', 'KernelArgumentValue'})

# The hand-written argument classes that hold a Windows handle another API exported, which the
# recorder gives the key of the command that exported it (see externalHandleCapture.h).
IMPORTED_HANDLE_ARGUMENTS = frozenset({'ExternalHandleArgument'})

# Arguments whose elements hold nothing the command reads, even where they are [in,out].
_WRITTEN_ELEMENT_KINDS = frozenset({
    ArgumentKind.HANDLE_ARRAY,
    ArgumentKind.BYTES,
    ArgumentKind.STRING_ARRAY,
})

# Argument classes that record whether a pointer is null (PresenceTag).
_PRESENCE_KINDS = frozenset({
    ArgumentKind.ARRAY,
    ArgumentKind.BYTES,
    ArgumentKind.HANDLE_ARRAY,
    ArgumentKind.STRUCT_ARRAY,
    ArgumentKind.STRING_ARRAY,
})

# Numbers whose width depends on the process, which a structure held as its bytes must not
# have.
_POINTER_WIDTH_TYPES = frozenset({'size_t', 'uintptr_t', 'intptr_t'})

_STRUCTURE_TYPE_SUFFIX = '_structure_type_t'


@dataclass(frozen=True, kw_only=True)
class CommandMember:
    """Member of a command class holding one argument of the command."""

    name: str  # 'm_hContext', 'm_Return'.
    type: str  # 'HandleArgument<ze_context_handle_t>'.
    # Arguments of the constructor of `type` before the driver is called, or None for a
    # member that is only filled after the call.
    initializer: str | None
    # Arguments of the constructor of `type` after the call succeeded, or None for a member
    # the command does not write.
    written: str | None
    argument: CapturedArgument


@dataclass(frozen=True, kw_only=True)
class StructureMember:
    """Member of a structure class holding one member of the structure."""

    name: str  # 'm_pNext'.
    type: str  # 'ChainArgument<ze_structure_type_t>'.
    arguments: str  # Arguments of the constructor of `type`: 'v.pNext, scope'.
    written_only: bool  # Whether only the capture after the call copies it.


@dataclass(frozen=True, kw_only=True)
class StructureClass:
    """The class holding a structure the generator captures (Structure<T>)."""

    name: str  # The C type: 'ze_device_properties_t'.
    plain: bool  # Held as its bytes, in m_Value.
    members: tuple[StructureMember, ...] = ()
    stype: str | None = None  # The value stype is initialized with.
    # The members that may hold objects, which VisitHandles walks: 'm_pNext'. Empty for a
    # structure that holds none, which has no VisitHandles.
    handle_members: tuple[str, ...] = ()


@dataclass(frozen=True, kw_only=True)
class StructureTypes:
    """The structures of the values of an enumeration of structure types."""

    name: str  # 'ze_structure_type_t'.
    captured: tuple[tuple[str, str], ...]  # Values and the structures GITS captures.
    refused: tuple[tuple[str, str], ...]  # Values and the structures GITS does not capture.

    @property
    def captured_structures(self) -> list[str]:
        """Each structure of `captured` once, in their order."""
        return list(dict.fromkeys(structure for _, structure in self.captured))


def member_name(argument_name: str) -> str:
    """Name of the member for the parameter or member `argument_name`, or for RETURN."""
    return 'm_Return' if argument_name == RETURN else f'm_{argument_name}'


def _argument_type(argument: CapturedArgument, stype_enum: str | None) -> str:
    kind = argument.kind
    if kind == ArgumentKind.CHAIN:
        return f'ChainArgument<{stype_enum}>'
    return {
        ArgumentKind.VALUE: 'Argument<{}>',
        ArgumentKind.HANDLE: 'HandleArgument<{}>',
        ArgumentKind.STRUCT: 'Structure<{}>',
        ArgumentKind.ARRAY: 'ArrayArgument<{}>',
        ArgumentKind.BYTES: 'ArrayArgument<uint8_t>',
        ArgumentKind.STRING: 'ArrayArgument<char>',
        ArgumentKind.HANDLE_ARRAY: 'HandleArrayArgument<{}>',
        ArgumentKind.STRUCT_ARRAY: 'StructArrayArgument<{}>',
        ArgumentKind.STRING_ARRAY: 'StringArrayArgument',
        ArgumentKind.MEMORY: 'MemoryArgument',
        ArgumentKind.MEMORY_ARRAY: 'MemoryArrayArgument',
        ArgumentKind.OPAQUE: 'PointerArgument',
        ArgumentKind.CUSTOM: '{}',
    }[kind].format(argument.type)


def _pointer(argument: CapturedArgument, prefix: str) -> str:
    """The C expression of the pointer to the elements of `argument`."""
    name = f'{prefix}{argument.name}'
    return f'({name} ? *{name} : nullptr)' if argument.indirect else name


def _count(argument: CapturedArgument, prefix: str) -> str:
    """The C expression of the number of elements of `argument`."""
    length = argument.length
    if length is None or length.kind == LengthKind.SINGLE:
        return '1'
    if length.kind == LengthKind.FIXED:
        return length.count
    if length.kind == LengthKind.RANGE:
        count = f'{prefix}{length.count}'
        if length.count_is_pointer:
            return f'({count} ? static_cast<size_t>(*{count}) : 0)'
        return f'static_cast<size_t>({count})'
    raise ValueError(f'{argument.name}: no count for a length of the kind {length.kind}')


def _arguments(argument: CapturedArgument, declaration: Declaration, prefix: str,
               scope: str) -> str:
    """Arguments of the constructor of the class of `argument`, which copies it from the
    parameter or member `declaration`. `prefix` precedes the names of the parameters or of
    the members: 'v.'. `scope` is the C expression of the capture scope."""
    name = f'{prefix}{argument.name}'
    kind = argument.kind
    if kind in (ArgumentKind.VALUE, ArgumentKind.HANDLE):
        return name
    if kind in (ArgumentKind.STRUCT, ArgumentKind.CHAIN):
        return f'{name}, {scope}'
    if kind == ArgumentKind.STRING:
        if declaration.base_type != 'char':
            return f'static_cast<const char*>({name}), NullTerminated'
        return f'{name}, NullTerminated'
    if kind in (ArgumentKind.ARRAY, ArgumentKind.HANDLE_ARRAY, ArgumentKind.STRING_ARRAY,
                ArgumentKind.MEMORY_ARRAY):
        return f'{_pointer(argument, prefix)}, {_count(argument, prefix)}'
    if kind == ArgumentKind.BYTES:
        return f'static_cast<const uint8_t*>({_pointer(argument, prefix)}), ' \
               f'{_count(argument, prefix)}'
    if kind == ArgumentKind.STRUCT_ARRAY:
        return f'{_pointer(argument, prefix)}, {_count(argument, prefix)}, {scope}'
    if kind == ArgumentKind.MEMORY:
        return f'{name} ? *{name} : nullptr' if declaration.pointer_depth == 2 else name
    if kind == ArgumentKind.OPAQUE:
        if declaration.pointer_depth == 2:
            return f'{name} ? reinterpret_cast<uintptr_t>(*{name}) : 0'
        return f'reinterpret_cast<uintptr_t>({name})'
    if kind == ArgumentKind.CUSTOM:
        if argument.type not in CUSTOM_ARGUMENT_SIBLINGS:
            raise ValueError(f'{argument.name}: the argument class {argument.type} is not '
                             f'in CUSTOM_ARGUMENT_SIBLINGS')
        siblings = [f'{prefix}{sibling}' for sibling in CUSTOM_ARGUMENT_SIBLINGS[argument.type]]
        return ', '.join([name, *siblings, scope])
    raise ValueError(f'{argument.name}: no argument class for the kind {kind}')


def _structure_type_enum(registry: Registry, name: str, where: str) -> str:
    if name not in registry.enums or not name.endswith(_STRUCTURE_TYPE_SUFFIX):
        raise ValueError(f'{where}: a chain without an enumeration of structure types '
                         f'({name})')
    return name


def _command_chain_enum(registry: Registry, command: Command) -> str:
    """The enumeration of the structure types of a chain a parameter of `command` points
    to: that of the namespace of the command."""
    return _structure_type_enum(registry, f'{command.namespace}{_STRUCTURE_TYPE_SUFFIX}',
                                command.name)


def _struct_chain_enum(registry: Registry, struct: Struct) -> str:
    """The enumeration of the structure types of the chain of `struct`: that of its stype."""
    stype = struct.member('stype')
    name = stype.type if stype is not None else f'{struct.namespace}{_STRUCTURE_TYPE_SUFFIX}'
    return _structure_type_enum(registry, name, struct.name)


def command_members(registry: Registry, command: Command,
                    capture: CommandCapture) -> list[CommandMember]:
    """Members of the class of an enabled `command`: its arguments in parameter order, then
    its return value."""
    stype_enum = None
    if any(argument.kind == ArgumentKind.CHAIN for argument in capture.arguments):
        stype_enum = _command_chain_enum(registry, command)
    members = []
    for argument in capture.arguments:
        param = command.param(argument.name)
        member_type = _argument_type(argument, stype_enum)
        written = None
        # The optional address queries are [in,out], but only the slot's presence is input.
        if (param.pointer_depth == 2 and argument.direction != Direction.IN and
                argument.kind in (ArgumentKind.MEMORY, ArgumentKind.OPAQUE)):
            member_type = 'OutputPointerArgument'
            initializer = f'Presence, {argument.name}'
            written = argument.name
        elif argument.direction == Direction.IN:
            initializer = _arguments(argument, param, '', 'CaptureScope::All')
        else:
            written = _arguments(argument, param, '', 'CaptureScope::All')
            elements_written = argument.kind in _WRITTEN_ELEMENT_KINDS or argument.indirect
            if argument.direction == Direction.IN_OUT and not elements_written:
                initializer = _arguments(argument, param, '', 'CaptureScope::Read')
            elif argument.kind in _PRESENCE_KINDS:
                initializer = f'Presence, {_pointer(argument, "")}'
            else:
                initializer = None
        members.append(CommandMember(name=member_name(argument.name), type=member_type,
                                     initializer=initializer, written=written,
                                     argument=argument))
    if capture.return_value is not None:
        members.append(CommandMember(name=member_name(RETURN),
                                     type=_argument_type(capture.return_value, None),
                                     initializer=None, written=None,
                                     argument=capture.return_value))
    return members


def _params_used(command: Command, expressions: list[str]) -> list[Declaration]:
    names = set()
    for expression in expressions:
        names.update(re.findall(r'[A-Za-z_]\w*', expression))
    return [param for param in command.params if param.name in names]


def constructor_params(command: Command, members: list[CommandMember]) -> list[Declaration]:
    """Parameters of `command` the constructor of its class takes: those it copies before
    the driver is called."""
    return _params_used(command, [m.initializer for m in members if m.initializer is not None])


def written_params(command: Command, members: list[CommandMember]) -> list[Declaration]:
    """Parameters of `command` that CaptureWritten takes: those it copies after the call."""
    return _params_used(command, [m.written for m in members if m.written is not None])


def _structure_class(registry: Registry, capture: StructCapture,
                     holding: set[str]) -> StructureClass:
    struct = registry.structs[capture.name]
    if capture.is_plain:
        wide = [member.name for member in struct.members
                if registry.resolve(member.base_type) in _POINTER_WIDTH_TYPES]
        if wide:
            raise ValueError(f'{struct.name}: held as its bytes, but the width of '
                             f'{", ".join(wide)} depends on the process')
        return StructureClass(name=struct.name, plain=True, stype=struct.stype)
    stype_enum = None
    if any(member.kind == ArgumentKind.CHAIN for member in capture.members):
        stype_enum = _struct_chain_enum(registry, struct)
    members = tuple(
        StructureMember(name=member_name(member.name),
                        type=_argument_type(member, stype_enum),
                        arguments=_arguments(member, struct.member(member.name), 'v.', 'scope'),
                        written_only=member.direction == Direction.OUT)
        for member in capture.members)
    handle_members = tuple(member_name(member.name) for member in capture.members
                           if holds_handles(member, holding))
    return StructureClass(name=struct.name, plain=False, members=members, stype=struct.stype,
                          handle_members=handle_members)


def _ordered_structures(captured: dict[str, StructCapture]) -> list[str]:
    """The names of the `captured` structures, each after those it holds."""
    ordered: list[str] = []
    visiting: set[str] = set()

    def visit(name: str) -> None:
        if name in ordered:
            return
        if name in visiting:
            raise ValueError(f'The structure {name} holds itself')
        visiting.add(name)
        for member in captured[name].members:
            if member.kind in (ArgumentKind.STRUCT, ArgumentKind.STRUCT_ARRAY):
                visit(member.type)
        visiting.discard(name)
        ordered.append(name)

    for name in captured:
        visit(name)
    return ordered


def holds_handles(argument: CapturedArgument, holding: set[str]) -> bool:
    """Whether `argument` may hold objects; `holding` are the structures that may (see
    structures_holding_handles). A chain may hold any structure."""
    if argument.kind in (ArgumentKind.HANDLE, ArgumentKind.HANDLE_ARRAY, ArgumentKind.CHAIN):
        return True
    if argument.kind in (ArgumentKind.STRUCT, ArgumentKind.STRUCT_ARRAY):
        return argument.type in holding
    if argument.kind == ArgumentKind.CUSTOM:
        return argument.type in CUSTOM_ARGUMENTS_HOLDING_HANDLES
    return False


def _captured_structures(structs: dict[str, StructCapture]) -> dict[str, StructCapture]:
    return {name: capture for name, capture in structs.items() if capture.enabled}


def _structures_where(structs: dict[str, StructCapture],
                      member_qualifies: Callable[[CapturedArgument, set[str]], bool]) -> set[str]:
    """The names of the captured structures with a member for which `member_qualifies`,
    given the structures found so far, each considered after those it holds."""
    captured = _captured_structures(structs)
    found: set[str] = set()
    for name in _ordered_structures(captured):
        if any(member_qualifies(member, found) for member in captured[name].members):
            found.add(name)
    return found


def structures_holding_handles(structs: dict[str, StructCapture]) -> set[str]:
    """The names of the captured structures that may hold objects, directly, in the
    structures they hold or in their chains."""
    return _structures_where(structs, holds_handles)


def may_import_handles(argument: CapturedArgument, importing: set[str]) -> bool:
    """Whether `argument` may hold a Windows handle another API exported; `importing` are the
    structures that may (see structures_importing_handles). A chain may hold any structure."""
    if argument.kind == ArgumentKind.CHAIN:
        return True
    if argument.kind in (ArgumentKind.STRUCT, ArgumentKind.STRUCT_ARRAY):
        return argument.type in importing
    if argument.kind == ArgumentKind.CUSTOM:
        return argument.type in IMPORTED_HANDLE_ARGUMENTS
    return False


def structures_importing_handles(structs: dict[str, StructCapture]) -> set[str]:
    """The names of the captured structures that may hold Windows handles another API
    exported, directly, in the structures they hold or in their chains."""
    return _structures_where(structs, may_import_handles)


def structure_classes(registry: Registry,
                      structs: dict[str, StructCapture]) -> list[StructureClass]:
    """The classes of the structures that are captured, each after those it holds."""
    captured = _captured_structures(structs)
    holding = structures_holding_handles(structs)
    return [_structure_class(registry, captured[name], holding)
            for name in _ordered_structures(captured)]


def structure_types(registry: Registry,
                    structs: dict[str, StructCapture]) -> list[StructureTypes]:
    """The enumerations of structure types, with the structure of each value. A value that
    names no structure is left out, and so is one that has the number of another value of
    the same structure."""
    by_stype = registry.structure_types()
    enumerations = []
    for enum in registry.enums.values():
        if not enum.name.endswith(_STRUCTURE_TYPE_SUFFIX):
            continue
        captured, refused = [], []
        structure_of_number: dict[int, str] = {}
        for value in enum.values:
            struct = by_stype.get(value.name)
            if struct is None:
                continue
            number = int(value.value, 0)
            if number in structure_of_number:
                if structure_of_number[number] != struct.name:
                    raise ValueError(f'{enum.name}: {value.name} has the number of a value of '
                                     f'{structure_of_number[number]}')
                continue
            structure_of_number[number] = struct.name
            (captured if structs[struct.name].enabled else refused).append(
                (value.name, struct.name))
        enumerations.append(StructureTypes(name=enum.name, captured=tuple(captured),
                                           refused=tuple(refused)))
    return enumerations


def generate_layer_interface_files(registry: Registry, capture: dict[str, CommandCapture],
                                   structs: dict[str, StructCapture],
                                   command_ids: dict[str, int], output_dir: Path,
                                   coder_tests: Path | None = None) -> None:
    """Generate the files of common/layer_interface.

    `capture` and `structs` say how the commands and the structures are captured (see
    command_support.py). `command_ids` are the identifiers of the allocation table (see
    command_ids.py).
    """
    layer_interface_dir = output_dir / 'common' / 'layer_interface'
    mako_write('commandIdsAuto.h.mako', layer_interface_dir / 'commandIdsAuto.h',
               command_ids=command_ids, id_meta_begin=ID_META_BEGIN,
               id_meta_unsupported_command=ID_META_UNSUPPORTED_COMMAND,
               id_meta_memory_update=ID_META_MEMORY_UPDATE,
               id_meta_blocking_call_returned=ID_META_BLOCKING_CALL_RETURNED,
               id_levelzero_begin=ID_LEVELZERO_BEGIN)

    enabled = enabled_commands(registry.commands)
    members = {command.name: command_members(registry, command, capture[command.name])
               for command in enabled}
    objects = {
        'commands': enabled,
        'members': members,
        'constructor_params': {command.name: constructor_params(command, members[command.name])
                               for command in enabled},
        'written_params': {command.name: written_params(command, members[command.name])
                           for command in enabled},
        'command_id_name': command_id_name,
        'structures': structure_classes(registry, structs),
        'structure_types': structure_types(registry, structs),
        'custom_commands': CUSTOM_COMMANDS,
    }
    for name in ('structuresAuto.h', 'structuresAuto.cpp', 'commandsAuto.h',
                 'commandIndexAuto.h', 'commandCodersAuto.h', 'commandCodersAuto.cpp',
                 'commandSerializersAuto.h', 'commandSerializersAuto.cpp', 'layerAuto.h'):
        mako_write(f'{name}.mako', layer_interface_dir / name, **objects)
    if coder_tests is not None:
        mako_write('commandCodersTestAuto.cpp.mako', coder_tests, **objects)

# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Per-command capture support, derived from the annotations of the specification.
#
# Capturing a command into a stream needs to know of every argument whether the command
# reads or writes it, how many elements a pointer points to, which values are objects and
# what the command does with them. The Level Zero specification states it for nearly every
# parameter and member: [in], [out] and [in,out] for the direction, [range(0, count)] for
# the length of an array, [optional] for a pointer that may be null, [release] for an
# object or allocation the command destroys, and stype and pNext for structures that are
# extended by chains. As with vk.xml for Vulkan, this module derives from them how each
# argument is captured, and enables every command whose arguments are all described.
# Nothing lists the enabled commands by name.
#
# Where the specification is silent or wrong (an address of device memory declared as a
# number pointer, a buffer of bytes without a range, a destroy without [release]),
# annotation_overrides.py states what applies. The summary of the generator says for every
# command that is not enabled what it lacks.
#
# A pointer to a number, an enumeration or a structure without a range points to one
# element. A pointer to bytes or characters without a range has no length the
# specification states, unless it is constant text that the command reads, which ends at
# its terminator.

import re
from dataclasses import dataclass

from annotation_overrides import (
    MEMBER_OVERRIDES,
    PARAM_OVERRIDES,
    Override,
    OverrideKind,
    check_overrides,
)
from intermediates import Command, Declaration, Direction, Range, Registry, StrEnum, Struct

# Name of the return value where an argument name is expected.
RETURN = 'return'

# C types of numbers, as the stream holds each. A stream holds a number whose width depends
# on the process in 64 bits.
NUMBER_TYPES: dict[str, str] = {
    'char': 'char',
    'int': 'int32_t',
    'unsigned int': 'uint32_t',
    'float': 'float',
    'double': 'double',
    'int8_t': 'int8_t',
    'int16_t': 'int16_t',
    'int32_t': 'int32_t',
    'int64_t': 'int64_t',
    'uint8_t': 'uint8_t',
    'uint16_t': 'uint16_t',
    'uint32_t': 'uint32_t',
    'uint64_t': 'uint64_t',
    'size_t': 'uint64_t',
    'uintptr_t': 'uint64_t',
    'ze_result_t': 'ze_result_t',
}

# Element types of pointers that point to bytes or text: without a range, their length is
# not known.
_BYTE_TYPES = frozenset({'void', 'char', 'uint8_t'})

# Names of commands whose handle outputs are objects that exist already, which the command
# looks up: zeDriverGet, zeDeviceGetSubDevices, zesDeviceEnumFans, zeInitDrivers. The
# handle outputs of every other command are objects it creates.
_LOOKUP_COMMAND = re.compile(r'(Get|Enum|Init)[A-Z0-9]?')


class ArgumentKind(StrEnum):
    """How a parameter, a member or a return value is captured."""

    VALUE = 'value'  # A number or an enumerant, as it is.
    HANDLE = 'handle'  # An object, by its key.
    STRUCT = 'struct'  # A structure, member by member; a union, as its bytes.
    ARRAY = 'array'  # The numbers a pointer or a member array holds.
    HANDLE_ARRAY = 'handle_array'  # The objects a pointer points to, by their keys.
    STRUCT_ARRAY = 'struct_array'  # The structures a pointer or a member array holds.
    STRING = 'string'  # Text up to and including its terminator.
    STRING_ARRAY = 'string_array'  # Pointers to texts, each up to its terminator.
    # The structures chained through pNext, each by the value of its stype; or such a
    # structure and its chain, where a pointer to void points to one.
    CHAIN = 'chain'
    # An address in memory the application allocated through the API or on the host. The
    # stream holds the address; what the memory holds is followed apart from the command,
    # as for the unified shared memory of OpenCL.
    MEMORY = 'memory'
    # The addresses a pointer points to, each as MEMORY, with the number of bytes at each
    # in a sibling array (`element_lengths`).
    MEMORY_ARRAY = 'memory_array'
    BYTES = 'bytes'  # Bytes a pointer points to, as many as a sibling states.
    OPAQUE = 'opaque'  # The value of a pointer that the command does not read through.
    CUSTOM = 'custom'  # By a hand-written argument class.


class LengthKind(StrEnum):
    """How the number of elements behind a pointer is known."""

    SINGLE = 'single'  # Exactly one element.
    # A sibling parameter or member holds the count (`count`), or points to it
    # (`count_is_pointer`). For a pointer the command writes through, that is the capacity
    # the application offers, and the count the command wrote when the sibling is written.
    RANGE = 'range'
    # As many elements as the declaration of a member array states, or as a constant
    # states for the buffer a pointer points to (`count`).
    FIXED = 'fixed'
    NULL_TERMINATED = 'null_terminated'  # Text, up to and including its terminator.


@dataclass(frozen=True, kw_only=True)
class Length:
    kind: LengthKind
    count: str | None = None  # RANGE: the sibling. FIXED: the constant or literal.
    count_is_pointer: bool = False


class HandleRole(StrEnum):
    """What a command does with an object it takes or returns."""

    USE = 'use'  # Takes an object that exists.
    CREATE = 'create'  # Returns a new object.
    GET = 'get'  # Returns an object that exists, or that the driver owns.
    RELEASE = 'release'  # Destroys the object.


class Unsupported(StrEnum):
    """Why an argument is not captured. The values complete 'N commands ...'."""

    ANNOTATION = 'with an annotation that cannot be resolved'
    POINTER = 'with a pointer to bytes whose length the specification does not state'
    STRUCT = 'with a structure that has a member that is not captured'
    TYPE = 'with an argument of a type that is not captured'
    PROCESS = 'with a value valid only in the recording process'
    RETURN = 'with a return value that is not captured'


@dataclass(frozen=True, kw_only=True)
class CapturedArgument:
    """How one parameter, member or return value is captured."""

    name: str  # Parameter or member name, or RETURN.
    kind: ArgumentKind
    direction: Direction
    # VALUE, ARRAY: the type a stream holds a number in. HANDLE, HANDLE_ARRAY: the C type
    # of the handle. STRUCT, STRUCT_ARRAY: the structure. CUSTOM: the argument class.
    # Otherwise None.
    type: str | None = None
    length: Length | None = None  # Pointers and member arrays; MEMORY: in bytes, if known.
    optional: bool = False  # A pointer that may be null, or an object that may be absent.
    role: HandleRole | None = None  # HANDLE, HANDLE_ARRAY.
    release: bool = False  # MEMORY: the command frees the allocation.
    # MEMORY_ARRAY: the sibling array holding the number of bytes at each address.
    element_lengths: str | None = None
    # BYTES, ARRAY: the elements are behind the pointer the argument points to, which the
    # application owns: char** pString.
    indirect: bool = False


@dataclass(frozen=True, kw_only=True)
class StructCapture:
    """How the members of a structure are captured, or why some are not."""

    name: str
    members: tuple[CapturedArgument, ...] = ()
    # Members that are not captured, with why: 'pInputModule'. A member of a nested
    # structure is named by its path: 'pBuildFlags->pFlags'.
    unsupported: tuple[tuple[Unsupported, str], ...] = ()
    # Whether the structure holds numbers only, directly or in nested structures and member
    # arrays, so that a stream can hold it as its bytes.
    is_plain: bool = False

    @property
    def enabled(self) -> bool:
        return not self.unsupported


@dataclass(frozen=True, kw_only=True)
class CommandCapture:
    """How a command is captured, or why it is not."""

    arguments: tuple[CapturedArgument, ...] = ()  # In parameter order.
    return_value: CapturedArgument | None = None
    # What keeps the command from being captured, with the argument each is about.
    unsupported: tuple[tuple[Unsupported, str], ...] = ()

    @property
    def enabled(self) -> bool:
        return not self.unsupported


class _Unsupported(Exception):
    def __init__(self, reason: Unsupported, detail: str) -> None:
        super().__init__(detail)
        self.reason = reason
        self.detail = detail


class _Resolver:
    def __init__(self, registry: Registry, param_overrides: dict[tuple[str, str], Override],
                 member_overrides: dict[tuple[str, str], Override]) -> None:
        self.registry = registry
        self.param_overrides = param_overrides
        self.member_overrides = member_overrides
        self.structs: dict[str, StructCapture | None] = {}

    def struct(self, name: str) -> StructCapture:
        """How the structure `name` is captured. A structure that contains itself is
        assumed captured where it recurs."""
        if name in self.structs:
            return self.structs[name] or StructCapture(name=name)
        self.structs[name] = None
        struct = self.registry.structs[name]
        siblings = {member.name: member for member in struct.members}
        members, unsupported = [], []
        for member in struct.members:
            try:
                members.append(self.argument(member, siblings, struct.name,
                                             self.member_overrides.get((name, member.name)),
                                             is_param=False))
            except _Unsupported as error:
                path = member.name if error.detail == member.name else \
                    f'{member.name}->{error.detail}'
                unsupported.append((error.reason, path))
        is_plain = not unsupported and all(self._is_plain(member) for member in members)
        if struct.is_union and not unsupported and not is_plain:
            unsupported.append((Unsupported.TYPE, 'members that are not numbers'))
        capture = StructCapture(name=name, members=tuple(members),
                                unsupported=tuple(unsupported), is_plain=is_plain)
        self.structs[name] = capture
        return capture

    def _is_plain(self, member: CapturedArgument) -> bool:
        if member.kind == ArgumentKind.VALUE:
            return True
        fixed = member.length is not None and member.length.kind == LengthKind.FIXED
        if member.kind == ArgumentKind.ARRAY:
            return fixed
        if member.kind == ArgumentKind.STRUCT or (member.kind == ArgumentKind.STRUCT_ARRAY
                                                  and fixed):
            return self.struct(member.type).is_plain
        return False

    def _length(self, declaration: Declaration, value_range: Range | None,
                siblings: dict[str, Declaration]) -> Length:
        if declaration.array_size is not None:
            return Length(kind=LengthKind.FIXED, count=declaration.array_size)
        if value_range is None:
            return Length(kind=LengthKind.SINGLE)
        sibling = siblings.get(value_range.end)
        if value_range.begin != '0' or sibling is None or sibling is declaration:
            raise _Unsupported(Unsupported.ANNOTATION, declaration.name)
        sibling_type = self.registry.resolve(sibling.base_type)
        depth = 1 if value_range.end_is_pointer else 0
        if sibling.pointer_depth != depth or sibling_type not in NUMBER_TYPES:
            raise _Unsupported(Unsupported.ANNOTATION, declaration.name)
        return Length(kind=LengthKind.RANGE, count=value_range.end,
                      count_is_pointer=value_range.end_is_pointer)

    def _handle_role(self, declaration: Declaration, release: bool, owner: str,
                     is_param: bool) -> HandleRole:
        """What the command `owner`, or a command taking the structure `owner`, does with
        the objects of a handle parameter or member."""
        if release:
            return HandleRole.RELEASE
        if not declaration.is_pointer or not declaration.annotations.direction.is_written:
            return HandleRole.USE
        if not is_param:
            return HandleRole.GET
        command = self.registry.command(owner)
        local_name = command.name[len(command.class_name):]
        return HandleRole.GET if _LOOKUP_COMMAND.match(local_name) else HandleRole.CREATE

    def _memory_array(self, declaration: Declaration, override: Override,
                      siblings: dict[str, Declaration], owner: str) -> CapturedArgument:
        where = f'{owner}.{declaration.name}'
        if declaration.pointer_depth != 2 or declaration.base_type != 'void':
            raise ValueError(f'{where}: a {override.kind} override of a "{declaration.type}", '
                             f'not of an array of addresses')
        value_range = override.range or declaration.annotations.range
        length = self._length(declaration, value_range, siblings)
        lengths = siblings[override.length]
        if lengths.pointer_depth != 1 or self.registry.resolve(lengths.base_type) \
                not in NUMBER_TYPES or lengths.annotations.range != value_range:
            raise ValueError(f'{where}: "{override.length}" is not an array of numbers with '
                             f'the range of the addresses')
        return CapturedArgument(name=declaration.name, kind=ArgumentKind.MEMORY_ARRAY,
                                direction=declaration.annotations.direction, length=length,
                                optional=declaration.annotations.optional,
                                element_lengths=override.length)

    def _overridden(self, declaration: Declaration, override: Override,
                    siblings: dict[str, Declaration], owner: str) -> CapturedArgument:
        annotations = declaration.annotations
        if override.kind == OverrideKind.MEMORY_ARRAY:
            return self._memory_array(declaration, override, siblings, owner)
        where = f'{owner}.{declaration.name}'
        length = None
        if override.length is not None:
            length = self._length(declaration, Range(begin='0', end=override.length,
                                                     end_is_pointer=override.length_is_pointer),
                                  siblings)
        elif override.size is not None:
            length = Length(kind=LengthKind.FIXED, count=override.size)
        common = {'name': declaration.name, 'direction': annotations.direction,
                  'optional': annotations.optional}
        if override.kind == OverrideKind.STRING:
            if declaration.pointer_depth != 1 or not declaration.is_const \
                    or declaration.base_type not in _BYTE_TYPES \
                    or annotations.direction != Direction.IN:
                raise ValueError(f'{where}: a {override.kind} override of a '
                                 f'"{declaration.type}" that the command does not only read')
            return CapturedArgument(kind=ArgumentKind.STRING, type='char',
                                    length=Length(kind=LengthKind.NULL_TERMINATED), **common)
        if override.kind == OverrideKind.CHAIN:
            if declaration.pointer_depth != 1 or declaration.base_type != 'void':
                raise ValueError(f'{where}: a {override.kind} override of a '
                                 f'"{declaration.type}", not of a pointer to void')
            return CapturedArgument(kind=ArgumentKind.CHAIN, **common)
        if override.kind == OverrideKind.MEMORY:
            if not declaration.is_pointer:
                raise ValueError(f'{where}: memory override of a value')
            return CapturedArgument(kind=ArgumentKind.MEMORY, length=length,
                                    release=annotations.release or override.release,
                                    **common)
        if override.kind == OverrideKind.OPAQUE:
            return CapturedArgument(kind=ArgumentKind.OPAQUE, **common)
        if override.kind == OverrideKind.CUSTOM:
            return CapturedArgument(kind=ArgumentKind.CUSTOM, type=override.argument,
                                    length=length, **common)
        if length is None:
            raise ValueError(f'{where}: {override.kind} override without a length')
        depth = 2 if override.indirect else 1
        if declaration.pointer_depth != depth:
            raise ValueError(f'{where}: a {override.kind} override of a '
                             f'"{declaration.type}" needs a pointer depth of {depth}')
        if override.kind == OverrideKind.BYTES:
            return CapturedArgument(kind=ArgumentKind.BYTES, type='uint8_t', length=length,
                                    indirect=override.indirect, **common)
        return CapturedArgument(kind=ArgumentKind.ARRAY, type='char', length=length,
                                indirect=override.indirect, **common)

    def argument(self, declaration: Declaration, siblings: dict[str, Declaration],
                 owner: str, override: Override | None, is_param: bool) -> CapturedArgument:
        """How a parameter (`is_param`: of the command `owner`) or a member (of the
        structure `owner`) is captured. Raises _Unsupported if it is not."""
        annotations = declaration.annotations
        if annotations.direction is None:
            raise _Unsupported(Unsupported.ANNOTATION, declaration.name)
        if override is not None and override.process_local:
            raise _Unsupported(Unsupported.PROCESS, declaration.name)
        if override is not None and override.kind is not None:
            return self._overridden(declaration, override, siblings, owner)

        value_range = annotations.range
        if override is not None and override.range is not None:
            value_range = override.range
        elif annotations.unknown:
            raise _Unsupported(Unsupported.ANNOTATION, declaration.name)
        release = annotations.release or (override is not None and override.release)
        common = {'name': declaration.name, 'direction': annotations.direction,
                  'optional': annotations.optional}

        base_type = self.registry.resolve(declaration.base_type)
        depth = declaration.pointer_depth
        if declaration.array_size is not None:
            depth += 1
        is_handle = base_type in self.registry.handles
        struct = self.registry.structs.get(base_type)
        enum = self.registry.enums.get(base_type)
        number_type = NUMBER_TYPES.get(base_type)
        if enum is not None:
            number_type = enum.name

        if depth == 0:
            if is_handle:
                return CapturedArgument(kind=ArgumentKind.HANDLE, type=declaration.type,
                                        role=self._handle_role(declaration, release, owner,
                                                               is_param), **common)
            if number_type is not None:
                return CapturedArgument(kind=ArgumentKind.VALUE, type=number_type, **common)
            if struct is not None:
                self._require_struct(struct)
                return CapturedArgument(kind=ArgumentKind.STRUCT, type=struct.name, **common)
            raise _Unsupported(Unsupported.TYPE, declaration.name)

        if depth == 1:
            if declaration.name == 'pNext' and base_type == 'void':
                return CapturedArgument(kind=ArgumentKind.CHAIN, **common)
            if declaration.base_type in _BYTE_TYPES and value_range is None \
                    and declaration.array_size is None:
                if base_type == 'char' and declaration.is_const \
                        and annotations.direction == Direction.IN:
                    return CapturedArgument(kind=ArgumentKind.STRING, type='char',
                                            length=Length(kind=LengthKind.NULL_TERMINATED),
                                            **common)
                raise _Unsupported(Unsupported.POINTER, declaration.name)
            length = self._length(declaration, value_range, siblings)
            if base_type == 'void':
                return CapturedArgument(kind=ArgumentKind.BYTES, type='uint8_t',
                                        length=length, **common)
            if is_handle:
                return CapturedArgument(kind=ArgumentKind.HANDLE_ARRAY,
                                        type=declaration.base_type, length=length,
                                        role=self._handle_role(declaration, release, owner,
                                                               is_param), **common)
            if number_type is not None:
                return CapturedArgument(kind=ArgumentKind.ARRAY, type=number_type,
                                        length=length, **common)
            if struct is not None:
                self._require_struct(struct)
                return CapturedArgument(kind=ArgumentKind.STRUCT_ARRAY, type=struct.name,
                                        length=length, **common)
            raise _Unsupported(Unsupported.TYPE, declaration.name)

        # Texts the driver owns, which the command returns: zeModuleGetKernelNames; or texts
        # the application passes, as many as a range states: the build flags of each module
        # of a program. A non-constant char** points to a buffer of the application instead.
        if depth == 2 and base_type == 'char' and declaration.is_const \
                and declaration.array_size is None \
                and (annotations.direction.is_written or value_range is not None):
            return CapturedArgument(kind=ArgumentKind.STRING_ARRAY, type='char',
                                    length=self._length(declaration, value_range, siblings),
                                    **common)
        if depth == 2 and declaration.base_type in _BYTE_TYPES and value_range is None:
            raise _Unsupported(Unsupported.POINTER, declaration.name)
        raise _Unsupported(Unsupported.TYPE, declaration.name)

    def _require_struct(self, struct: Struct) -> None:
        capture = self.struct(struct.name)
        if not capture.enabled:
            raise _Unsupported(Unsupported.STRUCT,
                               f'{struct.name}::{capture.unsupported[0][1]}')

    def command(self, command: Command) -> CommandCapture:
        siblings = {param.name: param for param in command.params}
        arguments, unsupported = [], []
        for param in command.params:
            try:
                arguments.append(self.argument(
                    param, siblings, command.name,
                    self.param_overrides.get((command.name, param.name)), is_param=True))
            except _Unsupported as error:
                detail = param.name if error.detail == param.name else \
                    f'{param.name}: {error.detail}'
                unsupported.append((error.reason, detail))

        return_value = None
        return_type = self.registry.resolve(command.return_type)
        if return_type in self.registry.handles:
            return_value = CapturedArgument(name=RETURN, kind=ArgumentKind.HANDLE,
                                            direction=Direction.OUT, type=command.return_type,
                                            role=HandleRole.GET)
        elif return_type in NUMBER_TYPES:
            return_value = CapturedArgument(name=RETURN, kind=ArgumentKind.VALUE,
                                            direction=Direction.OUT,
                                            type=NUMBER_TYPES[return_type])
        else:
            unsupported.append((Unsupported.RETURN, command.return_type))
        return CommandCapture(arguments=tuple(arguments), return_value=return_value,
                              unsupported=tuple(unsupported))


def resolve_command_support(
    registry: Registry, *,
    param_overrides: dict[tuple[str, str], Override] | None = None,
    member_overrides: dict[tuple[str, str], Override] | None = None,
) -> tuple[dict[str, CommandCapture], dict[str, StructCapture]]:
    """Derive how each command and each structure is captured, and set Command.enabled
    accordingly.

    The override tables default to those of annotation_overrides.py. Raises
    OverrideError if an override does not fit the specification.
    """
    if param_overrides is None:
        param_overrides = PARAM_OVERRIDES
    if member_overrides is None:
        member_overrides = MEMBER_OVERRIDES
    check_overrides(registry, param_overrides, member_overrides)
    resolver = _Resolver(registry, param_overrides, member_overrides)
    commands = {command.name: resolver.command(command) for command in registry.commands}
    structs = {name: resolver.struct(name) for name in registry.structs}
    for command in registry.commands:
        command.enabled = commands[command.name].enabled
    return commands, structs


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

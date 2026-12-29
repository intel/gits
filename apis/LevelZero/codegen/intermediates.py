# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Intermediate representation (IR) of the Level Zero specification: plain dataclasses
# describing the handles, enumerations, structures and functions of the ze, zet, zes and
# zer namespaces, with no JSON parsing or code generation logic attached.
# intermediates_creator.py builds it from the specification metadata that the Level Zero
# loader pins (scripts/spec_metadata/input.json), and the generator_*.py modules consume it.
#
# Names are those of the C headers: the tags of the specification ($x, $X, $t, ...) are
# resolved. The annotations that open the description of a parameter or a member
# ([in], [out], [optional], [range(...)], [release], ...) are parsed into Annotations; the
# specification states them for every parameter, which is what lets most commands be
# captured without hand-written metadata (see command_support.py).

from dataclasses import dataclass, field

try:
    from enum import StrEnum
except ImportError:
    # StrEnum was introduced in Python 3.11, but we must support 3.10.
    from enum import Enum

    class StrEnum(str, Enum):
        def __str__(self) -> str:
            return self.value


####### Annotations #######


class Direction(StrEnum):
    """Who writes a parameter or a member, as its [in], [out] or [in,out] states."""

    IN = 'in'
    OUT = 'out'
    IN_OUT = 'in,out'

    @property
    def is_read(self) -> bool:
        """Whether the command reads the value the application passes."""
        return self in (Direction.IN, Direction.IN_OUT)

    @property
    def is_written(self) -> bool:
        """Whether the command writes a value the application reads afterwards."""
        return self in (Direction.OUT, Direction.IN_OUT)


@dataclass(frozen=True, kw_only=True)
class Range:
    """Elements [begin, end) of the array a pointer points to: [range(begin, end)].

    `end` names a sibling parameter or member, dereferenced when written '*pCount'.
    """

    begin: str  # C expression, '0' throughout the specification.
    end: str  # Sibling name without the dereference: 'numWaitEvents', 'pCount'.
    end_is_pointer: bool = False  # Written '*pCount': the count is behind the sibling.


@dataclass(frozen=True, kw_only=True)
class Annotations:
    """The bracketed tags opening a description: '[in][optional][range(0, count)] ...'."""

    direction: Direction | None = None
    optional: bool = False
    range: Range | None = None
    release: bool = False  # The command destroys the object the handle names.
    mbz: bool = False  # Must be zero.
    # Tags the specification schema does not define, as written: '*pConcurrentGroupCount'.
    unknown: tuple[str, ...] = ()


####### Declarations #######


@dataclass(frozen=True, kw_only=True)
class Declaration:
    """A C declaration of a parameter or a member, split as the generators need it."""

    name: str
    type: str  # Declaration without the name and array size: 'const ze_event_handle_t*'.
    base_type: str  # Type the declaration is built on: 'ze_event_handle_t'.
    pointer_depth: int = 0
    is_const: bool = False  # Whether the base type is const.
    array_size: str | None = None  # Members only: 'ZE_MAX_DEVICE_NAME' in 'char name[...]'.
    annotations: Annotations = field(default_factory=Annotations)
    description: str = ''  # Text following the annotations.

    @property
    def is_pointer(self) -> bool:
        return self.pointer_depth > 0

    @property
    def declaration(self) -> str:
        """Full C declaration: 'const ze_event_handle_t* phWaitEvents', 'char name[256]'."""
        array = f'[{self.array_size}]' if self.array_size is not None else ''
        return f'{self.type} {self.name}{array}'


@dataclass(frozen=True, kw_only=True)
class Parameter(Declaration):
    """Function or callback parameter."""


@dataclass(frozen=True, kw_only=True)
class Member(Declaration):
    """Structure or union member."""

    init: str | None = None  # Initial value the specification gives, as C text.


@dataclass(frozen=True, kw_only=True)
class Deprecation:
    since: str  # Specification version: '1.10'.
    use: str | None = None  # What replaces it: 'zeInitDrivers'.


####### Type classes #######


@dataclass(frozen=True, kw_only=True)
class Macro:
    name: str
    value: str
    condition: str | None = None  # Preprocessor condition under which `value` applies.
    altvalue: str | None = None  # Value otherwise.
    namespace: str


@dataclass(frozen=True, kw_only=True)
class Typedef:
    """typedef of a C type or of a structure: ze_bool_t, zet_core_callbacks_t."""

    name: str
    value: str
    namespace: str


@dataclass(frozen=True, kw_only=True)
class Handle:
    """Opaque object handle: ze_context_handle_t."""

    name: str
    namespace: str
    class_name: str | None = None  # 'zeContext'
    alias_of: str | None = None  # zet_context_handle_t is a ze_context_handle_t.
    version: str = '1.0'


@dataclass(frozen=True, kw_only=True)
class EnumValue:
    name: str
    value: str  # C expression: '0x70000001', 'ZE_BIT(3)'.
    version: str = '1.0'


@dataclass(frozen=True, kw_only=True)
class Enum:
    name: str
    values: tuple[EnumValue, ...]
    namespace: str
    class_name: str | None = None
    version: str = '1.0'

    @property
    def is_flags(self) -> bool:
        """Whether a value of the type is a set of bits (ze_..._flags_t, ze_..._flag_t)."""
        return self.name.endswith('_flags_t')


@dataclass(frozen=True, kw_only=True)
class Struct:
    """Structure or union with the members the specification lists."""

    name: str
    members: tuple[Member, ...]
    namespace: str
    is_union: bool = False
    class_name: str | None = None
    # Structure whose members open this one: 'ze_base_desc_t'. Such structures start with
    # stype and pNext.
    base: str | None = None
    # Values of the structure type enumeration naming the structure, none for one without
    # stype or for the base structures. Taken from the descriptions of the values of
    # ze_structure_type_t, zet_structure_type_t and zes_structure_type_t, each of which names
    # its structure. A structure whose layout grew in a later version has a value per
    # version (ZE_STRUCTURE_TYPE_DEVICE_PROPERTIES_1_2); the one its stype is initialized
    # with comes first.
    stypes: tuple[str, ...] = ()
    version: str = '1.0'
    deprecated: Deprecation | None = None

    def member(self, name: str) -> Member | None:
        return next((member for member in self.members if member.name == name), None)

    @property
    def stype(self) -> str | None:
        """The value stype is initialized with, None for a structure without one."""
        return self.stypes[0] if self.stypes else None

    @property
    def pnext(self) -> Member | None:
        """The pNext member of a structure that has stype, else None."""
        if self.member('stype') is None:
            return None
        return self.member('pNext')

    @property
    def is_extendable(self) -> bool:
        """Whether further structures can be chained to this one through pNext."""
        return self.pnext is not None


@dataclass(frozen=True, kw_only=True)
class Callback:
    """Function pointer type of an application callback."""

    name: str
    return_type: str
    params: tuple[Parameter, ...]
    namespace: str


####### Command classes #######


@dataclass(kw_only=True)
class Command:
    """API function."""

    name: str  # 'zeCommandListAppendMemoryCopy'
    # 'ze', 'zet', 'zes', 'zer'; 'zel' for the loader's own functions (loader_functions.py).
    namespace: str
    class_name: str  # 'zeCommandList'
    return_type: str  # 'ze_result_t'
    params: list[Parameter]
    version: str = '1.0'  # Specification version that introduced the function.
    deprecated: Deprecation | None = None
    # C expression a function that does not return ze_result_t returns on failure.
    fail_value: str | None = None
    # Whether GITS captures and replays the command (see command_support.py). The
    # interceptor forwards every command to the loader regardless.
    enabled: bool = False

    def param(self, name: str) -> Parameter | None:
        """Return the parameter called `name`, or None if the command has none."""
        return next((param for param in self.params if param.name == name), None)

    @property
    def returns_result(self) -> bool:
        return self.return_type == 'ze_result_t'


####### Registry #######


@dataclass(frozen=True, kw_only=True)
class Namespace:
    name: str  # 'core', 'tools', 'sysman', 'runtime'
    prefix: str  # 'ze', 'zet', 'zes', 'zer'


@dataclass(kw_only=True)
class Registry:
    """Everything read from the specification metadata.

    Lists and dict values keep the order of the specification: by namespace, then by file.
    """

    namespaces: tuple[Namespace, ...] = ()
    # A macro can be defined more than once, under different conditions (ZE_APIEXPORT).
    macros: list[Macro] = field(default_factory=list)
    typedefs: dict[str, Typedef] = field(default_factory=dict)
    handles: dict[str, Handle] = field(default_factory=dict)
    enums: dict[str, Enum] = field(default_factory=dict)
    structs: dict[str, Struct] = field(default_factory=dict)
    callbacks: dict[str, Callback] = field(default_factory=dict)
    commands: list[Command] = field(default_factory=list)

    def command(self, name: str) -> Command:
        for command in self.commands:
            if command.name == name:
                return command
        raise KeyError(f'Command "{name}" is not in the Level Zero specification')

    def resolve(self, type_name: str) -> str:
        """Return the type `type_name` finally names, through typedefs and handle aliases."""
        seen = [type_name]
        while True:
            if type_name in self.typedefs:
                type_name = self.typedefs[type_name].value
            elif type_name in self.handles and self.handles[type_name].alias_of is not None:
                type_name = self.handles[type_name].alias_of
            else:
                return type_name
            if type_name in seen:
                raise ValueError(f'Type "{seen[0]}" is a typedef of itself')
            seen.append(type_name)

    def is_handle(self, type_name: str) -> bool:
        return self.resolve(type_name) in self.handles

    def struct(self, type_name: str) -> Struct | None:
        """The structure or union `type_name` names, through typedefs, or None."""
        return self.structs.get(self.resolve(type_name))

    def enum(self, type_name: str) -> Enum | None:
        return self.enums.get(self.resolve(type_name))

    def structure_types(self) -> dict[str, Struct]:
        """Structures that can be in a pNext chain, by each value of their stype."""
        return {stype: struct for struct in self.structs.values() for stype in struct.stypes}

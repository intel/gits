# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Intermediate representation (IR) of the Khronos OpenCL XML registry (cl.xml): plain
# dataclasses describing types, enumerants, commands, core versions and extensions, with
# no XML parsing or code generation logic attached. intermediates_creator.py builds it and
# the generator_*.py modules consume it.
#
# Supplementary registries, written in the same schema, add what cl.xml lacks. Their
# content is part of the same IR and marked with the file it comes from.
#
# The IR keeps what the registry states and derives only what follows mechanically from
# it. cl.xml carries no parameter semantics (lengths, directions, optionality), so none
# are modelled here; knowledge of that kind belongs in separate metadata modules keyed by
# command and parameter name.

from dataclasses import dataclass, field

try:
    from enum import StrEnum
except ImportError:
    # StrEnum was introduced in Python 3.11, but we must support 3.10.
    from enum import Enum

    class StrEnum(str, Enum):
        def __str__(self) -> str:
            return self.value


####### Type classes #######


class TypeCategory(StrEnum):
    """Shape of a type declaration in the registry."""

    BASE = 'base'  # C type the compiler or <stdint.h> provides: void, char, size_t, int32_t.
    EXTERNAL = 'external'  # Declared by a non-OpenCL header: ID3D10Buffer, VASurfaceID.
    ALIAS = 'alias'  # typedef of another type: cl_uint, cl_mem_flags, CLeglImageKHR.
    HANDLE = 'handle'  # typedef of a pointer to an opaque struct: cl_mem, cl_context.
    OPAQUE_STRUCT = 'opaque_struct'  # typedef of an opaque struct itself: cl_icd_dispatch.
    STRUCT = 'struct'  # Struct with members listed in the registry: cl_image_format.


@dataclass(frozen=True, kw_only=True)
class StructMember:
    """Member of a registry struct.

    An anonymous union member (cl_image_desc) has only its declaration: the registry gives
    it as raw C text.
    """

    declaration: str  # C declaration without the semicolon: 'const void* arg_value'.
    name: str | None = None
    type: str | None = None  # Declaration without the name and array size: 'const void*'.
    base_type: str | None = None  # Registry type the declaration is built on: 'void'.
    array_size: str | None = None  # Constant name or literal between the brackets.


@dataclass(frozen=True, kw_only=True)
class Type:
    """Type known to the registry."""

    name: str
    category: TypeCategory
    alias_of: str | None = None  # ALIAS only: the type it is declared from, e.g. 'cl_bitfield'.
    alias_pointer_depth: int = 0  # ALIAS only: 1 for 'typedef void* CLeglImageKHR'.
    struct_tag: str | None = None  # HANDLE/OPAQUE_STRUCT only: '_cl_mem'.
    members: tuple[StructMember, ...] = ()  # STRUCT only.
    requires: str | None = None  # Header or include name the registry says it needs.
    comment: str | None = None
    # File name of the supplementary registry that adds the type, None for the Khronos one.
    supplementary: str | None = None


####### Enumerant classes #######


@dataclass(frozen=True, kw_only=True)
class EnumValue:
    """Named constant. Exactly one of `value` and `bitpos` is given by the registry."""

    name: str
    value: str | None = None  # C expression as written: '0x1000', '-1', 'SIZE_MAX'.
    bitpos: int | None = None  # Bit index of a single-bit flag.
    comment: str | None = None

    @property
    def c_value(self) -> str:
        """Value as a C expression."""
        if self.bitpos is not None:
            return f'(1 << {self.bitpos})'
        assert self.value is not None
        return self.value


@dataclass(frozen=True, kw_only=True)
class EnumBlock:
    """One <enums> block: constants allocated together.

    A block's name is either a registry type (cl_device_type, cl_map_flags) or a
    dot-separated allocation label (ErrorCodes.0, Constants.uuid). Blocks do not partition
    constants by the parameter type that accepts them; that grouping only exists as the
    free-text comments kept in Require.comment.
    """

    name: str
    values: tuple[EnumValue, ...]
    is_bitmask: bool = False
    vendor: str | None = None
    comment: str | None = None
    range_start: str | None = None
    range_end: str | None = None
    # File name of the supplementary registry that adds the block, None for the Khronos one.
    supplementary: str | None = None


####### Command classes #######


class Platform(StrEnum):
    """Operating systems a command can be compiled on."""

    ALL = 'all'
    WINDOWS = 'windows'
    LINUX = 'linux'


@dataclass(frozen=True, kw_only=True)
class Parameter:
    """Command parameter, described by its C declaration only."""

    name: str
    declaration: str  # Full C declaration: 'const cl_device_id* devices'.
    type: str  # Declaration without the name: 'const cl_device_id*', 'void*[]'.
    base_type: str  # Registry type the declaration is built on: 'cl_device_id'.
    pointer_depth: int = 0  # Number of pointer levels, array brackets included.
    is_const: bool = False  # Whether the pointed-to (or by-value) base type is const.
    is_array: bool = False  # Declared with array brackets: 'void* svm_pointers[]'.
    # Function pointer parameters only: the callback's own parameter list as C text. `type`
    # is then the function pointer type and `base_type` the callback's return type.
    callback_params: str | None = None

    @property
    def is_callback(self) -> bool:
        return self.callback_params is not None

    @property
    def is_pointer(self) -> bool:
        return self.pointer_depth > 0 or self.is_callback


@dataclass(frozen=True, kw_only=True)
class ReturnValue:
    """Command return value."""

    type: str  # 'cl_int', 'void*'.
    base_type: str  # 'cl_int', 'void'.
    pointer_depth: int = 0

    @property
    def is_void(self) -> bool:
        return self.type == 'void'


@dataclass(kw_only=True)
class Command:
    """API entry point."""

    name: str
    return_value: ReturnValue
    params: list[Parameter]
    # Core version that introduced the command (name 'CL_VERSION_1_2', number '1.2'), or None
    # for a command that only extensions provide.
    feature: str | None = None
    version: str | None = None
    extensions: tuple[str, ...] = ()  # Extensions requiring the command.
    # Version annotation macros placed around the declaration in the Khronos headers.
    prefix: str | None = None  # 'CL_API_PREFIX__VERSION_1_1_DEPRECATED'
    suffix: str | None = None  # 'CL_API_SUFFIX__VERSION_1_0'
    deprecated: bool = False  # Whether those macros mark the command deprecated.
    experimental: bool = False  # Provided only by extensions the registry marks experimental.
    platform: Platform = Platform.ALL
    comment: str | None = None
    # File name of the supplementary registry that adds the command, None for the Khronos one.
    supplementary: str | None = None
    # Whether GITS captures and replays the command (see command_support.py). The
    # interceptor forwards every command to the driver regardless.
    enabled: bool = False

    @property
    def is_core(self) -> bool:
        return self.feature is not None

    def param(self, name: str) -> Parameter | None:
        """Return the parameter called `name`, or None if the command has none."""
        return next((param for param in self.params if param.name == name), None)


####### Version and extension classes #######


@dataclass(frozen=True, kw_only=True)
class Require:
    """One <require> block: the interface a core version or extension adds."""

    types: tuple[str, ...] = ()
    enums: tuple[str, ...] = ()
    commands: tuple[str, ...] = ()
    comment: str | None = None  # Often names the type the listed enums are values of.
    condition: str | None = None  # Preprocessor condition: 'defined(CL_VERSION_1_2)'.
    depends: str | None = None


@dataclass(frozen=True, kw_only=True)
class Feature:
    """Core API version."""

    name: str  # 'CL_VERSION_1_2'
    number: str  # '1.2'
    requires: tuple[Require, ...] = ()
    comment: str | None = None

    @property
    def commands(self) -> tuple[str, ...]:
        return tuple(name for require in self.requires for name in require.commands)


@dataclass(frozen=True, kw_only=True)
class Extension:
    """API extension."""

    name: str  # 'cl_khr_gl_sharing'
    revision: str | None = None
    requires: tuple[Require, ...] = ()
    depends: str | None = None  # Dependency expression: 'CL_VERSION_3_0+cl_ext_...'.
    condition: str | None = None  # Preprocessor condition guarding the whole extension.
    experimental: bool = False
    ratified: str | None = None
    promoted_to: str | None = None
    obsoleted_by: str | None = None
    comment: str | None = None
    # File name of the supplementary registry that adds the extension, None for the Khronos
    # one.
    supplementary: str | None = None

    @property
    def commands(self) -> tuple[str, ...]:
        return tuple(name for require in self.requires for name in require.commands)


####### Registry #######


@dataclass(kw_only=True)
class Registry:
    """Everything read from cl.xml and from the supplementary registries merged with it.

    Lists and dict values keep registry order, the Khronos registry first.
    """

    # File names of the supplementary registries, in the order they were merged.
    supplementary: tuple[str, ...] = ()
    headers: tuple[str, ...] = ()  # Names of the headers the registry's types refer to.
    types: dict[str, Type] = field(default_factory=dict)
    macros: dict[str, str] = field(default_factory=dict)  # Name -> preprocessor text.
    enum_blocks: list[EnumBlock] = field(default_factory=list)
    commands: list[Command] = field(default_factory=list)
    features: list[Feature] = field(default_factory=list)
    extensions: list[Extension] = field(default_factory=list)

    def command(self, name: str) -> Command:
        for command in self.commands:
            if command.name == name:
                return command
        raise KeyError(f'Command "{name}" is not in the OpenCL registry')

    def alias_chain(self, type_name: str) -> list[str]:
        """Return `type_name` followed by every type it is transitively a typedef of.

        For cl_mem_flags this is [cl_mem_flags, cl_bitfield, cl_ulong, uint64_t].
        """
        chain = [type_name]
        current = self.types.get(type_name)
        while current is not None and current.alias_of is not None:
            if current.alias_of in chain:
                raise ValueError(f'Type "{type_name}" is a typedef of itself')
            chain.append(current.alias_of)
            current = self.types.get(current.alias_of)
        return chain

    def is_handle(self, type_name: str) -> bool:
        """Whether a value of the type is an OpenCL object handle."""
        final = self.types.get(self.alias_chain(type_name)[-1])
        return final is not None and final.category == TypeCategory.HANDLE

    def is_bitfield(self, type_name: str) -> bool:
        """Whether the type is a set of flags, i.e. a typedef of cl_bitfield."""
        return 'cl_bitfield' in self.alias_chain(type_name)[1:]

    def enum_values(self) -> list[EnumValue]:
        return [value for block in self.enum_blocks for value in block.values]

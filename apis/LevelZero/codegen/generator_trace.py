# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Generates the trace layer (layers/trace): the layer that prints every command enabled for
# capture as a line of a trace, for the recorder and the player. A command is printed from
# its argument objects, so that a recorded call and the command read back from the stream
# print the same: the enumerants and the flags by their names, every captured structure
# member by member, and the structures of a chain after their stype.

from dataclasses import dataclass
from pathlib import Path

from command_support import RETURN, ArgumentKind, CapturedArgument, CommandCapture, StructCapture
from generator_helpers import enabled_commands, mako_write
from generator_layer_interface import command_members, member_name, structure_types
from intermediates import Command, Declaration, Registry


@dataclass(frozen=True, kw_only=True)
class EnumTable:
    """The names of the values of an enumeration, as a table of the trace layer."""

    name: str  # The C type: 'ze_result_t', 'ze_device_mem_alloc_flags_t'.
    constant: str  # 'ZE_RESULT_NAMES'.
    flags: bool  # A set of flags, printed as the names of its bits.
    values: tuple[str, ...]  # The enumerants, in the order of the specification.


@dataclass(frozen=True, kw_only=True)
class StructurePrinter:
    """How a captured structure is printed, member by member."""

    name: str  # 'ze_module_desc_t'.
    plain: bool  # Held as its bytes; printed from the C structure.
    union: bool  # A plain union, printed as its bytes.
    members: tuple[tuple[str, str], ...]  # Each member with the statement that prints it.


def names_constant(enum_name: str) -> str:
    """The table of the names of the values of the enumeration `enum_name`."""
    return f'{enum_name.removesuffix("_t").upper()}_NAMES'


def enum_tables(registry: Registry) -> list[EnumTable]:
    """The tables of every enumeration of the specification, in its order."""
    return [EnumTable(name=enum.name, constant=names_constant(enum.name), flags=enum.is_flags,
                      values=tuple(value.name for value in enum.values))
            for enum in registry.enums.values()]


def flags_constant(registry: Registry, declaration: Declaration | None) -> str | None:
    """The table a value of `declaration` is printed with as a set of flags, or None if it
    is not one."""
    if declaration is None:
        return None
    enum = registry.enum(declaration.base_type)
    return names_constant(enum.name) if enum is not None and enum.is_flags else None


def print_statement(registry: Registry, argument: CapturedArgument,
                    declaration: Declaration | None, value: str, stream: str) -> str:
    """The statement that prints `value`, the object of `argument`, to `stream`;
    `declaration` is the parameter or the member it is copied from."""
    kind = argument.kind
    flags = flags_constant(registry, declaration)
    if kind in (ArgumentKind.VALUE, ArgumentKind.ARRAY) and flags is not None:
        return f'PrintFlags({stream}, {value}, {flags});'
    if kind == ArgumentKind.BYTES:
        return f'PrintBytes({stream}, {value});'
    if kind == ArgumentKind.OPAQUE:
        return f'PrintPointer({stream}, {value}.Value);'
    return f'PrintArgument({stream}, {value});'


def command_statements(registry: Registry, command: Command,
                       capture: CommandCapture) -> list[str]:
    """The statements that print the arguments of an enabled `command` with a
    CommandPrinter called printer, then its return value."""
    statements = []
    for member in command_members(registry, command, capture):
        argument = member.argument
        is_return = argument.name == RETURN
        statements.append(print_statement(
            registry, argument, None if is_return else command.param(argument.name),
            f'command.{member.name}', 'printer.Result()' if is_return else 'printer.Next()'))
    return statements


def _plain_statement(registry: Registry, struct_name: str, member: Declaration) -> str:
    """The statement that prints `member` of the C structure called value."""
    if member.pointer_depth:
        raise ValueError(f'{struct_name}: held as its bytes, but {member.name} is a pointer')
    value = f'value.{member.name}'
    if member.array_size is not None:
        return f'PrintFixedArray(stream, {value});'
    flags = flags_constant(registry, member)
    if flags is not None:
        return f'PrintFlagBits(stream, {value}, {flags});'
    return f'PrintValue(stream, {value});'


def structure_printers(registry: Registry,
                       structs: dict[str, StructCapture]) -> list[StructurePrinter]:
    """The printers of the structures that are captured. A structure held as its bytes is
    printed from the C structure, so the structures it holds must be held so too."""
    printers = []
    for name, capture in structs.items():
        if not capture.enabled:
            continue
        struct = registry.structs[name]
        if capture.is_plain:
            for member in struct.members:
                held = registry.struct(member.base_type)
                if held is not None and not structs[held.name].is_plain:
                    raise ValueError(f'{name}: held as its bytes, but {member.name} is a '
                                     f'{held.name}, which is not')
            members = () if struct.is_union else tuple(
                (member.name, _plain_statement(registry, name, member))
                for member in struct.members)
        else:
            members = tuple(
                (argument.name,
                 print_statement(registry, argument, struct.member(argument.name),
                                 f'arg.{member_name(argument.name)}', 'stream'))
                for argument in capture.members)
        printers.append(StructurePrinter(name=name, plain=capture.is_plain,
                                         union=capture.is_plain and struct.is_union,
                                         members=members))
    return printers


def generate_trace_files(registry: Registry, capture: dict[str, CommandCapture],
                         structs: dict[str, StructCapture], output_dir: Path) -> None:
    """Generate the trace layer for the commands enabled for capture; `capture` and
    `structs` say how the commands and the structures are captured (see
    command_support.py)."""
    enabled = enabled_commands(registry.commands)
    tables = enum_tables(registry)
    objects = {
        'commands': enabled,
        'print_statements': {command.name: command_statements(registry, command,
                                                              capture[command.name])
                             for command in enabled},
        'enum_tables': tables,
        'value_enums': [table for table in tables if not table.flags],
        'structures': structure_printers(registry, structs),
        'structure_types': structure_types(registry, structs),
    }
    trace_dir = output_dir / 'layers' / 'trace'
    for name in ('traceLayerAuto.h', 'traceLayerAuto.cpp', 'printEnumsAuto.h',
                 'printStructuresAuto.h', 'printStructuresAuto.cpp'):
        mako_write(f'{name}.mako', trace_dir / name, **objects)

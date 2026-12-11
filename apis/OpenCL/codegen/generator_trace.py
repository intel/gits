# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Generates the trace layer (layers/trace): the layer that prints every command enabled for
# capture as a line of a trace, for the recorder and the player.

from dataclasses import dataclass
from pathlib import Path

from command_support import ArgumentKind, CommandCapture
from generator_helpers import enabled_commands, mako_write
from generator_layer_interface import Member, command_members
from handle_metadata import RETURN
from intermediates import Command, EnumValue, Registry

# The key of the error codes among the names enum_names returns.
ERROR_CODES = 'ErrorCodes'
# Parameters through which a command writes error codes, as it returns one of type cl_int.
ERROR_CODE_PARAMS = ('errcode_ret', 'binary_status')


@dataclass(frozen=True, kw_only=True)
class EnumNames:
    """The names the registry gives the values of a type, as a table of the trace layer."""

    constant: str  # 'CL_MEM_FLAGS_NAMES'.
    bitmask: bool  # A set of flags, printed as the names of its bits.
    values: tuple[tuple[int, str], ...]  # Each value with the first of its names.


def enum_number(value: EnumValue) -> int | None:
    """The number of an enumerant, or None if the registry gives it as an expression."""
    if value.bitpos is not None:
        return 1 << value.bitpos
    text = (value.value or '').strip()
    while text.startswith('(') and text.endswith(')'):
        text = text[1:-1].strip()
    try:
        return int(text.rstrip('uUlL'), 0)
    except ValueError:
        return None


def enum_names(registry: Registry) -> dict[str, EnumNames]:
    """The names of the values of each type the registry names values of, by type, and of
    the error codes (ERROR_CODES).

    The registry names the values of a type in a block of enumerants named after the type,
    or in a <require> whose comment is the name of the type; the error codes are the blocks
    named ErrorCodes.*. A value with several names gets the first: the core versions come
    before the blocks, and those before the extensions.
    """
    listed: dict[str, list[str]] = {}

    def add_requires(requires) -> None:
        for require in requires:
            if require.comment in registry.types:
                listed.setdefault(require.comment, []).extend(require.enums)

    for feature in registry.features:
        add_requires(feature.requires)
    for block in registry.enum_blocks:
        if block.name in registry.types:
            listed.setdefault(block.name, []).extend(value.name for value in block.values)
        elif block.name.startswith(f'{ERROR_CODES}.'):
            listed.setdefault(ERROR_CODES, []).extend(value.name for value in block.values)
    for extension in registry.extensions:
        add_requires(extension.requires)

    enumerants = {value.name: value for value in registry.enum_values()}
    bitmask_blocks = {block.name for block in registry.enum_blocks if block.is_bitmask}
    names = {}
    for type_name, listed_names in listed.items():
        values: dict[int, str] = {}
        for name in listed_names:
            number = enum_number(enumerants[name]) if name in enumerants else None
            if number is not None:
                values.setdefault(number, name)
        if not values:
            continue
        constant = 'ERROR_CODE_NAMES' if type_name == ERROR_CODES else f'{type_name.upper()}_NAMES'
        bitmask = type_name != ERROR_CODES and (type_name in bitmask_blocks or
                                                registry.is_bitfield(type_name))
        names[type_name] = EnumNames(constant=constant, bitmask=bitmask,
                                     values=tuple(values.items()))
    return names


def member_names(member: Member, command: Command,
                 names: dict[str, EnumNames]) -> EnumNames | None:
    """The names `member` of `command` is printed with, or None if it is printed as a
    number: the value of a type the registry names values of, and an error code."""
    argument = member.argument
    if argument.name == RETURN:
        return names.get(ERROR_CODES) if command.return_value.type == 'cl_int' else None
    param = command.param(argument.name)
    if argument.kind == ArgumentKind.VALUE:
        return names.get(param.base_type)
    if (argument.kind == ArgumentKind.ARRAY and argument.name in ERROR_CODE_PARAMS and
            param.base_type == 'cl_int'):
        return names.get(ERROR_CODES)
    return None


def print_statement(member: Member, names: EnumNames | None = None) -> str:
    """The C++ statement that prints `member` of a command with a CommandPrinter, by the
    `names` of its values if it has them."""
    # The value of a pointer has the type of a number and is told from one here.
    if member.argument.name == RETURN and member.argument.kind == ArgumentKind.POINTER:
        return f'printer.ResultPointer(command.{member.name});'
    if member.argument.name == RETURN and names is not None:
        return f'printer.ResultEnum(command.{member.name}, {names.constant});'
    if member.argument.name == RETURN:
        return f'printer.Result(command.{member.name});'
    if member.argument.kind == ArgumentKind.POINTER:
        return f'printer.AddPointer(command.{member.name});'
    if names is not None:
        method = 'AddFlags' if names.bitmask else 'AddEnum'
        return f'printer.{method}(command.{member.name}, {names.constant});'
    return f'printer.Add(command.{member.name});'


def cpp_number(number: int) -> str:
    """`number` as a C++ literal of type int64_t, which holds every enumerant: a flag of the
    64th bit wraps to a negative number."""
    if number >= 1 << 63:
        number -= 1 << 64
    if number == -(1 << 63):
        return 'INT64_MIN'
    return str(number) if -(1 << 31) <= number < 1 << 31 else f'{number}LL'


def generate_trace_files(registry: Registry, commands: list[Command],
                         capture: dict[str, CommandCapture], output_dir: Path) -> None:
    """Generate the trace layer for those of the intercepted `commands` that are enabled
    for capture; `capture` says how they are captured (see command_support.py), and the
    `registry` names the values of their arguments."""
    enabled = enabled_commands(commands)
    names = enum_names(registry)
    statements = {}
    used: dict[str, EnumNames] = {}
    for command in enabled:
        statements[command.name] = []
        for member in command_members(command, capture[command.name]):
            member_enum_names = member_names(member, command, names)
            if member_enum_names is not None:
                used[member_enum_names.constant] = member_enum_names
            statements[command.name].append(print_statement(member, member_enum_names))
    tables = [used[constant] for constant in sorted(used)]
    trace_dir = output_dir / 'layers' / 'trace'
    for name in ('traceLayerAuto.h', 'traceLayerAuto.cpp'):
        mako_write(f'{name}.mako', trace_dir / name, commands=enabled,
                   print_statements=statements, enum_tables=tables, cpp_number=cpp_number)

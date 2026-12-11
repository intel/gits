# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Generates the trace layer (layers/trace): the layer that prints every command enabled for
# capture as a line of a trace, for the recorder and the player.

import re
from dataclasses import dataclass
from pathlib import Path

from command_support import ArgumentKind, CommandCapture
from generator_helpers import enabled_commands, mako_write
from generator_layer_interface import Member, command_members
from handle_metadata import RETURN
from intermediates import Command, EnumValue, Registry
from trace_metadata import (INFO_RESULTS, NAMED_AS, PROPERTY_LISTS, InfoResult, PropertyList,
                            check_trace_metadata)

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
    # A number cast to a type, from which another may be subtracted: '(cl_type)0 - 1'.
    cast = re.fullmatch(r'\(\w+\)\s*(\w+)(?:\s*-\s*(\w+))?', text)
    try:
        if cast:
            return int(cast[1], 0) - (int(cast[2], 0) if cast[2] else 0)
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
    if argument.kind == ArgumentKind.ARRAY and argument.name in ERROR_CODE_PARAMS:
        return names.get(ERROR_CODES) if param.base_type == 'cl_int' else None
    if argument.kind == ArgumentKind.ARRAY:
        return names.get(param.base_type)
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


@dataclass(frozen=True, kw_only=True)
class PropertyValueNames:
    """How the value of one property of a list is printed, as a table of the trace."""

    number: int  # The property.
    names: str | None  # The constant of the names of its values, if they have names.
    flags: bool
    list_end: tuple[int, str] | None  # The end of a value that is a list.


@dataclass(frozen=True, kw_only=True)
class PropertyListNames:
    """The names of a property list, as a table of the trace."""

    constant: str  # 'CL_QUEUE_PROPERTIES_LIST'.
    names: tuple[tuple[int, str], ...]  # Each property with the first of its names.
    values: tuple[PropertyValueNames, ...]


@dataclass(frozen=True, kw_only=True)
class InfoResultNames:
    """How the value an information query returns for one property is printed."""

    number: int  # The property.
    kind: str  # A value of InfoResultKind: 'Enum', 'Flags', 'PropertyList', 'ImageFormat'.
    names: str | None  # The constant of the names of the elements (Enum, Flags).
    property_list: str | None  # The constant of the property list (PropertyList).
    element_type: str  # The type of an element.


@dataclass(frozen=True, kw_only=True)
class InfoResultTable:
    """The values of the properties of one query command that are printed by name."""

    constant: str  # 'CL_GET_DEVICE_INFO_RESULTS'.
    results: tuple[InfoResultNames, ...]


def enum_numbers(registry: Registry) -> dict[str, int]:
    """The number of each enumerant the registry gives as a number, by name."""
    numbers = {}
    for value in registry.enum_values():
        number = enum_number(value)
        if number is not None:
            numbers.setdefault(value.name, number)
    return numbers


def property_list_names(registry: Registry, names: dict[str, EnumNames],
                        property_lists: dict[str, PropertyList]
                        ) -> dict[str, PropertyListNames]:
    """The tables of the property lists, by the type of their elements. A list names the
    properties `property_lists` gives first, then those the registry names in a block of its
    type."""
    numbers = enum_numbers(registry)
    tables = {}
    for list_type, property_list in property_lists.items():
        listed: dict[int, str] = {}
        values = []
        for name, value in property_list.properties.items():
            listed.setdefault(numbers[name], name)
            value_names = names.get(value.type) if value.type else None
            if value_names is None and value.list_end is None:
                continue
            values.append(PropertyValueNames(
                number=numbers[name],
                names=value_names.constant if value_names else None,
                flags=bool(value_names and value_names.bitmask),
                list_end=((numbers[value.list_end], value.list_end) if value.list_end else None)))
        if list_type in names:
            for number, name in names[list_type].values:
                listed.setdefault(number, name)
        tables[list_type] = PropertyListNames(constant=f'{list_type.upper()}_LIST',
                                              names=tuple(listed.items()), values=tuple(values))
    return tables


def query_constant(command_name: str) -> str:
    """The name of the table of the results of the query command `command_name`."""
    return re.sub(r'(?<=[a-z0-9])(?=[A-Z])', '_', command_name).upper() + '_RESULTS'


def info_result_tables(registry: Registry, names: dict[str, EnumNames],
                       lists: dict[str, PropertyListNames],
                       info_results: dict[str, dict[str, InfoResult]]
                       ) -> dict[str, InfoResultTable]:
    """The tables of the results of the query commands, by command."""
    numbers = enum_numbers(registry)
    tables = {}
    for command_name, results in info_results.items():
        entries = []
        for name, result in results.items():
            if result.image_format:
                entries.append(InfoResultNames(number=numbers[name], kind='ImageFormat',
                                               names=None, property_list=None,
                                               element_type='cl_image_format'))
            elif result.property_list is not None:
                entries.append(InfoResultNames(
                    number=numbers[name], kind='PropertyList', names=None,
                    property_list=lists[result.property_list].constant,
                    element_type=result.property_list))
            else:
                table = names[result.type]
                entries.append(InfoResultNames(
                    number=numbers[name], kind='Flags' if table.bitmask else 'Enum',
                    names=table.constant, property_list=None, element_type=result.type))
        tables[command_name] = InfoResultTable(constant=query_constant(command_name),
                                               results=tuple(entries))
    return tables


def property_list_statement(member: Member, command: Command,
                            lists: dict[str, PropertyListNames]) -> str | None:
    """The statement that prints `member` of `command` as a property list, if it is one."""
    if member.argument.name == RETURN or member.argument.kind == ArgumentKind.VALUE:
        return None
    table = lists.get(command.param(member.argument.name).base_type)
    if table is None:
        return None
    return f'printer.AddProperties(command.{member.name}, {table.constant});'


def info_statement(member: Member, members: list[Member],
                   table: InfoResultTable | None) -> str | None:
    """The statement that prints `member`, the value a query command returns, by the names of
    the results of the command, if it has a `table`."""
    if table is None or member.argument.name != 'param_value':
        return None
    param_name = next(m for m in members if m.argument.name == 'param_name')
    return (f'printer.AddInfo(command.{member.name}, command.{param_name.name}, '
            f'{table.constant});')


def cpp_number(number: int) -> str:
    """`number` as a C++ literal of type int64_t, which holds every enumerant: a flag of the
    64th bit wraps to a negative number."""
    if number >= 1 << 63:
        number -= 1 << 64
    if number == -(1 << 63):
        return 'INT64_MIN'
    return str(number) if -(1 << 31) <= number < 1 << 31 else f'{number}LL'


def generate_trace_files(registry: Registry, commands: list[Command],
                         capture: dict[str, CommandCapture], output_dir: Path,
                         property_lists: dict[str, PropertyList] | None = None,
                         info_results: dict[str, dict[str, InfoResult]] | None = None,
                         named_as: dict[str, str] | None = None) -> None:
    """Generate the trace layer for those of the intercepted `commands` that are enabled
    for capture; `capture` says how they are captured (see command_support.py), and the
    `registry` names the values of their arguments, with the types of the values of
    `property_lists` and `info_results` and the types `named_as` others (see
    trace_metadata.py)."""
    if property_lists is None:
        property_lists = PROPERTY_LISTS
    if info_results is None:
        info_results = INFO_RESULTS
    if named_as is None:
        named_as = NAMED_AS
    enabled = enabled_commands(commands)
    names = enum_names(registry)
    check_trace_metadata(registry, set(names), enum_numbers(registry), property_lists,
                         info_results, named_as)
    enum_tables = [names[type_name] for type_name in sorted(names)]
    # A type named as another shares its table.
    names.update({type_name: names[other] for type_name, other in named_as.items()})
    lists = property_list_names(registry, names, property_lists)
    results = info_result_tables(registry, names, lists, info_results)
    statements = {}
    for command in enabled:
        statements[command.name] = []
        members = command_members(command, capture[command.name])
        for member in members:
            statement = (property_list_statement(member, command, lists) or
                         info_statement(member, members, results.get(command.name)) or
                         print_statement(member, member_names(member, command, names)))
            statements[command.name].append(statement)
    trace_dir = output_dir / 'layers' / 'trace'
    for name in ('traceLayerAuto.h', 'traceLayerAuto.cpp'):
        mako_write(f'{name}.mako', trace_dir / name, commands=enabled,
                   print_statements=statements)
    mako_write('printEnumsAuto.h.mako', trace_dir / 'printEnumsAuto.h',
               enum_tables=enum_tables,
               property_lists=[lists[list_type] for list_type in sorted(lists)],
               info_results=[results[command] for command in sorted(results)],
               cpp_number=cpp_number)

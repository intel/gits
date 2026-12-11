# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Identifiers of the OpenCL commands in a stream.
#
# A stream stores each command under a number, so a number given to a command must never
# change or be given to another one. The numbers are therefore kept in allocation tables
# (command_ids.json) that are part of the repository: a command gets the next free number
# of its table the first time the generator runs with the command enabled, and keeps it.
#
# The identifiers of the backend occupy the block of gits::stream::ApiId::ID_OPENCL (see
# common/stream/src/include/commandId.h): first those of the commands GITS adds itself,
# then two ranges of OpenCL commands, each with a table of its own. The second range is
# for the commands of the registries given to the generator with --supplementary-xml, so
# that a build without those registries never gives one of their numbers to another
# command.

import json
from collections.abc import Iterable
from dataclasses import dataclass
from pathlib import Path

from intermediates import Command

API_ID = 16  # gits::stream::ApiId::ID_OPENCL
ID_META_BEGIN = API_ID * 0x10000
# The commands GITS adds to a stream, numbered by hand from ID_META_BEGIN + 1.
ID_META_UNSUPPORTED_COMMAND = ID_META_BEGIN + 1
ID_META_BLOCKING_CALL_RETURNED = ID_META_BEGIN + 2
ID_META_USM_MEMORY_UPDATE = ID_META_BEGIN + 3
ID_META_USM_WRITER_EVENT = ID_META_BEGIN + 4
ID_META_BUFFER_CONTENTS = ID_META_BEGIN + 5
ID_CL_BEGIN = ID_META_BEGIN + 0x500
ID_CL_SUPPLEMENTARY_BEGIN = ID_CL_BEGIN + 0x4000
ID_CL_END = (API_ID + 1) * 0x10000


@dataclass(frozen=True)
class IdRange:
    """Identifiers one allocation table hands out: `begin` up to, not including, `end`."""

    begin: int
    end: int


# Commands of cl.xml and of supplementary_cl.xml.
CL_RANGE = IdRange(ID_CL_BEGIN, ID_CL_SUPPLEMENTARY_BEGIN)
# Commands of the registries given with --supplementary-xml.
SUPPLEMENTARY_RANGE = IdRange(ID_CL_SUPPLEMENTARY_BEGIN, ID_CL_END)


class CommandIdError(Exception):
    """An allocation table is invalid, or a command cannot be given an identifier."""


def command_id_name(command: Command) -> str:
    """Name of the identifier of `command`: 'ID_CLCREATEBUFFER'."""
    return f'ID_{command.name.upper()}'


def _load_allocations(allocations_path: Path, id_range: IdRange) -> dict[str, int]:
    """Read the identifiers of an allocation table, in the order they were given."""
    try:
        with allocations_path.open(encoding='utf-8') as allocations_file:
            allocations = json.load(allocations_file)
    except (OSError, ValueError) as error:
        raise CommandIdError(f'{allocations_path} cannot be read: {error}') from error

    if not isinstance(allocations, dict) or set(allocations) != {'command_count', 'command_ids'}:
        raise CommandIdError(f'{allocations_path} must hold exactly command_count and '
                             f'command_ids')
    count = allocations['command_count']
    command_ids = allocations['command_ids']
    if type(count) is not int or count < 0:
        raise CommandIdError(f'{allocations_path} has an invalid command_count')
    if not isinstance(command_ids, dict) or not all(
            isinstance(name, str) and type(command_id) is int
            for name, command_id in command_ids.items()):
        raise CommandIdError(f'{allocations_path} has invalid command_ids')
    # Identifiers are given in sequence and never removed, so a valid table holds exactly
    # the first `count` numbers of its range.
    if len(command_ids) != count or set(command_ids.values()) != set(
            range(id_range.begin, id_range.begin + count)):
        raise CommandIdError(
            f'The identifiers of {allocations_path} are not the first {count} numbers from '
            f'0x{id_range.begin:X}. Identifiers are only ever appended to the table.')
    if id_range.begin + count > id_range.end:
        raise CommandIdError(f'{allocations_path} holds more identifiers than its range has')
    return command_ids


def build_command_ids(commands: Iterable[Command], allocations_path: Path,
                      id_range: IdRange) -> dict[str, int]:
    """Give each enabled command of `commands` an identifier of `id_range`.

    Identifiers come from the table at `allocations_path`. A command it does not list yet
    is appended to it, and the table is written back if that changed it. Returns every
    identifier of the table by name, including those of commands no longer enabled: their
    numbers stay taken.
    """
    command_ids = _load_allocations(allocations_path, id_range)
    names = [command_id_name(command) for command in commands if command.enabled]
    if len(names) != len(set(names)):
        raise CommandIdError('Enabled commands have the same identifier name')

    changed = False
    for name in names:
        if name in command_ids:
            continue
        command_id = id_range.begin + len(command_ids)
        if command_id >= id_range.end:
            raise CommandIdError(f'No identifier is left for {name} in the range of '
                                 f'{allocations_path}')
        command_ids[name] = command_id
        changed = True

    if changed:
        with allocations_path.open('w', encoding='utf-8', newline='\n') as allocations_file:
            json.dump({'command_count': len(command_ids), 'command_ids': command_ids},
                      allocations_file, indent=4)
            allocations_file.write('\n')
    return command_ids


def check_distinct_names(command_ids: dict[str, int],
                         supplementary_command_ids: dict[str, int]) -> None:
    """Raise if a name has an identifier in both tables.

    That happens when a command moves from a registry given with --supplementary-xml to
    cl.xml or supplementary_cl.xml and is enabled there: streams recorded before still
    hold its first identifier, so the command must keep it.
    """
    both = sorted(set(command_ids) & set(supplementary_command_ids))
    if both:
        raise CommandIdError(f'Commands have an identifier in both allocation tables: '
                             f'{", ".join(both)}')


def allocate_command_ids(
    commands: Iterable[Command], further_registries: frozenset[str],
    allocations_path: Path, supplementary_allocations_path: Path | None,
) -> tuple[dict[str, int], dict[str, int]]:
    """Give the enabled commands of `commands` their identifiers.

    `further_registries` are the file names of the registries given with
    --supplementary-xml; their commands get identifiers of the table at
    `supplementary_allocations_path`, all others of the table at `allocations_path`.
    Returns the identifiers of the two tables.
    """
    commands = list(commands)
    further = [c for c in commands if c.supplementary in further_registries]
    command_ids = build_command_ids(
        (c for c in commands if c.supplementary not in further_registries),
        allocations_path, CL_RANGE)
    if supplementary_allocations_path is not None:
        supplementary_command_ids = build_command_ids(
            further, supplementary_allocations_path, SUPPLEMENTARY_RANGE)
    else:
        enabled = sorted(c.name for c in further if c.enabled)
        if enabled:
            raise CommandIdError(
                f'No allocation table was given for the identifiers of the enabled commands '
                f'of {", ".join(sorted(further_registries))}: {", ".join(enabled)}')
        supplementary_command_ids = {}
    check_distinct_names(command_ids, supplementary_command_ids)
    return command_ids, supplementary_command_ids

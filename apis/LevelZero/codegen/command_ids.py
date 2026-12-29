# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Identifiers of the Level Zero commands in a stream.
#
# A stream stores each command under a number, so a number given to a command must never
# change or be given to another one. The numbers are therefore kept in an allocation table
# (command_ids.json) that is part of the repository: a command gets the next free number
# when the generator runs with --assign-command-ids and the command enabled, and keeps it.
# A build never changes the table, because two branches that enable different commands
# would both give their command the same next number. A command without a number fails the
# build, and its author assigns the number and commits the table, so the merge of such
# branches conflicts in the table instead.
#
# The identifiers of the backend occupy the block of gits::stream::ApiId::ID_LEVELZERO (see
# common/stream/src/include/commandId.h): first those of the commands GITS adds itself,
# then those of the commands of the specification.

import json
from collections.abc import Iterable
from pathlib import Path

from intermediates import Command

API_ID = 17  # gits::stream::ApiId::ID_LEVELZERO
ID_META_BEGIN = API_ID * 0x10000
# The commands GITS adds to a stream, numbered by hand from ID_META_BEGIN + 1.
ID_META_UNSUPPORTED_COMMAND = ID_META_BEGIN + 1
ID_META_MEMORY_UPDATE = ID_META_BEGIN + 2
ID_META_BLOCKING_CALL_RETURNED = ID_META_BEGIN + 3
ID_LEVELZERO_BEGIN = ID_META_BEGIN + 0x500
ID_LEVELZERO_END = (API_ID + 1) * 0x10000


class CommandIdError(Exception):
    """The allocation table is invalid, or a command cannot be given an identifier."""


def command_id_name(command: Command) -> str:
    """Name of the identifier of `command`: 'ID_ZEMEMALLOCDEVICE'."""
    return f'ID_{command.name.upper()}'


def _load_allocations(allocations_path: Path) -> dict[str, int]:
    """Read the identifiers of the allocation table, in the order they were given."""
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
    # the first `count` numbers of the range.
    if len(command_ids) != count or set(command_ids.values()) != set(
            range(ID_LEVELZERO_BEGIN, ID_LEVELZERO_BEGIN + count)):
        raise CommandIdError(
            f'The identifiers of {allocations_path} are not the first {count} numbers from '
            f'0x{ID_LEVELZERO_BEGIN:X}. Identifiers are only ever appended to the table.')
    if ID_LEVELZERO_BEGIN + count > ID_LEVELZERO_END:
        raise CommandIdError(f'{allocations_path} holds more identifiers than its range has')
    return command_ids


def allocate_command_ids(commands: Iterable[Command], allocations_path: Path,
                         assign: bool = False) -> dict[str, int]:
    """Give each enabled command of `commands` an identifier.

    Identifiers come from the table at `allocations_path`. A command it does not list yet
    is an error, unless `assign` is set: then it is appended to the table, which is written
    back. Returns every identifier of the table by name, including those of commands no
    longer enabled: their numbers stay taken.
    """
    command_ids = _load_allocations(allocations_path)
    names = [command_id_name(command) for command in commands if command.enabled]
    if len(names) != len(set(names)):
        raise CommandIdError('Enabled commands have the same identifier name')

    missing = [name for name in names if name not in command_ids]
    if not missing:
        return command_ids
    if not assign:
        raise CommandIdError(
            f'{allocations_path} lacks identifiers of enabled commands: {", ".join(missing)}. '
            f'Run the generator with --assign-command-ids and commit the table.')
    for name in missing:
        command_id = ID_LEVELZERO_BEGIN + len(command_ids)
        if command_id >= ID_LEVELZERO_END:
            raise CommandIdError(f'No identifier is left for {name}')
        command_ids[name] = command_id

    try:
        with allocations_path.open('w', encoding='utf-8', newline='\n') as allocations_file:
            json.dump({'command_count': len(command_ids), 'command_ids': command_ids},
                      allocations_file, indent=4)
            allocations_file.write('\n')
    except OSError as error:
        raise CommandIdError(f'{allocations_path} cannot be updated: {error}') from error
    return command_ids
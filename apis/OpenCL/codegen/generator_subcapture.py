# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Generates what the subcapture of the player (subcapture/) knows of every command enabled for
# capture: the objects it takes, creates, retains and releases, by their keys, as
# handle_metadata.py states it (VisitObjects in subcapture/objectVisitor.h).

from pathlib import Path

from command_ids import command_id_name
from command_support import ArgumentKind, CapturedArgument, CommandCapture
from generator_helpers import enabled_commands, mako_write
from generator_layer_interface import member_name
from handle_metadata import HandleRole
from intermediates import Command

# The ObjectRole of the C++ code for each role of handle_metadata.py.
_OBJECT_ROLES = {
    HandleRole.LOOKUP: 'Lookup',
    HandleRole.CREATE: 'Create',
    HandleRole.GET: 'Get',
    HandleRole.RETAIN: 'Retain',
    HandleRole.RELEASE: 'Release',
    HandleRole.PARENT: 'Parent',
}


def object_visits(command: Command, capture: CommandCapture) -> list[str]:
    """The statements that give a visitor the objects of the enabled `command`, held by the
    command `c`, in the order of its parameters and then its return value, and then the value a
    query wrote. An argument written by hand that holds objects among other values names them as
    it takes them (Lookup)."""
    arguments: list[CapturedArgument] = list(capture.arguments)
    if capture.return_value is not None:
        arguments.append(capture.return_value)
    visits, queries = [], []
    for argument in arguments:
        member = f'c.{member_name(argument.name)}'
        if argument.kind in (ArgumentKind.HANDLE, ArgumentKind.HANDLE_ARRAY):
            if argument.role is None:
                raise ValueError(f'{command.name}.{argument.name}: an object without a role')
            visits.append(f'Visit(visitor, ObjectRole::{_OBJECT_ROLES[argument.role]}, '
                          f'{member});')
        elif (argument.kind == ArgumentKind.CUSTOM and argument.pointer is not None
              and argument.pointer.handles):
            visits.append(f'Visit(visitor, {member});')
        elif argument.kind == ArgumentKind.INFO_QUERY:
            if command.param('param_name') is None:
                raise ValueError(f'{command.name}: a query without param_name')
            queries.append(f'visitor.Query(c.{member_name("param_name")}.Value, {member});')
    return visits + queries


def generate_subcapture_files(commands: list[Command], capture: dict[str, CommandCapture],
                              output_dir: Path) -> None:
    """Generate the objects of those of the intercepted `commands` that are enabled for
    capture; `capture` says how they are captured (see command_support.py)."""
    enabled = enabled_commands(commands)
    visits = {command.name: object_visits(command, capture[command.name]) for command in enabled}
    mako_write('objectVisitorAuto.cpp.mako', output_dir / 'subcapture' / 'objectVisitorAuto.cpp',
               commands=[command for command in enabled if visits[command.name]],
               visits=visits, command_id_name=command_id_name)

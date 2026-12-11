# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Generates the trace layer (layers/trace): the layer that prints every command enabled for
# capture as a line of a trace, for the recorder and the player.

from pathlib import Path

from command_support import ArgumentKind, CommandCapture
from generator_helpers import enabled_commands, mako_write
from generator_layer_interface import Member, command_members
from handle_metadata import RETURN
from intermediates import Command


def print_statement(member: Member) -> str:
    """The C++ statement that prints `member` of a command with a CommandPrinter."""
    # The value of a pointer has the type of a number and is told from one here.
    if member.argument.name == RETURN and member.argument.kind == ArgumentKind.POINTER:
        return f'printer.ResultPointer(command.{member.name});'
    if member.argument.name == RETURN:
        return f'printer.Result(command.{member.name});'
    if member.argument.kind == ArgumentKind.POINTER:
        return f'printer.AddPointer(command.{member.name});'
    return f'printer.Add(command.{member.name});'


def generate_trace_files(commands: list[Command], capture: dict[str, CommandCapture],
                         output_dir: Path) -> None:
    """Generate the trace layer for those of the intercepted `commands` that are enabled
    for capture; `capture` says how they are captured (see command_support.py)."""
    enabled = enabled_commands(commands)
    statements = {
        command.name: [print_statement(member)
                       for member in command_members(command, capture[command.name])]
        for command in enabled}
    trace_dir = output_dir / 'layers' / 'trace'
    for name in ('traceLayerAuto.h', 'traceLayerAuto.cpp'):
        mako_write(f'{name}.mako', trace_dir / name, commands=enabled,
                   print_statements=statements)

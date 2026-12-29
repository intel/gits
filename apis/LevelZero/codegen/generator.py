#!/usr/bin/python

# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Entry point of the Level Zero code generator. Builds the intermediate representation
# (see intermediates.py and intermediates_creator.py) from the specification metadata the
# Level Zero loader pins, derives how each command is captured (command_support.py), and
# renders the Mako templates from it.

import argparse
from pathlib import Path

from annotation_overrides import MEMBER_OVERRIDES, PARAM_OVERRIDES
from command_ids import allocate_command_ids
from command_support import (
    CommandCapture,
    StructCapture,
    not_enabled_by_reason,
    resolve_command_support,
)
from ddi_tables import DdiTable, ddi_tables
from generator_dispatch import generate_dispatch_files
from generator_helpers import enabled_commands
from generator_interceptor import generate_interceptor_files
from generator_layer_interface import generate_layer_interface_files
from generator_player import generate_player_files
from generator_recorder import generate_recorder_files
from generator_trace import generate_trace_files
from intermediates import Command, Registry
from intermediates_creator import load_registry
from loader_functions import load_loader_functions


def _count(number: int, noun: str) -> str:
    return f'{number} {noun}' if number == 1 else f'{number} {noun}s'


def summary_lines(registry: Registry, capture: dict[str, CommandCapture],
                  structs: dict[str, StructCapture]) -> list[str]:
    """Report what the specification contains and how much of it the generated code
    covers, with what each command that is not enabled lacks."""
    lines = [
        f'Level Zero specification: {_count(len(registry.commands), "command")}, '
        f'{_count(len(registry.structs), "structure")} '
        f'({len(registry.structure_types())} structure types), '
        f'{_count(len(registry.enums), "enumeration")}, '
        f'{_count(len(registry.handles), "handle type")}.',
    ]
    enabled = enabled_commands(registry.commands)
    lines.append(f'Capture: {len(enabled)} of {_count(len(registry.commands), "command")} '
                 f'enabled, derived from the annotations of the specification and '
                 f'{_count(len(PARAM_OVERRIDES) + len(MEMBER_OVERRIDES), "override")} '
                 f'(see annotation_overrides.py).')
    for namespace in registry.namespaces:
        commands = [c for c in registry.commands if c.namespace == namespace.prefix]
        lines.append(f'  {namespace.prefix} ({namespace.name}): '
                     f'{len(enabled_commands(commands))} of {len(commands)}.')
    lines.append(f'  Structures: {len([s for s in structs.values() if s.enabled])} of '
                 f'{len(structs)} captured.')
    for reason, names in not_enabled_by_reason(capture).items():
        lines.append(f'  Not enabled: {_count(len(names), "command")} {reason}:')
        for name in names:
            details = '; '.join(detail for _, detail in capture[name].unsupported)
            lines.append(f'    {name} ({details})')
    return lines


def interceptor_summary_line(registry: Registry, loader_functions: list[Command],
                             tables: list[DdiTable]) -> str:
    return (f'Interceptor: {_count(len(registry.commands), "command")}, '
            f'{_count(len(loader_functions), "loader function")} and '
            f'{_count(len(tables), "function table")} '
            f'({sum(len(table.entries) for table in tables)} members).')


def main() -> None:
    parser = argparse.ArgumentParser(description='Generate Level Zero files.')
    parser.add_argument('--input-json', type=Path, required=True,
                        help='Path to the specification metadata of the Level Zero loader '
                             '(scripts/spec_metadata/input.json).')
    parser.add_argument('--include-dir', type=Path, required=True,
                        help='Include directory of the Level Zero loader, whose loader/ and '
                             'layers/ headers declare the functions of the loader itself.')
    parser.add_argument('--output', type=Path, required=True,
                        help='Directory to output generated files (the LevelZero API folder).')
    parser.add_argument('--coder-tests', type=Path,
                        help='Generate command coder round trips at this path.')
    parser.add_argument('--assign-command-ids', action='store_true',
                        help='Append the identifiers of the enabled commands that command_ids.json '
                             'does not list yet. Without it such a command is an error.')
    args = parser.parse_args()
    output_dir = args.output.absolute()

    registry = load_registry(args.input_json.absolute())
    capture, structs = resolve_command_support(registry)
    loader_functions = load_loader_functions(args.include_dir.absolute(),
                                             {command.name for command in registry.commands})
    tables = ddi_tables(registry.commands)
    command_ids = allocate_command_ids(registry.commands,
                                       Path(__file__).resolve().parent / 'command_ids.json',
                                       args.assign_command_ids)

    generate_dispatch_files(registry.commands, output_dir)
    generate_layer_interface_files(registry, capture, structs, command_ids, output_dir,
                                   args.coder_tests)
    generate_recorder_files(registry, capture, structs, output_dir)
    generate_player_files(registry, capture, structs, output_dir)
    generate_trace_files(registry, capture, structs, output_dir)
    generate_interceptor_files(registry.commands, loader_functions, tables, output_dir)
    print('\n'.join(summary_lines(registry, capture, structs) +
                    [interceptor_summary_line(registry, loader_functions, tables)]))


if __name__ == '__main__':
    main()

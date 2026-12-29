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
from command_support import (
    CommandCapture,
    StructCapture,
    not_enabled_by_reason,
    resolve_command_support,
)
from generator_dispatch import generate_dispatch_files
from generator_helpers import enabled_commands
from generator_interceptor import generate_interceptor_files
from intermediates import Registry
from intermediates_creator import load_registry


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
    lines.append(f'Interceptor: {_count(len(registry.commands), "trampoline")}.')
    return lines


def main() -> None:
    parser = argparse.ArgumentParser(description='Generate Level Zero files.')
    parser.add_argument('--input-json', type=Path, required=True,
                        help='Path to the specification metadata of the Level Zero loader '
                             '(scripts/spec_metadata/input.json).')
    parser.add_argument('--output', type=Path, required=True,
                        help='Directory to output generated files (the LevelZero API folder).')
    args = parser.parse_args()
    output_dir = args.output.absolute()

    registry = load_registry(args.input_json.absolute())
    capture, structs = resolve_command_support(registry)

    generate_dispatch_files(registry.commands, output_dir)
    generate_interceptor_files(registry.commands, output_dir)
    print('\n'.join(summary_lines(registry, capture, structs)))


if __name__ == '__main__':
    main()

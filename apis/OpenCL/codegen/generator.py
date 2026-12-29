#!/usr/bin/python

# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Entry point of the OpenCL code generator. Builds the intermediate representation (see
# intermediates.py and intermediates_creator.py) from the Khronos OpenCL XML registry and
# the supplementary registries, and renders the Mako templates from it.

import argparse
from collections import Counter
from pathlib import Path

from command_exclusion import CommandSelection, select_commands
from command_ids import allocate_command_ids
from command_routing import CustomRoute, DriverKey, command_routes
from command_support import CommandCapture, not_enabled_by_reason, resolve_command_support
from generator_cl_layer import generate_cl_layer_files, layer_entry_points
from generator_dispatch import generate_dispatch_files
from generator_helpers import enabled_commands
from generator_interceptor import generate_interceptor_files, windows_export_commands
from generator_layer_interface import generate_handle_type_index, generate_layer_interface_files
from generator_player import generate_player_files
from generator_recorder import (
    CUSTOM_WRAPPER_COMMANDS,
    generate_recorder_files,
    generated_wrapper_commands,
)
from generator_subcapture import generate_subcapture_files
from generator_trace import generate_trace_files
from generator_types import generate_types_files
from intermediates import Command, Platform, Registry
from intermediates_creator import load_registry

# Registry of what cl.xml lacks, merged with it on every run.
SUPPLEMENTARY_XML_PATH = Path(__file__).resolve().parent / 'supplementary_cl.xml'
# Allocation table of the identifiers of the commands of cl.xml and supplementary_cl.xml.
COMMAND_IDS_PATH = Path(__file__).resolve().parent / 'command_ids.json'


def _count(number: int, noun: str) -> str:
    return f'{number} {noun}' if number == 1 else f'{number} {noun}s'


def _route_kind(route: DriverKey | CustomRoute | None) -> str:
    """How a command finds its driver, as the summary counts it."""
    if route is None:
        return 'library'
    if isinstance(route, CustomRoute):
        return 'function'
    if route.is_custom:
        return 'rule'
    return 'parameter'


def summary_lines(registry: Registry, selection: CommandSelection,
                  routes: dict[str, DriverKey | CustomRoute | None],
                  entry_points: list[Command],
                  capture: dict[str, CommandCapture],
                  custom_wrappers: frozenset[str] = CUSTOM_WRAPPER_COMMANDS) -> list[str]:
    """Report what the registries contain and how much of it the generated code covers.
    `entry_points` are the entry points of the layer, `capture` says how the intercepted
    commands are captured, `custom_wrappers` are the commands whose wrappers are written
    by hand."""
    khronos = [c for c in registry.commands if c.supplementary is None]
    core = [c for c in khronos if c.is_core]
    extensions = [e for e in registry.extensions if e.supplementary is None]
    types = [t for t in registry.types.values() if t.supplementary is None]
    enumerants = [v for b in registry.enum_blocks if b.supplementary is None for v in b.values]
    lines = [
        f'OpenCL registry: {_count(len(khronos), "command")} ({len(core)} core, '
        f'{len(khronos) - len(core)} from {len([e for e in extensions if e.commands])} of '
        f'{len(extensions)} extensions), {_count(len(types), "type")}, '
        f'{_count(len(enumerants), "enumerant")}.',
    ]

    supplementary = [c for c in registry.commands if c.supplementary is not None]
    lines.append(f'Supplementary registries: {_count(len(supplementary), "command")} in '
                 f'{_count(len(registry.supplementary), "file")}.')
    for name in registry.supplementary:
        types = [t for t in registry.types.values() if t.supplementary == name]
        enumerants = [v for b in registry.enum_blocks if b.supplementary == name
                      for v in b.values]
        lines.append(
            f'  {name}: '
            f'{_count(len([c for c in supplementary if c.supplementary == name]), "command")}'
            f', {_count(len(types), "type")}, {_count(len(enumerants), "enumerant")}.')

    excluded = selection.excluded_commands
    intercepted = selection.intercepted
    if len(khronos) + len(supplementary) != len(intercepted) + len(excluded):
        raise ValueError('The intercepted and excluded commands do not add up to the commands '
                         'of the registries')
    lines.append(f'Excluded: {_count(len(excluded), "command")} of '
                 f'{len(khronos) + len(supplementary)}.')
    for extension, commands in selection.excluded.items():
        lines.append(f'  {extension}: {_count(len(commands), "command")} '
                     f'({", ".join(c.name for c in commands)}). '
                     f'{selection.reasons[extension]}')

    generated = generated_wrapper_commands(intercepted, custom_wrappers)
    lines.append(f'Recorder: {_count(len(intercepted), "command")} intercepted '
                 f'({len(generated)} generated wrappers, '
                 f'{len(intercepted) - len(generated)} hand-written).')
    for platform in (Platform.WINDOWS, Platform.LINUX):
        only = [c for c in intercepted if c.platform == platform]
        lines.append(f'  {_count(len(only), "command")} compile on {platform} only.')
    lines.append(f'Interceptor: {_count(len(intercepted), "trampoline")}, '
                 f'{len(windows_export_commands(intercepted))} exported on Windows.')
    if not {c.name for c in entry_points} <= {c.name for c in excluded}:
        raise ValueError('The entry points of the layer are not among the excluded commands')
    lines.append(f'Layer: {_count(len(entry_points), "entry point")} exported, written by '
                 f'hand; {_count(len(intercepted), "command")} matched against the members '
                 f'of cl_icd_dispatch when the layer is compiled.')

    kinds = Counter(_route_kind(route) for route in routes.values())
    routed = kinds['parameter'] + kinds['rule'] + kinds['function']
    lines.append(f'Routing: {_count(routed, "command")} routed by the driver of an object '
                 f'({kinds["rule"]} through a hand-written rule, {kinds["function"]} by a '
                 f'hand-written function), {kinds["library"]} of the OpenCL library as a '
                 f'whole.')

    enabled = enabled_commands(intercepted)
    lines.append(f'Capture: {len(enabled)} of {_count(len(intercepted), "command")} enabled '
                 f'(see command_support.py).')
    for reason, names in not_enabled_by_reason(capture).items():
        lines.append(f'  Not enabled: {_count(len(names), "command")} {reason}.')
    return lines


def main() -> None:
    parser = argparse.ArgumentParser(description='Generate OpenCL files.')
    parser.add_argument('--xml', type=Path, required=True, help='Path to the cl.xml file.')
    parser.add_argument('--supplementary-xml', type=Path, action='append', default=[],
                        help=f'Path to a further supplementary registry to merge, besides '
                             f'{SUPPLEMENTARY_XML_PATH.name}. Can be repeated.')
    parser.add_argument('--supplementary-command-ids', type=Path,
                        help='Path to the allocation table of the identifiers of the '
                             'commands of the registries given with --supplementary-xml.')
    parser.add_argument('--output', type=Path, required=True,
                        help='Directory to output generated files (the OpenCL API folder).')
    parser.add_argument('--coder-tests', type=Path,
                        help='Generate command coder round trips at this path.')
    args = parser.parse_args()
    output_dir = args.output.absolute()

    supplementary_paths = [SUPPLEMENTARY_XML_PATH,
                           *(path.absolute() for path in args.supplementary_xml)]
    registry = load_registry(args.xml.absolute(), supplementary_paths)
    selection = select_commands(registry)
    capture = resolve_command_support(registry, selection.intercepted)
    routes = command_routes(selection.intercepted, registry)
    command_ids, supplementary_command_ids = allocate_command_ids(
        selection.intercepted, frozenset(path.name for path in args.supplementary_xml),
        COMMAND_IDS_PATH,
        args.supplementary_command_ids.absolute() if args.supplementary_command_ids else None)

    generate_types_files(registry, output_dir)
    generate_dispatch_files(registry, selection.intercepted, routes, output_dir)
    generate_recorder_files(selection.intercepted, capture, output_dir)
    generate_trace_files(registry, selection.intercepted, capture, output_dir)
    generate_player_files(selection.intercepted, capture, output_dir)
    generate_subcapture_files(selection.intercepted, capture, output_dir)
    generate_interceptor_files(selection.intercepted, output_dir)
    entry_points = layer_entry_points(selection)
    generate_cl_layer_files(selection.intercepted, entry_points, output_dir)
    generate_layer_interface_files(selection.intercepted, capture, command_ids,
                                   supplementary_command_ids, output_dir, args.coder_tests)
    generate_handle_type_index(registry, output_dir)
    print('\n'.join(summary_lines(registry, selection, routes, entry_points, capture)))


if __name__ == '__main__':
    main()

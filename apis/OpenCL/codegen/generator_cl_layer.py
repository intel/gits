# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================


# Generates what the OpenCL layer needs of the registry. The layer is the library the ICD
# loader loads to pass the calls of applications through (cl_loader_layers). It has two
# sets of commands:
#
# - The entry points of cl_loader_layers, which the loader calls. The layer exports them,
#   and they are written by hand in layer/layerCustom.cpp. The recorder does not intercept
#   them (see command_exclusion.py).
# - The commands the loader passes through the ICD dispatch table, cl_icd_dispatch, which
#   the layer forwards to the recorder's wrappers. The registry declares that table as an
#   opaque type, so which of the intercepted commands are its members is settled when the
#   layer is compiled, against CL/cl_icd.h.

from pathlib import Path

from command_exclusion import CommandSelection
from generator_helpers import mako_write
from intermediates import Command

# The extension whose commands are the entry points of a layer.
LAYER_EXTENSION = 'cl_loader_layers'

# Entry points of the layer, written by hand in layer/layerCustom.cpp.
LAYER_ENTRY_POINTS: frozenset[str] = frozenset({
    'clDeinitLayer',
    'clGetLayerInfo',
    'clInitLayer',
    'clInitLayerWithProperties',
})


class LayerEntryPointError(Exception):
    """The entry points of the layer disagree with the registry."""


def layer_entry_points(selection: CommandSelection,
                       extension: str = LAYER_EXTENSION,
                       written: frozenset[str] = LAYER_ENTRY_POINTS) -> list[Command]:
    """Return the entry points the layer exports: the commands of `extension`.

    Each one is written by hand, so the registry has to list exactly the ones in `written`.
    """
    if extension not in selection.excluded:
        raise LayerEntryPointError(
            f'The commands of {extension} are the entry points of the layer and cannot be '
            f'intercepted as well')
    entry_points = selection.excluded[extension]
    names = {command.name for command in entry_points}
    unwritten = sorted(names - written)
    if unwritten:
        raise LayerEntryPointError(
            f'Entry points of {extension} that the layer does not implement: '
            f'{", ".join(unwritten)}')
    unknown = sorted(written - names)
    if unknown:
        raise LayerEntryPointError(
            f'Entry points of the layer that {extension} does not define: '
            f'{", ".join(unknown)}')
    return entry_points


def generate_cl_layer_files(commands: list[Command], entry_points: list[Command],
                            output_dir: Path) -> None:
    """Generate the search for ICD dispatch table members among the intercepted `commands`
    and the export list of the layer's `entry_points`."""
    layer_dir = output_dir / 'layer'
    mako_write('layerDispatchAuto.h.mako', layer_dir / 'layerDispatchAuto.h',
               commands=commands)
    mako_write('layerAuto.def.mako', layer_dir / 'layerAuto.def', commands=entry_points)

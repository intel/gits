# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Generates the player's code: what turns the structures a stream holds back into the
# structures the driver takes.

from dataclasses import dataclass
from pathlib import Path

from command_support import StructCapture
from generator_helpers import mako_write
from generator_layer_interface import structure_classes, structure_types
from intermediates import Registry


@dataclass(frozen=True, kw_only=True)
class ReplayStructure:
    """A structure the player fills from the Structure<T> a stream holds."""

    name: str  # The C type: 'ze_module_desc_t'.
    plain: bool  # Held as its bytes, so copied whole.
    members: tuple[str, ...] = ()  # The C names of the members it fills one by one.


def replay_structures(registry: Registry,
                      structs: dict[str, StructCapture]) -> list[ReplayStructure]:
    """The structures that are captured, each after those it holds."""
    return [ReplayStructure(name=structure.name, plain=structure.plain,
                            members=tuple(member.name.removeprefix('m_')
                                          for member in structure.members))
            for structure in structure_classes(registry, structs)]


def generate_player_files(registry: Registry, structs: dict[str, StructCapture],
                          output_dir: Path) -> None:
    """Generate the files of the player. `structs` say how the structures are captured
    (see command_support.py)."""
    player_dir = output_dir / 'player'
    objects = {
        'structures': replay_structures(registry, structs),
        'structure_types': structure_types(registry, structs),
    }
    for name in ('replayStructuresAuto.h', 'replayStructuresAuto.cpp'):
        mako_write(f'{name}.mako', player_dir / name, **objects)

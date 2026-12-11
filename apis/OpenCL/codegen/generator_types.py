# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Generates the declarations of what the supplementary registries add to the Khronos one.
# The Khronos headers declare the content of cl.xml only, so without these declarations
# every supplementary type, constant and command would need a hand-written header kept in
# step with its registry.

from pathlib import Path

from generator_helpers import mako_write
from intermediates import Registry, Type, TypeCategory


def type_declaration(declared: Type) -> list[str]:
    """Return the lines of the C declaration of a type, the way the Khronos headers word it."""
    if declared.category == TypeCategory.ALIAS:
        pointer = '*' * declared.alias_pointer_depth
        return [f'typedef {declared.alias_of}{pointer} {declared.name};']
    if declared.category == TypeCategory.HANDLE:
        return [f'typedef struct {declared.struct_tag}* {declared.name};']
    if declared.category == TypeCategory.OPAQUE_STRUCT:
        return [f'typedef struct {declared.struct_tag} {declared.name};']
    if declared.category == TypeCategory.STRUCT:
        return [
            f'typedef struct _{declared.name} {{',
            *(f'  {member.declaration};' for member in declared.members),
            f'}} {declared.name};',
        ]
    raise ValueError(f'Type "{declared.name}": a {declared.category} type cannot be declared '
                     f'from the registry')


def generate_types_files(registry: Registry, output_dir: Path) -> None:
    """Generate the header declaring the supplementary types, constants and commands."""
    types = [declared for declared in registry.types.values() if declared.supplementary]
    mako_write('clSupplementaryAuto.h.mako',
               output_dir / 'common' / 'types' / 'clSupplementaryAuto.h',
               supplementary=registry.supplementary,
               type_declarations=[type_declaration(declared) for declared in types],
               enum_blocks=[block for block in registry.enum_blocks if block.supplementary],
               commands=[command for command in registry.commands if command.supplementary])

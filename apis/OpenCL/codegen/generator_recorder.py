# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Generates the recorder's wrappers: the functions that the interceptor forwards the calls
# of applications to, one per intercepted command.

from pathlib import Path

from generator_helpers import mako_write
from intermediates import Command

# Commands whose wrappers are written by hand in recorder/recorderWrappersCustom.cpp.
# These return driver function pointers to the application; forwarding the result
# unchanged would let every call made through such a pointer bypass the recorder.
# They return the wrapper of the function instead. Only a function without a wrapper,
# which no generated code knows, is returned as the driver gave it.
CUSTOM_WRAPPER_COMMANDS: frozenset[str] = frozenset({
    'clGetExtensionFunctionAddress',
    'clGetExtensionFunctionAddressForPlatform',
})


def generated_wrapper_commands(commands: list[Command]) -> list[Command]:
    """Return those of the intercepted `commands` that get a generated wrapper."""
    names = {command.name for command in commands}
    missing = sorted(CUSTOM_WRAPPER_COMMANDS - names)
    if missing:
        raise ValueError(f'Commands with hand-written wrappers are not among the '
                         f'intercepted commands: {", ".join(missing)}')
    return [c for c in commands if c.name not in CUSTOM_WRAPPER_COMMANDS]


def generate_recorder_files(commands: list[Command], output_dir: Path) -> None:
    """Generate the recorder's wrappers for `commands`."""
    mako_write('recorderWrappersAuto.cpp.mako',
               output_dir / 'recorder' / 'recorderWrappersAuto.cpp',
               commands=generated_wrapper_commands(commands))

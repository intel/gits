# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Generates the interceptor library: one exported trampoline per intercepted command.

from pathlib import Path

from generator_helpers import mako_write
from intermediates import Command, Platform

# Commands whose trampolines are written by hand in interceptor/interceptorCustom.cpp.
# These return driver function pointers to the application; forwarding the result
# unchanged would let every call made through such a pointer bypass the interceptor.
CUSTOM_TRAMPOLINE_COMMANDS: frozenset[str] = frozenset({
    'clGetExtensionFunctionAddress',
    'clGetExtensionFunctionAddressForPlatform',
})


def generated_trampoline_commands(commands: list[Command]) -> list[Command]:
    """Return those of the intercepted `commands` that get a generated trampoline."""
    names = {command.name for command in commands}
    missing = sorted(CUSTOM_TRAMPOLINE_COMMANDS - names)
    if missing:
        raise ValueError(f'Commands with hand-written trampolines are not among the '
                         f'intercepted commands: {", ".join(missing)}')
    return [c for c in commands if c.name not in CUSTOM_TRAMPOLINE_COMMANDS]


def windows_export_commands(commands: list[Command]) -> list[Command]:
    """Return those of the intercepted `commands` that the interceptor exports on Windows,
    hand-written ones included."""
    return [c for c in commands if c.platform in (Platform.ALL, Platform.WINDOWS)]


def generate_interceptor_files(commands: list[Command], output_dir: Path) -> None:
    """Generate the interceptor's trampolines and its Windows export list for `commands`."""
    interceptor_dir = output_dir / 'interceptor'
    mako_write('interceptorAuto.cpp.mako', interceptor_dir / 'interceptorAuto.cpp',
               commands=generated_trampoline_commands(commands))
    mako_write('interceptorAuto.def.mako', interceptor_dir / 'interceptorAuto.def',
               commands=windows_export_commands(commands))

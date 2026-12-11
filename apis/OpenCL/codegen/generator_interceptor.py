# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Generates the interceptor library: one trampoline per intercepted command, which
# forwards to the recorder's wrapper of the command (see generator_recorder.py).

from pathlib import Path

from generator_helpers import mako_write
from intermediates import Command, Platform


def windows_export_commands(commands: list[Command]) -> list[Command]:
    """Return those of the intercepted `commands` that the interceptor exports on
    Windows."""
    return [c for c in commands if c.platform in (Platform.ALL, Platform.WINDOWS)]


def generate_interceptor_files(commands: list[Command], output_dir: Path) -> None:
    """Generate the interceptor's trampolines and its Windows export list for `commands`."""
    interceptor_dir = output_dir / 'interceptor'
    mako_write('interceptorAuto.cpp.mako', interceptor_dir / 'interceptorAuto.cpp',
               commands=commands)
    mako_write('interceptorAuto.def.mako', interceptor_dir / 'interceptorAuto.def',
               commands=windows_export_commands(commands))

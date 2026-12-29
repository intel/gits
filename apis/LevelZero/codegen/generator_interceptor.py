# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Generates the interceptor library, which takes the place of the Level Zero loader
# (ze_loader.dll, libze_loader.so.1): one trampoline per command, which forwards to the
# recorder's wrapper of the command.

from pathlib import Path

from generator_helpers import mako_write
from intermediates import Command

# Name of the library the interceptor exports its functions as on Windows.
WINDOWS_LIBRARY_NAME = 'ze_loader.dll'


def generate_interceptor_files(commands: list[Command], output_dir: Path) -> None:
    """Generate the interceptor's trampolines and its Windows export list for `commands`."""
    interceptor_dir = output_dir / 'interceptor'
    mako_write('interceptorAuto.cpp.mako', interceptor_dir / 'interceptorAuto.cpp',
               commands=commands)
    mako_write('interceptorAuto.def.mako', interceptor_dir / 'interceptorAuto.def',
               commands=commands, library_name=WINDOWS_LIBRARY_NAME)

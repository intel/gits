# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Generates the dispatch table through which GITS calls the real Level Zero loader.
#
# The loader exports every function of the specification and sends each call to the driver
# that owns the handles passed in, so unlike OpenCL no routing by object is needed: one
# function per command, taken from the exports of the loader.

from pathlib import Path

from generator_helpers import mako_write
from intermediates import Command

# Result of a command the loader does not export, which an older loader lacks. The loader
# reports the same for a function the driver does not implement.
UNAVAILABLE_COMMAND_RESULT = 'ZE_RESULT_ERROR_UNSUPPORTED_FEATURE'

# Local variables of the generated resolve-thunks, by the name templates refer to them.
THUNK_LOCAL_NAMES: dict[str, str] = {
    'real_function': 'realFunction',
    'resolve_thunk': 'resolveThunk',
}


def unavailable_value(command: Command) -> str:
    """The C++ expression `command` returns when the loader does not export it."""
    if command.returns_result:
        return UNAVAILABLE_COMMAND_RESULT
    if command.fail_value is None:
        raise ValueError(f'{command.name}: returns "{command.return_type}" and the '
                         f'specification states no value for failure')
    return command.fail_value


def check_thunk_local_names(commands: list[Command]) -> None:
    """Make sure no command parameter shadows a local variable of the generated functions."""
    for command in commands:
        for param in command.params:
            if param.name in THUNK_LOCAL_NAMES.values():
                raise ValueError(f'{command.name}: parameter "{param.name}" has the name of a '
                                 f'local variable of the generated dispatch functions')


def generate_dispatch_files(commands: list[Command], output_dir: Path) -> None:
    """Generate the dispatch table covering `commands`."""
    check_thunk_local_names(commands)
    unavailable_values = {command.name: unavailable_value(command) for command in commands}
    for extension in ('h', 'cpp'):
        mako_write(f'zeDispatchAuto.{extension}.mako',
                   output_dir / 'common' / 'dispatch' / f'zeDispatchAuto.{extension}',
                   commands=commands,
                   unavailable_values=unavailable_values,
                   unavailable_result=UNAVAILABLE_COMMAND_RESULT,
                   **THUNK_LOCAL_NAMES)

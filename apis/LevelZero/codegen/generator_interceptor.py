# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Generates the interceptor library, which takes the place of the Level Zero loader
# (ze_loader.dll) and so exports what the loader exports:
#  - the commands of the specification, each forwarding to the recorder's wrapper of the
#    command,
#  - the loader's own functions (loader_functions.py), forwarded to the real loader,
#  - the functions filling the tables of function pointers (ddi_tables.py), which fill
#    them through the real loader and then put the interceptor's commands in place of the
#    loader's, so that the calls made through a table reach the recorder as well.
#
# Calls that arrive while the process is ending get the value of a loader that has been
# torn down, as the libraries they would reach may have been already.

from collections import Counter
from pathlib import Path

from ddi_tables import DdiTable
from generator_dispatch import UNAVAILABLE_COMMAND_RESULT, unavailable_value
from generator_helpers import mako_write
from intermediates import Command

# Name of the library the interceptor exports its functions as on Windows.
WINDOWS_LIBRARY_NAME = 'ze_loader.dll'

# What a function returning ze_result_t returns while the process is ending.
TEARDOWN_RESULT = 'ZE_RESULT_ERROR_UNINITIALIZED'

# What the loader's functions that return neither ze_result_t nor nothing return while the
# process is ending, and when the real loader lacks them.
LOADER_FUNCTION_VALUES: dict[str, tuple[str, str]] = {
    # The loader is torn down; an older loader cannot tell.
    'zelCheckIsLoaderInTearDown': ('true', 'false'),
}


# Local variables of the generated functions.
LOCAL_NAMES: frozenset[str] = frozenset({'wrapper', 'realFunction', 'result'})


def check_local_names(functions: list[Command]) -> None:
    """Make sure no parameter shadows a local variable of the generated functions."""
    for function in functions:
        for param in function.params:
            if param.name in LOCAL_NAMES:
                raise ValueError(f'{function.name}: parameter "{param.name}" has the name of '
                                 f'a local variable of the generated interceptor functions')


def _return_statement(value: str | None) -> str:
    return 'return;' if value is None else f'return {value};'


def teardown_return(command: Command) -> str:
    """The statement returning what the command of the specification `command` returns
    while the process is ending."""
    if command.returns_result:
        return _return_statement(TEARDOWN_RESULT)
    return _return_statement(unavailable_value(command))


def _loader_function_value(function: Command, index: int) -> str | None:
    if function.returns_result:
        return (TEARDOWN_RESULT, UNAVAILABLE_COMMAND_RESULT)[index]
    if function.return_type == 'void':
        return None
    if function.name not in LOADER_FUNCTION_VALUES:
        raise ValueError(f'{function.name}: the loader function returns '
                         f'"{function.return_type}", and LOADER_FUNCTION_VALUES states no '
                         f'values for it')
    return LOADER_FUNCTION_VALUES[function.name][index]


def loader_function_teardown_return(function: Command) -> str:
    """The statement returning what the loader function `function` returns while the
    process is ending."""
    return _return_statement(_loader_function_value(function, 0))


def loader_function_unavailable_return(function: Command) -> str:
    """The statement returning what the loader function `function` returns when the real
    loader lacks it."""
    return _return_statement(_loader_function_value(function, 1))


def exported_names(commands: list[Command], loader_functions: list[Command],
                   tables: list[DdiTable]) -> list[str]:
    """Every name the interceptor exports, checked to be unique."""
    names = [c.name for c in commands] + [f.name for f in loader_functions] + \
        [t.export for t in tables]
    duplicates = sorted(name for name, count in Counter(names).items() if count > 1)
    if duplicates:
        raise ValueError(f'Exported more than once: {", ".join(duplicates)}')
    return names


def generate_interceptor_files(commands: list[Command], loader_functions: list[Command],
                               tables: list[DdiTable], output_dir: Path) -> None:
    """Generate the interceptor's exports and its Windows export list."""
    check_local_names(commands + loader_functions)
    names = exported_names(commands, loader_functions, tables)
    teardown_returns = {c.name: teardown_return(c) for c in commands} | \
        {f.name: loader_function_teardown_return(f) for f in loader_functions}
    unavailable_returns = {f.name: loader_function_unavailable_return(f)
                           for f in loader_functions}
    interceptor_dir = output_dir / 'interceptor'
    mako_write('interceptorAuto.cpp.mako', interceptor_dir / 'interceptorAuto.cpp',
               commands=commands,
               loader_functions=loader_functions,
               tables=tables,
               teardown_returns=teardown_returns,
               unavailable_returns=unavailable_returns,
               teardown_result=TEARDOWN_RESULT,
               unavailable_result=UNAVAILABLE_COMMAND_RESULT)
    mako_write('interceptorAuto.def.mako', interceptor_dir / 'interceptorAuto.def',
               names=names, library_name=WINDOWS_LIBRARY_NAME)

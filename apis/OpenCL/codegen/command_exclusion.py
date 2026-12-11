# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Commands the recorder does not intercept.
#
# The registry describes every entry point of the OpenCL ecosystem, including those that
# libraries other than an application's OpenCL library implement. Such commands stay in
# the intermediate representation; this module states which ones get no wrapper in the
# recorder, by the extension that owns them, and why.

from dataclasses import dataclass

from intermediates import Command, Registry

# Extensions whose commands are not intercepted, each with the reason.
EXCLUDED_EXTENSIONS: dict[str, str] = {
    'cl_khr_icd':
        'Entry points a driver implements for the ICD loader. Applications do not call '
        'them, and a library exporting them presents itself to a loader as a driver.',
    'cl_loader_layers':
        'Entry points a layer library implements for the ICD loader. Applications do not '
        'call them. The OpenCL layer exports them (see generator_cl_layer.py).',
}


class CommandExclusionError(Exception):
    """The excluded extensions disagree with the registry."""


@dataclass(frozen=True)
class CommandSelection:
    """The registry's commands, split into those the recorder intercepts and the others."""

    intercepted: list[Command]
    excluded: dict[str, list[Command]]  # Excluded extension -> its commands.
    reasons: dict[str, str]  # Excluded extension -> why it is excluded.

    @property
    def excluded_commands(self) -> list[Command]:
        return [command for commands in self.excluded.values() for command in commands]


def select_commands(
    registry: Registry, excluded_extensions: dict[str, str] = EXCLUDED_EXTENSIONS,
) -> CommandSelection:
    """Split the registry's commands by whether an excluded extension owns them.

    An excluded extension must own its commands alone. A command that a core version or
    another extension provides as well is part of an interface applications use, so
    leaving it out needs a decision of its own.
    """
    known = {extension.name for extension in registry.extensions}
    unknown = sorted(set(excluded_extensions) - known)
    if unknown:
        raise CommandExclusionError(
            f'Extensions excluded from the generated code but not defined by the OpenCL '
            f'registry: {", ".join(unknown)}')

    intercepted = []
    excluded: dict[str, list[Command]] = {name: [] for name in excluded_extensions}
    for command in registry.commands:
        owners = [name for name in command.extensions if name in excluded_extensions]
        if not owners:
            intercepted.append(command)
            continue
        others = [name for name in command.extensions if name not in excluded_extensions]
        if command.feature is not None:
            others.insert(0, command.feature)
        if others:
            raise CommandExclusionError(
                f'{command.name}: provided by the excluded extension {owners[0]} and also by '
                f'{", ".join(others)}')
        excluded[owners[0]].append(command)
    return CommandSelection(intercepted=intercepted, excluded=excluded,
                            reasons=dict(excluded_extensions))

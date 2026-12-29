# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# The tables of function pointers that the Level Zero loader exports a function for each
# of, such as zeGetContextProcAddrTable filling a ze_context_dditable_t. Layers and some
# applications call the commands through them instead of through the exports.
#
# The loader generates the tables (ze_ddi.h and the others) from the same specification,
# by the rule reproduced here: one table per class of commands, and a second one for its
# experimental commands, whose names end in Exp; the member of a command is 'pfn' followed
# by its name without the class.

import re
from dataclasses import dataclass

from intermediates import Command

_EXPERIMENTAL = re.compile(r'Exp[0-9]*$')
_VERSION = re.compile(r'(\d+)\.(\d+)')


@dataclass(frozen=True, kw_only=True)
class TableEntry:
    member: str  # 'pfnCreate'
    command: Command
    version: tuple[int, int]  # The API version from which the table has the member.


@dataclass(frozen=True, kw_only=True)
class DdiTable:
    name: str  # 'Context', 'KernelExp', 'Global'
    namespace: str  # 'ze'
    entries: tuple[TableEntry, ...]

    @property
    def type(self) -> str:
        """'ze_context_dditable_t'"""
        return f'{self.namespace}_{_camel_to_snake(self.name)}_dditable_t'

    @property
    def export(self) -> str:
        """The function filling the table: 'zeGetContextProcAddrTable'."""
        return f'{self.namespace}Get{self.name}ProcAddrTable'

    def entries_by_version(self) -> list[tuple[tuple[int, int], list[TableEntry]]]:
        """The entries grouped by the API version from which the table has them, oldest
        first."""
        groups: dict[tuple[int, int], list[TableEntry]] = {}
        for entry in self.entries:
            groups.setdefault(entry.version, []).append(entry)
        return sorted(groups.items())


def _camel_to_snake(name: str) -> str:
    """'RTASBuilderExp' -> 'rtas_builder_exp', as the loader names its tables."""
    name = re.sub('(.)([A-Z][a-z]+)', r'\1_\2', name)
    return re.sub('([a-z0-9])([A-Z])', r'\1_\2', name).lower()


def _version(command: Command) -> tuple[int, int]:
    match = _VERSION.fullmatch(command.version)
    if match is None:
        raise ValueError(f'{command.name}: cannot parse the version "{command.version}"')
    return int(match.group(1)), int(match.group(2))


def ddi_tables(commands: list[Command]) -> list[DdiTable]:
    """The tables holding `commands`, which are commands of the specification, in the order
    their first commands come."""
    tables: dict[tuple[str, str], list[TableEntry]] = {}
    for command in commands:
        local_name = command.name[len(command.class_name):]
        table_name = command.class_name[len(command.namespace):] or 'Global'
        if _EXPERIMENTAL.search(local_name):
            table_name += 'Exp'
        tables.setdefault((command.namespace, table_name), []).append(
            TableEntry(member=f'pfn{local_name}', command=command, version=_version(command)))
    return [DdiTable(name=name, namespace=namespace, entries=tuple(entries))
            for (namespace, name), entries in tables.items()]

# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Per-command capture support.
#
# The interceptor exports and forwards every command in the registry. Capturing a command
# into a stream and replaying it needs more than its C signature: how long each buffer is,
# which pointers are outputs, how property lists end, which arguments are object handles
# to remap. cl.xml carries none of that, so support is added command by command, and this
# module is the single place that states which commands have it.
#
# To enable a command, add its name to ENABLED_COMMANDS together with whatever metadata
# its capture needs. A name the registry does not define is rejected when the generator
# runs.

from intermediates import Registry

# Commands GITS captures and replays.
ENABLED_COMMANDS: frozenset[str] = frozenset()


class CommandSupportError(Exception):
    """ENABLED_COMMANDS disagrees with the registry."""


def apply_command_support(
    registry: Registry, enabled_commands: frozenset[str] = ENABLED_COMMANDS,
) -> None:
    """Set Command.enabled across the registry from `enabled_commands`."""
    known = {command.name for command in registry.commands}
    unknown = sorted(enabled_commands - known)
    if unknown:
        raise CommandSupportError(
            f'Commands enabled for capture but not defined by the OpenCL registry: '
            f'{", ".join(unknown)}')
    for command in registry.commands:
        command.enabled = command.name in enabled_commands

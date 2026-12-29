# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Generates the player's code: the runners of the commands enabled for capture, which give
# the commands of a stream to the driver, and what turns the structures a stream holds back
# into the structures the driver takes.

from dataclasses import dataclass
from pathlib import Path

from command_ids import command_id_name
from command_support import (
    RETURN,
    ArgumentKind,
    CapturedArgument,
    CommandCapture,
    HandleRole,
    LengthKind,
    StructCapture,
)
from generator_helpers import enabled_commands, mako_write
from generator_layer_interface import (
    CommandMember,
    command_members,
    structure_classes,
    structure_types,
)
from generator_recorder import failure_with_outputs, success_condition
from intermediates import Command, Direction, Parameter, Registry

# Commands the player cannot give to a driver yet, with why. When the player executes
# commands, their runners throw.
NOT_REPLAYED_COMMANDS: dict[str, str] = {
    **{name: 'returns an address, which the player does not map to the replay yet'
       for name in ('zeMemAllocHost', 'zeMemAllocShared', 'zeMemAllocDevice',
                    'zeMemOpenIpcHandle', 'zeVirtualMemReserve', 'zeMemGetAddressRange',
                    'zeModuleGetGlobalPointer')},
    'zeKernelGetSourceAttributes': 'writes through a pointer the application passes by '
                                   'reference, which the player does not provide yet',
    'zeEventQueryKernelTimestampsExt': 'writes results through pointers in a structure, which '
                                       'the player does not provide yet',
}

# The commands that wait for work to complete, with their timeout parameter. A wait that
# succeeded when the stream was recorded waits without a timeout in the replay, since the
# work may take longer there; one that returned ZE_RESULT_NOT_READY queries once.
WAIT_TIMEOUTS: dict[str, str] = {
    'zeCommandQueueSynchronize': 'timeout',
    'zeCommandListHostSynchronize': 'timeout',
    'zeEventHostSynchronize': 'timeout',
    'zeFenceHostSynchronize': 'timeout',
}

# The commands that query whether work completed, with the command that waits for it. A
# query that found the work complete when the stream was recorded waits for it in the
# replay, as the application went on knowing it was.
QUERY_WAITS: dict[str, str] = {
    'zeEventQueryStatus': 'zeEventHostSynchronize',
    'zeFenceQueryStatus': 'zeFenceHostSynchronize',
}

# The local variable of a runner that holds the result of the command in the stream.
_RECORDED = 'recorded'


@dataclass(frozen=True, kw_only=True)
class RunnerReplay:
    """What the runner of a command does to give it to the driver."""

    # Statements before the layers get the command: the objects it takes get their handles.
    handle_updates: tuple[str, ...]
    before_call: tuple[str, ...]  # Statements that prepare the arguments of the call.
    call: str  # C expression of the call, whose value the command returns.
    after_call: tuple[str, ...]  # Statements after the driver returned.
    after_success: tuple[str, ...]  # Statements after the call succeeded.
    succeeded: str  # C condition: the call succeeded.
    # C condition: the call failed yet wrote some outputs (see OUTPUTS_ON_FAILURE), and the
    # statements that register them then.
    failed_with_outputs: str | None = None
    after_failure: tuple[str, ...] = ()


def _real_function(name: str) -> str:
    return f'g_DispatchTable.{name}.load(std::memory_order_acquire)'


def _capacity(argument: CapturedArgument, source: str = 'command') -> str:
    """The number of elements the call takes behind the pointer of `argument`. For an
    output, the replay offers the count the driver wrote."""
    length = argument.length
    if length is None or length.kind == LengthKind.SINGLE:
        return '1'
    if length.kind == LengthKind.FIXED:
        return length.count
    if length.kind == LengthKind.RANGE:
        count = f'{source}.m_{length.count}'
        if length.count_is_pointer:
            return f'Count({count})'
        return f'static_cast<size_t>({count}.Value)'
    raise ValueError(f'{argument.name}: no capacity for a length of the kind {length.kind}')


def _input_checks(owner: str, arguments: tuple[CapturedArgument, ...],
                  source: str) -> tuple[str, ...]:
    """Check counts and string terminators before exposing input buffers to the driver.
    MEMORY holds an address, not the bytes the count describes."""
    checks = []
    for arg in arguments:
        if arg.direction != Direction.IN or arg.kind == ArgumentKind.MEMORY:
            continue
        target = f'"{owner}.{arg.name}", {source}.m_{arg.name}'
        if arg.length is not None and arg.length.kind == LengthKind.RANGE:
            checks.append(f'CheckInputRange({target}, {_capacity(arg, source)});')
        if arg.kind in (ArgumentKind.STRING, ArgumentKind.STRING_ARRAY):
            checks.append(f'CheckInputString({target});')
    return tuple(checks)


def _argument(registry: Registry, command: Command, member: CommandMember,
              param: Parameter) -> str:
    """The C expression of the argument the runner passes for `param`, of its type."""
    argument = member.argument
    kind = argument.kind
    target = f'command.{member.name}'
    reads = argument.direction == Direction.IN
    if kind == ArgumentKind.VALUE:
        return f'static_cast<{param.type}>({target}.Value)'
    if kind == ArgumentKind.HANDLE:
        return f'{target}.Value'
    if kind == ArgumentKind.STRUCT:
        return f'Resolve(resolver, {target})'
    if argument.indirect or kind == ArgumentKind.CUSTOM:
        raise ValueError(f'{command.name}.{argument.name}: no replay for the kind {kind}')
    if kind == ArgumentKind.MEMORY and param.pointer_depth == 2:
        raise ValueError(f'{command.name}.{argument.name}: no replay for an address the '
                         f'command returns')
    if kind in (ArgumentKind.HANDLE_ARRAY, ArgumentKind.ARRAY, ArgumentKind.BYTES,
                ArgumentKind.STRING_ARRAY) and not reads:
        pointer = f'ResolveOutput(resolver, {target}, {_capacity(argument)})'
    elif kind == ArgumentKind.STRUCT_ARRAY and not reads:
        struct = registry.struct(argument.type)
        stype = f', {struct.stype}' if struct is not None and struct.stype else ''
        pointer = f'ResolveOutput(resolver, {target}, {_capacity(argument)}{stype})'
    elif kind == ArgumentKind.OPAQUE:
        pointer = f'ResolveOutput(resolver, {target})'
    else:
        pointer = f'Resolve(resolver, {target})'
    return f'AsParameter<{param.type}>({pointer})'


def _query_counts(capture: CommandCapture) -> list[str]:
    """Statements that make each count the command reads and writes 0 where the pointers to
    the elements it counts are null. A stream holds the count the driver wrote, not the one
    the application passed; with no elements to write, the application asked for their number,
    which the driver writes for a count of 0 only."""
    counted: dict[str, list[str]] = {}
    for argument in capture.arguments:
        length = argument.length
        if length is not None and length.kind == LengthKind.RANGE and length.count_is_pointer:
            counted.setdefault(length.count, []).append(argument.name)
    statements = []
    for argument in capture.arguments:
        if argument.name in counted and argument.direction != Direction.IN:
            nulls = ' && '.join(f'{name} == nullptr' for name in counted[argument.name])
            statements += [f'if ({argument.name} != nullptr && {nulls}) {{',
                           f'  *{argument.name} = 0;', '}']
    return statements


def runner_replay(registry: Registry, command: Command,
                  capture: CommandCapture) -> RunnerReplay:
    """What the runner of the enabled `command` does to give it to the driver."""
    members = command_members(registry, command, capture)
    handle_updates, before, after, after_success = [], [], [], []
    if command.name in WAIT_TIMEOUTS or command.name in QUERY_WAITS:
        before.append(f'const ze_result_t {_RECORDED} = command.m_Return.Value;')
    before.extend(_input_checks(command.name, capture.arguments, 'command'))
    arguments = []
    for member in members:
        argument = member.argument
        target = f'command.{member.name}'
        if argument.name == RETURN:
            if argument.kind == ArgumentKind.HANDLE:
                after.append(f'RegisterHandle({target});')
            continue
        param = command.param(argument.name)
        if argument.kind in (ArgumentKind.HANDLE, ArgumentKind.HANDLE_ARRAY):
            if argument.role in (HandleRole.USE, HandleRole.RELEASE):
                handle_updates.append(f'ResolveHandle(resolver, {target});')
            else:
                after_success.append(f'RegisterHandles("{command.name}", {target});')
            if argument.role == HandleRole.RELEASE:
                after_success.append(f'ReleaseHandle({target});')
        elif member.written is not None and argument.kind != ArgumentKind.MEMORY:
            after_success.append(f'{target} = {member.type}({member.written});')
        value = _argument(registry, command, member, param)
        if WAIT_TIMEOUTS.get(command.name) == param.name:
            value = f'WaitTimeout({_RECORDED}, {target}.Value)'
        before.append(f'{param.type} {param.name} = {value};')
        arguments.append(param.name)
    before.extend(_query_counts(capture))
    call = f'{_real_function(command.name)}({", ".join(arguments)})'
    if command.name in QUERY_WAITS:
        wait = f'{_real_function(QUERY_WAITS[command.name])}({arguments[0]}, UINT64_MAX)'
        call = f'{_RECORDED} == ZE_RESULT_SUCCESS ? {wait} : {call}'
    failed_with_outputs, outputs = failure_with_outputs(command, members)
    after_failure = tuple(f'RegisterHandles("{command.name}", command.{member.name});'
                          for member in outputs)
    return RunnerReplay(handle_updates=tuple(handle_updates), before_call=tuple(before),
                        call=call, after_call=tuple(after), after_success=tuple(after_success),
                        succeeded=success_condition(command),
                        failed_with_outputs=failed_with_outputs, after_failure=after_failure)


def runner_replays(registry: Registry, capture: dict[str, CommandCapture],
                   not_replayed: dict[str, str] | None = None) -> dict[str, RunnerReplay]:
    """The replay of each command enabled for capture, but those in `not_replayed`
    (NOT_REPLAYED_COMMANDS)."""
    not_replayed = NOT_REPLAYED_COMMANDS if not_replayed is None else not_replayed
    enabled = {command.name for command in enabled_commands(registry.commands)}
    for what, names in (('Not replayed commands', not_replayed.keys()),
                        ('Waiting commands', WAIT_TIMEOUTS.keys() | QUERY_WAITS.keys())):
        missing = sorted(set(names) - enabled)
        if missing:
            raise ValueError(f'{what} are not enabled for capture: {", ".join(missing)}')
    return {command.name: runner_replay(registry, command, capture[command.name])
            for command in enabled_commands(registry.commands)
            if command.name not in not_replayed}


@dataclass(frozen=True, kw_only=True)
class ReplayStructure:
    """A structure the player fills from the Structure<T> a stream holds."""

    name: str  # The C type: 'ze_module_desc_t'.
    plain: bool  # Held as its bytes, so copied whole.
    members: tuple[str, ...] = ()  # The C names of the members it fills one by one.
    input_checks: tuple[str, ...] = ()  # Statements checking the arrays the structure holds.


def replay_structures(registry: Registry,
                      structs: dict[str, StructCapture]) -> list[ReplayStructure]:
    """The structures that are captured, each after those it holds."""
    return [ReplayStructure(name=structure.name, plain=structure.plain,
                            members=tuple(member.name.removeprefix('m_')
                                          for member in structure.members),
                            input_checks=_input_checks(structure.name,
                                                       structs[structure.name].members, 'arg'))
            for structure in structure_classes(registry, structs)]


def generate_player_files(registry: Registry, capture: dict[str, CommandCapture],
                          structs: dict[str, StructCapture], output_dir: Path) -> None:
    """Generate the files of the player. `capture` and `structs` say how the commands and
    the structures are captured (see command_support.py)."""
    player_dir = output_dir / 'player'
    objects = {
        'commands': enabled_commands(registry.commands),
        'replays': runner_replays(registry, capture),
        'not_replayed': NOT_REPLAYED_COMMANDS,
        'command_id_name': command_id_name,
        'structures': replay_structures(registry, structs),
        'structure_types': structure_types(registry, structs),
    }
    for name in ('commandRunnersAuto.h', 'commandRunnersAuto.cpp',
                 'levelZeroCommandFactoryAuto.cpp', 'replayStructuresAuto.h',
                 'replayStructuresAuto.cpp'):
        mako_write(f'{name}.mako', player_dir / name, **objects)

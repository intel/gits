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
from generator_helpers import Hooks, enabled_commands, mako_write, merged_hooks
from generator_layer_interface import (
    CommandMember,
    command_members,
    structure_classes,
    structure_types,
)
from generator_recorder import (
    MEMORY_USES,
    UNKNOWN_SIZE,
    MemoryRange,
    MemoryUse,
    blocking_targets,
    failure_with_outputs,
    returns_addresses,
    success_condition,
)
from intermediates import Command, Direction, Parameter, Registry

# Commands the player cannot give to a driver yet, with why. When the player executes
# commands, their runners throw.
NOT_REPLAYED_COMMANDS: dict[str, str] = {
    'zeEventCounterBasedGetDeviceAddress':
        'returns the address of the counter of an event, which the player does not map to the '
        'address in the replay, where a kernel that gets the address as an argument would '
        'access the wrong memory',
}

# The hand-written argument classes whose elements a sibling counts, with the sibling.
COUNTED_CUSTOM_ARGUMENTS: dict[str, str] = {'KernelTimestampsResultsArgument': 'pCount'}

# The hand-written argument classes whose entries and bytes the driver reads without a length
# of their own, with the function of replayArguments.h that checks them against the siblings
# that give their counts and sizes.
CUSTOM_INPUT_CHECKS: dict[str, tuple[str, tuple[str, ...]]] = {
    'ModuleConstantsArgument': ('CheckInputConstants', ('format', 'inputSize', 'pInputModule')),
    'ModuleInputsArgument': ('CheckInputModules', ('count', 'inputSizes')),
    'ModuleProgramConstantsArgument': ('CheckInputProgramConstants',
                                       ('count', 'inputSizes', 'pInputModules')),
}

_UNMAPPED: Hooks = ((), ('UnmapAllocation(command.m_ptr);',))
_IMAGE_VIEW_CREATED: Hooks = ((), ('ImageService::Get().Created(*phImageView, *desc);',))

# Statements of the runners of the commands that allocate or free memory or create or destroy
# images, before the call and after it succeeded (see player/include/allocationMapService.h).
MEMORY_HOOKS: dict[str, Hooks] = {
    **{name: ((), (f'MapAllocation(command.m_pptr, pptr ? *pptr : nullptr, size, '
                   f'AllocationKind::{kind}{imports});',))
       for name, kind, imports in (
           ('zeMemAllocHost', 'Host', ', ChainImportsMemory(host_desc)'),
           ('zeMemAllocShared', 'Shared',
            ', ChainImportsMemory(device_desc) || ChainImportsMemory(host_desc)'),
           ('zeMemAllocDevice', 'Device', ''), ('zeVirtualMemReserve', 'Device', ''))},
    'zeModuleGetGlobalPointer': ((), ('MapGlobalPointer(command.m_pptr, hModule, pGlobalName);',)),
    'zeModuleGetFunctionPointer': (
        ('const uint64_t recordedFunction = command.m_pfnFunction.Value;',),
        ('MapFunctionPointer(recordedFunction, pfnFunction ? *pfnFunction : nullptr, hModule);',)),
    'zeModuleDestroy': ((), ('UnmapModule(hModule);',)),
    'zeMemFree': _UNMAPPED,
    'zeMemFreeExt': _UNMAPPED,
    'zeVirtualMemFree': _UNMAPPED,
    'zeMemOpenIpcHandle': ((), ('MapIpcAllocation(command.m_pptr, hContext, '
                                'pptr ? *pptr : nullptr);',)),
    'zeMemCloseIpcHandle': _UNMAPPED,
    # The images that copies between an image and memory use (see ResolveImageCopy).
    'zeImageCreate': ((), ('ImageService::Get().Created(*phImage, *desc);',)),
    'zeImageViewCreateExt': _IMAGE_VIEW_CREATED,
    'zeImageViewCreateExp': _IMAGE_VIEW_CREATED,
    'zeImageDestroy': ((), ('ImageService::Get().Destroyed(hImage);',)),
}

# The parameters and members that hold the identifiers the driver gives the mutable commands
# of a command list (zeCommandListGetNextCommandIdExp), which may differ in the replay, and
# the parameter of the command list a command names them for (see
# player/include/commandIdMapService.h).
COMMAND_ID = 'commandId'
COMMAND_IDS = 'pCommandId'
COMMAND_LIST = 'hCommandList'

# Statements after a call successfully copied or ended the mutable commands of a command list.
COMMAND_ID_HOOKS: dict[str, Hooks] = {
    'zeCommandListCreateCloneExp': ((), (
        'CloneCommandIds(command.m_hCommandList, command.m_phClonedCommandList);',)),
    'zeCommandListReset': ((), ('UnmapCommandIds(command.m_hCommandList);',)),
    'zeCommandListDestroy': ((), ('UnmapCommandIds(command.m_hCommandList);',)),
}

# Statements of the runners of the commands that create and destroy the command queues and
# the immediate command lists that calls may block on, or that make a command list capture
# into a graph, after the call succeeded (see player/include/blockingCallService.h).
BLOCKING_HOOKS: dict[str, Hooks] = {
    'zeCommandQueueCreate': ((), (
        'BlockingCallService::Get().QueueCreated(*phCommandQueue, desc->mode);',)),
    'zeCommandListCreateImmediate': ((), (
        'BlockingCallService::Get().CommandListCreated(*phCommandList, altdesc->mode);',)),
    'zeCommandQueueDestroy': ((), ('BlockingCallService::Get().Destroyed(hCommandQueue);',)),
    'zeCommandListDestroy': ((), ('BlockingCallService::Get().Destroyed(hCommandList);',)),
    **{name: ((), (f'BlockingCallService::Get().GraphCapture{what}();',))
       for name, what in (('zeCommandListBeginGraphCaptureExt', 'Started'),
                          ('zeCommandListBeginCaptureIntoGraphExt', 'Started'),
                          ('zeCommandListEndGraphCaptureExt', 'Ended'))},
}

# Statements of the runners of the commands that get and put the IPC handles of memory, event
# pools and counter-based events, before the call and after it succeeded (see
# player/include/ipcHandleMapService.h).
_RECORDED_IPC_HANDLE = 'const StructArrayArgument<{}> recordedIpcHandle = command.m_{};'
IPC_HOOKS: dict[str, Hooks] = {
    **{name: ((_RECORDED_IPC_HANDLE.format(handle, param),),
              (f'MapIpcHandle(recordedIpcHandle, {param});',))
       for name, handle, param in (
           ('zeMemGetIpcHandle', 'ze_ipc_mem_handle_t', 'pIpcHandle'),
           ('zeMemGetIpcHandleWithProperties', 'ze_ipc_mem_handle_t', 'pIpcHandle'),
           ('zeEventPoolGetIpcHandle', 'ze_ipc_event_pool_handle_t', 'phIpc'),
           ('zeEventCounterBasedGetIpcHandle', 'ze_ipc_event_counter_based_handle_t', 'phIpc'))},
    'zeMemPutIpcHandle': ((), ('UnmapIpcHandle(command.m_handle);',)),
    'zeEventPoolPutIpcHandle': ((), ('UnmapIpcHandle(command.m_hIpc);',)),
}

_MEMORY_EXPORTS_RELEASED: Hooks = ((), ('MemoryExportsReleased(command.m_ptr);',))

# Statements of the runners of the commands that export Windows handles of memory and images for
# other APIs, and that free that memory or destroy those images, after the call succeeded (see
# KeepMemoryExports in player/include/replayArguments.h).
EXPORT_HOOKS: dict[str, Hooks] = {
    'zeMemGetAllocProperties': ((), (
        'KeepMemoryExports(pMemAllocProperties, hContext, command.m_ptr, ptr, command.m_Key);',)),
    'zeImageGetAllocPropertiesExt': ((), (
        'KeepImageExports(pImageAllocProperties, command.m_hImage.Key, command.m_Key);',)),
    'zeMemFree': _MEMORY_EXPORTS_RELEASED,
    'zeMemFreeExt': _MEMORY_EXPORTS_RELEASED,
    'zeImageDestroy': ((), ('ImageExportsReleased(command.m_hImage.Key);',)),
}

# C conditions on which the runners give commands to the driver, which may change the arguments
# they name. A command the runner does not give to the driver keeps the result the stream holds.
_IPC_HANDLE_CONDITION = 'ReplaysIpcHandle(command.m_Return.Value, {})'
CALL_CONDITIONS: dict[str, str] = {
    'zeMemOpenIpcHandle': _IPC_HANDLE_CONDITION.format('handle'),
    'zeMemPutIpcHandle': _IPC_HANDLE_CONDITION.format('handle'),
    'zeMemGetFileDescriptorFromIpcHandleExp': _IPC_HANDLE_CONDITION.format('ipcHandle'),
    **{name: _IPC_HANDLE_CONDITION.format('hIpc')
       for name in ('zeEventPoolOpenIpcHandle', 'zeEventPoolPutIpcHandle',
                    'zeEventCounterBasedOpenIpcHandle')},
}

# The parameters that hold an address at which the application asks the driver to place memory,
# which the driver may place elsewhere (see AddressHint).
ADDRESS_HINTS = frozenset({('zeVirtualMemReserve', 'pStart')})

# The commands that repeat the bytes of `pattern` at `ptr` (see ResolveFillPattern).
MEMORY_FILLS = frozenset({'zeCommandListAppendMemoryFill',
                          'zeCommandListAppendMemoryFillWithParameters'})

# The commands that return addresses in memory the player maps already, which need no hooks.
ADDRESS_QUERIES = frozenset({'zeMemGetAddressRange'})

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

# The commands that read what the work an event signals produced, with the parameter of the
# event, and succeed only once it was signaled. The replay waits for the event before such a
# query that succeeded when the stream was recorded, then runs the query for its results.
WAIT_BEFORE_QUERIES: dict[str, str] = {
    'zeEventQueryKernelTimestamp': 'hEvent',
    'zeEventQueryKernelTimestampsExt': 'hEvent',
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
    # The parameter of the queue or the command list on which the call may block, when the
    # call runs in a thread of its own there (see blocking_targets).
    blocking_target: str | None = None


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
        if arg.kind == ArgumentKind.CUSTOM and arg.type in CUSTOM_INPUT_CHECKS:
            check, siblings = CUSTOM_INPUT_CHECKS[arg.type]
            members = ''.join(f', {source}.m_{sibling}' for sibling in siblings)
            checks.append(f'{check}({target}{members});')
    return tuple(checks)


def _argument(registry: Registry, command: Command, member: CommandMember,
              param: Parameter) -> str:
    """The C expression of the argument the runner passes for `param`, of its type."""
    argument = member.argument
    kind = argument.kind
    target = f'command.{member.name}'
    reads = argument.direction == Direction.IN
    if (command.name, argument.name) in ADDRESS_HINTS:
        if kind != ArgumentKind.MEMORY or param.pointer_depth != 1 or not reads:
            raise ValueError(f'{command.name}.{argument.name}: an address hint that is not an '
                             f'address the command reads')
        return f'AsParameter<{param.type}>(AddressHint({target}))'
    if kind == ArgumentKind.VALUE:
        return f'static_cast<{param.type}>({target}.Value)'
    if kind == ArgumentKind.HANDLE:
        return f'{target}.Value'
    if kind == ArgumentKind.STRUCT:
        return f'Resolve(resolver, {target})'
    if argument.indirect:
        if kind != ArgumentKind.ARRAY or reads:
            raise ValueError(f'{command.name}.{argument.name}: no replay for an indirect {kind}')
        pointer = f'ResolveIndirectOutput(resolver, {target}, {_capacity(argument)})'
        return f'AsParameter<{param.type}>({pointer})'
    if kind in (ArgumentKind.MEMORY, ArgumentKind.OPAQUE) and param.pointer_depth == 2:
        if reads:
            raise ValueError(f'{command.name}.{argument.name}: no replay for an address the '
                             f'command reads through a pointer')
        pointer = f'ResolveOutput(resolver, {target})'
    elif kind in (ArgumentKind.HANDLE_ARRAY, ArgumentKind.ARRAY, ArgumentKind.BYTES,
                  ArgumentKind.STRING_ARRAY) and not reads:
        pointer = f'ResolveOutput(resolver, {target}, {_capacity(argument)})'
    elif kind == ArgumentKind.STRUCT_ARRAY and not reads:
        struct = registry.struct(argument.type)
        stype = f', {struct.stype}' if struct is not None and struct.stype else ''
        pointer = f'ResolveOutput(resolver, {target}, {_capacity(argument)}{stype})'
    elif kind == ArgumentKind.CUSTOM and argument.type in COUNTED_CUSTOM_ARGUMENTS:
        count = f'Count(command.m_{COUNTED_CUSTOM_ARGUMENTS[argument.type]})'
        pointer = f'Resolve(resolver, {target}, {count})'
    elif command.name in MEMORY_FILLS and argument.name == 'pattern':
        pointer = f'ResolveFillPattern(resolver, command.m_ptr, {target})'
    else:
        pointer = f'Resolve(resolver, {target})'
    return f'AsParameter<{param.type}>({pointer})'


def _plain_memory(use: MemoryUse | None) -> dict[str, MemoryRange]:
    """The ranges of `use` that may be host memory the application did not allocate through
    Level Zero, which the player knows only by the bytes the command uses, by pointer."""
    if use is None:
        return {}
    return {memory_range.pointer: memory_range
            for memory_range in (*use.reads, *use.writes)
            if memory_range.region is not None or memory_range.image is not None or
            memory_range.size not in ('0', UNKNOWN_SIZE)}


def _plain_memory_argument(memory_range: MemoryRange, target: str, param: Parameter) -> str:
    """The C expression of the argument for the memory of `memory_range`, of the type of
    `param`. It names the parameters of the command, so it follows their declarations."""
    if memory_range.region is not None:
        prefix = memory_range.region
        pointer = (f'ResolveRegion(resolver, {target}, {prefix}Region, {prefix}Pitch, '
                   f'{prefix}SlicePitch)')
    elif memory_range.image is not None:
        pointer = f'ResolveImageCopy(resolver, {target}, {", ".join(memory_range.image)})'
    else:
        pointer = f'Resolve(resolver, {target}, {memory_range.size})'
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
        elif argument.kind == ArgumentKind.CUSTOM and argument.type in COUNTED_CUSTOM_ARGUMENTS:
            counted.setdefault(COUNTED_CUSTOM_ARGUMENTS[argument.type], []).append(argument.name)
    statements = []
    for argument in capture.arguments:
        if argument.name in counted and argument.direction != Direction.IN:
            nulls = ' && '.join(f'{name} == nullptr' for name in counted[argument.name])
            statements += [f'if ({argument.name} != nullptr && {nulls}) {{',
                           f'  *{argument.name} = 0;', '}']
    return statements


def _command_ids(command: Command, member: CommandMember, param: Parameter,
                 before: list[str], after_success: list[str]) -> str | None:
    """The C expression of the argument the runner passes for `param` if it holds
    identifiers of mutable commands the command reads, else None. Identifiers the command
    writes are mapped to those of the stream after it succeeded."""
    argument = member.argument
    target = f'command.{member.name}'
    if argument.name == COMMAND_ID and argument.kind == ArgumentKind.VALUE:
        return f'ResolveCommandId(resolver, {target})'
    if argument.name != COMMAND_IDS or argument.kind != ArgumentKind.ARRAY:
        return None
    if argument.direction == Direction.IN:
        return f'AsParameter<{param.type}>(ResolveCommandIds(resolver, {target}))'
    if not any(p.name == COMMAND_LIST for p in command.params):
        raise ValueError(f'{command.name}: identifiers of mutable commands of no command list')
    before.append(f'const ArrayArgument<uint64_t> recordedCommandId = {target};')
    after_success.append(f'MapCommandId(command.m_{COMMAND_LIST}, recordedCommandId, '
                         f'{param.name});')
    return None


def runner_replay(registry: Registry, command: Command, capture: CommandCapture,
                  memory_use: MemoryUse | None = None,
                  hooks: Hooks = ((), ()),
                  blocking_target: str | None = None) -> RunnerReplay:
    """What the runner of the enabled `command` does to give it to the driver, with the
    memory it uses as the recorder follows it (MEMORY_USES), the statements of `hooks`
    (MEMORY_HOOKS, IPC_HOOKS, EXPORT_HOOKS, COMMAND_ID_HOOKS, BLOCKING_HOOKS) before the call
    and after it succeeded, and the parameter `blocking_target` of the queue or the command
    list on which it may block (see blocking_targets). Only the layers get a command that
    blocked after the call, so such a command has no statements after it."""
    members = command_members(registry, command, capture)
    handle_updates, before, after, after_success = [], [], [], []
    if any(param.name == COMMAND_LIST for param in command.params):
        before.append(f'resolver.SetCommandList(command.m_{COMMAND_LIST}.Key);')
    if (command.name in WAIT_TIMEOUTS or command.name in QUERY_WAITS or
            command.name in WAIT_BEFORE_QUERIES):
        before.append(f'const ze_result_t {_RECORDED} = command.m_Return.Value;')
    before.extend(_input_checks(command.name, capture.arguments, 'command'))
    plain_memory = _plain_memory(memory_use)
    plain_memory_arguments = []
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
        arguments.append(param.name)
        if param.name in plain_memory:
            value = _plain_memory_argument(plain_memory.pop(param.name), target, param)
            plain_memory_arguments.append(f'{param.type} {param.name} = {value};')
            continue
        value = _command_ids(command, member, param, before, after_success)
        if value is None:
            value = _argument(registry, command, member, param)
        if WAIT_TIMEOUTS.get(command.name) == param.name:
            value = f'WaitTimeout({_RECORDED}, {target}.Value)'
        before.append(f'{param.type} {param.name} = {value};')
    if plain_memory:
        raise ValueError(f'{command.name}: memory uses of no captured parameter: '
                         f'{", ".join(sorted(plain_memory))}')
    before.extend(plain_memory_arguments)
    if command.name in WAIT_BEFORE_QUERIES:
        event = WAIT_BEFORE_QUERIES[command.name]
        wait = f'{_real_function("zeEventHostSynchronize")}({event}, UINT64_MAX);'
        before.extend((f'if ({_RECORDED} == ZE_RESULT_SUCCESS) {{', f'  {wait}', '}'))
    before.extend(_query_counts(capture))
    before.extend(hooks[0])
    after_success.extend(hooks[1])
    call = f'{_real_function(command.name)}({", ".join(arguments)})'
    if command.name in QUERY_WAITS:
        wait = f'{_real_function(QUERY_WAITS[command.name])}({arguments[0]}, UINT64_MAX)'
        call = f'{_RECORDED} == ZE_RESULT_SUCCESS ? {wait} : {call}'
    if command.name in CALL_CONDITIONS:
        call = f'{CALL_CONDITIONS[command.name]} ? {call} : command.m_Return.Value'
    failed_with_outputs, outputs = failure_with_outputs(command, members)
    after_failure = tuple(f'RegisterHandles("{command.name}", command.{member.name});'
                          for member in outputs)
    if blocking_target is not None and (after or after_success or after_failure):
        raise ValueError(f'{command.name}: statements after a call that may block')
    return RunnerReplay(handle_updates=tuple(handle_updates), before_call=tuple(before),
                        call=call, after_call=tuple(after), after_success=tuple(after_success),
                        succeeded=success_condition(command),
                        failed_with_outputs=failed_with_outputs, after_failure=after_failure,
                        blocking_target=blocking_target)


def runner_replays(registry: Registry, capture: dict[str, CommandCapture],
                   not_replayed: dict[str, str] | None = None,
                   memory_uses: dict[str, MemoryUse] | None = None,
                   hooks: dict[str, Hooks] | None = None) -> dict[str, RunnerReplay]:
    """The replay of each command enabled for capture, but those in `not_replayed`
    (NOT_REPLAYED_COMMANDS), with `memory_uses` (MEMORY_USES) and `hooks` (MEMORY_HOOKS,
    IPC_HOOKS, EXPORT_HOOKS, COMMAND_ID_HOOKS and BLOCKING_HOOKS). The addresses a command
    returns must be mapped by its hooks, or be addresses the player maps already
    (ADDRESS_QUERIES)."""
    not_replayed = NOT_REPLAYED_COMMANDS if not_replayed is None else not_replayed
    memory_uses = MEMORY_USES if memory_uses is None else memory_uses
    if hooks is None:
        hooks = merged_hooks(MEMORY_HOOKS, IPC_HOOKS, EXPORT_HOOKS, COMMAND_ID_HOOKS,
                             BLOCKING_HOOKS)
    blocking = blocking_targets(registry.commands)
    enabled = {command.name for command in enabled_commands(registry.commands)}
    for what, names in (('Not replayed commands', not_replayed.keys()),
                        ('Waiting commands', WAIT_TIMEOUTS.keys() | QUERY_WAITS.keys() |
                         WAIT_BEFORE_QUERIES.keys()),
                        ('Commands with hooks', hooks.keys()),
                        ('Commands with call conditions', CALL_CONDITIONS.keys()),
                        ('Commands with address hints', {name for name, _ in ADDRESS_HINTS})):
        missing = sorted(set(names) - enabled)
        if missing:
            raise ValueError(f'{what} are not enabled for capture: {", ".join(missing)}')
    replays = {}
    for command in enabled_commands(registry.commands):
        if command.name in not_replayed:
            continue
        if (returns_addresses(command, capture[command.name]) and
                command.name not in hooks and command.name not in ADDRESS_QUERIES):
            raise ValueError(f'{command.name} returns an address that no memory hook maps')
        replays[command.name] = runner_replay(registry, command, capture[command.name],
                                              memory_uses.get(command.name),
                                              hooks.get(command.name, ((), ())),
                                              blocking.get(command.name))
    return replays


@dataclass(frozen=True, kw_only=True)
class ReplayStructure:
    """A structure the player fills from the Structure<T> a stream holds."""

    name: str  # The C type: 'ze_module_desc_t'.
    plain: bool  # Held as its bytes, so copied whole.
    members: tuple[str, ...] = ()  # The C names of the members it fills one by one.
    command_ids: tuple[str, ...] = ()  # The members that are identifiers of mutable commands.
    input_checks: tuple[str, ...] = ()  # Statements checking the arrays the structure holds.


def replay_structures(registry: Registry,
                      structs: dict[str, StructCapture]) -> list[ReplayStructure]:
    """The structures that are captured, each after those it holds."""
    replay = []
    for structure in structure_classes(registry, structs):
        captured = structs[structure.name].members
        command_ids = tuple(member.name for member in captured
                            if member.name == COMMAND_ID and member.kind == ArgumentKind.VALUE)
        checks = _input_checks(structure.name, captured, 'arg')
        replay.append(ReplayStructure(name=structure.name, plain=structure.plain,
                                      members=tuple(member.name.removeprefix('m_')
                                                    for member in structure.members),
                                      command_ids=command_ids, input_checks=checks))
    return replay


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

# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Generates the recorder's wrappers: the functions that the interceptor forwards the calls
# of applications to, one per command of the specification, and the layer that writes the
# commands enabled for capture to the stream.

import re
from dataclasses import dataclass
from pathlib import Path

from command_support import RETURN, ArgumentKind, CommandCapture, HandleRole, StructCapture
from generator_helpers import Hooks, enabled_commands, mako_write, merged_hooks
from generator_layer_interface import (
    CUSTOM_COMMANDS,
    CommandMember,
    command_members,
    constructor_params,
    holds_handles,
    may_import_handles,
    structures_holding_handles,
    structures_importing_handles,
    written_params,
)
from intermediates import Command, Direction, Registry

# Commands whose wrappers are written by hand in recorder/recorderWrappersCustom.cpp.
# These return driver function pointers to the application; forwarding the result
# unchanged would let every call made through such a pointer bypass the recorder.
# They return the wrapper of the function instead.
CUSTOM_WRAPPER_COMMANDS: frozenset[str] = frozenset({
    'zeDriverGetExtensionFunctionAddress',
    'zesDriverGetExtensionFunctionAddress',
})

# Commands that wait in the calling thread for work to complete, or that query whether it
# has, which may depend on a command another thread makes meanwhile, such as the one that
# signals an event from the host. The stream holds such a command where it returned, after
# what other threads did while it waited: a player that executes the stream in order would
# otherwise wait for a command it has not reached.
WAITING_COMMANDS: frozenset[str] = frozenset({
    'zeCommandQueueSynchronize',
    'zeCommandListHostSynchronize',
    'zeDeviceSynchronize',
    'zeEventHostSynchronize',
    'zeEventQueryStatus',
    'zeEventQueryKernelTimestamp',
    'zeEventQueryKernelTimestampsExt',
    'zeFenceHostSynchronize',
    'zeFenceQueryStatus',
})

# The waiting commands that wait for, or query, an event or a fence of the application, with
# its parameter: a sync point of the commands that signal it (see UsmWaited). A query of the
# timestamps of an event succeeds only once it was signaled.
WAITED_SIGNALS: dict[str, str] = {
    'zeEventHostSynchronize': 'hEvent',
    'zeEventQueryStatus': 'hEvent',
    'zeEventQueryKernelTimestamp': 'hEvent',
    'zeEventQueryKernelTimestampsExt': 'hEvent',
    'zeFenceHostSynchronize': 'hFence',
    'zeFenceQueryStatus': 'hFence',
}

WAITED_SCOPES = {
    'zeCommandQueueSynchronize': 'UsmScopeOf(hCommandQueue)',
    'zeCommandListHostSynchronize': 'UsmScopeOf(hCommandList)',
    'zeDeviceSynchronize': 'hDevice',
}

# Synchronous and default-mode submissions may block. Record both the call and its return
# so another thread can submit work or signal an event between them.
_EXECUTE_TARGETS: dict[str, str] = {'zeCommandQueueExecuteCommandLists': 'hCommandQueue'}
_APPEND_TARGETS: tuple[str, ...] = ('hCommandList', 'hCommandListImmediate')


def blocking_targets(commands: list[Command]) -> dict[str, str]:
    """The enabled commands of `commands` that may block on a queue or a command
    list, with the parameter of that queue or list: the execution of command
    lists, and every append."""
    targets = {}
    for command in enabled_commands(commands):
        target = _EXECUTE_TARGETS.get(command.name)
        if target is None and 'Append' in command.name:
            target = next((param.name for param in command.params
                           if param.name in _APPEND_TARGETS), None)
        if target is not None:
            targets[command.name] = target
    missing = sorted(_EXECUTE_TARGETS.keys() - targets.keys())
    if missing:
        raise ValueError(f'Commands that execute command lists are not enabled for capture: '
                         f'{", ".join(missing)}')
    return targets


UNKNOWN_SIZE = 'USM_UNKNOWN_SIZE'


@dataclass(frozen=True)
class MemoryRange:
    """The bytes of memory an append uses from the parameter `pointer`: `size` bytes, a C
    expression of the parameters, of which 0 is that of memory that may only be allocated
    through Level Zero and UNKNOWN_SIZE an unknown count; with a `region` prefix, the
    bytes of the copy region the parameters `<region>Region`, `<region>Pitch` and
    `<region>SlicePitch` describe; or with an `image`, the bytes of a copy between the
    memory and an image, by the C expressions of the image, of its region and of the pitches
    of the rows and the slices of the memory."""

    pointer: str
    size: str = '0'
    region: str | None = None
    image: tuple[str, str, str, str] | None = None

    @property
    def expression(self) -> str:
        """The C expression of the UsmRange."""
        if self.region is not None:
            prefix = self.region
            return (f'UsmRegionRange({self.pointer}, {prefix}Region, {prefix}Pitch, '
                    f'{prefix}SlicePitch)')
        if self.image is not None:
            return f'UsmImageRange({self.pointer}, {", ".join(self.image)})'
        return f'UsmRange{{{self.pointer}, {self.size}}}'


@dataclass(frozen=True, kw_only=True)
class MemoryUse:
    """What an append to a command list does with the host and shared memory the recorder
    follows (see recorder/include/usmMemoryCapture.h): the memory it reads and writes, the
    kernels it launches, which may read and write all they reach, or the graph it executes."""

    reads: tuple[MemoryRange, ...] = ()
    writes: tuple[MemoryRange, ...] = ()
    # C expressions of a pointer to the kernels and of their number.
    kernels: tuple[str, str] | None = None
    graph: str | None = None
    # It ends after all commands before it on its command list, which its event tells as well.
    barrier: bool = False
    command_list: str = 'hCommandList'
    # The parameter of the event it signals when it ended, if it has one.
    signal: str | None = 'hSignalEvent'


def _image_memory(pointer: str, image: str, region: str,
                  pitches: tuple[str, str] = ('0', '0')) -> MemoryRange:
    return MemoryRange(pointer, image=(image, region, *pitches))


_ONE_KERNEL = ('&hKernel', '1')
_COPY = {'reads': (MemoryRange('srcptr', 'size'),), 'writes': (MemoryRange('dstptr', 'size'),)}

# The appends through which a device may read or write memory the host writes without a
# command. Before each one, what the host wrote to the memory goes into the stream; on an
# immediate command list at once, on another one when it is executed.
MEMORY_USES: dict[str, MemoryUse] = {
    'zeCommandListAppendMemoryCopy': MemoryUse(**_COPY),
    'zeCommandListAppendMemoryCopyWithParameters': MemoryUse(**_COPY),
    'zeCommandListAppendMemoryCopyRegion': MemoryUse(
        reads=(MemoryRange('srcptr', region='src'),),
        writes=(MemoryRange('dstptr', region='dst'),)),
    'zeCommandListAppendMemoryCopyFromContext': MemoryUse(**_COPY),
    'zeCommandListAppendMemoryFill': MemoryUse(writes=(MemoryRange('ptr', 'size'),)),
    'zeCommandListAppendMemoryFillWithParameters': MemoryUse(
        writes=(MemoryRange('ptr', 'size'),)),
    'zeCommandListAppendImageCopyToMemory': MemoryUse(
        writes=(_image_memory('dstptr', 'hSrcImage', 'pSrcRegion'),)),
    'zeCommandListAppendImageCopyToMemoryExt': MemoryUse(
        writes=(_image_memory('dstptr', 'hSrcImage', 'pSrcRegion',
                              ('destRowPitch', 'destSlicePitch')),)),
    'zeCommandListAppendImageCopyFromMemory': MemoryUse(
        reads=(_image_memory('srcptr', 'hDstImage', 'pDstRegion'),)),
    'zeCommandListAppendImageCopyFromMemoryExt': MemoryUse(
        reads=(_image_memory('srcptr', 'hDstImage', 'pDstRegion',
                             ('srcRowPitch', 'srcSlicePitch')),)),
    'zeCommandListAppendWriteGlobalTimestamp': MemoryUse(
        writes=(MemoryRange('dstptr', 'sizeof(uint64_t)'),)),
    # The memory of both must be accessible by the device.
    'zeCommandListAppendQueryKernelTimestamps': MemoryUse(reads=(MemoryRange('pOffsets'),),
                                                          writes=(MemoryRange('dstptr'),)),
    'zeRTASBuilderCommandListAppendCopyExt': MemoryUse(**_COPY),
    # A shared allocation the driver moves to a device is hashed again when it comes back,
    # which would take what the host wrote before for what the device wrote.
    'zeCommandListAppendMemoryPrefetch': MemoryUse(reads=(MemoryRange('ptr'),), signal=None),
    'zeCommandListAppendMemAdvise': MemoryUse(reads=(MemoryRange('ptr'),), signal=None),
    'zeCommandListAppendLaunchKernel': MemoryUse(kernels=_ONE_KERNEL),
    'zeCommandListAppendLaunchKernelWithParameters': MemoryUse(kernels=_ONE_KERNEL),
    'zeCommandListAppendLaunchCooperativeKernel': MemoryUse(kernels=_ONE_KERNEL),
    'zeCommandListAppendLaunchKernelIndirect': MemoryUse(
        reads=(MemoryRange('pLaunchArgumentsBuffer'),), kernels=_ONE_KERNEL),
    'zeCommandListAppendLaunchMultipleKernelsIndirect': MemoryUse(
        reads=(MemoryRange('pCountBuffer'), MemoryRange('pLaunchArgumentsBuffer')),
        kernels=('phKernels', 'numKernels')),
    'zeCommandListAppendGraphExt': MemoryUse(graph='hGraph'),
    # On a list that runs its commands in order, an event ends after all commands before it.
    'zeCommandListAppendSignalEvent': MemoryUse(signal='hEvent'),
    'zeCommandListAppendSignalEventWithParameters': MemoryUse(signal='hEvent'),
    'zeCommandListAppendBarrier': MemoryUse(barrier=True),
    'zeCommandListAppendMemoryRangesBarrier': MemoryUse(barrier=True),
}

_FREED: Hooks = (('const UsmAllocation usmAllocation = UsmAllocationAt(ptr);',),
                  ('UsmFreed(ptr, usmAllocation);',))
_MUTATED: Hooks = (('CheckUsmCommandListMutation();',), ())
_SIGNAL_UPDATED: Hooks = (('CheckUsmSignalEventUpdate();',), ())
_IMAGE_VIEW_CREATED: Hooks = ((), (
    'UsmImageCreated(*phImageView, desc, command.m_phImageView.Key[0]);',))
_GRAPH_CAPTURE_STARTED: Hooks = ((), ('UsmGraphCaptureStarted();',))
_APPENDED_LISTS: Hooks = (
    ('const UsmUse usmUse = UsmUseOfLists(numCommandLists, phCommandLists);',
     'const UsmCaptured usmCaptured = CaptureUsmBeforeAppend(submissionMode, usmUse, hSignalEvent);'),
    ('UsmAppended(hCommandListImmediate, usmUse, usmCaptured, hSignalEvent);',))
_SIGNAL_RESET: dict[str, Hooks] = {
    name: ((f'UsmSignalReset({param});',), ())
    for name, param in (('zeEventHostReset', 'hEvent'), ('zeEventHostSignal', 'hEvent'),
                        ('zeEventDestroy', 'hEvent'), ('zeFenceReset', 'hFence'),
                        ('zeFenceDestroy', 'hFence'))}


def _returned_pointer(output: str, statement: str) -> Hooks:
    return (), (f'if ({output} != nullptr) {{', f'  {statement}', '}')


_PLACED: Hooks = _returned_pointer('pptr', 'UsmPlaced(*pptr, size);')

# Statements of the wrappers through which the recorder follows that memory: where it is
# allocated and freed, the global variables of modules, what kernels reach, the images that
# copies between an image and memory use, the command lists and queues the appends go to, and
# the points at which the application learns that commands ended, with the events and the
# fences that tell it (see UsmSignalReset). The first ones run before the wrapper takes the
# key of its command, the second ones after the call succeeded.
MEMORY_HOOKS: dict[str, Hooks] = {
    'zeMemAllocHost': _returned_pointer(
        'pptr', 'UsmAllocated(*pptr, size, false, hContext, nullptr, '
               'ChainImportsMemory(host_desc));'),
    'zeMemAllocShared': _returned_pointer(
        'pptr', 'UsmAllocated(*pptr, size, true, hContext, hDevice, '
               'ChainImportsMemory(device_desc) || ChainImportsMemory(host_desc));'),
    'zeMemAllocDevice': _PLACED,
    'zeMemFree': _FREED,
    'zeMemFreeExt': _FREED,
    'zeVirtualMemReserve': _PLACED,
    'zeVirtualMemFree': _FREED,
    'zePhysicalMemCreate': (('CheckUsmPhysicalMemory(desc);',), ()),
    'zeMemOpenIpcHandle': _returned_pointer('pptr', 'UsmIpcOpened(hContext, *pptr);'),
    'zeMemCloseIpcHandle': _FREED,
    'zeKernelSetArgumentValue': ((), (
        'UsmKernelArgSet(command.m_hKernel.Key, argIndex, argSize, pArgValue);',)),
    'zeKernelSetIndirectAccess': ((), ('UsmKernelIndirectAccess(command.m_hKernel.Key, flags);',)),
    'zeKernelDestroy': ((), ('UsmKernelDestroyed(command.m_hKernel.Key);',)),
    'zeContextMakeMemoryResident': ((), ('UsmMadeResident(ptr, size);',)),
    'zeContextEvictMemory': ((), ('UsmEvicted(ptr, size);',)),
    'zeModuleGetGlobalPointer': ((), (
        'UsmGlobalPlaced(hModule, command.m_hModule.Key, pGlobalName);',)),
    'zeModuleGetFunctionPointer': _returned_pointer(
        'pfnFunction', 'UsmFunctionPlaced(command.m_hModule.Key, *pfnFunction);'),
    'zeModuleDestroy': ((), ('UsmModuleDestroyed(command.m_hModule.Key);',)),
    'zeImageCreate': ((), ('UsmImageCreated(*phImage, desc, command.m_phImage.Key[0]);',)),
    'zeImageViewCreateExt': _IMAGE_VIEW_CREATED,
    'zeImageViewCreateExp': _IMAGE_VIEW_CREATED,
    'zeImageDestroy': ((), ('UsmImageDestroyed(hImage, command.m_hImage.Key);',)),
    'zeCommandListCreate': (('CheckUsmDevice(hDevice);',), (
        'UsmCommandListCreated(*phCommandList, hContext, hDevice, std::nullopt, '
        'desc != nullptr && (desc->flags & ZE_COMMAND_LIST_FLAG_IN_ORDER) != 0);',)),
    'zeCommandListCreateImmediate': (('CheckUsmDevice(hDevice);',), (
        'UsmCommandListCreated(*phCommandList, hContext, hDevice, altdesc->mode);',)),
    'zeCommandListCreateCloneExp': ((), ('UsmCommandListCloned(hCommandList, '
                                         '*phClonedCommandList);',)),
    'zeCommandListReset': ((), ('UsmCommandListReset(hCommandList);',)),
    'zeCommandListDestroy': (
        ('const uint64_t usmListId = UsmCommandListId(hCommandList);',),
        ('UsmCommandListDestroyed(hCommandList, usmListId);',)),
    'zeCommandListUpdateMutableCommandSignalEventExp': _SIGNAL_UPDATED,
    'zeCommandListUpdateMutableCommandSignalEventExt': _SIGNAL_UPDATED,
    'zeCommandListUpdateMutableCommandsExp': _MUTATED,
    'zeCommandListUpdateMutableCommandKernelsExp': _MUTATED,
    'zeCommandListUpdateMutableCommandsExt': _MUTATED,
    'zeCommandListUpdateMutableCommandKernelsExt': _MUTATED,
    'zeCommandListBeginGraphCaptureExt': _GRAPH_CAPTURE_STARTED,
    'zeCommandListBeginCaptureIntoGraphExt': _GRAPH_CAPTURE_STARTED,
    'zeCommandListEndGraphCaptureExt': ((), (
        'UsmGraphCaptureEnded(*phGraph, command.m_phGraph.Key[0]);',)),
    'zeGraphInstantiateExt': ((), (
        'UsmGraphInstantiated(command.m_hGraph.Key, command.m_phExecutableGraph.Key[0]);',)),
    'zeGraphDestroyExt': ((), ('UsmGraphDestroyed(command.m_hGraph.Key);',)),
    'zeExecutableGraphDestroyExt': ((), ('UsmGraphDestroyed(command.m_hGraph.Key);',)),
    'zeCommandQueueCreate': (('CheckUsmDevice(hDevice);',), (
        'UsmQueueCreated(*phCommandQueue, hContext, hDevice, desc->ordinal, desc->mode);',)),
    'zeCommandQueueDestroy': (
        ('const uint64_t usmQueueId = UsmBeforeQueueDestroy(hCommandQueue);',),
        ('UsmQueueDestroyed(hCommandQueue, usmQueueId);',)),
    'zeContextDestroy': (
        ('const uint64_t usmLastId = UsmBeforeContextDestroy(hContext);',),
        ('UsmContextDestroyed(hContext, usmLastId);',)),
    'zeCommandQueueExecuteCommandLists': (
        ('const UsmCaptured usmCaptured = CaptureUsmBeforeExecute(numCommandLists, '
         'phCommandLists, hFence);',),
        ('UsmExecuted(hCommandQueue, usmCaptured);',)),
    'zeCommandListImmediateAppendCommandListsExp': _APPENDED_LISTS,
    'zeCommandListImmediateAppendCommandListsWithParameters': _APPENDED_LISTS,
    **_SIGNAL_RESET,
}

_MEMORY_EXPORTS_RELEASED: Hooks = ((), ('MemoryExportsReleased(usmAllocation.RangeId());',))

# Statements of the wrappers of the commands that export Windows handles of memory and images
# for other APIs, and that free that memory or destroy those images, after the call succeeded
# (see externalHandleCapture.h).
EXPORT_HOOKS: dict[str, Hooks] = {
    'zeMemGetAllocProperties': ((), (
        'RecordMemoryExports(pMemAllocProperties, hContext, ptr, command.m_Key);',)),
    'zeImageGetAllocPropertiesExt': ((), (
        'RecordImageExports(pImageAllocProperties, command.m_hImage.Key, command.m_Key);',)),
    'zeMemFree': _MEMORY_EXPORTS_RELEASED,
    'zeMemFreeExt': _MEMORY_EXPORTS_RELEASED,
    'zeImageDestroy': ((), ('ImageExportsReleased(command.m_hImage.Key);',)),
}


def _addresses(ranges: tuple[MemoryRange, ...]) -> str:
    return '{' + ', '.join(memory_range.expression for memory_range in ranges) + '}'


def _usm_use(use: MemoryUse) -> str:
    """The C expression of the UsmUse of `use`."""
    if use.barrier:
        return 'UsmUseOfBarrier()'
    if use.graph:
        return f'UsmUseOfGraph({use.graph})'
    kernels = '{}'
    if use.kernels is not None:
        kernels = f'std::span<const ze_kernel_handle_t>({use.kernels[0]}, {use.kernels[1]})'
    return f'UsmUseOf({_addresses(use.reads)}, {_addresses(use.writes)}, {kernels})'


def memory_hooks(waiting_commands: frozenset[str] = frozenset(),
                 uses: dict[str, MemoryUse] | None = None,
                 hooks: dict[str, Hooks] | None = None) -> dict[str, Hooks]:
    """The statements of each wrapper that follow host and shared memory and the Windows
    handles exported from it, before the key of the command and after the call succeeded, from
    `uses` (MEMORY_USES) and `hooks` (MEMORY_HOOKS and EXPORT_HOOKS). `waiting_commands` are
    the points at which the application learns that commands ended, by the events and the
    fences of WAITED_SIGNALS."""
    uses = MEMORY_USES if uses is None else uses
    hooks = merged_hooks(MEMORY_HOOKS, EXPORT_HOOKS) if hooks is None else hooks
    result = dict(hooks)
    for name, use in uses.items():
        if name in result:
            raise ValueError(f'{name}: both a memory use and memory hooks')
        signal = use.signal or 'nullptr'
        result[name] = (
            (f'const UsmUse usmUse = {_usm_use(use)};',
             f'const UsmCaptured usmCaptured = CaptureUsmBeforeAppend(submissionMode, '
             f'usmUse, {signal});'),
            (f'UsmAppended({use.command_list}, usmUse, usmCaptured, {signal});',))
    for name in waiting_commands:
        before, after = result.get(name, ((), ()))
        target = 'usmWait' if name in WAITED_SCOPES else WAITED_SIGNALS.get(name, '')
        result[name] = (before, after + (f'UsmWaited({target});',))
    return result


@dataclass(frozen=True, kw_only=True)
class WrapperCapture:
    """What the wrapper of a command enabled for capture does to record it. The layers get
    the command whether or not a stream is recorded; host and shared memory and imported
    Windows handles are followed only when one is."""

    # Type and name of each guard that must outlive the wrapper body on a structured exception.
    recovery_state: tuple[tuple[str, str], ...]
    # Other variables the statements that follow memory set, declared before the command key.
    memory_declarations: tuple[str, ...]
    # Statements that follow memory, before the wrapper takes the key of its command.
    before_key: tuple[str, ...]
    constructor_arguments: str  # 'CurrentThreadId(), hContext, desc'.
    before_call: tuple[str, ...]  # Statements before the layers get the command.
    # Statements after the driver returned, whether or not the call succeeded.
    after_call: tuple[str, ...]
    after_success: tuple[str, ...]  # Statements after the call succeeded.
    # Statements that follow memory and imported Windows handles, after the call succeeded.
    memory_after_success: tuple[str, ...]
    succeeded: str  # C condition: the call succeeded.
    # C condition: the call failed yet wrote some outputs (see OUTPUTS_ON_FAILURE), and the
    # statements that capture them then.
    failed_with_outputs: str | None = None
    after_failure: tuple[str, ...] = ()
    # The command takes its place in the stream when it returns: a command that waits (see
    # WAITING_COMMANDS), or one that returns addresses, which another thread may have freed
    # by a command that came later than this one was called.
    key_after_call: bool
    # The parameter of the queue or the command list on which the command may block (see
    # blocking_targets). When the command submits its work asynchronously, the wrapper holds
    # the submission lock of the recorder from its key until the driver returned.
    blocking_target: str | None = None
    # Snapshot submissions after pre-layers, immediately before the driver wait.
    wait_scope: str | None = None


_DECLARATION = re.compile(r'const (\w+) (\w+) = (.+);')


def _hoist_declarations(statements: tuple[str, ...]) -> tuple[
        tuple[tuple[str, str], ...], tuple[str, ...], tuple[str, ...]]:
    """The declarations of the variables `statements` define ('const T name = value;') and
    the statements with the definitions turned into assignments, which can then run under a
    condition while the variables stay in scope."""
    guards, declarations, assignments = [], [], []
    for statement in statements:
        declaration = _DECLARATION.fullmatch(statement)
        if declaration is None:
            assignments.append(statement)
            continue
        if declaration[1] in ('UsmAllocation', 'UsmCaptured'):
            guards.append((declaration[1], declaration[2]))
        else:
            declarations.append(f'{declaration[1]} {declaration[2]}{{}};')
        assignments.append(f'{declaration[2]} = {declaration[3]};')
    return tuple(guards), tuple(declarations), tuple(assignments)


def _check_commands(names: frozenset[str], commands: list[Command], what: str,
                    must_be_enabled: bool) -> None:
    by_name = {command.name: command for command in commands}
    missing = sorted(names - by_name.keys())
    if missing:
        raise ValueError(f'{what} are not in the specification: {", ".join(missing)}')
    if not must_be_enabled:
        return
    not_enabled = sorted(name for name in names if not by_name[name].enabled)
    if not_enabled:
        raise ValueError(f'{what} are not enabled for capture: {", ".join(not_enabled)}')


def generated_wrapper_commands(commands: list[Command]) -> list[Command]:
    """Return those of `commands` that get a generated wrapper."""
    _check_commands(CUSTOM_WRAPPER_COMMANDS, commands, 'Commands with hand-written wrappers',
                    must_be_enabled=False)
    return [c for c in commands if c.name not in CUSTOM_WRAPPER_COMMANDS]


# The commands that write some of their outputs also when they fail with a result, with the
# result and the parameters of those outputs: the log of a module that failed to build.
OUTPUTS_ON_FAILURE: dict[str, tuple[str, frozenset[str]]] = {
    'zeModuleCreate': ('ZE_RESULT_ERROR_MODULE_BUILD_FAILURE', frozenset({'phBuildLog'})),
}


def failure_with_outputs(command: Command,
                         members: list[CommandMember]) -> tuple[str | None, list[CommandMember]]:
    """The C condition under which the call of `command` failed yet wrote some outputs (see
    OUTPUTS_ON_FAILURE), and the `members` of those outputs, which are objects it creates."""
    if command.name not in OUTPUTS_ON_FAILURE:
        return None, []
    result, names = OUTPUTS_ON_FAILURE[command.name]
    outputs = [member for member in members if member.argument.name in names]
    if {member.argument.name for member in outputs} != names or any(
            member.written is None or member.argument.role != HandleRole.CREATE
            for member in outputs):
        raise ValueError(f'{command.name}: outputs on failure that are not objects it creates: '
                         f'{", ".join(sorted(names))}')
    return f'command.m_Return.Value == {result}', outputs


def success_condition(command: Command) -> str:
    """The C condition under which the call of `command` succeeded."""
    if command.returns_result:
        return 'command.m_Return.Value == ZE_RESULT_SUCCESS'
    if command.fail_value is None:
        raise ValueError(f'{command.name}: returns "{command.return_type}" and the '
                         f'specification states no value for failure')
    return f'command.m_Return.Value != {command.fail_value}'


def returns_addresses(command: Command, capture: CommandCapture) -> bool:
    """Whether the enabled `command` writes addresses to the application: the memory it
    allocates or finds."""
    return any(argument.kind == ArgumentKind.MEMORY and argument.name != RETURN and
               argument.direction != Direction.IN and
               command.param(argument.name).pointer_depth == 2
               for argument in capture.arguments)


def wrapper_capture(registry: Registry, command: Command, capture: CommandCapture,
                    holding: set[str], waits: bool = False,
                    memory: Hooks = ((), ()),
                    blocking_target: str | None = None,
                    importing: set[str] = frozenset()) -> WrapperCapture:
    """What the wrapper of the enabled `command` does to record it. `holding` are the
    structures that may hold objects (see structures_holding_handles), `waits` tells that
    the command is one of WAITING_COMMANDS, `memory` are its statements that follow host
    and shared memory (see memory_hooks), `blocking_target` is the parameter of the
    queue or the command list on which it may block (see blocking_targets), and `importing`
    are the structures that may hold Windows handles another API exported (see
    structures_importing_handles)."""
    if waits and blocking_target is not None:
        raise ValueError(f'{command.name}: both a waiting command and one that may block')
    if blocking_target is not None and returns_addresses(command, capture):
        raise ValueError(f'{command.name}: submits work and returns addresses, so it would '
                         f'take its key after the driver got the work')
    members = command_members(registry, command, capture)
    before, after, after_success, imports = [], [], [], []
    written = [member for member in members if member.written is not None]
    if written:
        names = ', '.join(param.name for param in written_params(command, members))
        after_success.append(f'command.CaptureWritten({names});')
    for member in members:
        argument = member.argument
        target = f'command.{member.name}'
        if argument.kind in (ArgumentKind.HANDLE, ArgumentKind.HANDLE_ARRAY):
            if argument.role == HandleRole.USE:
                before.append(f'UpdateHandle(manager, {target});')
            elif argument.role == HandleRole.CREATE:
                after_success.append(f'UpdateCreatedHandle(manager, {target});')
            elif argument.name == RETURN:
                # Set whether or not the call succeeded.
                after.append(f'UpdateHandle(manager, {target});')
            elif argument.role == HandleRole.GET:
                after_success.append(f'UpdateHandle(manager, {target});')
            elif argument.kind == ArgumentKind.HANDLE:
                before.append(f'UpdateReleasedHandle(manager, {target});')
                after_success.append(f'ReleaseHandle({target});')
            else:
                raise ValueError(f'{command.name}.{argument.name}: an array of objects the '
                                 f'command destroys')
        elif holds_handles(argument, holding):
            if member.initializer is not None:
                before.append(f'UpdateHandles(manager, {target});')
            if member.written is not None:
                after_success.append(f'UpdateHandles(manager, {target});')
        if member.initializer is not None and may_import_handles(argument, importing):
            imports.append(f'UpdateExportKeys("{command.name}", {target}, command.m_Key);')
    failed_with_outputs, outputs = failure_with_outputs(command, members)
    after_failure = []
    for member in outputs:
        after_failure += [f'command.{member.name} = {member.type}({member.written});',
                          f'UpdateCreatedHandle(manager, command.{member.name});']
    constructor = ['CurrentThreadId()']
    constructor += [param.name for param in constructor_params(command, members)]
    guards, declarations, before_key = _hoist_declarations(memory[0])
    return WrapperCapture(recovery_state=guards, memory_declarations=declarations,
                          before_key=before_key,
                          constructor_arguments=', '.join(constructor),
                          before_call=tuple(before), after_call=tuple(after),
                          after_success=tuple(after_success),
                          memory_after_success=memory[1] + tuple(imports),
                          succeeded=success_condition(command),
                          failed_with_outputs=failed_with_outputs,
                          after_failure=tuple(after_failure),
                          key_after_call=waits or returns_addresses(command, capture),
                          blocking_target=blocking_target,
                          wait_scope=WAITED_SCOPES.get(command.name) if waits else None)


def generate_recorder_files(registry: Registry, capture: dict[str, CommandCapture],
                            structs: dict[str, StructCapture], output_dir: Path,
                            waiting_commands: frozenset[str] = WAITING_COMMANDS) -> None:
    """Generate the recorder's wrappers for the commands of `registry` and the layer that
    encodes those of them that are enabled for capture; `capture` and `structs` say how
    (see command_support.py). `waiting_commands` are the commands that take their place in
    the stream when they returned."""
    commands = generated_wrapper_commands(registry.commands)
    _check_commands(waiting_commands, registry.commands, 'Waiting commands',
                    must_be_enabled=True)
    memory = memory_hooks(waiting_commands)
    _check_commands(frozenset(memory), registry.commands,
                    'Commands that follow host and shared memory', must_be_enabled=True)
    hand_written = sorted(memory.keys() & CUSTOM_WRAPPER_COMMANDS)
    if hand_written:
        raise ValueError(f'Commands that follow host and shared memory have hand-written '
                         f'wrappers: {", ".join(hand_written)}')
    holding = structures_holding_handles(structs)
    importing = structures_importing_handles(structs)
    blocking = blocking_targets(registry.commands)
    captures = {command.name: wrapper_capture(registry, command, capture[command.name],
                                              holding, command.name in waiting_commands,
                                              memory.get(command.name, ((), ())),
                                              blocking.get(command.name), importing)
                for command in commands if command.enabled}
    recorder_dir = output_dir / 'recorder'
    mako_write('recorderWrappersAuto.cpp.mako', recorder_dir / 'recorderWrappersAuto.cpp',
               commands=commands, captures=captures)
    enabled = enabled_commands(registry.commands)
    mako_write('encoderLayerAuto.h.mako', recorder_dir / 'encoderLayerAuto.h',
               commands=enabled, custom_commands=CUSTOM_COMMANDS)
    mako_write('encoderLayerAuto.cpp.mako', recorder_dir / 'encoderLayerAuto.cpp',
               commands=enabled, custom_commands=CUSTOM_COMMANDS)

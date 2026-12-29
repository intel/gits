# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# What the annotations of the Level Zero specification leave out or get wrong, for the
# parameters and members whose capture command_support.py would otherwise not know or
# get wrong. Everything else is derived from the specification.
#
# An entry either completes an annotation (a range, a [release]) or states the kind of a
# pointer the annotations cannot express (an address of memory, bytes with a length). An
# entry that completes what the specification states by now is an error, so that entries
# do not outlive the gap they fill.

from dataclasses import dataclass

from intermediates import Range, Registry, StrEnum


class OverrideKind(StrEnum):
    """What a pointer points to, where the annotations cannot say it."""

    # An address in memory allocated through the API (zeMemAlloc*, zeVirtualMemReserve)
    # or on the host. The stream holds the address, and the memory is followed apart from
    # the command (see ArgumentKind.MEMORY). `length` is the sibling holding the number of
    # bytes the command reads or writes there, where it has one.
    MEMORY = 'memory'
    # Addresses as MEMORY, as many as the range of the parameter states. `length` is the
    # sibling array holding the number of bytes at each address.
    MEMORY_ARRAY = 'memory_array'
    # Bytes, as many as the sibling `length` or the constant `size` states.
    BYTES = 'bytes'
    # Characters the command writes, at most as many as the sibling `length` or the
    # constant `size` states, and ending with a terminator.
    TEXT = 'text'
    # Text the command reads, up to its terminator, declared as bytes: const void* pElement.
    STRING = 'string'
    # A structure of any type a chain can hold, by its stype, and the chain of its pNext:
    # const void* pObjDesc.
    CHAIN = 'chain'
    # A value the command passes on without reading through it: user data of a callback,
    # an address the driver returns.
    OPAQUE = 'opaque'
    # A hand-written argument class captures it (`argument`).
    CUSTOM = 'custom'


@dataclass(frozen=True, kw_only=True)
class Override:
    kind: OverrideKind | None = None
    argument: str | None = None  # CUSTOM: the argument class.
    # Sibling holding the length (MEMORY, BYTES, TEXT, CUSTOM), or the lengths (MEMORY_ARRAY).
    length: str | None = None
    length_is_pointer: bool = False  # The sibling points to the length.
    # BYTES, TEXT: the constant holding the length, where no sibling does.
    size: str | None = None
    # BYTES, TEXT: the parameter points to the pointer to the bytes, which the application
    # owns: char** pString.
    indirect: bool = False
    range: Range | None = None  # The range the specification omits or misspells.
    release: bool = False  # The command destroys the object, or frees the memory.
    # A value valid only in the recording process, such as a file descriptor, which a replay
    # cannot pass on: the argument is not captured.
    process_local: bool = False


class OverrideError(Exception):
    """An override does not fit the specification."""


def _memory(length: str | None = None, *, release: bool = False) -> Override:
    return Override(kind=OverrideKind.MEMORY, length=length, release=release)


def _bytes(length: str, *, length_is_pointer: bool = False) -> Override:
    return Override(kind=OverrideKind.BYTES, length=length, length_is_pointer=length_is_pointer)


def _memory_array(lengths: str) -> Override:
    return Override(kind=OverrideKind.MEMORY_ARRAY, length=lengths)


def _text(length: str, *, indirect: bool = False) -> Override:
    return Override(kind=OverrideKind.TEXT, length=length, length_is_pointer=True,
                    indirect=indirect)


def _fixed_text(size: str) -> Override:
    return Override(kind=OverrideKind.TEXT, size=size)


def _range(end: str, *, end_is_pointer: bool = False) -> Override:
    return Override(range=Range(begin='0', end=end, end_is_pointer=end_is_pointer))


def _custom(argument: str) -> Override:
    return Override(kind=OverrideKind.CUSTOM, argument=argument)


_OPAQUE = Override(kind=OverrideKind.OPAQUE)
_STRING = Override(kind=OverrideKind.STRING)
_CHAIN = Override(kind=OverrideKind.CHAIN)
_RELEASE = Override(release=True)
_PROCESS_LOCAL = Override(process_local=True)
_KERNEL_ARGUMENT = Override(kind=OverrideKind.CUSTOM, argument='KernelArgumentValue',
                            length='argSize')

# Parameters by (command, parameter).
PARAM_OVERRIDES: dict[tuple[str, str], Override] = {
    # Allocations and the addresses the driver returns for them.
    ('zeMemAllocShared', 'pptr'): _memory(),
    ('zeMemAllocDevice', 'pptr'): _memory(),
    ('zeMemAllocHost', 'pptr'): _memory(),
    ('zeMemFree', 'ptr'): _memory(),
    ('zeMemFreeExt', 'ptr'): _memory(),
    ('zeMemGetAllocProperties', 'ptr'): _memory(),
    ('zeMemGetAddressRange', 'ptr'): _memory(),
    ('zeMemGetAddressRange', 'pBase'): _memory(),
    ('zeMemGetIpcHandle', 'ptr'): _memory(),
    ('zeMemGetIpcHandleWithProperties', 'ptr'): _memory(),
    ('zeMemOpenIpcHandle', 'pptr'): _memory(),
    ('zeMemCloseIpcHandle', 'ptr'): _memory(),
    ('zeMemSetAtomicAccessAttributeExp', 'ptr'): _memory('size'),
    ('zeMemGetAtomicAccessAttributeExp', 'ptr'): _memory('size'),
    ('zeModuleGetGlobalPointer', 'pptr'): _memory(),
    ('zeContextMakeMemoryResident', 'ptr'): _memory('size'),
    ('zeContextEvictMemory', 'ptr'): _memory('size'),
    ('zeDeviceSetCacheAdviceExt', 'ptr'): _memory('regionSize'),
    ('zeVirtualMemReserve', 'pStart'): _memory(),
    ('zeVirtualMemReserve', 'pptr'): _memory(),
    ('zeVirtualMemFree', 'ptr'): _memory('size', release=True),
    ('zeVirtualMemMap', 'ptr'): _memory('size'),
    ('zeVirtualMemUnmap', 'ptr'): _memory('size'),
    ('zeVirtualMemSetAccessAttribute', 'ptr'): _memory('size'),
    ('zeVirtualMemGetAccessAttribute', 'ptr'): _memory('size'),

    # Memory that commands appended to a command list read or write.
    ('zeCommandListAppendMemoryCopy', 'dstptr'): _memory('size'),
    ('zeCommandListAppendMemoryCopy', 'srcptr'): _memory('size'),
    ('zeCommandListAppendMemoryCopyWithParameters', 'dstptr'): _memory('size'),
    ('zeCommandListAppendMemoryCopyWithParameters', 'srcptr'): _memory('size'),
    ('zeCommandListAppendMemoryCopyFromContext', 'dstptr'): _memory('size'),
    ('zeCommandListAppendMemoryCopyFromContext', 'srcptr'): _memory('size'),
    ('zeCommandListAppendMemoryCopyRegion', 'dstptr'): _memory(),
    ('zeCommandListAppendMemoryCopyRegion', 'srcptr'): _memory(),
    ('zeCommandListAppendMemoryFill', 'ptr'): _memory('size'),
    ('zeCommandListAppendMemoryFill', 'pattern'): _bytes('pattern_size'),
    ('zeCommandListAppendMemoryFillWithParameters', 'ptr'): _memory('size'),
    ('zeCommandListAppendMemoryFillWithParameters', 'pattern'): _bytes('pattern_size'),
    ('zeCommandListAppendImageCopyToMemory', 'dstptr'): _memory(),
    ('zeCommandListAppendImageCopyFromMemory', 'srcptr'): _memory(),
    ('zeCommandListAppendImageCopyToMemoryExt', 'dstptr'): _memory(),
    ('zeCommandListAppendImageCopyFromMemoryExt', 'srcptr'): _memory(),
    ('zeCommandListAppendMemoryPrefetch', 'ptr'): _memory('size'),
    ('zeCommandListAppendMemAdvise', 'ptr'): _memory('size'),
    ('zeCommandListAppendQueryKernelTimestamps', 'dstptr'): _memory(),
    ('zeCommandListAppendMemoryRangesBarrier', 'pRanges'): _memory_array('pRangeSizes'),
    ('zeRTASBuilderCommandListAppendCopyExt', 'dstptr'): _memory('size'),
    ('zeRTASBuilderCommandListAppendCopyExt', 'srcptr'): _memory('size'),
    # Declared as numbers and structures, but in device memory, which the command list
    # reads or writes when it runs.
    ('zeCommandListAppendWriteGlobalTimestamp', 'dstptr'): _memory(),
    ('zeCommandListAppendQueryKernelTimestamps', 'pOffsets'): _memory(),
    ('zeCommandListAppendLaunchKernelIndirect', 'pLaunchArgumentsBuffer'): _memory(),
    ('zeCommandListAppendLaunchMultipleKernelsIndirect', 'pCountBuffer'): _memory(),
    ('zeCommandListAppendLaunchMultipleKernelsIndirect', 'pLaunchArgumentsBuffer'): _memory(),

    # Kernel arguments, which may be images or samplers.
    ('zeKernelSetArgumentValue', 'pArgValue'): _KERNEL_ARGUMENT,

    # Bytes and text with a length in a sibling.
    ('zeModuleGetNativeBinary', 'pModuleNativeBinary'): _bytes('pSize', length_is_pointer=True),
    ('zeKernelGetBinaryExp', 'pKernelBinary'): _bytes('pSize', length_is_pointer=True),
    ('zeModuleBuildLogGetString', 'pBuildLog'): _text('pSize'),
    ('zeKernelGetName', 'pName'): _text('pSize'),
    # The command writes the text to the buffer *pString points to.
    ('zeKernelGetSourceAttributes', 'pString'): _text('pSize', indirect=True),
    ('zeDeviceGetRuntimeRequirements', 'pRequirements'): _text('pSize'),
    ('zetModuleGetDebugInfo', 'pDebugInfo'): _bytes('pSize', length_is_pointer=True),
    ('zetDebugReadMemory', 'buffer'): _bytes('size'),
    ('zetDebugWriteMemory', 'buffer'): _bytes('size'),
    ('zetMetricGroupGetExportDataExp', 'pRawData'): _bytes('rawDataSize'),
    ('zesFirmwareFlash', 'pImage'): _bytes('size'),
    ('zesFirmwareGetConsoleLogs', 'pFirmwareLog'): _text('pSize'),
    # The application passes a buffer of ZES_STRING_PROPERTY_SIZE characters.
    ('zesFirmwareGetSecurityVersionExp', 'pVersion'): _fixed_text('ZES_STRING_PROPERTY_SIZE'),
    # Every category of paramName names its elements by text, numbers included.
    ('zeDeviceGetCompilerInfoSupported', 'pElement'): _STRING,

    # Structures of any type, told apart by their stype.
    ('zeDeviceGetRuntimeRequirements', 'pObjDesc'): _CHAIN,

    # A single structure, whose buffers hold *pCount results each, which its members cannot
    # state: their range names a parameter of the command.
    ('zeEventQueryKernelTimestampsExt', 'pResults'): _custom('KernelTimestampsResultsArgument'),

    # Functions the driver returns, which the player looks up itself.
    ('zeDriverGetExtensionFunctionAddress', 'ppFunctionAddress'): _OPAQUE,
    ('zesDriverGetExtensionFunctionAddress', 'ppFunctionAddress'): _OPAQUE,
    ('zeModuleGetFunctionPointer', 'pfnFunction'): _OPAQUE,

    # Ranges the specification omits or misspells.
    ('zetDeviceGetConcurrentMetricGroupsExp', 'pMetricGroupsCountPerConcurrentGroup'):
        _range('pConcurrentGroupCount', end_is_pointer=True),
    ('zetMetricCreateFromProgrammableExp', 'pParameterValues'): _range('parameterCount'),
    ('zetMetricCreateFromProgrammableExp2', 'pParameterValues'): _range('parameterCount'),
    ('zetMetricProgrammableGetParamInfoExp', 'pParameterInfo'):
        _range('pParameterCount', end_is_pointer=True),
    ('zetMetricProgrammableGetParamValueInfoExp', 'pValueInfo'):
        _range('pValueInfoCount', end_is_pointer=True),

    # Destroys without [release].
    ('zeDeviceReleaseExternalSemaphoreExt', 'hSemaphore'): _RELEASE,
    ('zetMetricGroupDestroyExp', 'hMetricGroup'): _RELEASE,
    ('zetMetricDestroyExp', 'hMetric'): _RELEASE,
    ('zetMetricTracerDestroyExp', 'hMetricTracer'): _RELEASE,
    ('zetMetricDecoderDestroyExp', 'phMetricDecoder'): _RELEASE,
}

# Members by (structure, member).
MEMBER_OVERRIDES: dict[tuple[str, str], Override] = {
    ('ze_module_desc_t', 'pInputModule'): _bytes('inputSize'),
    # Each specialization constant has the size of its type in the module, which the API
    # does not pass.
    ('ze_module_desc_t', 'pConstants'): _custom('ModuleConstantsArgument'),
    # Each module of a program has its own size, and each of its specialization constants the
    # size of its type in that module.
    ('ze_module_program_exp_desc_t', 'pInputModules'): _custom('ModuleInputsArgument'),
    ('ze_module_program_exp_desc_t', 'pConstants'): _custom('ModuleProgramConstantsArgument'),
    ('ze_mutable_kernel_argument_exp_desc_t', 'pArgValue'): _KERNEL_ARGUMENT,
    ('ze_mutable_kernel_argument_ext_desc_t', 'pArgValue'): _KERNEL_ARGUMENT,
    # A Windows handle another API exported, which is valid only in the recorded process, and
    # the name of an object to import, which GITS does not replay.
    ('ze_external_semaphore_win32_ext_desc_t', 'handle'): _custom('ExternalHandleArgument'),
    ('ze_external_memory_import_win32_handle_t', 'handle'): _custom('ExternalHandleArgument'),
    ('ze_external_memory_import_win32_handle_t', 'name'): _custom('ExternalNameArgument'),
    # A Windows handle the command exports for another API, valid only in the process exporting it.
    ('ze_external_memory_export_win32_handle_t', 'handle'): _custom('ExportedHandleArgument'),
    ('ze_external_memory_import_fd_t', 'fd'): _PROCESS_LOCAL,
    ('ze_external_semaphore_fd_ext_desc_t', 'fd'): _PROCESS_LOCAL,
    # The imported allocation aliases the original system buffer. Its address alone cannot
    # recreate that mapping or the contents of the buffer in another process.
    ('ze_external_memmap_sysmem_ext_desc_t', 'pSystemMemory'): _PROCESS_LOCAL,
    ('ze_image_pitched_exp_desc_t', 'ptr'): _memory(),
    ('ze_sub_allocation_t', 'base'): _memory('size'),
    # Declared as numbers, but addresses the device updates.
    ('ze_event_counter_based_external_sync_allocation_desc_t', 'deviceAddress'): _memory(),
    # Counter storage in host memory that a kernel signaling the event writes, which the
    # recorder does not follow.
    ('ze_event_counter_based_external_sync_allocation_desc_t', 'hostAddress'): _PROCESS_LOCAL,
    ('ze_event_counter_based_external_aggregate_storage_desc_t', 'deviceAddress'): _memory(),
}


def _check(owner: str, name: str, override: Override, declarations: dict, kind: str,
           constants: set[str]) -> None:
    declaration = declarations.get(name)
    where = f'{owner}.{name}'
    if declaration is None:
        raise OverrideError(f'{where}: the {kind} has no such member or parameter')
    annotations = declaration.annotations
    if override.range is not None and annotations.range is not None \
            and annotations.range.begin == '0' and not annotations.unknown:
        raise OverrideError(f'{where}: the specification states the range by now')
    if override.release and annotations.release:
        raise OverrideError(f'{where}: the specification states [release] by now')
    if override.process_local and override != Override(process_local=True):
        raise OverrideError(f'{where}: an argument that is not captured has no other override')
    for sibling in (override.length, override.range.end if override.range else None):
        if sibling is not None and sibling not in declarations:
            raise OverrideError(f'{where}: no sibling "{sibling}"')
    if override.kind is not None and not declaration.is_pointer:
        raise OverrideError(f'{where}: a {override.kind} override of a value that is not a '
                            f'pointer')
    if (override.kind == OverrideKind.CUSTOM) != (override.argument is not None):
        raise OverrideError(f'{where}: an argument class is given for, and only for, a '
                            f'{OverrideKind.CUSTOM} override')
    if override.kind in (OverrideKind.BYTES, OverrideKind.TEXT) \
            and (override.length is None) == (override.size is None):
        raise OverrideError(f'{where}: a {override.kind} override needs either a length or '
                            f'a size')
    if override.kind == OverrideKind.MEMORY_ARRAY and override.length is None:
        raise OverrideError(f'{where}: a {override.kind} override needs a length')
    if override.size is not None:
        if override.kind not in (OverrideKind.BYTES, OverrideKind.TEXT):
            raise OverrideError(f'{where}: only a {OverrideKind.BYTES} or '
                                f'{OverrideKind.TEXT} override has a size')
        if override.size not in constants:
            raise OverrideError(f'{where}: no constant "{override.size}"')
    if override.indirect and override.kind not in (OverrideKind.BYTES, OverrideKind.TEXT):
        raise OverrideError(f'{where}: only a {OverrideKind.BYTES} or {OverrideKind.TEXT} '
                            f'override is indirect')
    if override.kind == OverrideKind.MEMORY_ARRAY and annotations.range is None \
            and override.range is None:
        raise OverrideError(f'{where}: a {override.kind} override needs a range')


def check_overrides(registry: Registry, param_overrides: dict[tuple[str, str], Override],
                    member_overrides: dict[tuple[str, str], Override]) -> None:
    """Raise OverrideError if an override names something the specification does not
    define, or completes what it states by now."""
    commands = {command.name: command for command in registry.commands}
    constants = {macro.name for macro in registry.macros}
    for (command_name, param), override in param_overrides.items():
        command = commands.get(command_name)
        if command is None:
            raise OverrideError(f'{command_name}: no such command')
        _check(command_name, param, override, {p.name: p for p in command.params},
               'command', constants)
    for (struct_name, member), override in member_overrides.items():
        struct = registry.structs.get(struct_name)
        if struct is None:
            raise OverrideError(f'{struct_name}: no such structure')
        _check(struct_name, member, override, {m.name: m for m in struct.members},
               'structure', constants)

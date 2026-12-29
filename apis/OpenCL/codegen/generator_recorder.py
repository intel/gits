# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Generates the recorder's wrappers: the functions that the interceptor forwards the calls
# of applications to, one per intercepted command, and the layer that writes the commands
# to the stream.

import re
from dataclasses import dataclass
from pathlib import Path

from command_support import ArgumentKind, CommandCapture, success_condition
from generator_helpers import (
    BUILD_OPTION_COMMANDS,
    blocking_param,
    enabled_commands,
    mako_write,
)
from generator_layer_interface import constructor_params, member_name
from handle_metadata import RETURN, HandleRole
from info_query_metadata import InfoValueKind
from intermediates import Command
from pointer_metadata import LengthSourceKind, PointerDirection

# Commands whose wrappers are written by hand in recorder/recorderWrappersCustom.cpp.
CUSTOM_WRAPPER_COMMANDS: frozenset[str] = frozenset({
    # These return driver function pointers to the application; forwarding the result
    # unchanged would let every call made through such a pointer bypass the recorder.
    # They return the wrapper of the function instead. Only a function without a wrapper,
    # which no generated code knows, is returned as the driver gave it.
    'clGetExtensionFunctionAddress',
    'clGetExtensionFunctionAddressForPlatform',
    # Takes the value of an argument and a memory object or sampler passed as one in the
    # same way. Telling them apart takes the objects the recorder knows and a query of the
    # kernel.
    'clSetKernelArg',
    # A map remembers the region it mapped, and the unmap of the region records what the
    # application wrote there before the driver takes the region back.
    'clEnqueueMapBuffer',
    'clEnqueueUnmapMemObject',
    # As the buffer maps, and the pitches of the mapped region come from the driver.
    'clEnqueueMapImage',
    # The size of the memory is that of a region of the image, which takes the size of a pixel
    # of the format of the image that the wrapper asks the driver for.
    'clEnqueueWriteImage',
    # The recorder keeps the shared virtual memory the application allocated and has not
    # freed, which tells an address in it from one in the memory of the host. The application
    # writes to fine-grained memory without a map, which no command shows, so the recorder
    # keeps it as shared memory of USM, or stops at an allocation with atomics with an error.
    'clSVMAlloc',
    'clSVMFree',
    'clEnqueueSVMFree',
    # As the maps of memory objects.
    'clEnqueueSVMMap',
    'clEnqueueSVMUnmap',
    # Of an address in the memory of the host, the recorder copies what the command reads.
    'clEnqueueSVMMemcpy',
    # As the copy: a buffer may use shared virtual memory, or memory of the host whose bytes
    # the recorder copies.
    'clCreateBuffer',
    'clCreateBufferWithProperties',
    'clCreateBufferWithPropertiesINTEL',
    # The recorder keeps unified shared memory as it keeps shared virtual memory, and compares
    # host and shared memory with what it last knew of it (see usmMemoryService.h). The blocking
    # free takes its place in the stream where it returned: it waits for the commands that use
    # the memory, which may wait for a command of another thread.
    'clDeviceMemAllocINTEL',
    'clHostMemAllocINTEL',
    'clSharedMemAllocINTEL',
    'clMemFreeINTEL',
    'clMemBlockingFreeINTEL',
    # As clEnqueueSVMMemcpy.
    'clEnqueueMemcpyINTEL',
    # The driver calls a callback of the recorder, which copies the unified shared memory a
    # device wrote before it calls the application's callback (FollowsUsmEventCallbacks).
    'clSetEventCallback',
})

# Those of them whose wrappers record the command with its arguments. The command class
# they use exists only while the command is enabled for capture.
CUSTOM_WRAPPERS_OF_ENABLED_COMMANDS: frozenset[str] = frozenset({
    'clGetExtensionFunctionAddress', 'clGetExtensionFunctionAddressForPlatform',
    'clSetKernelArg', 'clEnqueueMapBuffer', 'clEnqueueUnmapMemObject', 'clEnqueueMapImage',
    'clEnqueueWriteImage', 'clSVMAlloc', 'clSVMFree', 'clEnqueueSVMFree', 'clEnqueueSVMMap',
    'clEnqueueSVMUnmap', 'clEnqueueSVMMemcpy', 'clCreateBuffer', 'clCreateBufferWithProperties',
    'clCreateBufferWithPropertiesINTEL', 'clDeviceMemAllocINTEL', 'clHostMemAllocINTEL',
    'clSharedMemAllocINTEL', 'clMemFreeINTEL', 'clMemBlockingFreeINTEL', 'clEnqueueMemcpyINTEL',
    'clSetEventCallback'})

# Commands that wait in the calling thread until the commands their queue got before the call
# completed. Such a command takes its place at the call, where it divides the commands of its
# queue, and the wrapper records a BlockingCallReturnedCommand where the call returned, as for
# a blocking call of an enqueue (see WAITING_COMMANDS). The player enqueues a marker at the
# call and waits for it at the BlockingCallReturnedCommand (see commandRunnersCustom.cpp).
QUEUE_WAITS: frozenset[str] = frozenset({'clFinish'})

# Commands that wait in the calling thread for commands to complete, which may take a
# command another thread makes meanwhile, such as the one that sets the status of a user
# event. The stream holds such a command where it returned, after what other threads did
# while it waited: the player executes the stream in order and would otherwise wait for a
# command it has not reached. The player also waits at a query of the status of an event
# until the event has the status the query found, and at one of the end of its command until
# the command completed (WAITING_QUERIES in generator_player.py).
#
# A blocking call of an enqueue (see blocking_param) waits as well, but its command takes its
# place at the call, in the order in which its queue got the commands. After the layers got
# it, the wrapper records a BlockingCallReturnedCommand where the call returned, at which the
# player waits for the command it enqueued without blocking (see commandsCustom.h). The
# wrappers written by hand do the same, and so do those of QUEUE_WAITS.
WAITING_COMMANDS: frozenset[str] = frozenset({'clWaitForEvents', 'clGetEventInfo',
                                              'clGetEventProfilingInfo'})

# Commands that build a program again, which may change the binaries a query of it returns
# (PROGRAM_BINARY_QUERIES), with the statement before the call, while which queries are not
# kept, and the one after it, which forgets the binaries queries returned before unless the
# driver rejected the call before it built anything.
PROGRAM_BUILDS: dict[str, tuple[str, str]] = {
    'clBuildProgram': ('ProgramBinariesBuilding(command.m_program);',
                       'ProgramBinariesBuilt(command.m_program, command.m_Return.Value);'),
    'clCompileProgram': ('ProgramBinariesBuilding(command.m_program);',
                         'ProgramBinariesBuilt(command.m_program, command.m_Return.Value);'),
}

# Queries that give the application the binaries of a program, with the statement that keeps
# what the recorder needs to tell them when the application creates a program from them
# (ProgramBinariesArgument), and the statement before the call that tells whether a build changed
# them in between. The second runs after a query that succeeded.
PROGRAM_BINARY_QUERIES: dict[str, tuple[str, str]] = {
    'clGetProgramInfo': (
        'const uint64_t binariesGeneration = '
        'ProgramBinariesGeneration(command.m_program, param_name);',
        'ProgramBinariesQueried(command.m_program, binariesGeneration, param_name, '
        'param_value_size, param_value);'),
}

# Commands through which a device may read or write host or shared memory of unified shared
# memory, which the host writes without a command, or that may move it to a device, with the
# statement that records what the host wrote to the memory the command reaches before the command
# (see usmMemoryCapture.h). A driver may protect memory it moved, which the recorder then does not
# read. It runs before the key of the command is reserved, so that the memory comes before the
# command in the stream, and keeps the memory the command reaches reserved until the wrapper
# returns. The wrappers of copies and of buffers, written by hand, do the same.
USM_CAPTURE_POINTS: dict[str, str] = {
    'clEnqueueNDRangeKernel':
        'const UsmReservation usmReservation = CaptureUsmOfKernel(kernel, command_queue);',
    'clEnqueueTask':
        'const UsmReservation usmReservation = CaptureUsmOfKernel(kernel, command_queue);',
    'clEnqueueReadBuffer': 'const UsmReservation usmReservation = CaptureUsmAt(ptr);',
    'clEnqueueReadBufferRect': 'const UsmReservation usmReservation = CaptureUsmAt(ptr);',
    'clEnqueueWriteBuffer': 'const UsmReservation usmReservation = CaptureUsmAt(ptr);',
    'clEnqueueWriteBufferRect': 'const UsmReservation usmReservation = CaptureUsmAt(ptr);',
    'clEnqueueFillBuffer': 'const UsmReservation usmReservation = CaptureUsmAt(pattern);',
    'clEnqueueReadImage': 'const UsmReservation usmReservation = CaptureUsmAt(ptr);',
    'clEnqueueSVMMemFill': 'const UsmReservation usmReservation = CaptureUsmAt(svm_ptr);',
    'clEnqueueMemFillINTEL': 'const UsmReservation usmReservation = CaptureUsmAt(dst_ptr);',
    'clEnqueueMemsetINTEL': 'const UsmReservation usmReservation = CaptureUsmAt(dst_ptr);',
    'clEnqueueMigrateMemINTEL': 'const UsmReservation usmReservation = CaptureUsmAt(ptr);',
    'clEnqueueMemAdviseINTEL': 'const UsmReservation usmReservation = CaptureUsmAt(ptr);',
    'clCreateImage': 'CaptureUsmOfMemObject("clCreateImage", flags, host_ptr);',
    'clCreateImageWithProperties':
        'CaptureUsmOfMemObject("clCreateImageWithProperties", flags, host_ptr);',
    'clCreateImageWithPropertiesINTEL':
        'CaptureUsmOfMemObject("clCreateImageWithPropertiesINTEL", '
        'IntelMemFlags(flags, properties), hostPtr);',
    'clCreateImage2D': 'CaptureUsmOfMemObject("clCreateImage2D", flags, host_ptr);',
    'clCreateImage3D': 'CaptureUsmOfMemObject("clCreateImage3D", flags, host_ptr);',
}

# Commands through which a device may use the memory of the host that a memory object created
# with CL_MEM_USE_HOST_PTR uses, with the statement that records what the host wrote to the memory
# without a command, or checks that it wrote nothing, before the key of the command is reserved
# (see hostPtrMemoryCapture.h). The wrappers of maps, unmaps and image writes, written by hand, do
# the same.
HOST_PTR_CAPTURE_POINTS: dict[str, str] = {
    'clEnqueueNDRangeKernel':
        'CheckHostPtrOfKernel("clEnqueueNDRangeKernel", command_queue, kernel);',
    'clEnqueueTask': 'CheckHostPtrOfKernel("clEnqueueTask", command_queue, kernel);',
    'clEnqueueReadBuffer': 'CaptureHostPtrOf("clEnqueueReadBuffer", command_queue, buffer);',
    'clEnqueueReadBufferRect':
        'CaptureHostPtrOf("clEnqueueReadBufferRect", command_queue, buffer);',
    'clEnqueueWriteBuffer': 'CaptureHostPtrOf("clEnqueueWriteBuffer", command_queue, buffer);',
    'clEnqueueWriteBufferRect':
        'CaptureHostPtrOf("clEnqueueWriteBufferRect", command_queue, buffer);',
    'clEnqueueFillBuffer': 'CaptureHostPtrOf("clEnqueueFillBuffer", command_queue, buffer);',
    'clEnqueueCopyBuffer':
        'CaptureHostPtrOf("clEnqueueCopyBuffer", command_queue, src_buffer); '
        'CaptureHostPtrOf("clEnqueueCopyBuffer", command_queue, dst_buffer);',
    'clEnqueueCopyBufferRect':
        'CaptureHostPtrOf("clEnqueueCopyBufferRect", command_queue, src_buffer); '
        'CaptureHostPtrOf("clEnqueueCopyBufferRect", command_queue, dst_buffer);',
    'clEnqueueReadImage': 'CaptureHostPtrOf("clEnqueueReadImage", command_queue, image);',
    'clEnqueueCopyImage':
        'CaptureHostPtrOf("clEnqueueCopyImage", command_queue, src_image); '
        'CaptureHostPtrOf("clEnqueueCopyImage", command_queue, dst_image);',
    'clEnqueueFillImage': 'CaptureHostPtrOf("clEnqueueFillImage", command_queue, image);',
    'clEnqueueCopyImageToBuffer':
        'CaptureHostPtrOf("clEnqueueCopyImageToBuffer", command_queue, src_image); '
        'CaptureHostPtrOf("clEnqueueCopyImageToBuffer", command_queue, dst_buffer);',
    'clEnqueueCopyBufferToImage':
        'CaptureHostPtrOf("clEnqueueCopyBufferToImage", command_queue, src_buffer); '
        'CaptureHostPtrOf("clEnqueueCopyBufferToImage", command_queue, dst_image);',
    'clEnqueueMigrateMemObjects':
        'CaptureHostPtrOfEach("clEnqueueMigrateMemObjects", command_queue, num_mem_objects, '
        'mem_objects);',
}

# Commands that give a kernel or a queue an address that a device with fine-grained system
# shared virtual memory may take for one in memory of the host, which a stream cannot hold, with
# the statement that refuses that before the call (see hostMemoryCheck.h). The wrappers of the
# maps of shared virtual memory, written by hand, do the same.
SYSTEM_SVM_CHECKS: dict[str, str] = {
    'clSetKernelArgSVMPointer':
        'CheckSystemSvmPointer("clSetKernelArgSVMPointer", kernel, arg_value);',
    'clSetKernelExecInfo':
        'CheckKernelExecInfo(kernel, param_name, param_value_size, param_value);',
    'clEnqueueSVMMemFill':
        'CheckSystemSvmPointer("clEnqueueSVMMemFill", command_queue, svm_ptr);',
    'clSetKernelArgMemPointerINTEL':
        'CheckSystemSvmPointer("clSetKernelArgMemPointerINTEL", kernel, arg_value);',
    'clEnqueueMemsetINTEL':
        'CheckSystemSvmPointer("clEnqueueMemsetINTEL", command_queue, dst_ptr);',
    'clEnqueueMemFillINTEL':
        'CheckSystemSvmPointer("clEnqueueMemFillINTEL", command_queue, dst_ptr);',
}

# Commands that export a Windows handle another API may import, with the statement that keeps
# the handle with the key of the command after it succeeded (see externalHandleService.h).
HANDLE_EXPORTS: dict[str, str] = {
    'clGetSemaphoreHandleForTypeKHR':
        'RecordExportedHandle(command.m_sema_object, command.m_handle_type.Value, '
        'command.m_handle_ptr, command.m_Key);',
}

# Commands that give the driver a callback of the application, with how often the driver calls
# it and what tells, once the call returned `{result}`, for how long (see applicationCallback.h):
# Taken for one it calls once, if the condition holds, the others for one it calls until an
# object is destroyed. While a stream is recorded or a plugin waits for commands, the driver gets
# a callback of the recorder, which calls the application's in a callback scope. The wrappers
# written by hand do the same, that of clSetEventCallback with a callback of its own.
APPLICATION_CALLBACKS: dict[str, tuple[str, str]] = {
    'clCreateContext': ('Repeatedly', 'KeptWithContext({result})'),
    'clCreateContextFromType': ('Repeatedly', 'KeptWithContext({result})'),
    'clSetContextDestructorCallback': ('Once', 'Taken({result} == CL_SUCCESS)'),
    'clSetMemObjectDestructorCallback': ('Once', 'Taken({result} == CL_SUCCESS)'),
    'clSetMemObjectDestructorAPPLE': ('Once', 'Taken({result} == CL_SUCCESS)'),
    'clSetProgramReleaseCallback': ('Once', 'Taken({result} == CL_SUCCESS)'),
    # Given a callback, a build may still wait until it ended, report its failure and call the
    # callback.
    'clBuildProgram':
        ('Once', 'Taken({result} == CL_SUCCESS || {result} == CL_BUILD_PROGRAM_FAILURE)'),
    'clCompileProgram':
        ('Once', 'Taken({result} == CL_SUCCESS || {result} == CL_COMPILE_PROGRAM_FAILURE)'),
    # A link that began returns its program, with which the driver calls the callback.
    'clLinkProgram': ('Once', 'Taken({result} != nullptr)'),
    'clEnqueueSVMFreeARM': ('Once', 'Taken({result} == CL_SUCCESS)'),
    'clCreateTracingHandleINTEL':
        ('Repeatedly', 'KeptWithTracingHandle({result} == CL_SUCCESS ? *handle : nullptr)'),
}

# Commands after which the driver calls a callback of APPLICATION_CALLBACKS no more, with the
# statement that takes what the recorder kept for it before the call, and the one that keeps it
# again once the call returned `{result}`. Once the driver destroyed the object, it may give its
# address to one another thread creates before the call returned.
APPLICATION_CALLBACK_ENDS: dict[str, tuple[str, str]] = {
    'clDestroyTracingHandleINTEL':
        ('std::unique_ptr<ApplicationCallbackData> tracingCallbackData = '
         'TakeTracingCallbackData(handle);',
         'if ({result} != CL_SUCCESS) { KeepUntilTracingHandleDestroyed('
         'std::move(tracingCallbackData), handle); }'),
}

# Commands whose callback the driver gets as the application passed it, with the reason.
UNWRAPPED_CALLBACKS: dict[str, str] = {
    'clEnqueueNativeKernel': 'The function is a native kernel, which the command enqueues, and '
                             'gets a copy of the arguments instead of user data that could hold '
                             'it.',
}


# Before the recorder captures memory of the host that a command reads through an untyped
# pointer (an array, or an SvmOrHostPointerArgument that reads bytes), the wrapper checks that
# the memory is not that of a device (CheckHostMemory, which asks the driver in the context of
# one of HOST_MEMORY_CONTEXT_TYPES), and passes the command to the driver without capturing it
# if it is.
HOST_MEMORY_CONTEXT_TYPES: tuple[str, ...] = ('cl_command_queue', 'cl_context', 'cl_kernel',
                                              'cl_program')


def host_memory_checks(command: Command, capture: CommandCapture) -> list[str]:
    """Calls that check, before the recorder copies them, the memory of the host the enabled
    `command` reads through untyped pointers; each is true if the recorder can copy it.

    Raises ValueError for a command that reads such memory and takes no object of
    HOST_MEMORY_CONTEXT_TYPES to ask the driver in the context of.
    """
    params = {param.name: param for param in command.params}
    checked = []  # The parameters, each with the condition under which the copy reads it.
    for argument in capture.arguments:
        param, metadata = params.get(argument.name), argument.pointer
        if (param is None or metadata is None or not param.is_pointer
                or param.base_type != 'void' or metadata.direction != PointerDirection.IN):
            continue
        if argument.kind == ArgumentKind.ARRAY:
            checked.append((argument.name, metadata.condition))
        elif argument.kind == ArgumentKind.CUSTOM and metadata.bytes_read not in (None, '0'):
            checked.append((argument.name, None))
    if not checked:
        return []
    owner = next((param.name for param in command.params
                  if not param.is_pointer and param.base_type in HOST_MEMORY_CONTEXT_TYPES), None)
    if owner is None:
        raise ValueError(f'{command.name} reads memory of the host and takes no object to ask '
                         f'the driver about it in the context of')
    return [f'CheckHostMemory("{command.name}", "{name}", {owner}, '
            f'{name if condition is None else f"({condition}) ? {name} : nullptr"})'
            for name, condition in checked]


def located_bytes(command: str, name: str, member: str, bytes_read: str,
                  succeeded: str | None) -> tuple[list[str], list[str]]:
    """Return the statements of the wrapper of `command` that copy the bytes of `name` it reads
    (bytes_read) into `member` before the call, and those that run right after the call.

    An expression that counts the bytes is evaluated only for an address, and its exception is
    kept (CountHostBytes): the other arguments may be invalid, such as an image whose size does
    not fit into memory, and the driver reports the error, not the recorder. Nothing is copied
    then, and if the driver took the arguments (`succeeded`), a stream being recorded stops
    (RefuseUncountedHostBytes). A name or a number is used as it is.
    """
    if re.fullmatch(r'\w+', bytes_read):
        return [f'LocateAddress({member}, {name}, {bytes_read});'], []
    if succeeded is None:
        raise ValueError(f'{command}: the bytes {name} reads are counted, and the command does '
                         f'not report whether it succeeded')
    counted = f'{name}_bytes'
    return ([f'const HostBytes {counted} = {name} != nullptr ? '
             f'CountHostBytes([&] {{ return {bytes_read}; }}) : HostBytes{{}};',
             f'LocateAddress({member}, {name}, {counted}.Count);'],
            [f'RefuseUncountedHostBytes("{command}", "{name}", {counted}, {succeeded});'])


def generated_wrapper_commands(
        commands: list[Command],
        custom_wrappers: frozenset[str] = CUSTOM_WRAPPER_COMMANDS) -> list[Command]:
    """Return those of the intercepted `commands` that get a generated wrapper: all but
    `custom_wrappers`."""
    names = {command.name for command in commands}
    missing = sorted(custom_wrappers - names)
    if missing:
        raise ValueError(f'Commands with hand-written wrappers are not among the '
                         f'intercepted commands: {", ".join(missing)}')
    return [c for c in commands if c.name not in custom_wrappers]


@dataclass(frozen=True, kw_only=True)
class CallbackStatements:
    """What the wrapper of a command does about a callback of the application, as C++."""

    before_call: tuple[str, ...]
    # The arguments the driver gets in place of the parameters of the command named.
    arguments: dict[str, str]
    after_call: tuple[str, ...]  # Statements that run first after the driver returned.

    def call_arguments(self, command: Command) -> str:
        return ', '.join(self.arguments.get(param.name, param.name) for param in command.params)


def callback_statements(
        command: Command, result: str,
        callbacks: dict[str, tuple[str, str]] = APPLICATION_CALLBACKS,
        ends: dict[str, tuple[str, str]] = APPLICATION_CALLBACK_ENDS) -> CallbackStatements | None:
    """What the generated wrapper of `command`, whose call returned `result`, does about callbacks
    of the application (APPLICATION_CALLBACKS and APPLICATION_CALLBACK_ENDS), or None if
    nothing."""
    before, arguments, after = [], {}, []
    if command.name in callbacks:
        calls, statement = callbacks[command.name]
        index = next((i for i, param in enumerate(command.params) if param.is_callback), None)
        user_data = (command.params[index + 1]
                     if index is not None and index + 1 < len(command.params) else None)
        if (user_data is None or user_data.base_type != 'void'
                or user_data.pointer_depth != 1):
            raise ValueError(f'{command.name} takes no callback followed by its user data')
        if calls not in ('Once', 'Repeatedly'):
            raise ValueError(f'{command.name}: a callback is called Once or Repeatedly, not '
                             f'{calls}')
        callback = command.params[index].name
        before.append(f'ApplicationCallback applicationCallback({callback}, {user_data.name}, '
                      f'CallbackCalls::{calls}, FollowsApplicationCallbacks());')
        arguments = {callback: 'applicationCallback.Callback()',
                     user_data.name: 'applicationCallback.UserData()'}
        after.append(f'applicationCallback.{statement.replace("{result}", result)};')
    if command.name in ends:
        take, failed = ends[command.name]
        before.append(take)
        after.append(failed.replace('{result}', result))
    if not before and not after:
        return None
    if command.return_value.type == 'void':
        raise ValueError(f'{command.name} keeps a callback of the application and returns '
                         f'nothing that tells whether it succeeded')
    return CallbackStatements(before_call=tuple(before), arguments=arguments,
                              after_call=tuple(after))


@dataclass(frozen=True, kw_only=True)
class WrapperCapture:
    """What the wrapper of an enabled command does besides calling the driver, as C++."""

    constructor_arguments: str  # Arguments of the constructor of the command class.
    # Calls that tell, before the command class copies what the command reads, whether it can
    # (host_memory_checks); if one is false, the command goes to the driver uncaptured.
    host_memory_checks: tuple[str, ...]
    # Statements that run before the key of the command is reserved (USM_CAPTURE_POINTS).
    before_key: tuple[str, ...]
    before_call: tuple[str, ...]  # Statements that run before the driver is called.
    call_arguments: str  # Arguments the driver is called with.
    # Condition under which the driver wrote what the command returns through pointers,
    # or None if the command reports no failure.
    succeeded: str | None
    after_call: tuple[str, ...]  # Statements that run after the driver returned.
    after_success: tuple[str, ...]  # Statements that run if `succeeded`.
    # Statements that run if not `succeeded`: they capture which of the pointers the
    # command writes through only on success the application passed, without what they
    # point to, so that the player passes the same.
    after_failure: tuple[str, ...]
    # Statements that run if `succeeded`, after the command was given to the layers.
    after_layers: tuple[str, ...]
    # Whether the command takes its place in the stream when the driver returned rather
    # than before the call; the layers before the call see no key then.
    key_after_call: bool = False
    # The parameter with which the application makes the call blocking (see blocking_param),
    # after whose blocking call the wrapper records where the call returned.
    blocking_parameter: str | None = None
    # Whether the wrapper records where any call returned (QUEUE_WAITS).
    marks_return: bool = False


def _handle_update(role: HandleRole | None) -> str:
    """Function that gives the handles a command writes their keys: a new key for an object
    the command created, the existing key otherwise."""
    return 'UpdateOutputHandle' if role == HandleRole.CREATE else 'UpdateHandle'


def _info_query_update(capture: CommandCapture, member: str) -> list[str]:
    """Statements that give the value of a query its content type and its keys."""
    if not capture.info_query:
        return []
    lines = ['switch (command.m_param_name.Value) {']
    for name, value in capture.info_query.items():
        lines.append(f'case {name}:')
        if value.kind == InfoValueKind.HANDLES:
            lines.append(f'  UpdateInfoQueryHandles<{value.handle_type}>(manager, {member});')
        elif value.kind == InfoValueKind.CONTEXT_PROPERTIES:
            lines.append(f'  UpdateInfoQueryContextProperties(manager, {member});')
        else:
            content = {InfoValueKind.POINTERS: 'Pointers', InfoValueKind.SIZES: 'Sizes',
                       InfoValueKind.INTPTRS: 'IntPtrs'}[value.kind]
            lines.append(f'  UpdateInfoQueryElements({member}, '
                         f'InfoQueryArgument::Content::{content});')
        lines.append('  break;')
    lines += ['default:', '  break;', '}']
    return lines


def wrapper_capture(command: Command, capture: CommandCapture, waits: bool = False,
                    binary_query: tuple[str, str] | None = None,
                    system_svm_check: str | None = None,
                    usm_capture_point: str | None = None,
                    handle_export: str | None = None,
                    host_ptr_capture_point: str | None = None,
                    callback: CallbackStatements | None = None) -> WrapperCapture:
    """What the wrapper of the enabled `command` does to capture it; `waits` tells that it
    is one of WAITING_COMMANDS, `binary_query` are its statements in PROGRAM_BINARY_QUERIES,
    `system_svm_check` its statement in SYSTEM_SVM_CHECKS, `usm_capture_point` its statement
    in USM_CAPTURE_POINTS, `handle_export` its statement in HANDLE_EXPORTS,
    `host_ptr_capture_point` its statement in HOST_PTR_CAPTURE_POINTS, `callback` what it does
    about callbacks of the application (callback_statements)."""
    params = {param.name: param for param in command.params}
    call_arguments = {param.name: param.name for param in command.params}
    succeeded = success_condition(capture.return_value)
    before, after, after_success, after_failure, after_layers = [], [], [], [], []
    counted = []  # What runs first after the call (located_bytes).
    if system_svm_check is not None:
        before.append(system_svm_check)
    if command.name in BUILD_OPTION_COMMANDS:
        before.append(f'HoldIncludeDirectories("{command.name}", '
                      f'command.{member_name(BUILD_OPTION_COMMANDS[command.name])});')
    for argument in capture.arguments:
        name, metadata = argument.name, argument.pointer
        member = f'command.{member_name(name)}'
        if argument.kind == ArgumentKind.HANDLE:
            # The application holds one reference more or less once the command succeeded.
            if argument.role == HandleRole.RELEASE:
                before.append(f'UpdateReleasedHandle(manager, {member});')
                after_layers.append(f'ReleaseHandle({member});')
                continue
            before.append(f'UpdateHandle(manager, {member});')
            if argument.role == HandleRole.RETAIN:
                after_layers.append(f'RetainHandle({member});')
            elif argument.role == HandleRole.PARENT:
                after_success.append(f'HoldParent(command.{member_name(RETURN)}, {member});')
            continue
        if argument.kind == ArgumentKind.GL_OBJECT:
            # The OpenGL backend gave the object its key; the driver tells whether the command
            # took an object that has none.
            gl_object = argument.gl_object
            before.append(f'UpdateGlObject({member}, GlObject::{gl_object.kind.value}, '
                          f'{gl_object.context});')
            if succeeded is None:
                raise ValueError(f'{command.name} takes an object of OpenGL and does not '
                                 f'report whether it succeeded')
            counted.append(f'RefuseUnrecordedGlObject("{command.name}", "{name}", {member}, '
                           f'{succeeded});')
            continue
        if argument.kind == ArgumentKind.CUSTOM:
            if metadata.handles:
                before.append(f'UpdateHandle(manager, {member});')
            if metadata.argument == 'ImageDescArgument':
                # An image made of a buffer or of another image holds it, as a sub-buffer does.
                after_success.append(f'HoldParent(command.{member_name(RETURN)}, {member});')
            if metadata.external_handles:
                # The latest export before the command is found by the key of the command.
                if succeeded is None or waits:
                    raise ValueError(f'{command.name} takes external handles, and does not '
                                     f'report whether it succeeded or has no key before the '
                                     f'call')
                before.append(f'UpdateExportKeys({member}, command.m_Key);')
                counted.append(f'RefuseUnexportedHandles("{command.name}", "{name}", {member}, '
                               f'{succeeded});')
            if metadata.argument == 'SvmOrHostPointerArgument':
                if metadata.bytes_read is None:
                    raise ValueError(f'{command.name}: a generated wrapper needs the bytes '
                                     f'{name} reads (bytes_read)')
                located, checked = located_bytes(command.name, name, member,
                                                 metadata.bytes_read, succeeded)
                before.extend(located)
                counted.extend(checked)
            continue
        if metadata is None or argument.kind == ArgumentKind.POINTER:
            continue
        if metadata.direction == PointerDirection.IN:
            if metadata.image is not None:
                before.append(f'{member}.Capture({name}, ImageOriginCount({metadata.image}));')
            if argument.kind == ArgumentKind.HANDLE_ARRAY:
                before.append(f'UpdateHandle(manager, {member});')
            continue

        # What the command writes is captured after the driver returned.
        target = after if metadata.written_on_failure else after_success
        if metadata.kind == LengthSourceKind.SINGLE_ELEMENT:
            count = '1'
        elif metadata.count_param is None:
            count = metadata.length_param
        else:
            # The application may pass no pointer for the count. The wrapper then gives
            # the driver one of its own, because it needs the count to capture the array.
            # It does so only for a call that has an array to fill: a call without either
            # pointer stays the invalid call it is.
            count_param = metadata.count_param
            written = f'written_{count_param}'
            if call_arguments[count_param] == count_param:
                count_type = params[count_param].base_type
                before.append(f'{count_type} {written} = 0;')
                before.append(f'{count_type}* const real_{count_param} = '
                              f'({count_param} == nullptr && {name} != nullptr) '
                              f'? &{written} : {count_param};')
                call_arguments[count_param] = f'real_{count_param}'
            count = f'WrittenCount({metadata.length_param}, real_{count_param})'
        target.append(f'{member}.Capture({name}, {count});')
        if not metadata.written_on_failure:
            after_failure.append(f'{member}.Capture({name}, 0);')
        if argument.kind == ArgumentKind.HANDLE_ARRAY:
            target.append(f'{_handle_update(argument.role)}(manager, {member});')
        elif argument.kind == ArgumentKind.INFO_QUERY:
            target.extend(_info_query_update(capture, member))

    # The program has its key only once the handles were looked up.
    if command.name in PROGRAM_BUILDS:
        before.append(PROGRAM_BUILDS[command.name][0])
        after.append(PROGRAM_BUILDS[command.name][1])
    if binary_query is not None:
        before.append(binary_query[0])
        after_success.append(binary_query[1])
    if handle_export is not None:
        after_success.append(handle_export)
    if callback is not None:
        before.extend(callback.before_call)
        call_arguments.update(callback.arguments)
        counted[:0] = callback.after_call
    value = capture.return_value
    if value is not None and value.kind == ArgumentKind.HANDLE:
        after.append(f'{_handle_update(value.role)}(manager, command.{member_name(RETURN)});')
    if after_success and succeeded is None:
        raise ValueError(f'{command.name} writes through its parameters and does not '
                         f'report whether it succeeded')
    if after_layers and succeeded is None:
        raise ValueError(f'{command.name} retains or releases an object and does not '
                         f'report whether it succeeded')

    constructor = ['GetCurrentThreadId()',
                   *(param.name for param in constructor_params(command, capture))]
    return WrapperCapture(
        constructor_arguments=', '.join(constructor),
        host_memory_checks=tuple(host_memory_checks(command, capture)),
        before_key=tuple(statement for statement in (usm_capture_point, host_ptr_capture_point)
                         if statement is not None),
        before_call=tuple(before),
        call_arguments=', '.join(call_arguments[param.name] for param in command.params),
        succeeded=succeeded,
        after_call=tuple(counted + after),
        after_success=tuple(after_success),
        after_failure=tuple(after_failure),
        after_layers=tuple(after_layers),
        key_after_call=waits,
        blocking_parameter=None if waits else blocking_param(command),
        marks_return=not waits and command.name in QUEUE_WAITS)


def generate_recorder_files(
        commands: list[Command], capture: dict[str, CommandCapture], output_dir: Path,
        custom_wrappers: frozenset[str] = CUSTOM_WRAPPER_COMMANDS,
        custom_wrappers_of_enabled: frozenset[str] = CUSTOM_WRAPPERS_OF_ENABLED_COMMANDS,
        waiting_commands: frozenset[str] = WAITING_COMMANDS,
        binary_queries: dict[str, tuple[str, str]] = PROGRAM_BINARY_QUERIES,
        system_svm_checks: dict[str, str] = SYSTEM_SVM_CHECKS,
        usm_capture_points: dict[str, str] = USM_CAPTURE_POINTS,
        handle_exports: dict[str, str] = HANDLE_EXPORTS,
        host_ptr_capture_points: dict[str, str] = HOST_PTR_CAPTURE_POINTS,
        application_callbacks: dict[str, tuple[str, str]] = APPLICATION_CALLBACKS,
        application_callback_ends: dict[str, tuple[str, str]] = APPLICATION_CALLBACK_ENDS,
        unwrapped_callbacks: dict[str, str] = UNWRAPPED_CALLBACKS,
) -> None:
    """Generate the recorder's wrappers for `commands` and the layer that encodes those of
    them that are enabled for capture; `capture` says how (see command_support.py).

    `custom_wrappers` are the commands whose wrappers are written by hand,
    `custom_wrappers_of_enabled` those of them whose wrappers need their command enabled.
    `waiting_commands` are the commands that take their place in the stream when they
    returned, `binary_queries` the queries of program binaries with their statements,
    `system_svm_checks` the commands with their checks of system shared virtual memory,
    `usm_capture_points` those with their capture of unified shared memory, `handle_exports`
    those that export handles with their statements, `host_ptr_capture_points` those with their
    checks of memory objects created with CL_MEM_USE_HOST_PTR; all need a generated wrapper and
    their command enabled. `application_callbacks`, `application_callback_ends` and
    `unwrapped_callbacks` are those of APPLICATION_CALLBACKS, APPLICATION_CALLBACK_ENDS and
    UNWRAPPED_CALLBACKS, which need a generated wrapper; every generated wrapper of a command
    that takes a callback is in the first or the last.
    """
    if not custom_wrappers_of_enabled <= custom_wrappers:
        raise ValueError('Commands whose hand-written wrappers record them are not among '
                         'the commands with hand-written wrappers')
    wrappers = generated_wrapper_commands(commands, custom_wrappers)
    not_enabled = sorted(name for name in custom_wrappers_of_enabled
                         if not capture[name].enabled)
    if not_enabled:
        raise ValueError(f'Commands whose hand-written wrappers record them are not '
                         f'enabled for capture: {", ".join(not_enabled)}')
    recorded = {command.name for command in wrappers if command.enabled}
    for names, description in (
            (waiting_commands, 'Waiting commands without a generated wrapper that records them'),
            (binary_queries,
             'Queries of program binaries without a generated wrapper that records them'),
            (system_svm_checks, 'Checks of system shared virtual memory without a generated '
                                'wrapper that records the command'),
            (usm_capture_points, 'Capture points of unified shared memory without a generated '
                                 'wrapper that records the command'),
            (handle_exports,
             'Exports of handles without a generated wrapper that records the command'),
            (host_ptr_capture_points, 'Checks of memory objects created with CL_MEM_USE_HOST_PTR '
                                      'without a generated wrapper that records the command')):
        not_recorded = sorted(set(names) - recorded)
        if not_recorded:
            raise ValueError(f'{description}: {", ".join(not_recorded)}')
    with_callback = {command.name for command in wrappers
                     if any(param.is_callback for param in command.params)}
    for names, description in (
            (application_callbacks, 'Callbacks of the application kept'),
            (unwrapped_callbacks, 'Callbacks of the application given as they are')):
        not_generated = sorted(set(names) - with_callback)
        if not_generated:
            raise ValueError(f'{description} without a generated wrapper of a command that takes '
                             f'one: {", ".join(not_generated)}')
    both = sorted(set(application_callbacks) & set(unwrapped_callbacks))
    unclassified = sorted(with_callback - set(application_callbacks) - set(unwrapped_callbacks))
    if both or unclassified:
        raise ValueError(f'Generated wrappers of commands that take a callback of the '
                         f'application need it kept or given as it is, once: '
                         f'{", ".join(both + unclassified)}')
    not_generated = sorted(set(application_callback_ends) - {c.name for c in wrappers})
    if not_generated:
        raise ValueError(f'Ends of callbacks of the application without a generated wrapper: '
                         f'{", ".join(not_generated)}')
    callbacks = {command.name: statements for command in wrappers
                 if (statements := callback_statements(
                     command, 'command.m_Return.Value' if command.enabled else 'result',
                     application_callbacks, application_callback_ends)) is not None}
    recorder_dir = output_dir / 'recorder'
    mako_write('recorderWrappersAuto.cpp.mako', recorder_dir / 'recorderWrappersAuto.cpp',
               commands=wrappers,
               captures={command.name: wrapper_capture(command, capture[command.name],
                                                       command.name in waiting_commands,
                                                       binary_queries.get(command.name),
                                                       system_svm_checks.get(command.name),
                                                       usm_capture_points.get(command.name),
                                                       handle_exports.get(command.name),
                                                       host_ptr_capture_points.get(command.name),
                                                       callbacks.get(command.name))
                         for command in wrappers if command.enabled},
               callbacks=callbacks)
    enabled = enabled_commands(commands)
    for name in ('encoderLayerAuto.h', 'encoderLayerAuto.cpp'):
        mako_write(f'{name}.mako', recorder_dir / name, commands=enabled)
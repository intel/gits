# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Generates the player: the runners of the commands enabled for capture, which decode the
# commands of a stream, give them to the layers of the player and call the driver with
# them, and the factory that creates the runner of a command from its identifier.

from dataclasses import dataclass
from pathlib import Path

from command_ids import command_id_name
from command_support import ArgumentKind, CommandCapture, success_condition
from generator_helpers import (
    BUILD_OPTION_COMMANDS,
    blocking_param,
    enabled_commands,
    mako_write,
)
from generator_layer_interface import member_name
from handle_metadata import RETURN, HandleRole
from intermediates import Command
from pointer_metadata import LengthSourceKind, PointerDirection, PointerMetadata

# Commands whose runners are written by hand in player/commandRunnersCustom.cpp, with the
# reason for each. The driver uses the memory they give it after they returned, which the
# runner of the command does not outlive.
CUSTOM_RUNNER_COMMANDS: dict[str, str] = {
    'clCreateSubDevices': 'A device of the replay that is not partitioned as the device of the '
                          'stream lacks sub-devices the stream uses; the player stops then.',
    'clCreateBuffer': 'A buffer created with CL_MEM_USE_HOST_PTR uses the memory it was '
                      'created with for as long as it exists.',
    'clCreateBufferWithProperties': 'A buffer created with CL_MEM_USE_HOST_PTR uses the '
                                    'memory it was created with for as long as it exists.',
    'clCreateBufferWithPropertiesINTEL': 'A buffer created with CL_MEM_USE_HOST_PTR, in the '
                                         'flags or the properties, uses the memory it was '
                                         'created with for as long as it exists.',
    'clCreateImage': 'An image created with CL_MEM_USE_HOST_PTR uses the memory it was '
                     'created with for as long as it exists.',
    'clCreateImageWithProperties': 'An image created with CL_MEM_USE_HOST_PTR uses the memory '
                                   'it was created with for as long as it exists.',
    'clCreateImageWithPropertiesINTEL': 'An image created with CL_MEM_USE_HOST_PTR, in the '
                                        'flags or the properties, uses the memory it was '
                                        'created with for as long as it exists.',
    'clCreateImage2D': 'An image created with CL_MEM_USE_HOST_PTR uses the memory it was '
                       'created with for as long as it exists.',
    'clCreateImage3D': 'An image created with CL_MEM_USE_HOST_PTR uses the memory it was '
                       'created with for as long as it exists.',
    'clEnqueueReadBuffer': 'The stream holds the address the application read to and not '
                           'what it read; a non-blocking read fills the memory after the '
                           'command returned.',
    'clEnqueueWriteBuffer': 'A non-blocking write reads the memory after the command '
                            'returned.',
    'clEnqueueFillBuffer': 'The addresses a pattern holds are those of the replay in a buffer '
                           'that uses shared virtual or unified shared memory.',
    'clEnqueueReadImage': 'The stream holds the address the application read to and not '
                          'what it read; a non-blocking read fills the memory after the '
                          'command returned, and the size of the memory is that of the region '
                          'of the image.',
    'clEnqueueReadBufferRect': 'The stream holds the address the application read to and not '
                               'what it read; a non-blocking read fills the memory after the '
                               'command returned.',
    'clEnqueueWriteImage': 'A non-blocking write reads the memory after the command '
                           'returned.',
    'clEnqueueWriteBufferRect': 'A non-blocking write reads the memory after the command '
                                'returned.',
    'clEnqueueMapImage': 'The driver maps the region at an address of its own, which the '
                         'unmap of the region is given in place of the recorded one.',
    'clFinish': 'The runner enqueues a marker at the call and waits for it where the call '
                'returned, after the commands of other threads meanwhile; the memory kept for '
                'the commands before the marker is freed once it completed.',
    'clWaitForEvents': 'The application waited for commands, and the memory of released '
                       'objects is freed.',
    'clEnqueueMapBuffer': 'The driver maps the region at an address of its own, which the '
                          'unmap of the region is given in place of the recorded one.',
    'clEnqueueUnmapMemObject': 'What the application wrote to the region is copied to it '
                               'before the driver takes it back.',
    'clGetExtensionFunctionAddress': 'The function the driver returns becomes the one the '
                                     'commands after the lookup are given to.',
    'clGetExtensionFunctionAddressForPlatform': 'The function the driver returns becomes the '
                                                'one the commands after the lookup are given '
                                                'to.',
    'clSVMAlloc': 'The commands after it take addresses in the memory of the stream, in place '
                  'of which they are given those in the memory the driver allocated.',
    'clSVMFree': 'The addresses in the memory are no longer given to the commands after it.',
    'clEnqueueSVMMap': 'The unmap of the region copies what the application wrote to it only '
                       'if the driver mapped it.',
    'clEnqueueSVMUnmap': 'What the application wrote to the region is copied to it before the '
                         'driver takes it back.',
    'clEnqueueSVMFree': 'Without a callback the addresses in the memory are no longer given to '
                        'the commands after it once it completed.',
    'clEnqueueSVMMemFill': 'The addresses in shared virtual memory a pattern holds are those '
                           'of the replay in the memory it fills.',
    'clEnqueueSVMMemcpy': 'A non-blocking copy reads or fills the memory of the host after the '
                          'command returned.',
    'clDeviceMemAllocINTEL': 'The commands after it take addresses in the memory of the stream, '
                             'in place of which they are given those in the memory the driver '
                             'allocated.',
    'clHostMemAllocINTEL': 'As clDeviceMemAllocINTEL, and the memory is zeroed, as the recorder '
                           'zeroed it.',
    'clSharedMemAllocINTEL': 'As clDeviceMemAllocINTEL, and the memory is zeroed, as the '
                             'recorder zeroed it.',
    'clMemFreeINTEL': 'The addresses in the memory are no longer given to the commands after '
                      'it.',
    'clMemBlockingFreeINTEL': 'The addresses in the memory are no longer given to the commands '
                              'after it.',
    'clEnqueueMemFillINTEL': 'The addresses in unified shared memory a pattern holds are those '
                             'of the replay in the memory it fills.',
    'clEnqueueMemcpyINTEL': 'A non-blocking copy reads or fills the memory of the host after '
                            'the command returned.',
}

# Commands the player cannot give to a driver yet, with the reason for each. Their runners
# throw when the player executes commands.
NOT_REPLAYED_COMMANDS: dict[str, str] = {}

# Commands the player gives no callback, with the reason for each. Other commands get a
# function that does nothing where the application passed a callback.
COMMANDS_WITHOUT_CALLBACK: dict[str, str] = {
    'clBuildProgram': 'Given a callback, the command may return before the build completed, '
                      'and the commands after it in the stream would use a program that '
                      'is not built yet.',
    'clCompileProgram': 'Given a callback, the command may return before the compilation '
                        'completed, and the commands after it in the stream would use a '
                        'program that is not compiled yet.',
    'clLinkProgram': 'Given a callback, the command may return before the link completed, and '
                     'the commands after it in the stream would use a program that is not '
                     'linked yet.',
}

# Queries of the status of commands, with the statement that waits before the query until the
# replay reached the status the query found when it was recorded. The application relied on
# that status, as it relies on a wait: it may write to the region of a non-blocking map once
# the map completed. The driver tells the end of a command once the command completed.
WAITING_QUERIES: dict[str, str] = {
    'clGetEventInfo': 'WaitForEventStatus(command.m_event, command.m_param_name.Value, '
                      'command.m_param_value, command.m_Return.Value);',
    'clGetEventProfilingInfo': 'WaitForEventEnd(command.m_event, command.m_param_name.Value, '
                               'command.m_Return.Value);',
}

# Commands that build a program, with the parameter that holds the program and the one that
# holds the result. The player reports a result that differs from the recorded one with the
# build log of the replay (ReportBuildResult). Of a link the application passed no pointer for
# the error code, the stream holds no result; a link that returned no program is reported as
# any command that created no object.
BUILD_COMMANDS: dict[str, tuple[str, str]] = {
    'clBuildProgram': ('program', RETURN),
    'clCompileProgram': ('program', RETURN),
    'clLinkProgram': (RETURN, 'errcode_ret'),
}

# Arguments that hold arrays which the command takes with the length of each, as
# ArrayOfArrays does (ArrayPointers).
ARRAYS_OF_ARRAYS: tuple[str, ...] = ('ArrayOfArrays<', 'ProgramBinariesArgument')

# Statements that run before and after the call of the commands that give out and take the
# binaries of programs, which are specific to a device and a driver. A query of the binaries
# of a program keeps those the replay built (KeepProgramBinaries), which a binary that came
# from that program is replaced with (ProgramBinariesArgument). A creation from binaries that
# fails where the recording succeeded stops the replay (ReportProgramBinaryResult).
PROGRAM_BINARY_COMMANDS: dict[str, tuple[tuple[str, ...], tuple[str, ...]]] = {
    'clGetProgramInfo': ((), (
        'KeepProgramBinaries(command.m_program, command.m_param_name.Value, '
        'command.m_param_value, command.m_Return.Value);',)),
    'clCreateProgramWithBinary': (
        ('const GITSKey recordedProgram = command.m_Return.Key;',),
        ('ReportProgramBinaryResult(recordedProgram, command.m_Return.Value, '
         'command.m_binaries, command.m_binary_status, command.m_errcode_ret);',)),
}

# Commands that export a Windows handle another API may import, with the statement that keeps
# the handle of the replay with the key of the command after it succeeded, which the import of
# the other API is given (see externalHandleService.h).
HANDLE_EXPORTS: dict[str, str] = {
    'clGetSemaphoreHandleForTypeKHR':
        'KeepExportedHandle(command.m_sema_object, command.m_handle_type.Value, '
        'command.m_handle_ptr, command.m_Key);',
}

# Commands that a layer of the player may skip by setting Command::m_Skip before the driver is
# called, with the reason for each. The runner of a skipped command enqueues a marker instead
# (EnqueueSkippedCommand in skippedCommand.h), which waits only for the events the command waits
# for and gives out the event of the command, so that the commands after it that wait for that
# event, or follow it in its queue, still run.
SKIPPABLE_COMMANDS: dict[str, str] = {
    'clEnqueueNDRangeKernel': 'The LaunchOverride plugin skips kernel launches, to find the one '
                              'that hangs or that writes what it should not.',
}

# The parameters a skippable command passes to the marker that takes its place.
MARKER_PARAMS: tuple[str, ...] = ('command_queue', 'num_events_in_wait_list', 'event_wait_list',
                                  'event')


@dataclass(frozen=True, kw_only=True)
class RunnerReplay:
    """What the runner of an enabled command does to call the driver with it, as C++."""

    # Statements that give the objects the command takes the handles they have in the
    # player, before the command goes through the layers.
    handle_updates: tuple[str, ...]
    before_call: tuple[str, ...]  # Statements that run right before the driver is called.
    call_arguments: tuple[str, ...]  # Arguments the driver is called with.
    # Condition under which the driver wrote what the command returns through pointers,
    # or None if the command reports no failure.
    succeeded: str | None
    after_call: tuple[str, ...]  # Statements that run after the driver returned.
    after_success: tuple[str, ...]  # Statements that run if `succeeded`.
    # Statements that run if not `succeeded`: the stream holds nothing of what a failed
    # command wrote through the pointers it writes through only on success.
    after_failure: tuple[str, ...]
    # The call of the marker that takes the place of the command when a layer skipped it, or
    # None if the command cannot be skipped (SKIPPABLE_COMMANDS).
    skipped_call: str | None = None

    @property
    def argument_lines(self) -> str:
        """The arguments of the call, each on a line of its own."""
        return ','.join(f'\n        {argument}' for argument in self.call_arguments)


def _user_data_callback(command: Command, name: str) -> str | None:
    """The callback the parameter `name` is passed back to, or None if it is not the pointer
    a command passes back to a callback."""
    index = [param.name for param in command.params].index(name)
    if name == 'user_data' and index > 0 and command.params[index - 1].is_callback:
        return command.params[index - 1].name
    return None


def runner_replay(command: Command, capture: CommandCapture,
                  pass_callbacks: bool = True) -> RunnerReplay:
    """What the runner of the enabled `command` does to call the driver with it; without
    `pass_callbacks` it passes no callback.

    Raises ValueError for an argument the generated runners cannot pass; the command then
    needs a hand-written runner.
    """
    arguments = {argument.name: argument for argument in capture.arguments}
    call_arguments: dict[str, str] = {}
    handle_updates, before, after, after_success, after_failure = [], [], [], [], []

    def refuse(name: str, what: str) -> ValueError:
        return ValueError(f'{command.name}.{name}: the generated runner cannot pass {what}; '
                          f'add the command to CUSTOM_RUNNER_COMMANDS or '
                          f'NOT_REPLAYED_COMMANDS')

    def pass_written_count(name: str, member: str,
                           metadata: PointerMetadata) -> tuple[str, str]:
        """Pass memory for the output `name` and a pointer for the count the driver wrote to
        it, also where the application passed none but one for the output, as the recorder
        does. Returns the capacity of the output and the pointer to the count."""
        count_param = metadata.count_param
        count_type = arguments[count_param].type
        written, real = f'written_{count_param}', f'real_{count_param}'
        capacity = f'command.{member_name(metadata.length_param)}.Value'
        before.append(f'{count_type} {written} = 0;')
        before.append(f'{count_type}* const {real} = OutputCount('
                      f'command.{member_name(count_param)}, {written}, {member}.HasValue);')
        call_arguments[name] = f'OutputPointer({member}, {capacity})'
        call_arguments[count_param] = real
        if not arguments[count_param].pointer.written_on_failure:
            after_failure.append(f'DiscardOutput(command.{member_name(count_param)});')
        return capacity, real

    consumed = {name for argument in capture.arguments if argument.pointer is not None
                for name in argument.pointer.consumes}
    for param in command.params:
        if param.name in call_arguments:
            continue
        argument = arguments.get(param.name)
        if argument is None:
            if param.name in consumed:
                continue
            raise refuse(param.name, 'a parameter that no argument captures')
        member = f'command.{member_name(param.name)}'
        kind, metadata = argument.kind, argument.pointer
        if kind == ArgumentKind.VALUE:
            call_arguments[param.name] = f'{member}.Value'
            continue
        if kind == ArgumentKind.GL_OBJECT:
            handle_updates.append(f'UpdateGlObject({member}, '
                                  f'GlObject::{argument.gl_object.kind.value});')
            call_arguments[param.name] = f'{member}.Value'
            continue
        if kind == ArgumentKind.HANDLE:
            handle_updates.append(f'UpdateHandle({member});')
            call_arguments[param.name] = f'{member}.Value'
            # The application holds one reference more or less once the command succeeded.
            if argument.role == HandleRole.RETAIN:
                after_success.append(f'RetainHandle({member});')
            elif argument.role == HandleRole.RELEASE:
                after_success.append(f'ReleaseHandle({member});')
            elif argument.role == HandleRole.PARENT:
                after_success.append(f'HoldParent(command.{member_name(RETURN)}, {member});')
            continue
        if kind == ArgumentKind.CUSTOM:
            if metadata.handles:
                handle_updates.append(f'UpdateHandle({member});')
            if not metadata.consumes:
                call_arguments[param.name] = f'InputPointer({member})'
            elif metadata.argument.startswith(ARRAYS_OF_ARRAYS) and len(metadata.consumes) == 1:
                # An array of arrays is captured with the lengths of its arrays.
                arrays = f'arrays_{param.name}'
                before.append(f'ArrayPointers {arrays}({member});')
                call_arguments[param.name] = f'{arrays}.Pointers()'
                call_arguments[metadata.consumes[0]] = f'{arrays}.Lengths()'
            else:
                raise refuse(param.name, 'an argument that captures other parameters')
            continue
        if kind == ArgumentKind.POINTER:
            if metadata.kind == LengthSourceKind.CALLBACK:
                call_arguments[param.name] = (f'ReplayCallback({member})' if pass_callbacks
                                              else 'nullptr')
            elif (callback := _user_data_callback(command, param.name)) is not None:
                # The callbacks of the player do not read it, but a command checks whether
                # it is null.
                call_arguments[param.name] = (
                    f'ReplayUserData({member})' if pass_callbacks
                    else f'ReplayUserDataWithoutCallback({member}, '
                         f'command.{member_name(callback)})')
            else:
                raise refuse(param.name, 'memory for a pointer whose value is all the stream '
                                         'holds')
            continue
        if metadata.direction == PointerDirection.IN:
            if kind == ArgumentKind.HANDLE_ARRAY:
                handle_updates.append(f'UpdateHandle({member});')
            call_arguments[param.name] = f'InputPointer({member})'
            continue

        # What the command wrote is taken after the driver returned.
        target = after if metadata.written_on_failure else after_success
        if not metadata.written_on_failure:
            after_failure.append(f'DiscardOutput({member});')
        if kind == ArgumentKind.INFO_QUERY:
            capacity, real = pass_written_count(param.name, member, metadata)
            target.append(f'UpdateInfoQueryOutput({member}, {capacity}, {real});')
        elif kind == ArgumentKind.HANDLE_ARRAY:
            capacity = ('1' if metadata.kind == LengthSourceKind.SINGLE_ELEMENT
                        else f'command.{member_name(metadata.length_param)}.Value')
            call_arguments[param.name] = f'OutputHandles({member}, {capacity})'
            update = {HandleRole.CREATE: 'UpdateCreatedHandles',
                      HandleRole.GET: 'UpdateFoundHandles'}.get(argument.role,
                                                                'UpdateOutputHandles')
            target.append(f'{update}("{command.name}", {member});')
        elif metadata.kind == LengthSourceKind.SINGLE_ELEMENT:
            call_arguments[param.name] = f'OutputPointer({member}, 1)'
        elif metadata.kind == LengthSourceKind.SIBLING_PARAM and metadata.count_param is None:
            call_arguments[param.name] = (f'OutputPointer({member}, '
                                          f'command.{member_name(metadata.length_param)}.Value)')
        elif kind == ArgumentKind.ARRAY and metadata.kind == LengthSourceKind.SIBLING_PARAM:
            capacity, real = pass_written_count(param.name, member, metadata)
            target.append(f'TrimOutput({member}, {capacity}, {real});')
        else:
            raise refuse(param.name, 'an array that the command writes')

    if command.name in WAITING_QUERIES:
        before.append(WAITING_QUERIES[command.name])
    if command.name in BUILD_COMMANDS:
        program, result = (f'command.{member_name(name)}' for name in BUILD_COMMANDS[command.name])
        result = (f'{result}.Value' if BUILD_COMMANDS[command.name][1] == RETURN
                  else f'WrittenErrorCode({result})')
        options = BUILD_OPTION_COMMANDS.get(command.name)
        options = f'&command.{member_name(options)}' if options else 'nullptr'
        before.append(f'const cl_int recordedResult = {result};')
        after.append(f'ReportBuildResult("{command.name}", {program}.Value, recordedResult, '
                     f'{result}, {options});')
    if command.name in PROGRAM_BINARY_COMMANDS:
        before.extend(PROGRAM_BINARY_COMMANDS[command.name][0])
        after.extend(PROGRAM_BINARY_COMMANDS[command.name][1])
    if command.name in HANDLE_EXPORTS:
        after_success.append(HANDLE_EXPORTS[command.name])
    skipped_call = None
    if command.name in SKIPPABLE_COMMANDS:
        if (command.return_value.type != 'cl_int'
                or any(name not in call_arguments for name in MARKER_PARAMS)):
            raise ValueError(f'{command.name} cannot be skipped: a marker takes the place of a '
                             f'command that returns cl_int and has the parameters '
                             f'{", ".join(MARKER_PARAMS)}')
        skipped_call = (f'EnqueueSkippedCommand('
                        f'{", ".join(call_arguments[name] for name in MARKER_PARAMS)})')

    value = capture.return_value
    if value is not None and value.kind == ArgumentKind.HANDLE:
        update = 'UpdateCreatedHandle' if value.role == HandleRole.CREATE else 'UpdateOutputHandle'
        after.append(f'{update}(command.{member_name(RETURN)});')
    succeeded = success_condition(value)
    if after_success and succeeded is None:
        raise ValueError(f'{command.name} writes through its parameters and does not report '
                         f'whether it succeeded')

    return RunnerReplay(
        handle_updates=tuple(handle_updates),
        before_call=tuple(before),
        call_arguments=tuple(call_arguments[param.name] for param in command.params),
        succeeded=succeeded,
        after_call=tuple(after),
        after_success=tuple(after_success),
        after_failure=tuple(after_failure),
        skipped_call=skipped_call)


def _check_commands(names: dict[str, str], what: str, enabled: list[Command]) -> None:
    missing = sorted(set(names) - {command.name for command in enabled})
    if missing:
        raise ValueError(f'Commands {what} are not enabled for capture: {", ".join(missing)}')


def generate_player_files(commands: list[Command], capture: dict[str, CommandCapture],
                          output_dir: Path,
                          custom_runners: dict[str, str] = CUSTOM_RUNNER_COMMANDS,
                          not_replayed: dict[str, str] = NOT_REPLAYED_COMMANDS,
                          without_callback: dict[str, str] = COMMANDS_WITHOUT_CALLBACK) -> None:
    """Generate the runners of those of the intercepted `commands` that are enabled for
    capture and the factory that creates them; `capture` says how the commands are
    captured (see command_support.py).

    `custom_runners` are the commands whose runners are written by hand, `not_replayed`
    those the player cannot give to a driver yet, `without_callback` those it gives no
    callback.
    """
    enabled = enabled_commands(commands)
    _check_commands(custom_runners, 'with hand-written runners', enabled)
    _check_commands(not_replayed, 'that are not replayed', enabled)
    _check_commands(without_callback, 'given no callback', enabled)
    both = sorted(set(custom_runners) & set(not_replayed))
    if both:
        raise ValueError(f'Commands with hand-written runners are not replayed: '
                         f'{", ".join(both)}')
    waiting = sorted(set(WAITING_QUERIES) & (set(custom_runners) | set(not_replayed)))
    if waiting:
        raise ValueError(f'Queries that wait have no generated runner: {", ".join(waiting)}')
    builds = sorted(set(BUILD_COMMANDS) & (set(custom_runners) | set(not_replayed)))
    if builds:
        raise ValueError(f'Commands that build a program have no generated runner: '
                         f'{", ".join(builds)}')
    binaries = sorted(set(PROGRAM_BINARY_COMMANDS) & (set(custom_runners) | set(not_replayed)))
    if binaries:
        raise ValueError(f'Commands that give out or take program binaries have no generated '
                         f'runner: {", ".join(binaries)}')
    exports = sorted(set(HANDLE_EXPORTS) & (set(custom_runners) | set(not_replayed)))
    if exports:
        raise ValueError(f'Commands that export handles have no generated runner: '
                         f'{", ".join(exports)}')
    skippable = sorted(set(SKIPPABLE_COMMANDS) & (set(custom_runners) | set(not_replayed)))
    if skippable:
        raise ValueError(f'Commands that may be skipped have no generated runner: '
                         f'{", ".join(skippable)}')
    generated = [command for command in enabled
                 if command.name not in custom_runners and command.name not in not_replayed]
    # The runner of a blocking call enqueues the command without blocking and finishes it
    # where the call returned (player/include/blockingCallService.h).
    blocking = sorted(command.name for command in generated if blocking_param(command))
    if blocking:
        raise ValueError(f'Commands that may be called blocking have no generated runner: '
                         f'{", ".join(blocking)}')
    no_callback = sorted(set(without_callback) - {
        command.name for command in generated
        if any(param.is_callback for param in command.params)})
    if no_callback:
        raise ValueError(f'Commands given no callback have no generated runner that takes '
                         f'one: {", ".join(no_callback)}')
    replays = {command.name: runner_replay(command, capture[command.name],
                                           pass_callbacks=command.name not in without_callback)
               for command in generated}
    player_dir = output_dir / 'player'
    for name in ('commandRunnersAuto.h', 'commandRunnersAuto.cpp',
                 'openCLCommandFactoryAuto.cpp'):
        mako_write(f'{name}.mako', player_dir / name, commands=enabled,
                   command_id_name=command_id_name, replays=replays,
                   custom_runners=custom_runners)

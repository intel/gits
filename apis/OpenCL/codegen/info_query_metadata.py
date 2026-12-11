# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# What the information queries of OpenCL return.
#
# A query command (clGetDeviceInfo and the like) writes the value of the property named by
# its param_name into the memory behind param_value. Most values are numbers and strings,
# which a stream holds as they are. The values listed here are not: they are handles, or
# pointers of the application, which mean nothing outside the process that recorded them,
# or numbers of a type as wide as a pointer, which a stream holds in 64 bits (see
# STREAM_TYPES in command_support.py).
#
# cl.xml does not give the type of a value; the OpenCL specification does, in the table of
# each query command. INFO_QUERIES lists a command once every value its table gives such a
# type is entered here. Only the queries of a listed command are captured (see
# pointer_metadata.py). The value of a property that no table of the specification
# describes, such as one of a vendor's extension, is held as the bytes the driver wrote.

from dataclasses import dataclass

from intermediates import EnumValue, Registry, StrEnum


class InfoValueKind(StrEnum):
    """What a value is, if not plain data."""

    HANDLES = 'handles'  # One handle, or an array of them.
    # The property list a context was created with: names and values, the value of
    # CL_CONTEXT_PLATFORM being a platform.
    CONTEXT_PROPERTIES = 'context_properties'
    # Pointers into the memory of the application. Their values are not captured.
    POINTERS = 'pointers'
    SIZES = 'sizes'  # One size_t, or an array of them.
    # An array of intptr_t, such as a list of cl_device_partition_property.
    INTPTRS = 'intptrs'


@dataclass(frozen=True, kw_only=True)
class InfoValue:
    """Value of one property."""

    kind: InfoValueKind
    handle_type: str | None = None  # HANDLES only: 'cl_device_id'.


class InfoQueryMetadataError(Exception):
    """INFO_QUERIES disagrees with the registry."""


def _handles(handle_type: str) -> InfoValue:
    return InfoValue(kind=InfoValueKind.HANDLES, handle_type=handle_type)


_POINTERS = InfoValue(kind=InfoValueKind.POINTERS)
_SIZES = InfoValue(kind=InfoValueKind.SIZES)
_INTPTRS = InfoValue(kind=InfoValueKind.INTPTRS)

# The values that are not plain data, by query command and property name.
INFO_QUERIES: dict[str, dict[str, InfoValue]] = {
    'clGetPlatformInfo': {},
    'clGetDeviceInfo': {
        'CL_DEVICE_PLATFORM': _handles('cl_platform_id'),
        'CL_DEVICE_PARENT_DEVICE': _handles('cl_device_id'),
        'CL_DEVICE_PARENT_DEVICE_EXT': _handles('cl_device_id'),
        'CL_DEVICE_COMMAND_BUFFER_SYNC_DEVICES_KHR': _handles('cl_device_id'),
        # Arrays of pointers to strings the driver owns.
        'CL_DEVICE_SPIRV_EXTENDED_INSTRUCTION_SETS': _POINTERS,
        'CL_DEVICE_SPIRV_EXTENSIONS': _POINTERS,
        'CL_DEVICE_MAX_WORK_ITEM_SIZES': _SIZES,
        'CL_DEVICE_MAX_WORK_GROUP_SIZE': _SIZES,
        'CL_DEVICE_IMAGE2D_MAX_WIDTH': _SIZES,
        'CL_DEVICE_IMAGE2D_MAX_HEIGHT': _SIZES,
        'CL_DEVICE_IMAGE3D_MAX_WIDTH': _SIZES,
        'CL_DEVICE_IMAGE3D_MAX_HEIGHT': _SIZES,
        'CL_DEVICE_IMAGE3D_MAX_DEPTH': _SIZES,
        'CL_DEVICE_IMAGE_MAX_BUFFER_SIZE': _SIZES,
        'CL_DEVICE_IMAGE_MAX_ARRAY_SIZE': _SIZES,
        'CL_DEVICE_MAX_PARAMETER_SIZE': _SIZES,
        'CL_DEVICE_MAX_GLOBAL_VARIABLE_SIZE': _SIZES,
        'CL_DEVICE_GLOBAL_VARIABLE_PREFERRED_TOTAL_SIZE': _SIZES,
        'CL_DEVICE_PROFILING_TIMER_RESOLUTION': _SIZES,
        'CL_DEVICE_PRINTF_BUFFER_SIZE': _SIZES,
        'CL_DEVICE_PREFERRED_WORK_GROUP_SIZE_MULTIPLE': _SIZES,
        'CL_DEVICE_PARTITION_PROPERTIES': _INTPTRS,
        'CL_DEVICE_PARTITION_TYPE': _INTPTRS,
    },
    'clGetContextInfo': {
        'CL_CONTEXT_DEVICES': _handles('cl_device_id'),
        'CL_CONTEXT_PROPERTIES': InfoValue(kind=InfoValueKind.CONTEXT_PROPERTIES),
    },
    'clGetCommandQueueInfo': {
        'CL_QUEUE_CONTEXT': _handles('cl_context'),
        'CL_QUEUE_DEVICE': _handles('cl_device_id'),
        'CL_QUEUE_DEVICE_DEFAULT': _handles('cl_command_queue'),
    },
    'clGetMemObjectInfo': {
        'CL_MEM_CONTEXT': _handles('cl_context'),
        'CL_MEM_ASSOCIATED_MEMOBJECT': _handles('cl_mem'),
        'CL_MEM_DEVICE_HANDLE_LIST_KHR': _handles('cl_device_id'),
        'CL_MEM_HOST_PTR': _POINTERS,
        # The Direct3D resource a memory object was created from.
        'CL_MEM_D3D10_RESOURCE_KHR': _POINTERS,
        'CL_MEM_D3D11_RESOURCE_KHR': _POINTERS,
        # A cl_dx9_surface_info_khr: the surface and its shared handle.
        'CL_MEM_DX9_MEDIA_SURFACE_INFO_KHR': _POINTERS,
        'CL_MEM_SIZE': _SIZES,
        'CL_MEM_OFFSET': _SIZES,
    },
    'clGetImageInfo': {
        'CL_IMAGE_BUFFER': _handles('cl_mem'),
        'CL_IMAGE_ELEMENT_SIZE': _SIZES,
        'CL_IMAGE_ROW_PITCH': _SIZES,
        'CL_IMAGE_SLICE_PITCH': _SIZES,
        'CL_IMAGE_WIDTH': _SIZES,
        'CL_IMAGE_HEIGHT': _SIZES,
        'CL_IMAGE_DEPTH': _SIZES,
        'CL_IMAGE_ARRAY_SIZE': _SIZES,
    },
    'clGetPipeInfo': {
        'CL_PIPE_PROPERTIES': _INTPTRS,
    },
    'clGetSamplerInfo': {
        'CL_SAMPLER_CONTEXT': _handles('cl_context'),
    },
    'clGetProgramInfo': {
        'CL_PROGRAM_CONTEXT': _handles('cl_context'),
        'CL_PROGRAM_DEVICES': _handles('cl_device_id'),
        # An array of pointers to the memory the command copies the binaries to.
        'CL_PROGRAM_BINARIES': _POINTERS,
        'CL_PROGRAM_BINARY_SIZES': _SIZES,
        'CL_PROGRAM_NUM_KERNELS': _SIZES,
    },
    'clGetProgramBuildInfo': {
        'CL_PROGRAM_BUILD_GLOBAL_VARIABLE_TOTAL_SIZE': _SIZES,
    },
    'clGetKernelInfo': {
        'CL_KERNEL_CONTEXT': _handles('cl_context'),
        'CL_KERNEL_PROGRAM': _handles('cl_program'),
    },
    'clGetKernelArgInfo': {},
    'clGetKernelWorkGroupInfo': {
        'CL_KERNEL_GLOBAL_WORK_SIZE': _SIZES,
        'CL_KERNEL_WORK_GROUP_SIZE': _SIZES,
        'CL_KERNEL_COMPILE_WORK_GROUP_SIZE': _SIZES,
        'CL_KERNEL_PREFERRED_WORK_GROUP_SIZE_MULTIPLE': _SIZES,
    },
    'clGetKernelSubGroupInfo': {
        'CL_KERNEL_MAX_SUB_GROUP_SIZE_FOR_NDRANGE': _SIZES,
        'CL_KERNEL_SUB_GROUP_COUNT_FOR_NDRANGE': _SIZES,
        'CL_KERNEL_LOCAL_SIZE_FOR_SUB_GROUP_COUNT': _SIZES,
        'CL_KERNEL_MAX_NUM_SUB_GROUPS': _SIZES,
        'CL_KERNEL_COMPILE_NUM_SUB_GROUPS': _SIZES,
    },
    # The query of cl_khr_subgroups, with the two names of that extension.
    'clGetKernelSubGroupInfoKHR': {
        'CL_KERNEL_MAX_SUB_GROUP_SIZE_FOR_NDRANGE_KHR': _SIZES,
        'CL_KERNEL_SUB_GROUP_COUNT_FOR_NDRANGE_KHR': _SIZES,
    },
    'clGetEventInfo': {
        'CL_EVENT_COMMAND_QUEUE': _handles('cl_command_queue'),
        'CL_EVENT_CONTEXT': _handles('cl_context'),
    },
    'clGetEventProfilingInfo': {},
    # The query of unified shared memory, which tells of an address in which allocation it is.
    'clGetMemAllocInfoINTEL': {
        'CL_MEM_ALLOC_BASE_PTR_INTEL': _POINTERS,
        'CL_MEM_ALLOC_SIZE_INTEL': _SIZES,
        'CL_MEM_ALLOC_DEVICE_INTEL': _handles('cl_device_id'),
    },
    # The devices that can share objects with an OpenGL context (cl_khr_gl_sharing).
    'clGetGLContextInfoKHR': {
        'CL_CURRENT_DEVICE_FOR_GL_CONTEXT_KHR': _handles('cl_device_id'),
        'CL_DEVICES_FOR_GL_CONTEXT_KHR': _handles('cl_device_id'),
    },
    'clGetGLTextureInfo': {},
    # The query of cl_khr_semaphore. The properties a semaphore was created with are held as the
    # bytes the driver wrote, with the devices and the handles of the process that recorded them.
    'clGetSemaphoreInfoKHR': {
        'CL_SEMAPHORE_CONTEXT_KHR': _handles('cl_context'),
        'CL_SEMAPHORE_DEVICE_HANDLE_LIST_KHR': _handles('cl_device_id'),
    },
}

# The parameters every query command has.
QUERY_PARAMS = ('param_name', 'param_value_size', 'param_value', 'param_value_size_ret')


def _number(constant: EnumValue) -> int | None:
    """Return the value of `constant`, or None if the registry gives it as an expression."""
    if constant.bitpos is not None:
        return 1 << constant.bitpos
    try:
        return int(constant.value, 0)
    except ValueError:
        return None


def check_info_query_metadata(registry: Registry,
                              info_queries: dict[str, dict[str, InfoValue]] | None = None,
                              ) -> None:
    """Raise InfoQueryMetadataError if an entry does not fit the registry."""
    if info_queries is None:
        info_queries = INFO_QUERIES
    commands = {command.name: command for command in registry.commands}
    enumerants = {value.name: _number(value) for value in registry.enum_values()}
    for command_name, values in info_queries.items():
        command = commands.get(command_name)
        if command is None:
            raise InfoQueryMetadataError(f'{command_name} is not a command of the registry')
        names = [param.name for param in command.params]
        if not set(QUERY_PARAMS) <= set(names):
            raise InfoQueryMetadataError(
                f'{command_name} does not have the parameters of a query command: '
                f'{", ".join(QUERY_PARAMS)}')
        names_by_number: dict[int, str] = {}
        for property_name, value in values.items():
            if property_name not in enumerants:
                raise InfoQueryMetadataError(
                    f'{command_name}: {property_name} is not a constant of the registry')
            # A wrapper tells the properties apart by their values, so it can have only one
            # of two names the registry gives one value.
            number = enumerants[property_name]
            if number is not None:
                other = names_by_number.setdefault(number, property_name)
                if other != property_name:
                    raise InfoQueryMetadataError(
                        f'{command_name}: {property_name} and {other} are two names of one '
                        f'value; enter one of them')
            is_handles = value.kind == InfoValueKind.HANDLES
            if is_handles != (value.handle_type is not None) or (
                    is_handles and not registry.is_handle(value.handle_type)):
                raise InfoQueryMetadataError(
                    f'{command_name}: {property_name} must name the handle type of its '
                    f'value, and only a value of handles has one')

# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# The names the trace prints in property lists and in the values information queries return.
#
# cl.xml names the values of many types, but it does not say which property of a list takes
# a value of which type, nor which type an information query returns; the OpenCL specification
# does, in the tables of the commands. The trace prints a value by name where an entry here
# gives its type and the registry names the values of that type; any other value is printed
# as a number. An entry changes only the trace.

from dataclasses import dataclass, field

from intermediates import Registry


@dataclass(frozen=True, kw_only=True)
class PropertyValue:
    """The value of a property of a list."""

    type: str | None = None  # The type whose names the value is printed by, if any.
    # The value is a list of elements ended by this constant, rather than one element.
    list_end: str | None = None


@dataclass(frozen=True, kw_only=True)
class PropertyList:
    """The properties of a list of names and values that ends with the name 0."""

    # The properties, with the type of their values. The trace prints every property listed
    # here by its name, and those the registry names in a block of the type of the list.
    properties: dict[str, PropertyValue] = field(default_factory=dict)


@dataclass(frozen=True, kw_only=True)
class InfoResult:
    """The value an information query returns for one property."""

    type: str | None = None  # Elements of the type whose names they are printed by.
    property_list: str | None = None  # A property list of the type of PROPERTY_LISTS.
    image_format: bool = False  # A cl_image_format.


def _value(type_name: str) -> PropertyValue:
    return PropertyValue(type=type_name)


def _list(list_end: str, type_name: str | None = None) -> PropertyValue:
    return PropertyValue(type=type_name, list_end=list_end)


_NUMBER = PropertyValue()


def _of(type_name: str) -> InfoResult:
    return InfoResult(type=type_name)


def _properties(list_type: str) -> InfoResult:
    return InfoResult(property_list=list_type)


_QUEUE_PROPERTIES = {
    'CL_QUEUE_PROPERTIES': _value('cl_command_queue_properties'),
    'CL_QUEUE_SIZE': _NUMBER,
    'CL_QUEUE_PRIORITY_KHR': _value('cl_queue_priority_khr'),
    'CL_QUEUE_THROTTLE_KHR': _value('cl_queue_throttle_khr'),
    'CL_QUEUE_FAMILY_INTEL': _NUMBER,
    'CL_QUEUE_INDEX_INTEL': _NUMBER,
}

# The property lists, by the type of their elements.
PROPERTY_LISTS: dict[str, PropertyList] = {
    'cl_context_properties': PropertyList(properties={
        'CL_CONTEXT_PLATFORM': _NUMBER,
        'CL_CONTEXT_INTEROP_USER_SYNC': _value('cl_bool'),
        'CL_CONTEXT_MEMORY_INITIALIZE_KHR': _value('cl_context_memory_initialize_khr'),
        'CL_CONTEXT_TERMINATE_KHR': _value('cl_bool'),
        'CL_GL_CONTEXT_KHR': _NUMBER,
        'CL_EGL_DISPLAY_KHR': _NUMBER,
        'CL_GLX_DISPLAY_KHR': _NUMBER,
        'CL_WGL_HDC_KHR': _NUMBER,
        'CL_CGL_SHAREGROUP_KHR': _NUMBER,
    }),
    'cl_queue_properties': PropertyList(properties=_QUEUE_PROPERTIES),
    'cl_queue_properties_khr': PropertyList(properties=_QUEUE_PROPERTIES),
    'cl_sampler_properties': PropertyList(properties={
        'CL_SAMPLER_NORMALIZED_COORDS': _value('cl_bool'),
        'CL_SAMPLER_ADDRESSING_MODE': _value('cl_addressing_mode'),
        'CL_SAMPLER_FILTER_MODE': _value('cl_filter_mode'),
        'CL_SAMPLER_MIP_FILTER_MODE_KHR': _value('cl_filter_mode'),
    }),
    'cl_mem_properties': PropertyList(properties={
        'CL_MEM_DEVICE_HANDLE_LIST_KHR': _list('CL_MEM_DEVICE_HANDLE_LIST_END_KHR'),
        'CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_FD_KHR': _NUMBER,
        'CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KHR': _NUMBER,
        'CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KMT_KHR': _NUMBER,
        'CL_EXTERNAL_MEMORY_HANDLE_DMA_BUF_KHR': _NUMBER,
    }),
    'cl_mem_properties_intel': PropertyList(properties={
        'CL_MEM_FLAGS': _value('cl_mem_flags'),
        'CL_MEM_ALLOC_FLAGS_INTEL': _value('cl_mem_alloc_flags_intel'),
    }),
    'cl_device_partition_property': PropertyList(properties={
        'CL_DEVICE_PARTITION_EQUALLY': _NUMBER,
        'CL_DEVICE_PARTITION_BY_COUNTS': _list('CL_DEVICE_PARTITION_BY_COUNTS_LIST_END'),
        'CL_DEVICE_PARTITION_BY_AFFINITY_DOMAIN': _value('cl_device_affinity_domain'),
    }),
    'cl_device_partition_property_ext': PropertyList(properties={
        'CL_DEVICE_PARTITION_EQUALLY_EXT': _NUMBER,
        'CL_DEVICE_PARTITION_BY_COUNTS_EXT': _list('CL_PARTITION_BY_COUNTS_LIST_END_EXT'),
        'CL_DEVICE_PARTITION_BY_NAMES_EXT': _list('CL_PARTITION_BY_NAMES_LIST_END_EXT'),
        'CL_DEVICE_PARTITION_BY_AFFINITY_DOMAIN_EXT': _NUMBER,
    }),
    'cl_semaphore_properties_khr': PropertyList(properties={
        'CL_SEMAPHORE_TYPE_KHR': _value('cl_semaphore_type_khr'),
        'CL_SEMAPHORE_DEVICE_HANDLE_LIST_KHR': _list('CL_SEMAPHORE_DEVICE_HANDLE_LIST_END_KHR'),
        'CL_SEMAPHORE_EXPORT_HANDLE_TYPES_KHR': _list(
            'CL_SEMAPHORE_EXPORT_HANDLE_TYPES_LIST_END_KHR',
            'cl_external_semaphore_handle_type_khr'),
        'CL_SEMAPHORE_HANDLE_OPAQUE_FD_KHR': _NUMBER,
        'CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_KHR': _NUMBER,
        'CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_KMT_KHR': _NUMBER,
        'CL_SEMAPHORE_HANDLE_SYNC_FD_KHR': _NUMBER,
        'CL_SEMAPHORE_HANDLE_D3D12_FENCE_KHR': _NUMBER,
    }),
}

_BOOL = _of('cl_bool')
_QUEUE_PROPERTY_FLAGS = _of('cl_command_queue_properties')
_USM_CAPABILITIES = _of('cl_device_unified_shared_memory_capabilities_intel')
_FP_ATOMIC_CAPABILITIES = _of('cl_device_fp_atomic_capabilities_ext')

# The values of information queries printed by name, by query command and property.
INFO_RESULTS: dict[str, dict[str, InfoResult]] = {
    'clGetPlatformInfo': {
        'CL_PLATFORM_EXTERNAL_MEMORY_IMPORT_HANDLE_TYPES_KHR':
            _of('cl_external_memory_handle_type_khr'),
        'CL_PLATFORM_SEMAPHORE_TYPES_KHR': _of('cl_semaphore_type_khr'),
        'CL_PLATFORM_SEMAPHORE_IMPORT_HANDLE_TYPES_KHR':
            _of('cl_external_semaphore_handle_type_khr'),
        'CL_PLATFORM_SEMAPHORE_EXPORT_HANDLE_TYPES_KHR':
            _of('cl_external_semaphore_handle_type_khr'),
    },
    'clGetDeviceInfo': {
        'CL_DEVICE_TYPE': _of('cl_device_type'),
        'CL_DEVICE_AVAILABLE': _BOOL,
        'CL_DEVICE_COMPILER_AVAILABLE': _BOOL,
        'CL_DEVICE_LINKER_AVAILABLE': _BOOL,
        'CL_DEVICE_ENDIAN_LITTLE': _BOOL,
        'CL_DEVICE_ERROR_CORRECTION_SUPPORT': _BOOL,
        'CL_DEVICE_HOST_UNIFIED_MEMORY': _BOOL,
        'CL_DEVICE_IMAGE_SUPPORT': _BOOL,
        'CL_DEVICE_PREFERRED_INTEROP_USER_SYNC': _BOOL,
        'CL_DEVICE_NON_UNIFORM_WORK_GROUP_SUPPORT': _BOOL,
        'CL_DEVICE_WORK_GROUP_COLLECTIVE_FUNCTIONS_SUPPORT': _BOOL,
        'CL_DEVICE_GENERIC_ADDRESS_SPACE_SUPPORT': _BOOL,
        'CL_DEVICE_PIPE_SUPPORT': _BOOL,
        'CL_DEVICE_SUB_GROUP_INDEPENDENT_FORWARD_PROGRESS': _BOOL,
        'CL_DEVICE_SINGLE_FP_CONFIG': _of('cl_device_fp_config'),
        'CL_DEVICE_DOUBLE_FP_CONFIG': _of('cl_device_fp_config'),
        'CL_DEVICE_HALF_FP_CONFIG': _of('cl_device_fp_config'),
        'CL_DEVICE_GLOBAL_MEM_CACHE_TYPE': _of('cl_device_mem_cache_type'),
        'CL_DEVICE_LOCAL_MEM_TYPE': _of('cl_device_local_mem_type'),
        'CL_DEVICE_EXECUTION_CAPABILITIES': _of('cl_device_exec_capabilities'),
        'CL_DEVICE_QUEUE_PROPERTIES': _QUEUE_PROPERTY_FLAGS,
        'CL_DEVICE_QUEUE_ON_DEVICE_PROPERTIES': _QUEUE_PROPERTY_FLAGS,
        'CL_DEVICE_PARTITION_PROPERTIES': _of('cl_device_partition_property'),
        'CL_DEVICE_PARTITION_AFFINITY_DOMAIN': _of('cl_device_affinity_domain'),
        'CL_DEVICE_PARTITION_TYPE': _properties('cl_device_partition_property'),
        'CL_DEVICE_SVM_CAPABILITIES': _of('cl_device_svm_capabilities'),
        'CL_DEVICE_ATOMIC_MEMORY_CAPABILITIES': _of('cl_device_atomic_capabilities'),
        'CL_DEVICE_ATOMIC_FENCE_CAPABILITIES': _of('cl_device_atomic_capabilities'),
        'CL_DEVICE_DEVICE_ENQUEUE_CAPABILITIES': _of('cl_device_device_enqueue_capabilities'),
        'CL_DEVICE_HOST_MEM_CAPABILITIES_INTEL': _USM_CAPABILITIES,
        'CL_DEVICE_DEVICE_MEM_CAPABILITIES_INTEL': _USM_CAPABILITIES,
        'CL_DEVICE_SINGLE_DEVICE_SHARED_MEM_CAPABILITIES_INTEL': _USM_CAPABILITIES,
        'CL_DEVICE_CROSS_DEVICE_SHARED_MEM_CAPABILITIES_INTEL': _USM_CAPABILITIES,
        'CL_DEVICE_SHARED_SYSTEM_MEM_CAPABILITIES_INTEL': _USM_CAPABILITIES,
        'CL_DEVICE_HALF_FP_ATOMIC_CAPABILITIES_EXT': _FP_ATOMIC_CAPABILITIES,
        'CL_DEVICE_SINGLE_FP_ATOMIC_CAPABILITIES_EXT': _FP_ATOMIC_CAPABILITIES,
        'CL_DEVICE_DOUBLE_FP_ATOMIC_CAPABILITIES_EXT': _FP_ATOMIC_CAPABILITIES,
        'CL_DEVICE_INTEGER_DOT_PRODUCT_CAPABILITIES_KHR':
            _of('cl_device_integer_dot_product_capabilities_khr'),
        'CL_DEVICE_FEATURE_CAPABILITIES_INTEL': _of('cl_device_feature_capabilities_intel'),
        'CL_DEVICE_EXTERNAL_MEMORY_IMPORT_HANDLE_TYPES_KHR':
            _of('cl_external_memory_handle_type_khr'),
        'CL_DEVICE_SEMAPHORE_TYPES_KHR': _of('cl_semaphore_type_khr'),
        'CL_DEVICE_SEMAPHORE_IMPORT_HANDLE_TYPES_KHR':
            _of('cl_external_semaphore_handle_type_khr'),
        'CL_DEVICE_SEMAPHORE_EXPORT_HANDLE_TYPES_KHR':
            _of('cl_external_semaphore_handle_type_khr'),
    },
    'clGetContextInfo': {
        'CL_CONTEXT_PROPERTIES': _properties('cl_context_properties'),
    },
    'clGetCommandQueueInfo': {
        'CL_QUEUE_PROPERTIES': _QUEUE_PROPERTY_FLAGS,
        'CL_QUEUE_PROPERTIES_ARRAY': _properties('cl_queue_properties'),
    },
    'clGetMemObjectInfo': {
        'CL_MEM_TYPE': _of('cl_mem_object_type'),
        'CL_MEM_FLAGS': _of('cl_mem_flags'),
        'CL_MEM_USES_SVM_POINTER': _BOOL,
        'CL_MEM_PROPERTIES': _properties('cl_mem_properties'),
    },
    'clGetImageInfo': {
        'CL_IMAGE_FORMAT': InfoResult(image_format=True),
    },
    'clGetSamplerInfo': {
        'CL_SAMPLER_NORMALIZED_COORDS': _BOOL,
        'CL_SAMPLER_ADDRESSING_MODE': _of('cl_addressing_mode'),
        'CL_SAMPLER_FILTER_MODE': _of('cl_filter_mode'),
        'CL_SAMPLER_PROPERTIES': _properties('cl_sampler_properties'),
    },
    'clGetProgramInfo': {
        'CL_PROGRAM_SCOPE_GLOBAL_CTORS_PRESENT': _BOOL,
        'CL_PROGRAM_SCOPE_GLOBAL_DTORS_PRESENT': _BOOL,
    },
    'clGetProgramBuildInfo': {
        'CL_PROGRAM_BUILD_STATUS': _of('cl_build_status'),
        'CL_PROGRAM_BINARY_TYPE': _of('cl_program_binary_type'),
    },
    'clGetKernelArgInfo': {
        'CL_KERNEL_ARG_ADDRESS_QUALIFIER': _of('cl_kernel_arg_address_qualifier'),
        'CL_KERNEL_ARG_ACCESS_QUALIFIER': _of('cl_kernel_arg_access_qualifier'),
        'CL_KERNEL_ARG_TYPE_QUALIFIER': _of('cl_kernel_arg_type_qualifier'),
    },
    'clGetEventInfo': {
        'CL_EVENT_COMMAND_TYPE': _of('cl_command_type'),
    },
    'clGetMemAllocInfoINTEL': {
        'CL_MEM_ALLOC_TYPE_INTEL': _of('cl_unified_shared_memory_type_intel'),
        'CL_MEM_ALLOC_FLAGS_INTEL': _of('cl_mem_alloc_flags_intel'),
    },
}

# Types whose values the registry names in the block of another type, by that type: the flags
# of clSVMAlloc are those of cl_mem_flags.
NAMED_AS: dict[str, str] = {
    'cl_svm_mem_flags': 'cl_mem_flags',
}


class TraceMetadataError(Exception):
    """PROPERTY_LISTS, INFO_RESULTS or NAMED_AS disagrees with the registry."""


def check_trace_metadata(registry: Registry, named_types: set[str], numbers: dict[str, int],
                         property_lists: dict[str, PropertyList] | None = None,
                         info_results: dict[str, dict[str, InfoResult]] | None = None,
                         named_as: dict[str, str] | None = None) -> None:
    """Raise TraceMetadataError if an entry names a constant the registry does not give as a
    number (`numbers`), a command or a type the registry does not have, or a type whose values
    it does not name (`named_types`), or names a type of NAMED_AS whose values it does."""
    if property_lists is None:
        property_lists = PROPERTY_LISTS
    if info_results is None:
        info_results = INFO_RESULTS
    if named_as is None:
        named_as = NAMED_AS

    for type_name, other in named_as.items():
        if type_name not in registry.types:
            raise TraceMetadataError(f'{type_name} is not a type of the registry')
        if type_name in named_types:
            raise TraceMetadataError(f'the registry names the values of {type_name}')
        if other not in named_types:
            raise TraceMetadataError(f'{type_name}: the registry names no values of {other}')
    named_types = named_types | set(named_as)

    def check_constant(where: str, name: str) -> None:
        if name not in numbers:
            raise TraceMetadataError(f'{where}: {name} is not a number of the registry')

    def check_type(where: str, type_name: str | None) -> None:
        if type_name is not None and type_name not in named_types:
            raise TraceMetadataError(f'{where}: the registry names no values of {type_name}')

    for list_type, property_list in property_lists.items():
        if list_type not in registry.types:
            raise TraceMetadataError(f'{list_type} is not a type of the registry')
        for name, value in property_list.properties.items():
            check_constant(list_type, name)
            check_type(f'{list_type}: {name}', value.type)
            if value.list_end is not None:
                check_constant(f'{list_type}: {name}', value.list_end)
    commands = {command.name: command for command in registry.commands}
    for command_name, results in info_results.items():
        if command_name not in commands:
            raise TraceMetadataError(f'{command_name} is not a command of the registry')
        for name, result in results.items():
            where = f'{command_name}: {name}'
            check_constant(command_name, name)
            if sum((result.type is not None, result.property_list is not None,
                    result.image_format)) != 1:
                raise TraceMetadataError(
                    f'{where} must be of one of a type, a property list and an image format')
            check_type(where, result.type)
            if result.property_list is not None and result.property_list not in property_lists:
                raise TraceMetadataError(
                    f'{where}: {result.property_list} is not a property list')

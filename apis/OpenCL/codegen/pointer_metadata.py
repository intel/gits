# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# What the pointer parameters of the OpenCL commands point to.
#
# cl.xml gives the C declaration of a parameter and nothing else. Capturing a call needs to
# know, for every pointer, whether the command reads or writes through it and how much. This
# module states it: for the parameters that follow a naming convention of the API by a rule,
# for all others by an entry of POINTER_PARAMS. An entry takes precedence over the rules. A
# pointer that neither describes is unresolved, and its command is not captured (see
# command_support.py).

from dataclasses import dataclass

from handle_metadata import RETURN
from intermediates import Command, Parameter, Registry, StrEnum


class PointerDirection(StrEnum):
    """Who writes what a pointer points to."""

    IN = 'in'  # The application; the command reads it.
    OUT = 'out'  # The command; the application reads it afterwards.


class LengthSourceKind(StrEnum):
    """How the number of elements behind a pointer is known."""

    # Another parameter holds the count. For an OUT pointer that is the capacity the
    # application offers; the count the command wrote comes through `count_param`, and
    # without one the command writes every element.
    SIBLING_PARAM = 'sibling_param'
    SINGLE_ELEMENT = 'single_element'  # Exactly one element.
    # A number of elements the command fixes: the three coordinates of an origin or a region,
    # the sixteen bytes of a fill colour. Only a pointer the command reads has it.
    FIXED_COUNT = 'fixed_count'
    NULL_TERMINATED = 'null_terminated'  # A string, up to and including its terminator.
    # Name and value pairs, up to and including the name zero that ends the list.
    ZERO_TERMINATED_LIST = 'zero_terminated_list'
    # The value of an information query: `length_param` bytes at most, of which the command
    # reports through `count_param` how many it wrote (see info_query_metadata.py).
    INFO_QUERY = 'info_query'
    # Never read through: the value of the pointer itself is what the command gets.
    OPAQUE = 'opaque'
    CALLBACK = 'callback'  # A function of the application; handled like OPAQUE.
    # A hand-written argument class captures it (see `argument`).
    CUSTOM = 'custom'


@dataclass(frozen=True, kw_only=True)
class PointerMetadata:
    """What one pointer parameter points to."""

    direction: PointerDirection
    kind: LengthSourceKind
    # SIBLING_PARAM, INFO_QUERY: the parameter holding the count or the capacity.
    length_param: str | None = None
    # INFO_QUERY, and OUT SIBLING_PARAM unless the command writes every element: the pointer
    # parameter through which the command reports the count it wrote.
    count_param: str | None = None
    # FIXED_COUNT: the number of elements.
    count: int | None = None
    # FIXED_COUNT, the origin of a region of an image: the parameter of the image. With
    # cl_khr_mipmap_image the origin of a mipmapped 2D image array or 3D image has a fourth
    # coordinate, the mip level, which the wrapper captures (ImageOriginCount).
    image: str | None = None
    # IN SIBLING_PARAM: C++ condition on the parameters of the command under which it reads
    # through the pointer at all.
    condition: str | None = None
    # OUT: the command writes through the pointer when it fails, too.
    written_on_failure: bool = False
    # CUSTOM: the argument class, and the parameters its constructor takes after the pointer.
    argument: str | None = None
    captured_with: tuple[str, ...] = ()
    # CUSTOM: parameters the argument class captures the content of, which therefore get no
    # argument of their own.
    consumes: tuple[str, ...] = ()
    # CUSTOM: the argument holds objects, which get their keys like any other.
    handles: bool = False
    # CUSTOM properties: some values are Windows handles another API exported, which the stream
    # holds as the keys of the commands that exported them (UpdateExportKeys); the recorder
    # refuses a handle no recorded command exported (RefuseUnexportedHandles).
    external_handles: bool = False
    # CUSTOM SvmOrHostPointerArgument: C++ expression on the parameters of the command for
    # how many bytes of the memory of the host the command reads, which a generated wrapper
    # refers to (LocateAddress); an expression is evaluated only for a pointer that is not
    # null, and refers to nothing if it throws (see located_bytes in generator_recorder.py);
    # '0' for memory the command only writes.
    bytes_read: str | None = None


class PointerMetadataError(Exception):
    """POINTER_PARAMS disagrees with the registry."""


def _in(kind: LengthSourceKind, **kwargs) -> PointerMetadata:
    return PointerMetadata(direction=PointerDirection.IN, kind=kind, **kwargs)


def _out(kind: LengthSourceKind, **kwargs) -> PointerMetadata:
    return PointerMetadata(direction=PointerDirection.OUT, kind=kind, **kwargs)


def _in_array(length_param: str, condition: str | None = None) -> PointerMetadata:
    return _in(LengthSourceKind.SIBLING_PARAM, length_param=length_param, condition=condition)


def _in_fixed(count: int) -> PointerMetadata:
    return _in(LengthSourceKind.FIXED_COUNT, count=count)


def _image_origin(image: str) -> PointerMetadata:
    return _in(LengthSourceKind.FIXED_COUNT, count=3, image=image)


def _out_array(length_param: str, count_param: str) -> PointerMetadata:
    return _out(LengthSourceKind.SIBLING_PARAM, length_param=length_param,
                count_param=count_param)


# The value of CL_CONTEXT_PLATFORM is a platform, that of CL_GL_CONTEXT_KHR an OpenGL context.
_CONTEXT_PROPERTIES = _in(LengthSourceKind.CUSTOM, argument='ContextPropertiesArgument',
                          handles=True)

# The properties of a memory object or a semaphore end with the name zero; some of their values
# are devices, some Windows handles that Vulkan exported (cl_khr_external_memory_win32,
# cl_khr_external_semaphore_win32).
_MEM_PROPERTIES = _in(LengthSourceKind.CUSTOM, argument='MemPropertiesArgument', handles=True,
                      external_handles=True)
_SEMAPHORE_PROPERTIES = _in(LengthSourceKind.CUSTOM, argument='SemaphorePropertiesArgument',
                            handles=True, external_handles=True)

# An address in an allocation the recorder keeps (see svmService.h), anywhere in it; the player
# passes the address at the same offset in the memory of the replay.
_SVM_POINTER = _in(LengthSourceKind.CUSTOM, argument='SvmPointerArgument')
_SVM_POINTERS = _in(LengthSourceKind.CUSTOM, argument='SvmPointerArrayArgument',
                    captured_with=('num_svm_pointers',))
# An address in an allocation the recorder keeps (see svmService.h), which the stream holds as
# the address, or in the memory of the host, of which it holds the bytes the command reads.
_SVM_OR_HOST_POINTER = _in(LengthSourceKind.CUSTOM, argument='SvmOrHostPointerArgument')


def _svm_or_host(bytes_read: str) -> PointerMetadata:
    return _in(LengthSourceKind.CUSTOM, argument='SvmOrHostPointerArgument',
               bytes_read=bytes_read)

# The options of a build or compilation, text that ends with a null character, with the files
# in the directories they name with -I; the driver reads headers from those.
_BUILD_OPTIONS = _in(LengthSourceKind.CUSTOM, argument='BuildOptionsArgument')

_IMAGE_FORMAT = _in(LengthSourceKind.CUSTOM, argument='ImageFormatArgument')
# An image can be made of a buffer or of another image, which the description names.
_IMAGE_DESC = _in(LengthSourceKind.CUSTOM, argument='ImageDescArgument', handles=True)

# Pointer parameters by (command, parameter).
POINTER_PARAMS: dict[tuple[str, str], PointerMetadata] = {
    ('clGetPlatformIDs', 'platforms'): _out_array('num_entries', 'num_platforms'),
    ('clGetPlatformIDs', 'num_platforms'): _out(LengthSourceKind.SINGLE_ELEMENT),
    ('clGetDeviceIDs', 'devices'): _out_array('num_entries', 'num_devices'),
    ('clGetDeviceIDs', 'num_devices'): _out(LengthSourceKind.SINGLE_ELEMENT),
    # A partition type and its value, of which that of CL_DEVICE_PARTITION_BY_COUNTS is a list
    # with an end of its own: the list is not one of names and values.
    ('clCreateSubDevices', 'properties'): _in(
        LengthSourceKind.CUSTOM, argument='DevicePartitionPropertiesArgument'),
    ('clCreateSubDevices', 'out_devices'): _out_array('num_devices', 'num_devices_ret'),
    ('clCreateSubDevices', 'num_devices_ret'): _out(LengthSourceKind.SINGLE_ELEMENT),
    # As those of clCreateSubDevices, with the types, values and list ends of
    # cl_ext_device_fission.
    ('clCreateSubDevicesEXT', 'properties'): _in(
        LengthSourceKind.CUSTOM, argument='DevicePartitionPropertiesExtArgument'),
    ('clCreateSubDevicesEXT', 'out_devices'): _out_array('num_entries', 'num_devices'),
    ('clCreateSubDevicesEXT', 'num_devices'): _out(LengthSourceKind.SINGLE_ELEMENT),
    # A list of names and values in which the value of CL_CONTEXT_PLATFORM is a platform.
    ('clCreateContext', 'properties'): _CONTEXT_PROPERTIES,
    ('clCreateContext', 'devices'): _in_array('num_devices'),
    ('clCreateContextFromType', 'properties'): _CONTEXT_PROPERTIES,
    ('clCreateCommandQueueWithProperties', 'properties'):
        _in(LengthSourceKind.ZERO_TERMINATED_LIST),
    # The memory is shared virtual memory or memory of the host, which the recorder tells apart
    # as those of a copy; it reads the memory of the host with CL_MEM_USE_HOST_PTR or
    # CL_MEM_COPY_HOST_PTR only (see recorderWrappersCustom.cpp).
    ('clCreateBuffer', 'host_ptr'): _SVM_OR_HOST_POINTER,
    # A cl_buffer_region, the only kind of description of a sub-buffer there is.
    ('clCreateSubBuffer', 'buffer_create_info'): _in(
        LengthSourceKind.CUSTOM, argument='BufferRegionArgument',
        captured_with=('buffer_create_type',)),
    # A string without a length, or with the length zero, ends at its terminator.
    ('clCreateProgramWithSource', 'strings'): _in(
        LengthSourceKind.CUSTOM, argument='ArrayOfArrays<char>',
        captured_with=('count', 'lengths'), consumes=('lengths',)),
    ('clCreateProgramWithBinary', 'device_list'): _in_array('num_devices'),
    # A binary has the length the application gave, and no terminator. One that a query of
    # a program of the stream returned names that program and its device, the device the
    # binary is passed for if the program has it (ProgramBinariesArgument).
    ('clCreateProgramWithBinary', 'binaries'): _in(
        LengthSourceKind.CUSTOM, argument='ProgramBinariesArgument',
        captured_with=('num_devices', 'lengths', 'device_list'), consumes=('lengths',),
        handles=True),
    # Whether the binary of each device loaded: the command reports it when it fails, too.
    ('clCreateProgramWithBinary', 'binary_status'): _out(
        LengthSourceKind.SIBLING_PARAM, length_param='num_devices', written_on_failure=True),
    ('clBuildProgram', 'device_list'): _in_array('num_devices'),
    ('clBuildProgram', 'options'): _BUILD_OPTIONS,
    ('clCreateKernel', 'kernel_name'): _in(LengthSourceKind.NULL_TERMINATED),
    # The function the application got, by its address in the process that recorded the
    # stream; the player looks the function up by its name again.
    ('clGetExtensionFunctionAddress', 'func_name'): _in(LengthSourceKind.NULL_TERMINATED),
    ('clGetExtensionFunctionAddress', RETURN): _out(LengthSourceKind.OPAQUE),
    ('clGetExtensionFunctionAddressForPlatform', 'func_name'):
        _in(LengthSourceKind.NULL_TERMINATED),
    ('clGetExtensionFunctionAddressForPlatform', RETURN): _out(LengthSourceKind.OPAQUE),
    # The value of an argument, or the memory object or sampler passed as one: the command
    # does not say which.
    ('clSetKernelArg', 'arg_value'): _in(
        LengthSourceKind.CUSTOM, argument='KernelArgValueArgument',
        captured_with=('arg_size',), handles=True),
    ('clEnqueueNDRangeKernel', 'global_work_offset'): _in_array('work_dim'),
    ('clEnqueueNDRangeKernel', 'global_work_size'): _in_array('work_dim'),
    ('clEnqueueNDRangeKernel', 'local_work_size'): _in_array('work_dim'),
    # The memory a write reads and a read fills may be an allocation the recorder keeps, which
    # the replay reads or fills in its own allocation.
    ('clEnqueueWriteBuffer', 'ptr'): _svm_or_host('size'),
    # The memory of a region of an image or a rectangle of a buffer takes more than one count
    # tells: the sizes of the region and the pitches do. The wrapper of a command that writes
    # an image asks the driver for the size of a pixel (see recorderWrappersCustom.cpp).
    ('clEnqueueWriteImage', 'ptr'): _SVM_OR_HOST_POINTER,
    ('clEnqueueWriteBufferRect', 'ptr'): _svm_or_host(
        'host_origin != nullptr && region != nullptr ? '
        'HostRectBytes(host_origin, region, host_row_pitch, host_slice_pitch) : 0'),
    ('clEnqueueReadImage', 'ptr'): _svm_or_host('0'),
    ('clEnqueueReadBufferRect', 'ptr'): _svm_or_host('0'),
    ('clEnqueueMapImage', RETURN): _out(LengthSourceKind.OPAQUE),
    # The pitches of the mapped region, which the driver chooses.
    ('clEnqueueMapImage', 'image_row_pitch'): _out(LengthSourceKind.SINGLE_ELEMENT),
    ('clEnqueueMapImage', 'image_slice_pitch'): _out(LengthSourceKind.SINGLE_ELEMENT),
    ('clEnqueueMapImage', 'origin'): _image_origin('image'),
    ('clEnqueueMapImage', 'region'): _in_fixed(3),
    ('clEnqueueReadImage', 'origin'): _image_origin('image'),
    ('clEnqueueReadImage', 'region'): _in_fixed(3),
    ('clEnqueueWriteImage', 'origin'): _image_origin('image'),
    ('clEnqueueWriteImage', 'region'): _in_fixed(3),
    ('clEnqueueReadBufferRect', 'buffer_origin'): _in_fixed(3),
    ('clEnqueueReadBufferRect', 'host_origin'): _in_fixed(3),
    ('clEnqueueReadBufferRect', 'region'): _in_fixed(3),
    ('clEnqueueWriteBufferRect', 'buffer_origin'): _in_fixed(3),
    ('clEnqueueWriteBufferRect', 'host_origin'): _in_fixed(3),
    ('clEnqueueWriteBufferRect', 'region'): _in_fixed(3),
    # The command copies the pattern before it returns.
    ('clEnqueueFillBuffer', 'pattern'): _svm_or_host('pattern_size'),
    # The command may fill the memory after it returned, so its content is not captured.
    ('clEnqueueReadBuffer', 'ptr'): _svm_or_host('0'),
    # The address of the mapped region; the unmap that names it holds what the application
    # wrote there.
    ('clEnqueueMapBuffer', RETURN): _out(LengthSourceKind.OPAQUE),
    ('clEnqueueUnmapMemObject', 'mapped_ptr'): _in(
        LengthSourceKind.CUSTOM, argument='MappedPointerArgument'),
    ('clWaitForEvents', 'event_list'): _in_array('num_events'),
    ('clEnqueueWaitForEvents', 'event_list'): _in_array('num_events'),
    ('clEnqueueMigrateMemObjects', 'mem_objects'): _in_array('num_mem_objects'),
    # The properties of a new object end with the name zero, as those of a command queue.
    ('clCreateSamplerWithProperties', 'sampler_properties'):
        _in(LengthSourceKind.ZERO_TERMINATED_LIST),
    ('clCreateBufferWithProperties', 'properties'): _MEM_PROPERTIES,
    ('clCreateBufferWithProperties', 'host_ptr'): _SVM_OR_HOST_POINTER,
    # Intel's driver adds the value of CL_MEM_FLAGS in the properties to the flags
    # (IntelMemFlags), which tell whether the command reads the memory.
    ('clCreateBufferWithPropertiesINTEL', 'properties'): _MEM_PROPERTIES,
    ('clCreateBufferWithPropertiesINTEL', 'host_ptr'): _SVM_OR_HOST_POINTER,
    # An intermediate language module has the length the application gave.
    ('clCreateProgramWithIL', 'il'): _in_array('length'),
    ('clCreateProgramWithILKHR', 'il'): _in_array('length'),
    ('clCreateProgramWithBuiltInKernels', 'device_list'): _in_array('num_devices'),
    ('clCreateProgramWithBuiltInKernels', 'kernel_names'): _in(LengthSourceKind.NULL_TERMINATED),
    ('clSetProgramSpecializationConstant', 'spec_value'): _in_array('spec_size'),
    ('clCompileProgram', 'device_list'): _in_array('num_devices'),
    ('clCompileProgram', 'options'): _BUILD_OPTIONS,
    ('clCompileProgram', 'input_headers'): _in_array('num_input_headers'),
    # The names of the headers are strings that end with a null character.
    ('clCompileProgram', 'header_include_names'): _in(
        LengthSourceKind.CUSTOM, argument='ArrayOfArrays<char>',
        captured_with=('num_input_headers',)),
    ('clLinkProgram', 'device_list'): _in_array('num_devices'),
    ('clLinkProgram', 'options'): _in(LengthSourceKind.NULL_TERMINATED),
    ('clLinkProgram', 'input_programs'): _in_array('num_input_programs'),
    ('clCreateKernelsInProgram', 'kernels'): _out_array('num_kernels', 'num_kernels_ret'),
    ('clCreateKernelsInProgram', 'num_kernels_ret'): _out(LengthSourceKind.SINGLE_ELEMENT),
    ('clGetKernelSuggestedLocalWorkSize', 'global_work_offset'): _in_array('work_dim'),
    ('clGetKernelSuggestedLocalWorkSize', 'global_work_size'): _in_array('work_dim'),
    ('clGetKernelSuggestedLocalWorkSize', 'suggested_local_work_size'): _out(
        LengthSourceKind.SIBLING_PARAM, length_param='work_dim'),
    ('clGetKernelSuggestedLocalWorkSizeKHR', 'global_work_offset'): _in_array('work_dim'),
    ('clGetKernelSuggestedLocalWorkSizeKHR', 'global_work_size'): _in_array('work_dim'),
    ('clGetKernelSuggestedLocalWorkSizeKHR', 'suggested_local_work_size'): _out(
        LengthSourceKind.SIBLING_PARAM, length_param='work_dim'),
    ('clCreateCommandQueueWithPropertiesKHR', 'properties'):
        _in(LengthSourceKind.ZERO_TERMINATED_LIST),
    ('clCreatePipe', 'properties'): _in(LengthSourceKind.ZERO_TERMINATED_LIST),
    # The size_t values the query is about, such as the local work sizes of an NDRange, held
    # as the bytes the application gave, like the value of a kernel argument.
    ('clGetKernelSubGroupInfo', 'input_value'): _in_array('input_value_size'),
    ('clGetKernelSubGroupInfoKHR', 'input_value'): _in_array('input_value_size'),
    # The properties the queue had before the command changed them.
    ('clSetCommandQueueProperty', 'old_properties'): _out(LengthSourceKind.SINGLE_ELEMENT),
    # The timestamps the driver read.
    ('clGetDeviceAndHostTimer', 'device_timestamp'): _out(LengthSourceKind.SINGLE_ELEMENT),
    ('clGetDeviceAndHostTimer', 'host_timestamp'): _out(LengthSourceKind.SINGLE_ELEMENT),
    ('clGetHostTimer', 'host_timestamp'): _out(LengthSourceKind.SINGLE_ELEMENT),
    # Shared virtual memory: the address of the memory clSVMAlloc allocated, and addresses in
    # it. The application reaches the memory of a coarse-grained allocation only through a
    # map; the unmap holds what it wrote, as the unmap of a memory object does.
    ('clSVMAlloc', RETURN): _out(LengthSourceKind.OPAQUE),
    ('clSVMFree', 'svm_pointer'): _SVM_POINTER,
    ('clSetKernelArgSVMPointer', 'arg_value'): _SVM_POINTER,
    # The value of CL_KERNEL_EXEC_INFO_SVM_PTRS is addresses in shared virtual memory, that of
    # CL_KERNEL_EXEC_INFO_USM_PTRS_INTEL addresses in unified shared memory; that of any other
    # name is bytes.
    ('clSetKernelExecInfo', 'param_value'): _in(
        LengthSourceKind.CUSTOM, argument='KernelExecInfoArgument',
        captured_with=('param_name', 'param_value_size')),
    ('clEnqueueSVMMap', 'svm_ptr'): _SVM_POINTER,
    ('clEnqueueSVMUnmap', 'svm_ptr'): _in(
        LengthSourceKind.CUSTOM, argument='MappedPointerArgument'),
    ('clEnqueueSVMMemFill', 'svm_ptr'): _SVM_POINTER,
    # The command copies the pattern before it returns.
    ('clEnqueueSVMMemFill', 'pattern'): _in_array('pattern_size'),
    ('clEnqueueSVMMigrateMem', 'svm_pointers'): _SVM_POINTERS,
    ('clEnqueueSVMMigrateMem', 'sizes'): _in_array('num_svm_pointers'),
    ('clEnqueueSVMFree', 'svm_pointers'): _SVM_POINTERS,
    # Either address is in shared virtual memory or in the memory of the host, which the
    # recorder tells apart by the allocations it saw; of the memory of the host it copies
    # what the command reads (see recorderWrappersCustom.cpp).
    ('clEnqueueSVMMemcpy', 'dst_ptr'): _SVM_OR_HOST_POINTER,
    ('clEnqueueSVMMemcpy', 'src_ptr'): _SVM_OR_HOST_POINTER,
    # Unified shared memory (USM), which the recorder keeps as it keeps shared virtual memory,
    # and addresses in it. The properties of an allocation are those of a memory object.
    ('clDeviceMemAllocINTEL', 'properties'): _MEM_PROPERTIES,
    ('clDeviceMemAllocINTEL', RETURN): _out(LengthSourceKind.OPAQUE),
    ('clHostMemAllocINTEL', 'properties'): _MEM_PROPERTIES,
    ('clHostMemAllocINTEL', RETURN): _out(LengthSourceKind.OPAQUE),
    ('clSharedMemAllocINTEL', 'properties'): _MEM_PROPERTIES,
    ('clSharedMemAllocINTEL', RETURN): _out(LengthSourceKind.OPAQUE),
    ('clMemFreeINTEL', 'ptr'): _SVM_POINTER,
    ('clMemBlockingFreeINTEL', 'ptr'): _SVM_POINTER,
    # The query takes any address, of which it tells in which allocation it is; applications
    # ask it whether memory of the host is USM.
    ('clGetMemAllocInfoINTEL', 'ptr'): _in(LengthSourceKind.CUSTOM, argument='AddressArgument'),
    ('clSetKernelArgMemPointerINTEL', 'arg_value'): _SVM_POINTER,
    ('clEnqueueMemsetINTEL', 'dst_ptr'): _SVM_POINTER,
    ('clEnqueueMemFillINTEL', 'dst_ptr'): _SVM_POINTER,
    # The command copies the pattern before it returns.
    ('clEnqueueMemFillINTEL', 'pattern'): _in_array('pattern_size'),
    # As those of clEnqueueSVMMemcpy.
    ('clEnqueueMemcpyINTEL', 'dst_ptr'): _SVM_OR_HOST_POINTER,
    ('clEnqueueMemcpyINTEL', 'src_ptr'): _SVM_OR_HOST_POINTER,
    ('clEnqueueMigrateMemINTEL', 'ptr'): _SVM_POINTER,
    ('clEnqueueMemAdviseINTEL', 'ptr'): _SVM_POINTER,
    # The format of the pixels and the description of an image, and the memory the application
    # gives to an image created with CL_MEM_USE_HOST_PTR or CL_MEM_COPY_HOST_PTR, which takes
    # as many bytes as the two say.
    ('clCreateImage', 'image_format'): _IMAGE_FORMAT,
    ('clCreateImage', 'image_desc'): _IMAGE_DESC,
    ('clCreateImage', 'host_ptr'): _svm_or_host(
        'ImageHostMemoryBytes(flags, image_format, image_desc)'),
    ('clCreateImageWithProperties', 'properties'): _MEM_PROPERTIES,
    ('clCreateImageWithProperties', 'image_format'): _IMAGE_FORMAT,
    ('clCreateImageWithProperties', 'image_desc'): _IMAGE_DESC,
    ('clCreateImageWithProperties', 'host_ptr'): _svm_or_host(
        'ImageHostMemoryBytes(flags, image_format, image_desc)'),
    ('clCreateImageWithPropertiesINTEL', 'properties'): _MEM_PROPERTIES,
    ('clCreateImageWithPropertiesINTEL', 'imageFormat'): _IMAGE_FORMAT,
    ('clCreateImageWithPropertiesINTEL', 'imageDesc'): _IMAGE_DESC,
    ('clCreateImageWithPropertiesINTEL', 'hostPtr'): _svm_or_host(
        'ImageHostMemoryBytes(IntelMemFlags(flags, properties), imageFormat, imageDesc)'),
    ('clCreateImage2D', 'image_format'): _IMAGE_FORMAT,
    ('clCreateImage2D', 'host_ptr'): _svm_or_host(
        'ImageHostMemoryBytes(flags, image_format, image_width, image_height, '
        'image_row_pitch)'),
    ('clCreateImage3D', 'image_format'): _IMAGE_FORMAT,
    ('clCreateImage3D', 'host_ptr'): _svm_or_host(
        'ImageHostMemoryBytes(flags, image_format, image_width, image_height, image_depth, '
        'image_row_pitch, image_slice_pitch)'),
    ('clGetSupportedImageFormats', 'image_formats'): _out_array('num_entries',
                                                                'num_image_formats'),
    ('clGetSupportedImageFormats', 'num_image_formats'): _out(LengthSourceKind.SINGLE_ELEMENT),
    # Origins and regions are three coordinates, whatever the dimension of the image, but for
    # the mip level in the origin of a mipmapped 2D image array or 3D image (_image_origin).
    ('clEnqueueCopyImage', 'src_origin'): _image_origin('src_image'),
    ('clEnqueueCopyImage', 'dst_origin'): _image_origin('dst_image'),
    ('clEnqueueCopyImage', 'region'): _in_fixed(3),
    ('clEnqueueCopyImageToBuffer', 'src_origin'): _image_origin('src_image'),
    ('clEnqueueCopyImageToBuffer', 'region'): _in_fixed(3),
    ('clEnqueueCopyBufferToImage', 'dst_origin'): _image_origin('dst_image'),
    ('clEnqueueCopyBufferToImage', 'region'): _in_fixed(3),
    ('clEnqueueCopyBufferRect', 'src_origin'): _in_fixed(3),
    ('clEnqueueCopyBufferRect', 'dst_origin'): _in_fixed(3),
    ('clEnqueueCopyBufferRect', 'region'): _in_fixed(3),
    # Four components of 32 bits, whatever the format of the image.
    ('clEnqueueFillImage', 'fill_color'): _in_fixed(16),
    ('clEnqueueFillImage', 'origin'): _image_origin('image'),
    ('clEnqueueFillImage', 'region'): _in_fixed(3),
    # cl_khr_gl_sharing. The properties of an OpenCL context name the OpenGL context whose
    # devices the query returns.
    ('clGetGLContextInfoKHR', 'properties'): _CONTEXT_PROPERTIES,
    # The kind and the name of the OpenGL object a memory object was created from.
    ('clGetGLObjectInfo', 'gl_object_type'): _out(LengthSourceKind.SINGLE_ELEMENT),
    ('clGetGLObjectInfo', 'gl_object_name'): _out(LengthSourceKind.SINGLE_ELEMENT),
    ('clEnqueueAcquireGLObjects', 'mem_objects'): _in_array('num_objects'),
    ('clEnqueueReleaseGLObjects', 'mem_objects'): _in_array('num_objects'),
    # cl_khr_external_memory: the memory objects another API shares with OpenCL.
    ('clEnqueueAcquireExternalMemObjectsKHR', 'mem_objects'): _in_array('num_mem_objects'),
    ('clEnqueueReleaseExternalMemObjectsKHR', 'mem_objects'): _in_array('num_mem_objects'),
    # cl_khr_semaphore and cl_khr_external_semaphore.
    ('clCreateSemaphoreWithPropertiesKHR', 'sema_props'): _SEMAPHORE_PROPERTIES,
    ('clEnqueueWaitSemaphoresKHR', 'sema_objects'): _in_array('num_sema_objects'),
    ('clEnqueueWaitSemaphoresKHR', 'sema_payload_list'): _in_array('num_sema_objects'),
    ('clEnqueueSignalSemaphoresKHR', 'sema_objects'): _in_array('num_sema_objects'),
    ('clEnqueueSignalSemaphoresKHR', 'sema_payload_list'): _in_array('num_sema_objects'),
    # The handle the command exports means nothing outside the process; another API imports it
    # by the key of the command (see externalHandleService.h).
    ('clGetSemaphoreHandleForTypeKHR', 'handle_ptr'): _out(
        LengthSourceKind.CUSTOM, argument='ExportedHandleArgument',
        captured_with=('handle_size',)),
    ('clGetSemaphoreHandleForTypeKHR', 'handle_size_ret'): _out(LengthSourceKind.SINGLE_ELEMENT),
}


def _rule(command: Command, param: Parameter, info_query_commands: frozenset[str],
          ) -> PointerMetadata | None:
    """Metadata of a parameter that follows a naming convention of the API, or None."""
    if param.is_callback:
        return _in(LengthSourceKind.CALLBACK)
    index = command.params.index(param)
    if (param.name == 'user_data' and param.type == 'void*' and index > 0
            and command.params[index - 1].is_callback):
        # Passed back to the callback unread.
        return _in(LengthSourceKind.OPAQUE)
    if param.name == 'errcode_ret' and param.type == 'cl_int*':
        return _out(LengthSourceKind.SINGLE_ELEMENT, written_on_failure=True)
    if (param.name == 'event_wait_list' and param.type == 'const cl_event*'
            and command.param('num_events_in_wait_list') is not None):
        return _in_array('num_events_in_wait_list')
    if param.name == 'event' and param.type == 'cl_event*':
        return _out(LengthSourceKind.SINGLE_ELEMENT)
    if command.name in info_query_commands:
        if param.name == 'param_value' and param.type == 'void*':
            return _out(LengthSourceKind.INFO_QUERY, length_param='param_value_size',
                        count_param='param_value_size_ret')
        if param.name == 'param_value_size_ret' and param.type == 'size_t*':
            return _out(LengthSourceKind.SINGLE_ELEMENT)
    return None


def pointer_metadata(command: Command, info_query_commands: frozenset[str],
                     pointer_params: dict[tuple[str, str], PointerMetadata] | None = None,
                     ) -> dict[str, PointerMetadata]:
    """Metadata of the pointer parameters of `command` that have any, by parameter name.

    `info_query_commands` are the commands whose information queries are described (see
    info_query_metadata.py).
    """
    if pointer_params is None:
        pointer_params = POINTER_PARAMS
    resolved = {}
    for param in command.params:
        if not param.is_pointer:
            continue
        metadata = pointer_params.get((command.name, param.name))
        if metadata is None:
            metadata = _rule(command, param, info_query_commands)
        if metadata is not None:
            resolved[param.name] = metadata
    return resolved


def consumed_params(metadata: dict[str, PointerMetadata]) -> frozenset[str]:
    """Parameters of a command that another parameter's argument captures."""
    return frozenset(name for entry in metadata.values() for name in entry.consumes)


def _check_entry(command: Command, param: Parameter, metadata: PointerMetadata) -> None:
    where = f'{command.name}.{param.name}'
    if not param.is_pointer:
        raise PointerMetadataError(f'{where} is not a pointer')
    if metadata.direction == PointerDirection.OUT and param.is_const:
        raise PointerMetadataError(f'{where} points to const data, which no command writes')

    def sibling(name: str | None, what: str, pointer: bool) -> None:
        other = command.param(name) if name is not None else None
        if other is None or other is param:
            raise PointerMetadataError(f'{where}: {what} {name!r} is not another parameter of '
                                       f'{command.name}')
        if other.is_pointer != pointer:
            raise PointerMetadataError(
                f'{where}: {what} {name!r} must {"" if pointer else "not "}be a pointer')

    if metadata.kind == LengthSourceKind.FIXED_COUNT:
        if metadata.direction != PointerDirection.IN or not metadata.count or metadata.count < 0:
            raise PointerMetadataError(f'{where}: only a pointer the command reads has a fixed '
                                       f'count, which is positive')
    elif metadata.count is not None:
        raise PointerMetadataError(f'{where}: only a fixed count pointer has a count')
    if metadata.image is not None:
        if metadata.kind != LengthSourceKind.FIXED_COUNT or metadata.count != 3:
            raise PointerMetadataError(f'{where}: only an origin of three coordinates has an '
                                       f'image')
        image = command.param(metadata.image)
        if image is None or image.type != 'cl_mem':
            raise PointerMetadataError(f'{where}: image {metadata.image!r} is not a memory '
                                       f'object parameter of {command.name}')
    counted = metadata.kind in (LengthSourceKind.SIBLING_PARAM, LengthSourceKind.INFO_QUERY)
    reported = counted and metadata.direction == PointerDirection.OUT and (
        metadata.kind == LengthSourceKind.INFO_QUERY or metadata.count_param is not None)
    if counted:
        sibling(metadata.length_param, 'length parameter', pointer=False)
    elif metadata.length_param is not None:
        raise PointerMetadataError(f'{where}: a {metadata.kind} pointer has no length parameter')
    if reported:
        sibling(metadata.count_param, 'count parameter', pointer=True)
    elif metadata.count_param is not None:
        raise PointerMetadataError(f'{where}: only a command that writes an array reports a '
                                   f'count')
    if metadata.condition is not None and not (
            metadata.kind == LengthSourceKind.SIBLING_PARAM
            and metadata.direction == PointerDirection.IN):
        raise PointerMetadataError(f'{where}: only an array the command reads has a condition')
    if metadata.kind == LengthSourceKind.CUSTOM:
        if not metadata.argument:
            raise PointerMetadataError(f'{where}: a custom pointer names its argument class')
        for name in metadata.captured_with:
            if command.param(name) in (None, param):
                raise PointerMetadataError(f'{where}: {name!r} is not another parameter of '
                                           f'{command.name}')
        if not set(metadata.consumes) <= set(metadata.captured_with):
            raise PointerMetadataError(f'{where}: a consumed parameter must be captured with '
                                       f'the pointer')
        if metadata.bytes_read is not None and (metadata.argument != 'SvmOrHostPointerArgument'
                                                or metadata.captured_with):
            raise PointerMetadataError(f'{where}: only an SvmOrHostPointerArgument captured '
                                       f'with nothing else tells the bytes it reads')
        if metadata.external_handles and metadata.direction != PointerDirection.IN:
            raise PointerMetadataError(f'{where}: only properties the command reads hold '
                                       f'external handles')
    elif (metadata.argument or metadata.captured_with or metadata.consumes or metadata.handles
          or metadata.external_handles or metadata.bytes_read is not None):
        raise PointerMetadataError(f'{where}: only a custom pointer has an argument class')


def check_pointer_metadata(
    registry: Registry,
    pointer_params: dict[tuple[str, str], PointerMetadata] | None = None,
) -> None:
    """Raise PointerMetadataError if an entry does not fit the command it is for."""
    if pointer_params is None:
        pointer_params = POINTER_PARAMS
    commands = {command.name: command for command in registry.commands}
    for (command_name, param_name), metadata in pointer_params.items():
        command = commands.get(command_name)
        if command is None:
            raise PointerMetadataError(f'{command_name} is not a command of the registry')
        if param_name == RETURN:
            if not command.return_value.pointer_depth:
                raise PointerMetadataError(f'{command_name} does not return a pointer')
            if (metadata.direction, metadata.kind) != (PointerDirection.OUT,
                                                       LengthSourceKind.OPAQUE):
                raise PointerMetadataError(f'{command_name}: a returned pointer is captured '
                                           f'as its value only')
            continue
        param = command.param(param_name)
        if param is None:
            raise PointerMetadataError(f'{command_name} has no parameter {param_name!r}')
        _check_entry(command, param, metadata)

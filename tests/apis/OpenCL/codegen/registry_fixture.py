# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# A small registry in the format of cl.xml, containing one instance of every declaration
# shape the parser supports, for tests that should not depend on the real registry, and a
# supplementary registry to merge with it.

import sys
import xml.etree.ElementTree as ET
from pathlib import Path

CODEGEN_DIR = Path(__file__).resolve().parents[4] / 'apis' / 'OpenCL' / 'codegen'
sys.path.insert(0, str(CODEGEN_DIR))

from command_exclusion import CommandSelection, select_commands
from command_routing import CustomRoute, DriverKey, FirstHandle, command_routes
from command_support import CommandCapture, resolve_command_support
from intermediates import Registry
from intermediates_creator import build_registry

REGISTRY_XML = """<?xml version="1.0" encoding="UTF-8"?>
<registry>
    <comment>Test registry</comment>
    <types>
        <comment>Headers and external types</comment>
        <type category="include" name="stdint">#include &lt;stdint.h&gt;</type>
        <type category="include" name="d3d10.h">#include &lt;d3d10.h&gt;</type>
        <type category="include" name="va/va.h">#include &lt;va/va.h&gt;</type>
        <type category="include" name="ID3D10Buffer" requires="d3d10.h"/>
        <type category="include" name="VASurfaceID" requires="va/va.h"/>
        <type category="basetype" requires="CL/cl_platform.h" name="void"/>
        <type category="basetype" requires="CL/cl_platform.h" name="char"/>
        <type category="basetype" requires="CL/cl_platform.h" name="size_t"/>
        <type category="basetype" requires="CL/cl_platform.h" name="int32_t"/>
        <type category="basetype" requires="CL/cl_platform.h" name="uint32_t"/>
        <type category="basetype" requires="CL/cl_platform.h" name="uint64_t"/>
        <type category="define" requires="stdint">typedef <type>int32_t</type>  <name>cl_int</name> __attribute__((aligned(4)));</type>
        <type category="define" requires="stdint">typedef <type>uint32_t</type> <name>cl_uint</name> __attribute__((aligned(4)));</type>
        <type category="define" requires="stdint">typedef <type>uint64_t</type> <name>cl_ulong</name> __attribute__((aligned(8)));</type>
        <type category="define">typedef <type>cl_ulong</type>         <name>cl_bitfield</name>;</type>
        <type category="define">typedef <type>cl_bitfield</type>      <name>cl_mem_flags</name>;</type>
        <type category="define">typedef <type>cl_uint</type>          <name>cl_mem_object_type</name>;</type>
        <type category="define">typedef <type>void</type>*            <name>CLeglImageKHR</name>;</type>
        <type category="define">typedef struct _cl_context *          <name>cl_context</name>;</type>
        <type category="define">typedef struct _cl_mem *              <name>cl_mem</name>;</type>
        <type category="define">typedef struct _cl_command_queue*     <name>cl_command_queue</name>;</type>
        <type category="define">typedef struct _cl_icd_dispatch <name>cl_icd_dispatch</name>;</type>
        <type category="define">#define <name>CL_MAKE_VERSION</name>(major, minor) (((major) &lt;&lt; 22) | (minor))</type>
        <type category="define" name="CL_TAG" comment="Conditional macro">
#if INTPTR_MAX == INT32_MAX
#define CL_TAG 1
#else
#define CL_TAG 2
#endif
        </type>
        <type category="struct" name="cl_image_desc">
            <member><type>cl_mem_object_type</type>  <name>image_type</name></member>
            <member><type>size_t</type>              <name>image_width</name></member>
            <member>const <type>void</type>*         <name>host_data</name></member>
            <member><type>char</type> <name>name</name>[<enum>CL_NAME_SIZE</enum>]</member>
            <member>union {
        cl_mem buffer;
        cl_mem mem_object;
    }</member>
        </type>
        <type category="struct" name="cl_d3d10_info">
            <member><type>ID3D10Buffer</type>*  <name>resource</name></member>
        </type>
    </types>

    <enums name="Constants" vendor="Khronos" comment="Miscellaneous constants">
        <enum value="64" name="CL_NAME_SIZE"/>
    </enums>
    <enums start="0" end="-999" name="ErrorCodes.0" vendor="Khronos" comment="Error codes">
        <enum value="0" name="CL_SUCCESS"/>
        <enum value="-34" name="CL_INVALID_CONTEXT"/>
        <enum value="-36" name="CL_INVALID_COMMAND_QUEUE"/>
        <enum value="-59" name="CL_INVALID_OPERATION" comment="Unsupported operation"/>
            <unused start="-60" end="-999"/>
    </enums>
    <enums name="cl_mem_flags" vendor="Khronos" type="bitmask">
        <enum bitpos="0" name="CL_MEM_READ_WRITE"/>
        <enum bitpos="3" name="CL_MEM_USE_HOST_PTR"/>
            <unused start="4" end="63"/>
    </enums>

    <commands>
        <command suffix="CL_API_SUFFIX__VERSION_1_0">
            <proto><type>cl_context</type>                    <name>clCreateContext</name></proto>
            <param>const <type>cl_uint</type>*                <name>properties</name></param>
            <param>void (CL_CALLBACK*                         <name>pfn_notify</name>)(const char* errinfo, const void* private_info, size_t cb, void* user_data)</param>
            <param><type>void</type>*                         <name>user_data</name></param>
            <param><type>cl_int</type>*                       <name>errcode_ret</name></param>
        </command>
        <command suffix="CL_API_SUFFIX__VERSION_1_0">
            <proto><type>cl_int</type>                        <name>clReleaseContext</name></proto>
            <param><type>cl_context</type>                    <name>context</name></param>
        </command>
        <command suffix="CL_API_SUFFIX__VERSION_1_0">
            <proto><type>cl_mem</type>                        <name>clCreateImage</name></proto>
            <param><type>cl_context</type>                    <name>context</name></param>
            <param><type>cl_mem_flags</type>                  <name>flags</name></param>
            <param>const <type>cl_image_desc</type>*          <name>image_desc</name></param>
            <param>const <type>char</type>**                  <name>names</name></param>
            <param><type>cl_int</type>*                       <name>errcode_ret</name></param>
        </command>
        <command prefix="CL_API_PREFIX__VERSION_1_1_DEPRECATED" suffix="CL_API_SUFFIX__VERSION_1_1_DEPRECATED">
            <proto><type>cl_int</type> <name>clUnloadCompiler</name></proto>
        </command>
        <command prefix="CL_API_PREFIX__VERSION_1_1_DEPRECATED" suffix="CL_API_SUFFIX__VERSION_1_1_DEPRECATED">
            <proto><type>void</type>*  <name>clGetExtensionFunctionAddress</name></proto>
            <param>const <type>char</type>*                   <name>func_name</name></param>
        </command>
        <command suffix="CL_API_SUFFIX__VERSION_1_2">
            <proto><type>void</type>*  <name>clGetExtensionFunctionAddressForPlatform</name></proto>
            <param><type>cl_context</type>                    <name>platform</name></param>
            <param>const <type>char</type>*                   <name>func_name</name></param>
        </command>
        <command suffix="CL_API_SUFFIX__VERSION_2_0">
            <proto><type>cl_int</type>                        <name>clEnqueueSVMFree</name></proto>
            <param><type>cl_command_queue</type>              <name>command_queue</name></param>
            <param><type>cl_uint</type>                       <name>num_svm_pointers</name></param>
            <param><type>void</type>*                         <name>svm_pointers</name>[]</param>
            <param>void (CL_CALLBACK*                         <name>pfn_free_func</name>)(cl_command_queue queue, cl_uint num_svm_pointers, void * svm_pointers[], void *user_data)</param>
            <param><type>void</type>*                         <name>user_data</name></param>
        </command>
        <command suffix="CL_API_SUFFIX__VERSION_2_0">
            <proto><type>void</type>                          <name>clSVMFree</name></proto>
            <param><type>cl_context</type>                    <name>context</name></param>
            <param><type>void</type>*                         <name>svm_pointer</name></param>
        </command>
        <command suffix="CL_API_SUFFIX__VERSION_2_0">
            <proto><type>void</type>*                         <name>clSVMAlloc</name></proto>
            <param><type>cl_context</type>                    <name>context</name></param>
            <param><type>size_t</type>                        <name>size</name></param>
        </command>
        <command>
            <proto><type>cl_mem</type>                        <name>clCreateFromD3D10BufferKHR</name></proto>
            <param><type>cl_context</type>                    <name>context</name></param>
            <param><type>ID3D10Buffer</type>*                 <name>resource</name></param>
            <param><type>cl_int</type>*                       <name>errcode_ret</name></param>
        </command>
        <command>
            <proto><type>cl_int</type>                        <name>clGetDeviceIDsFromD3D10KHR</name></proto>
            <param><type>cl_context</type>                    <name>context</name></param>
        </command>
        <command>
            <proto><type>cl_mem</type>                        <name>clCreateFromVA_APIMediaSurfaceINTEL</name></proto>
            <param><type>cl_context</type>                    <name>context</name></param>
            <param><type>VASurfaceID</type>*                  <name>surface</name></param>
            <param><type>cl_int</type>*                       <name>errcode_ret</name></param>
        </command>
        <command>
            <proto><type>cl_int</type>                        <name>clUpdateMutableCommandsKHR</name></proto>
            <param><type>cl_command_queue</type>              <name>command_queue</name></param>
        </command>
        <command>
            <proto><type>cl_mem</type>                        <name>clCreateFromEGLImageKHR</name></proto>
            <param><type>cl_context</type>                    <name>context</name></param>
            <param><type>CLeglImageKHR</type>                 <name>image</name></param>
            <param><type>cl_int</type>*                       <name>errcode_ret</name></param>
        </command>
    </commands>

    <feature api="opencl" name="CL_VERSION_1_0" number="1.0" comment="Core">
        <require>
            <type name="cl_context"/>
        </require>
        <require comment="cl_mem_flags">
            <enum name="CL_MEM_READ_WRITE"/>
            <enum name="CL_MEM_USE_HOST_PTR"/>
        </require>
        <require>
            <command name="clCreateContext"/>
            <command name="clReleaseContext"/>
            <command name="clCreateImage"/>
            <command name="clUnloadCompiler"/>
            <command name="clGetExtensionFunctionAddress"/>
        </require>
    </feature>
    <feature api="opencl" name="CL_VERSION_2_0" number="2.0" comment="Core">
        <require>
            <command name="clGetExtensionFunctionAddressForPlatform"/>
            <command name="clEnqueueSVMFree"/>
            <command name="clSVMFree"/>
            <command name="clSVMAlloc"/>
        </require>
    </feature>

    <extensions>
        <extension name="cl_khr_d3d10_sharing" revision="1.0.0" supported="opencl" ratified="opencl">
            <require>
                <type name="cl_d3d10_info"/>
            </require>
            <require condition="defined(_WIN32)">
                <command name="clCreateFromD3D10BufferKHR"/>
                <command name="clGetDeviceIDsFromD3D10KHR"/>
            </require>
        </extension>
        <extension name="cl_intel_va_api_media_sharing" revision="0.0.0" supported="opencl">
            <require>
                <command name="clCreateFromVA_APIMediaSurfaceINTEL"/>
            </require>
        </extension>
        <extension name="cl_khr_command_buffer_mutable_dispatch" revision="0.9.5" supported="opencl" depends="cl_khr_command_buffer" experimental="true">
            <require>
                <command name="clUpdateMutableCommandsKHR"/>
            </require>
        </extension>
        <extension name="cl_khr_egl_image" revision="1.0.0" supported="opencl" promotedto="CL_VERSION_9_9">
            <require>
                <command name="clCreateFromEGLImageKHR"/>
            </require>
        </extension>
        <extension name="cl_khr_fp64" revision="1.0.0" supported="opencl">
            <require comment="cl_device_info">
                <enum name="CL_NAME_SIZE"/>
            </require>
        </extension>
    </extensions>
</registry>
"""


SUPPLEMENTARY_NAME = 'supplementary_test.xml'

SUPPLEMENTARY_XML = """<?xml version="1.0" encoding="UTF-8"?>
<registry>
    <comment>Test supplementary registry</comment>
    <types>
        <type category="define">typedef <type>cl_uint</type> <name>cl_barrier_type_test</name>;</type>
        <type category="define">typedef <type>void</type>* <name>cl_barrier_data_test</name>;</type>
        <type category="define">typedef struct _cl_token_test* <name>cl_token_test</name>;</type>
        <type category="define">typedef struct _cl_token_table_test <name>cl_token_table_test</name>;</type>
        <type category="struct" name="cl_barrier_test">
            <member><type>cl_barrier_data_test</type> <name>data</name></member>
            <member><type>cl_barrier_type_test</type> <name>type</name></member>
        </type>
    </types>

    <enums name="cl_barrier_type_test" vendor="Test" comment="Barrier types">
        <enum value="0x1" name="CL_BARRIER_ACQUIRE_TEST"/>
        <enum bitpos="2" name="CL_BARRIER_FLUSH_TEST"/>
    </enums>

    <commands>
        <command>
            <proto><type>cl_int</type> <name>clEnqueueBarrierTEST</name></proto>
            <param><type>cl_command_queue</type> <name>command_queue</name></param>
            <param>const <type>cl_barrier_test</type>* <name>barriers</name></param>
        </command>
        <command>
            <proto><type>cl_mem</type> <name>clWaitForQueuesTEST</name></proto>
            <param><type>cl_uint</type> <name>num_queues</name></param>
            <param>const <type>cl_command_queue</type>* <name>queues</name></param>
            <param><type>cl_int</type>* <name>errcode_ret</name></param>
        </command>
    </commands>

    <extensions>
        <extension name="cl_test_barrier" supported="opencl">
            <require>
                <type name="cl_barrier_test"/>
            </require>
            <require>
                <command name="clEnqueueBarrierTEST"/>
                <command name="clWaitForQueuesTEST"/>
            </require>
        </extension>
    </extensions>
</registry>
"""

# The supplementary registry with two more commands, built around a handle that is not an
# OpenCL object and a callback declared without the calling convention macro.
SUPPLEMENTARY_WITH_TOKENS_XML = SUPPLEMENTARY_XML.replace("""    </commands>
""", """        <command>
            <proto><type>cl_int</type> <name>clCreateTokenTEST</name></proto>
            <param><type>cl_context</type> <name>context</name></param>
            <param>void (*<name>notify</name>)(cl_barrier_type_test type, void *user_data)</param>
            <param><type>cl_token_test</type>* <name>token</name></param>
        </command>
        <command>
            <proto><type>cl_int</type> <name>clReleaseTokenTEST</name></proto>
            <param><type>cl_token_test</type> <name>token</name></param>
        </command>
    </commands>
""").replace("""                <command name="clWaitForQueuesTEST"/>
""", """                <command name="clWaitForQueuesTEST"/>
                <command name="clCreateTokenTEST"/>
                <command name="clReleaseTokenTEST"/>
""")

# The registry with an extension whose commands are the entry points of a layer.
REGISTRY_WITH_LAYER_XML = REGISTRY_XML.replace("""    </commands>
""", """        <command>
            <proto><type>cl_int</type> <name>clGetLayerInfoTEST</name></proto>
            <param><type>cl_uint</type> <name>param_name</name></param>
        </command>
        <command>
            <proto><type>cl_int</type> <name>clInitLayerTEST</name></proto>
            <param><type>cl_uint</type> <name>num_entries</name></param>
            <param>const <type>cl_icd_dispatch</type>* <name>target_dispatch</name></param>
        </command>
    </commands>
""").replace("""    <extensions>
""", """    <extensions>
        <extension name="cl_test_layer" revision="1.0.0" supported="opencl">
            <require>
                <command name="clGetLayerInfoTEST"/>
                <command name="clInitLayerTEST"/>
            </require>
        </extension>
""")

# The registry with core commands of the shapes that capture metadata describes: an
# information query, and a command with a buffer, a wait list and an event.
REGISTRY_WITH_CAPTURE_XML = REGISTRY_XML.replace("""    </commands>
""", """        <command suffix="CL_API_SUFFIX__VERSION_2_0">
            <proto><type>cl_int</type> <name>clGetContextInfo</name></proto>
            <param><type>cl_context</type> <name>context</name></param>
            <param><type>cl_uint</type> <name>param_name</name></param>
            <param><type>size_t</type> <name>param_value_size</name></param>
            <param><type>void</type>* <name>param_value</name></param>
            <param><type>size_t</type>* <name>param_value_size_ret</name></param>
        </command>
        <command suffix="CL_API_SUFFIX__VERSION_2_0">
            <proto><type>cl_int</type> <name>clEnqueueWriteBuffer</name></proto>
            <param><type>cl_command_queue</type> <name>command_queue</name></param>
            <param><type>cl_mem</type> <name>buffer</name></param>
            <param><type>size_t</type> <name>size</name></param>
            <param>const <type>void</type>* <name>ptr</name></param>
            <param><type>cl_uint</type> <name>num_events_in_wait_list</name></param>
            <param>const <type>cl_event</type>* <name>event_wait_list</name></param>
            <param><type>cl_event</type>* <name>event</name></param>
        </command>
    </commands>
""", 1).replace("""            <command name="clSVMAlloc"/>
""", """            <command name="clSVMAlloc"/>
            <command name="clGetContextInfo"/>
            <command name="clEnqueueWriteBuffer"/>
""").replace("""        <type category="define">typedef struct _cl_icd_dispatch""",
             """        <type category="define">typedef struct _cl_event* <name>cl_event</name>;</type>
        <type category="define">typedef struct _cl_icd_dispatch""")

# Rules standing in for those of command_exclusion.py, command_routing.py and
# generator_cl_layer.py, which name commands and extensions of the real registry.
EXCLUDED_EXTENSIONS = {'cl_khr_egl_image': 'Left out for the test.'}
CUSTOM_DRIVER_KEYS = {'clWaitForQueuesTEST': FirstHandle(array='queues', count='num_queues')}
LIBRARY_COMMANDS = {
    'clCreateContext': 'Takes no object in this registry.',
    'clGetExtensionFunctionAddress': 'Names no platform.',
    'clUnloadCompiler': 'Takes no arguments.',
}
INVALID_OBJECT_ERRORS = {
    'cl_command_queue': 'CL_INVALID_COMMAND_QUEUE',
    'cl_context': 'CL_INVALID_CONTEXT',
}
NON_OPENCL_HANDLES = frozenset({'cl_token_test'})
# Standing in for the commands generator_recorder.py lists as having hand-written wrappers.
CUSTOM_WRAPPER_COMMANDS = frozenset({'clGetExtensionFunctionAddress',
                                     'clGetExtensionFunctionAddressForPlatform'})
# Standing in for the commands generator_recorder.py lists as giving the driver callbacks of the
# application, for the wrappers CUSTOM_WRAPPER_COMMANDS leaves generated.
APPLICATION_CALLBACKS = {
    'clCreateContext': ('Repeatedly', 'KeptWithContext({result})'),
    'clEnqueueSVMFree': ('Once', 'Taken({result} == CL_SUCCESS)'),
}
# For a registry built with REGISTRY_WITH_LAYER_XML.
LAYER_EXTENSION = 'cl_test_layer'
LAYER_ENTRY_POINTS = frozenset({'clGetLayerInfoTEST', 'clInitLayerTEST'})
# For a registry built with SUPPLEMENTARY_WITH_TOKENS_XML.
TOKEN_DISPATCH_CUSTOM_COMMANDS = {
    'clCreateTokenTEST': 'Returns a token.',
    'clReleaseTokenTEST': 'Takes a token only.',
}
TOKEN_UNWRAPPED_CALLBACKS = {'clCreateTokenTEST': 'Takes no user data.'}


def parse_xml(xml_text: str = REGISTRY_XML) -> ET.Element:
    return ET.fromstring(xml_text)


def build_test_registry(supplementary_xml: str | None = None,
                        registry_xml: str = REGISTRY_XML) -> Registry:
    """Build the test registry, or the one of `registry_xml`, merged with
    `supplementary_xml` if given."""
    supplementary = []
    if supplementary_xml is not None:
        supplementary.append((SUPPLEMENTARY_NAME, parse_xml(supplementary_xml)))
    return build_registry(parse_xml(registry_xml), supplementary)


def select_test_commands(registry: Registry, with_layer: bool = False) -> CommandSelection:
    """Select the commands of a registry, leaving out the entry points of the layer if
    `with_layer` is set, for a registry built with REGISTRY_WITH_LAYER_XML."""
    excluded = dict(EXCLUDED_EXTENSIONS)
    if with_layer:
        excluded[LAYER_EXTENSION] = 'Entry points of the layer.'
    return select_commands(registry, excluded)


def capture_test_commands(registry: Registry, selection: CommandSelection,
                          **metadata) -> dict[str, CommandCapture]:
    """Derive how the intercepted commands of a registry are captured, from the metadata
    tables given and from no others."""
    tables = {'supported_extensions': frozenset(), 'supported_commands': frozenset(),
              'pointer_params': {}, 'roles': {}, 'info_queries': {}, 'gl_object_params': {}}
    return resolve_command_support(registry, selection.intercepted, **{**tables, **metadata})


def route_test_commands(registry: Registry, selection: CommandSelection,
                        with_tokens: bool = False,
                        ) -> dict[str, DriverKey | CustomRoute | None]:
    """Route the intercepted commands of a registry built with SUPPLEMENTARY_XML, or with
    SUPPLEMENTARY_WITH_TOKENS_XML if `with_tokens` is set."""
    return command_routes(selection.intercepted, registry, CUSTOM_DRIVER_KEYS,
                          LIBRARY_COMMANDS, INVALID_OBJECT_ERRORS,
                          TOKEN_DISPATCH_CUSTOM_COMMANDS if with_tokens else {},
                          NON_OPENCL_HANDLES)

# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# A small specification in the shape of input.json, with the cases the creator and the
# capture rules distinguish, for the tests that need no fetched specification.

import copy
import sys
from pathlib import Path
from typing import Any

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / 'apis' / 'LevelZero' / 'codegen'))

from intermediates import Registry  # noqa: E402
from intermediates_creator import build_registry  # noqa: E402

TAGS = {'$OneApi': "'oneAPI'", '$r': 'zer', '$s': 'zes', '$t': 'zet', '$x': 'ze'}


def _param(type_name: str, name: str, desc: str) -> dict[str, str]:
    return {'type': type_name, 'name': name, 'desc': desc}


def _function(class_name: str, name: str, params: list[dict[str, str]],
              **extra: Any) -> dict[str, Any]:
    return {'type': 'function', 'class': class_name, 'name': name, 'params': params,
            'return_type': 'ze_result_t', 'version': '1.0', **extra}


def _stype_and_pnext(init: str, *, output: bool = False) -> list[dict[str, str]]:
    return [
        {'type': '$x_structure_type_t', 'name': 'stype', 'desc': '[in] type of this structure',
         'init': init},
        {'type': 'void*' if output else 'const void*', 'name': 'pNext',
         'desc': '[in][optional] must be null or a pointer to an extension-specific structure',
         'init': 'nullptr'},
    ]


CORE_OBJECTS: list[dict[str, Any]] = [
    {'type': 'header', 'desc': 'common types', 'ordinal': 0, 'version': '1.0'},
    {'type': 'macro', 'name': '$X_APICALL', 'value': '__cdecl', 'condition': 'defined(_WIN32)',
     'altvalue': '', 'desc': 'Calling convention'},
    {'type': 'macro', 'name': '$X_APICALL', 'value': '', 'desc': 'Calling convention'},
    {'type': 'macro', 'name': '$X_MAX_NAME', 'value': '256', 'desc': 'Name size'},
    {'type': 'typedef', 'name': '$x_bool_t', 'value': 'uint8_t', 'desc': 'boolean'},
    {'type': 'handle', 'name': '$x_context_handle_t', 'class': '$xContext', 'desc': 'context'},
    {'type': 'handle', 'name': '$x_device_handle_t', 'class': '$xDevice', 'desc': 'device'},
    {'type': 'handle', 'name': '$x_module_handle_t', 'class': '$xModule', 'desc': 'module'},
    {'type': 'enum', 'name': '$x_result_t', 'desc': 'results',
     'etors': [{'name': '$X_RESULT_SUCCESS', 'value': '0', 'desc': 'success'}]},
    {'type': 'enum', 'name': '$x_structure_type_t', 'desc': 'structure types', 'etors': [
        {'name': '$X_STRUCTURE_TYPE_MODULE_DESC', 'value': '0x1', 'desc': '$x_module_desc_t'},
        {'name': '$X_STRUCTURE_TYPE_DEVICE_PROPERTIES', 'value': '0x2',
         'desc': '$x_device_properties_t'},
        {'name': '$X_STRUCTURE_TYPE_DEVICE_PROPERTIES_1_2', 'value': '0x3',
         'desc': '$x_device_properties_t'},
        {'name': '$X_STRUCTURE_TYPE_RENAMED_EXT_DESC', 'value': '0x4',
         'desc': '$x_renamed_ext_desc_t'},
    ]},
    {'type': 'enum', 'name': '$x_device_property_flags_t', 'desc': 'flags', 'etors': [
        {'name': '$X_DEVICE_PROPERTY_FLAG_INTEGRATED', 'value': '$X_BIT(0)', 'desc': 'flag'}]},
    {'type': 'struct', 'name': '$x_base_desc_t', 'desc': 'base',
     'members': [{'type': '$x_structure_type_t', 'name': 'stype', 'desc': '[in] stype'},
                 {'type': 'const void*', 'name': 'pNext', 'desc': '[in][optional] chain'}]},
    {'type': 'struct', 'name': '$x_module_desc_t', 'base': '$x_base_desc_t', 'class': '$xModule',
     'desc': 'module descriptor', 'members': [
         *_stype_and_pnext('$X_STRUCTURE_TYPE_MODULE_DESC'),
         {'type': 'size_t', 'name': 'inputSize', 'desc': '[in] size of the input'},
         {'type': 'const uint8_t*', 'name': 'pInputModule', 'desc': '[in] input module'},
         {'type': 'const char*', 'name': 'pBuildFlags', 'desc': '[in][optional] build flags'},
     ]},
    {'type': 'struct', 'name': '$x_device_properties_t', 'base': '$x_base_desc_t',
     'desc': 'device properties', 'members': [
         *_stype_and_pnext('$X_STRUCTURE_TYPE_DEVICE_PROPERTIES', output=True),
         {'type': '$x_device_property_flags_t', 'name': 'flags', 'desc': '[out] flags'},
         {'type': 'char', 'name': 'name[$X_MAX_NAME]', 'desc': '[out] device name'},
     ]},
    # Its stype is initialized with a value that the structure type enumeration names
    # differently.
    {'type': 'struct', 'name': '$x_renamed_ext_desc_t', 'base': '$x_base_desc_t',
     'desc': 'renamed', 'members': [*_stype_and_pnext('$X_STRUCTURE_TYPE_EXT_RENAMED_DESC')]},
    {'type': 'struct', 'name': '$x_numbers_t', 'desc': 'numbers', 'members': [
        {'type': 'uint32_t', 'name': 'x', 'desc': '[out] x'},
        {'type': 'float', 'name': 'y', 'desc': '[out] y'}]},
    {'type': 'union', 'name': '$x_value_t', 'desc': 'value', 'members': [
        {'type': 'uint32_t', 'name': 'ui32', 'desc': '[out] value'},
        {'type': '$x_numbers_t', 'name': 'numbers', 'desc': '[out] numbers'}]},
    {'type': 'union', 'name': '$x_pointer_value_t', 'desc': 'value', 'members': [
        {'type': 'uint32_t', 'name': 'ui32', 'desc': '[out] value'},
        {'type': 'void*', 'name': 'ptr', 'desc': '[out] pointer'}]},
    {'type': 'callback', 'name': '$x_callback_t', 'returntype': 'void',
     'params': [_param('void*', 'pUserData', '[in] user data')], 'desc': 'callback'},
    {'type': 'class', 'name': '$xContext', 'desc': 'wrapper', 'members': []},
    {'type': 'env', 'name': '$X_AFFINITY_MASK', 'desc': 'mask', 'values': 'Hex String'},

    _function('$xDevice', 'Get', [
        _param('$x_context_handle_t', 'hContext', '[in] context'),
        _param('uint32_t*', 'pCount', '[in,out] count'),
        _param('$x_device_handle_t*', 'phDevices',
               '[in,out][optional][range(0, *pCount)] devices'),
    ]),
    _function('$xDevice', 'GetProperties', [
        _param('$x_device_handle_t', 'hDevice', '[in] device'),
        _param('$x_device_properties_t*', 'pDeviceProperties', '[in,out] properties'),
    ]),
    _function('$xDevice', 'CanAccessPeer', [
        _param('$x_device_handle_t', 'hDevice', '[in] device'),
        _param('$x_bool_t*', 'value', '[out] access'),
    ]),
    _function('$xModule', 'Create', [
        _param('$x_context_handle_t', 'hContext', '[in] context'),
        _param('const $x_module_desc_t*', 'desc', '[in] descriptor'),
        _param('$x_module_handle_t*', 'phModule', '[out] module'),
    ]),
    _function('$xModule', 'Destroy', [
        _param('$x_module_handle_t', 'hModule', '[in][release] module'),
    ]),
    _function('$xModule', 'GetNativeBinary', [
        _param('$x_module_handle_t', 'hModule', '[in] module'),
        _param('size_t*', 'pSize', '[in,out] size'),
        _param('uint8_t*', 'pModuleNativeBinary', '[in,out][optional] binary'),
    ]),
    _function('$xModule', 'GetKernelNames', [
        _param('$x_module_handle_t', 'hModule', '[in] module'),
        _param('uint32_t*', 'pCount', '[in,out] count'),
        _param('const char**', 'pNames', '[in,out][optional][range(0, *pCount)] names'),
    ]),
    _function('$xModule', 'GetFunctionPointer', [
        _param('$x_module_handle_t', 'hModule', '[in] module'),
        _param('const char*', 'pFunctionName', '[in] name'),
        _param('void**', 'pfnFunction', '[out] function'),
    ]),
    _function('$xMem', 'Fill', [
        _param('$x_context_handle_t', 'hContext', '[in] context'),
        _param('void*', 'ptr', '[in] memory'),
        _param('const void*', 'pattern', '[in] pattern'),
        _param('size_t', 'pattern_size', '[in] pattern size'),
        _param('size_t', 'size', '[in] size'),
    ]),
    _function('$xMem', 'Enqueue', [
        _param('$x_context_handle_t', 'hContext', '[in] context'),
        _param('const uint64_t*', 'pValues', '[in][range(0, `numValues`)] values'),
        _param('uint32_t', 'numValues', '[in] count'),
        _param('$x_value_t*', 'pValue', '[out] value'),
    ]),
    _function('$xMem', 'Misspelled', [
        _param('uint32_t*', 'pCount', '[in,out] count'),
        _param('uint32_t*', 'pValues', '[in,out][*pCount] values'),
    ]),
    _function('$xMem', 'GetPointerValue', [
        _param('$x_pointer_value_t*', 'pValue', '[out] value'),
    ]),
    _function('$xMem', 'SetCallback', [
        _param('$x_callback_t', 'pfnCallback', '[in] callback'),
    ]),
    _function('$xDriver', 'GetDefaultContext', [], return_type='$x_context_handle_t',
              return_fail_value='nullptr'),
    _function('$x', 'Init', [_param('uint32_t', 'flags', '[in] flags')], decl='static',
              deprecated={'since': '1.10', 'use': '$xInitDrivers'}),
]

TOOLS_OBJECTS: list[dict[str, Any]] = [
    {'type': 'handle', 'name': '$t_context_handle_t', 'alias': '$x_context_handle_t',
     'class': '$tContext', 'desc': 'context'},
    _function('$tContext', 'ActivateMetricGroups', [
        _param('$t_context_handle_t', 'hContext', '[in] context'),
        _param('uint32_t', 'count', '[in] count'),
    ]),
]


def make_spec(core_objects: list[dict[str, Any]] | None = None,
              tools_objects: list[dict[str, Any]] | None = None) -> dict[str, Any]:
    """The content of an input.json with a core and a tools namespace."""
    core = copy.deepcopy(CORE_OBJECTS if core_objects is None else core_objects)
    tools = copy.deepcopy(TOOLS_OBJECTS if tools_objects is None else tools_objects)
    return {
        'configs': [{'name': 'core', 'namespace': 'ze', 'tags': dict(TAGS)},
                    {'name': 'tools', 'namespace': 'zet', 'tags': dict(TAGS)}],
        'meta': {},
        'ref': {},
        'specs': [[{'name': 'common', 'header': {}, 'objects': core}],
                  [{'name': 'common', 'header': {}, 'objects': tools}]],
    }


def build_test_registry(core_objects: list[dict[str, Any]] | None = None,
                        tools_objects: list[dict[str, Any]] | None = None) -> Registry:
    return build_registry(make_spec(core_objects, tools_objects))

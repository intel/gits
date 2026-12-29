# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# The functions of the Level Zero loader itself, which the specification does not describe:
# the loader's versions, handle translation and teardown (zel*), and its tracing layer
# (zelTracer*). Applications import them from the loader like the commands of the API, so
# a library that stands in for the loader has to export them as well. They are read from
# the declarations in the loader's headers.

import re
from pathlib import Path

from intermediates import Annotations, Command, Parameter
from intermediates_creator import SpecificationError, parse_type

# Headers of the loader, relative to its include directory, that declare its own functions.
LOADER_HEADERS: tuple[str, ...] = (
    'loader/ze_loader.h',
    'layers/zel_tracing_api.h',
    'layers/zel_tracing_register_cb.h',
    'layers/zel_tracing_ddi.h',
)

_COMMENT = re.compile(r'/\*.*?\*/|//[^\n]*', re.DOTALL)
_PREPROCESSOR_LINE = re.compile(r'^[ \t]*#(?:[^\n]*\\\n)*[^\n]*', re.MULTILINE)
_EXPORT = re.compile(r'\bZE_(?:APIEXPORT|DLLEXPORT)\b')
_DECLARATION = re.compile(r'\bZE_(?:APIEXPORT|DLLEXPORT)\s+(?P<return_type>[\w\s*]+?)\s*'
                          r'\bZE_APICALL\s+(?P<name>\w+)\s*\((?P<params>[^()]*)\)\s*;')
_PARAMETER = re.compile(r'(?P<type>.*?[\w*])\s*\b(?P<name>[A-Za-z_]\w*)')


def _parameter(text: str, function: str) -> Parameter:
    match = _PARAMETER.fullmatch(' '.join(text.split()))
    if match is None:
        raise SpecificationError(f'{function}: cannot parse the parameter "{text}"')
    type_text, base_type, depth, is_const = parse_type(match.group('type'))
    return Parameter(name=match.group('name'), type=type_text, base_type=base_type,
                     pointer_depth=depth, is_const=is_const, array_size=None,
                     annotations=Annotations(), description='')


def parse_loader_header(text: str) -> list[Command]:
    """The functions a loader header declares for export, in their order."""
    text = _PREPROCESSOR_LINE.sub(' ', _COMMENT.sub(' ', text))
    commands = []
    for match in _DECLARATION.finditer(text):
        name = match.group('name')
        params_text = match.group('params').strip()
        params = [] if params_text in ('', 'void') else \
            [_parameter(param, name) for param in params_text.split(',')]
        return_type, _, _, _ = parse_type(match.group('return_type'))
        commands.append(Command(name=name, namespace='zel', class_name='zel',
                                return_type=return_type, params=params, version='1.0',
                                deprecated=None, fail_value=None))
    if len(commands) != len(_EXPORT.findall(text)):
        raise SpecificationError('A loader header declares a function for export in a form '
                                 'that cannot be parsed')
    return commands


def load_loader_functions(include_dir: Path, specification_names: set[str]) -> list[Command]:
    """The functions of the loader's headers under `include_dir` that are not commands of
    the specification (`specification_names`)."""
    functions: dict[str, Command] = {}
    for header in LOADER_HEADERS:
        for function in parse_loader_header((include_dir / header).read_text(encoding='utf-8')):
            if function.name in specification_names:
                continue
            if function.name in functions:
                raise SpecificationError(f'{function.name} is declared twice in the loader '
                                         f'headers')
            functions[function.name] = function
    return list(functions.values())

# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Builds the intermediate representation (see intermediates.py) from the specification
# metadata of the Level Zero loader, scripts/spec_metadata/input.json. That file is the
# parsed form of the YAML sources of the Level Zero specification, produced by the
# specification's own scripts; the loader generates its headers and sources from it.
#
# Only its "configs" (namespaces and tags) and "specs" (the objects of each file of each
# namespace) are read. Its "ref" index is keyed by unqualified names, which collide across
# namespaces.

import json
import re
from dataclasses import replace
from pathlib import Path
from typing import Any

from intermediates import (
    Annotations,
    Callback,
    Command,
    Deprecation,
    Direction,
    Enum,
    EnumValue,
    Handle,
    Macro,
    Member,
    Namespace,
    Parameter,
    Range,
    Registry,
    Struct,
    Typedef,
)

# Object types of the specification that carry nothing the generators use: C++ wrapper
# classes, environment variables, file headers and the default descriptors of the runtime
# namespace, which are variables rather than types.
IGNORED_OBJECT_TYPES: frozenset[str] = frozenset({'class', 'default_struct', 'env', 'header'})

_ANNOTATIONS = re.compile(r'((?:\[[^\]]*\])+)\s*(.*)', re.DOTALL)
_TAG = re.compile(r'\[([^\]]*)\]')
_RANGE = re.compile(r'range\(\s*([^,()]+?)\s*,\s*`?(\*?)\s*([A-Za-z_]\w*)`?\s*\)')
# The range of the values of a number, as for the components of a colour: not an array.
_VALUE_RANGE = re.compile(r'range\(\s*[\d.]+\s*,\s*[\d.]+\s*\)')
_ARRAY_NAME = re.compile(r'([A-Za-z_]\w*)\s*\[\s*([^\]]+?)\s*\]')
_STRUCTURE_TYPE_ENUM = re.compile(r'z[a-z]*_structure_type_t')


class SpecificationError(ValueError):
    """The specification metadata has a shape the creator does not handle."""


class TagResolver:
    """Replaces the tags of the specification ($x, $X, $t, ...) with the names they stand
    for. A lower-case tag stands for a prefix, the tag with its letter in upper case for the
    prefix in upper case: $x is ze, $X is ZE."""

    def __init__(self, tags: dict[str, str]) -> None:
        replacements: dict[str, str] = {}
        for tag, value in tags.items():
            value = value.strip("'")
            replacements[tag] = value
            if len(tag) == 2 and tag[1].islower():
                replacements[tag.upper()] = value.upper()
        self._replacements = replacements
        pattern = '|'.join(re.escape(tag) for tag in sorted(replacements, key=len,
                                                             reverse=True))
        self._pattern = re.compile(pattern)

    def __call__(self, text: str) -> str:
        return self._pattern.sub(lambda match: self._replacements[match.group(0)], text)


def parse_annotations(description: str) -> tuple[Annotations, str]:
    """Split a description into its opening annotations and the text that follows."""
    match = _ANNOTATIONS.match(description.lstrip())
    if match is None:
        return Annotations(), description.strip()
    direction: Direction | None = None
    flags = {'optional': False, 'release': False, 'mbz': False}
    value_range: Range | None = None
    unknown: list[str] = []
    for tag in _TAG.findall(match.group(1)):
        text = tag.strip()
        normalized = text.replace(' ', '')
        if normalized in ('in', 'out', 'in,out'):
            # [in][out] is written for [in,out] as well.
            if direction is None:
                direction = Direction(normalized)
            elif {direction, Direction(normalized)} == {Direction.IN, Direction.OUT}:
                direction = Direction.IN_OUT
            else:
                raise SpecificationError(f'Two directions in "{description}"')
        elif normalized in flags:
            flags[normalized] = True
        elif _VALUE_RANGE.fullmatch(text) is not None:
            pass
        elif (range_match := _RANGE.fullmatch(text)) is not None:
            if value_range is not None:
                raise SpecificationError(f'Two ranges in "{description}"')
            value_range = Range(begin=range_match.group(1), end=range_match.group(3),
                                end_is_pointer=bool(range_match.group(2)))
        else:
            unknown.append(text)
    annotations = Annotations(direction=direction, optional=flags['optional'],
                              range=value_range, release=flags['release'],
                              mbz=flags['mbz'], unknown=tuple(unknown))
    return annotations, match.group(2).strip()


def parse_type(text: str) -> tuple[str, str, int, bool]:
    """Split a C type into (type, base type, pointer depth, whether the base type is const).

    The type comes back normalized: 'const void *' becomes 'const void*'.
    """
    normalized = re.sub(r'\s*\*\s*', '*', ' '.join(text.split()))
    depth = normalized.count('*')
    if '*' in normalized.rstrip('*'):
        raise SpecificationError(f'Cannot parse the type "{text}"')
    base = normalized.rstrip('*').strip()
    is_const = base.startswith('const ')
    if is_const:
        base = base[len('const '):]
    if not base or 'const' in base.split():
        raise SpecificationError(f'Cannot parse the type "{text}"')
    return f'{"const " if is_const else ""}{base}{"*" * depth}', base, depth, is_const


def _declaration_fields(entry: dict[str, Any], resolve: TagResolver) -> dict[str, Any]:
    name = resolve(entry['name'])
    array_size = None
    array_match = _ARRAY_NAME.fullmatch(name)
    if array_match is not None:
        name, array_size = array_match.group(1), array_match.group(2)
    type_text, base_type, depth, is_const = parse_type(resolve(entry['type']))
    annotations, description = parse_annotations(resolve(entry.get('desc', '')))
    return {'name': name, 'type': type_text, 'base_type': base_type, 'pointer_depth': depth,
            'is_const': is_const, 'array_size': array_size, 'annotations': annotations,
            'description': description}


def _parameter(entry: dict[str, Any], resolve: TagResolver) -> Parameter:
    fields = _declaration_fields(entry, resolve)
    if fields['array_size'] is not None:
        raise SpecificationError(f'Parameter "{entry["name"]}" is an array')
    return Parameter(**fields)


def _member(entry: dict[str, Any], resolve: TagResolver) -> Member:
    init = entry.get('init')
    return Member(**_declaration_fields(entry, resolve),
                  init=None if init is None else resolve(str(init)))


def _version(entry: dict[str, Any]) -> str:
    return str(entry.get('version', '1.0'))


def _deprecation(entry: dict[str, Any], resolve: TagResolver) -> Deprecation | None:
    deprecated = entry.get('deprecated')
    if not deprecated:
        return None
    use = deprecated.get('use')
    return Deprecation(since=str(deprecated['since']),
                       use=None if use is None else resolve(str(use)))


def _add(table: dict[str, Any], item: Any) -> None:
    if item.name in table:
        raise SpecificationError(f'"{item.name}" is defined twice')
    table[item.name] = item


def _structure_types(registry: Registry,
                     descriptions: dict[str, str]) -> dict[str, list[str]]:
    """Map each structure to the values of the structure type enumerations that name it.

    The description of each value of ze_structure_type_t, zet_structure_type_t and
    zes_structure_type_t (`descriptions`, by value name) is the name of its structure, or
    of a typedef of it.
    """
    stypes: dict[str, list[str]] = {}
    for enum in registry.enums.values():
        if _STRUCTURE_TYPE_ENUM.fullmatch(enum.name) is None:
            continue
        for value in enum.values:
            described = descriptions[value.name].strip()
            struct = registry.struct(described)
            if struct is None:
                raise SpecificationError(f'{value.name} names "{described}", which is not a '
                                         f'structure')
            stypes.setdefault(struct.name, []).append(value.name)
    return stypes


def _is_base_struct(struct: Struct) -> bool:
    """Whether the structure is one of those that open the others: ze_base_desc_t, ..."""
    return re.fullmatch(r'z[a-z]*_base_\w+_t', struct.name) is not None


def _assign_structure_types(registry: Registry, descriptions: dict[str, str]) -> None:
    stypes = _structure_types(registry, descriptions)
    for name, struct in registry.structs.items():
        stype_member = struct.member('stype')
        if stype_member is None or _is_base_struct(struct):
            continue
        if name not in stypes:
            raise SpecificationError(f'No structure type value names {name}')
        # The initial value of stype is wrong for some structures; it only orders the values.
        values = sorted(stypes[name], key=lambda value: value != stype_member.init)
        registry.structs[name] = replace(struct, stypes=tuple(values))


def build_registry(spec: dict[str, Any]) -> Registry:
    """Build the IR from the parsed content of input.json."""
    configs = spec['configs']
    tags = configs[0]['tags']
    if any(config['tags'] != tags for config in configs):
        raise SpecificationError('The namespaces define different tags')
    resolve = TagResolver(tags)
    if len(spec['specs']) != len(configs):
        raise SpecificationError('The specification has a different number of namespaces '
                                 'than configurations')

    registry = Registry(namespaces=tuple(Namespace(name=config['name'],
                                                   prefix=config['namespace'])
                                         for config in configs))
    enum_value_descriptions: dict[str, str] = {}
    for namespace, files in zip(registry.namespaces, spec['specs'], strict=True):
        prefix = namespace.prefix
        for spec_file in files:
            for entry in spec_file['objects']:
                kind = entry['type']
                if kind in IGNORED_OBJECT_TYPES:
                    continue
                class_name = resolve(entry['class']) if 'class' in entry else None
                if kind == 'macro':
                    registry.macros.append(Macro(
                        name=resolve(entry['name']), value=resolve(str(entry['value'])),
                        condition=entry.get('condition'),
                        altvalue=(resolve(str(entry['altvalue']))
                                  if 'altvalue' in entry else None),
                        namespace=prefix))
                elif kind == 'typedef':
                    _add(registry.typedefs, Typedef(name=resolve(entry['name']),
                                                    value=resolve(entry['value']),
                                                    namespace=prefix))
                elif kind == 'handle':
                    _add(registry.handles, Handle(
                        name=resolve(entry['name']), namespace=prefix, class_name=class_name,
                        alias_of=resolve(entry['alias']) if 'alias' in entry else None,
                        version=_version(entry)))
                elif kind == 'enum':
                    values = []
                    for etor in entry['etors']:
                        value = EnumValue(name=resolve(etor['name']),
                                          value=resolve(str(etor['value'])),
                                          version=_version(etor))
                        enum_value_descriptions[value.name] = resolve(etor.get('desc', ''))
                        values.append(value)
                    _add(registry.enums, Enum(name=resolve(entry['name']),
                                              values=tuple(values), namespace=prefix,
                                              class_name=class_name, version=_version(entry)))
                elif kind in ('struct', 'union'):
                    _add(registry.structs, Struct(
                        name=resolve(entry['name']),
                        members=tuple(_member(member, resolve)
                                      for member in entry['members']),
                        namespace=prefix, is_union=kind == 'union', class_name=class_name,
                        base=resolve(entry['base']) if 'base' in entry else None,
                        version=_version(entry), deprecated=_deprecation(entry, resolve)))
                elif kind == 'callback':
                    _add(registry.callbacks, Callback(
                        name=resolve(entry['name']),
                        return_type=resolve(entry['returntype']),
                        params=tuple(_parameter(param, resolve) for param in entry['params']),
                        namespace=prefix))
                elif kind == 'function':
                    if class_name is None:
                        raise SpecificationError(f'Function "{entry["name"]}" has no class')
                    fail_value = entry.get('return_fail_value')
                    registry.commands.append(Command(
                        name=class_name + resolve(entry['name']), namespace=prefix,
                        class_name=class_name, return_type=resolve(entry['return_type']),
                        params=[_parameter(param, resolve) for param in entry['params']],
                        version=_version(entry), deprecated=_deprecation(entry, resolve),
                        fail_value=None if fail_value is None else resolve(str(fail_value))))
                else:
                    raise SpecificationError(f'Unknown object type "{kind}" in '
                                             f'{prefix}/{spec_file["name"]}')

    names = [command.name for command in registry.commands]
    duplicates = sorted({name for name in names if names.count(name) > 1})
    if duplicates:
        raise SpecificationError(f'Functions defined twice: {", ".join(duplicates)}')
    _assign_structure_types(registry, enum_value_descriptions)
    return registry


def load_registry(input_json_path: Path) -> Registry:
    """Read input.json and build the IR from it."""
    with input_json_path.open(encoding='utf-8') as file:
        return build_registry(json.load(file))

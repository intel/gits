# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Builds the intermediate representation (see intermediates.py) from the Khronos OpenCL
# XML registry and from the supplementary registries that add what it lacks.
#
# The parser is deliberately strict: a construct it does not recognise raises
# RegistryError instead of being skipped, so that a registry update which introduces a
# new declaration shape is noticed when the generator runs rather than as missing or
# miscompiled code later.

import re
import xml.etree.ElementTree as ET
from collections.abc import Sequence
from dataclasses import dataclass, replace
from pathlib import Path

from intermediates import (
    Command,
    EnumBlock,
    EnumValue,
    Extension,
    Feature,
    Parameter,
    Platform,
    Registry,
    Require,
    ReturnValue,
    StructMember,
    Type,
    TypeCategory,
)

# Operating system each non-OpenCL header named by the registry exists on. The registry
# says which header an external type comes from, but not where that header is available.
EXTERNAL_HEADER_PLATFORMS: dict[str, Platform] = {
    'd3d10.h': Platform.WINDOWS,
    'd3d11.h': Platform.WINDOWS,
    'd3d9.h': Platform.WINDOWS,
    'd3d9types.h': Platform.WINDOWS,
    'dxgiformat.h': Platform.WINDOWS,
    'dxvahd.h': Platform.WINDOWS,
    'wtypes.h': Platform.WINDOWS,
    'va/va.h': Platform.LINUX,
}

_SUPPORTED_API = 'opencl'
# Type categories of the registry whose declarations are given by name only.
_NAMED_TYPE_CATEGORIES: dict[str, TypeCategory] = {
    'include': TypeCategory.EXTERNAL,
    'basetype': TypeCategory.BASE,
}
_OPAQUE_STRUCT_TYPEDEF = re.compile(r'typedef\s+struct\s+(\w+)\s*(\*?)\s*')
_MACRO_NAME = re.compile(r'#define\s+(\w+)')
_CALLBACK_HEAD = re.compile(r'(.+?)\(\s*(CL_CALLBACK)?\s*\*\s*')
_CALLBACK_TAIL = re.compile(r'\s*\)\s*\((.*)\)\s*', re.DOTALL)
_ARRAY_SIZE = re.compile(r'\[(.*)\]')


class RegistryError(Exception):
    """The registry contains something this parser does not understand."""


@dataclass(frozen=True)
class _Source:
    """Registry file being parsed."""

    name: str  # File name, as messages and the IR refer to the registry.
    is_supplementary: bool = False

    @property
    def marker(self) -> str | None:
        """Value of the `supplementary` field of what this registry adds to the IR."""
        return self.name if self.is_supplementary else None


class _Definitions:
    """Records which registry defines each name, and rejects a second definition.

    A supplementary registry exists for what the Khronos registry lacks. Once Khronos
    publishes one of its entries, the two definitions could silently drift apart, so the
    duplicate is an error that names the entry to remove.
    """

    def __init__(self) -> None:
        self._sources: dict[tuple[str, str], _Source] = {}

    def add(self, kind: str, name: str, source: _Source) -> None:
        first = self._sources.get((kind, name))
        if first is None:
            self._sources[(kind, name)] = source
            return
        if first is source:
            raise RegistryError(
                f'{kind.capitalize()} "{name}" is defined more than once in {source.name}')
        raise RegistryError(
            f'{source.name}: {kind} "{name}" is already defined in {first.name}. A '
            f'supplementary registry may only add what the other registries lack; remove '
            f'the entry from {source.name}.')


def normalize_declaration(text: str) -> str:
    """Bring C declaration text to a single spelling: 'const char **x' -> 'const char** x'."""
    text = ' '.join(text.split())
    text = re.sub(r'\s+\*', '*', text)
    text = re.sub(r'\*(?=\w)', '* ', text)
    text = re.sub(r'\s+([,)\[\]])', r'\1', text)
    return re.sub(r'\(\s+', '(', text)


def _text(element: ET.Element) -> str:
    return ''.join(element.itertext())


def _required(element: ET.Element, attribute: str) -> str:
    value = element.get(attribute)
    if value is None:
        raise RegistryError(f'<{element.tag}> is missing the "{attribute}" attribute')
    return value


def _child_text(element: ET.Element, tag: str, context: str) -> str:
    child = element.find(tag)
    if child is None or not child.text:
        raise RegistryError(f'{context}: missing <{tag}>')
    return child.text.strip()


def _split_qualifiers(text: str | None, context: str) -> bool:
    """Return whether the text preceding a <type> is 'const'; nothing else may be there."""
    qualifiers = (text or '').split()
    if qualifiers not in ([], ['const']):
        raise RegistryError(f'{context}: unsupported qualifiers "{" ".join(qualifiers)}"')
    return bool(qualifiers)


def _pointer_depth(text: str | None, context: str) -> int:
    """Count the pointer stars following a <type>; nothing else may be there."""
    stars = ''.join((text or '').split())
    if stars.strip('*'):
        raise RegistryError(f'{context}: unsupported declarator "{stars}"')
    return len(stars)


####### Types #######


def _parse_typedef(element: ET.Element) -> Type:
    name = _child_text(element, 'name', 'typedef')
    type_element = element.find('type')
    comment = element.get('comment')
    requires = element.get('requires')
    if type_element is not None:
        return Type(
            name=name,
            category=TypeCategory.ALIAS,
            alias_of=(type_element.text or '').strip(),
            alias_pointer_depth=_pointer_depth(type_element.tail, f'typedef {name}'),
            requires=requires,
            comment=comment,
        )
    match = _OPAQUE_STRUCT_TYPEDEF.fullmatch(element.text or '')
    if match is None:
        raise RegistryError(f'typedef {name}: unsupported declaration "{_text(element)}"')
    category = TypeCategory.HANDLE if match.group(2) else TypeCategory.OPAQUE_STRUCT
    return Type(name=name, category=category, struct_tag=match.group(1), requires=requires,
                comment=comment)


def _parse_struct_member(element: ET.Element, struct_name: str) -> StructMember:
    declaration = normalize_declaration(_text(element))
    if len(element) == 0:
        # Anonymous union, given as raw C text.
        return StructMember(declaration=declaration)
    context = f'struct {struct_name}'
    name_element = element.find('name')
    type_element = element.find('type')
    if name_element is None or type_element is None:
        raise RegistryError(f'{context}: unsupported member "{declaration}"')
    type_text = (element.text or '') + (type_element.text or '') + (type_element.tail or '')
    array_match = _ARRAY_SIZE.search(declaration)
    return StructMember(
        declaration=declaration,
        name=(name_element.text or '').strip(),
        type=normalize_declaration(type_text),
        base_type=(type_element.text or '').strip(),
        array_size=array_match.group(1) if array_match else None,
    )


def _parse_struct(element: ET.Element) -> Type:
    name = _required(element, 'name')
    members = []
    for child in element:
        if child.tag != 'member':
            raise RegistryError(f'struct {name}: unexpected <{child.tag}>')
        members.append(_parse_struct_member(child, name))
    return Type(name=name, category=TypeCategory.STRUCT, members=tuple(members),
                requires=element.get('requires'), comment=element.get('comment'))


def _parse_types(root: ET.Element, registry: Registry, source: _Source,
                 definitions: _Definitions) -> None:
    headers = []
    for element in root.findall('types/*'):
        if element.tag == 'comment':
            continue
        if element.tag != 'type':
            raise RegistryError(f'<types>: unexpected <{element.tag}>')
        category = element.get('category')
        text = _text(element).strip()
        if source.is_supplementary and not (
                category == 'struct' or (category == 'define' and text.startswith('typedef'))):
            # Declarations are generated for what a supplementary registry adds, and only
            # these two shapes can be declared from the registry alone.
            raise RegistryError(
                f'{source.name}: a supplementary registry can declare typedefs and structs '
                f'only, not "{text}"')
        if category == 'include' and text.startswith('#include'):
            headers.append(_required(element, 'name'))
            continue
        if category == 'define' and '#define' in text:
            name = element.get('name')
            if name is None:
                match = _MACRO_NAME.search(text)
                if match is None:
                    raise RegistryError(f'<types>: macro without a name: "{text}"')
                name = match.group(1)
            registry.macros[name] = text
            continue
        if category in _NAMED_TYPE_CATEGORIES:
            parsed = Type(name=_required(element, 'name'),
                          category=_NAMED_TYPE_CATEGORIES[category],
                          requires=element.get('requires'), comment=element.get('comment'))
        elif category == 'define' and text.startswith('typedef'):
            parsed = _parse_typedef(element)
        elif category == 'struct':
            parsed = _parse_struct(element)
        else:
            raise RegistryError(f'<types>: unsupported type declaration "{text}"')
        definitions.add('type', parsed.name, source)
        registry.types[parsed.name] = replace(parsed, supplementary=source.marker)
    registry.headers += tuple(headers)


####### Enumerants #######


def _parse_enum_blocks(root: ET.Element, registry: Registry, source: _Source,
                       definitions: _Definitions) -> None:
    for block in root.findall('enums'):
        block_name = _required(block, 'name')
        block_type = block.get('type')
        if block_type not in (None, 'bitmask'):
            raise RegistryError(f'<enums name="{block_name}">: unsupported type "{block_type}"')
        values = []
        for element in block:
            if element.tag in ('unused', 'comment'):
                continue
            if element.tag != 'enum':
                raise RegistryError(f'<enums name="{block_name}">: unexpected <{element.tag}>')
            name = _required(element, 'name')
            value = element.get('value')
            bitpos = element.get('bitpos')
            if (value is None) == (bitpos is None):
                raise RegistryError(f'Enum "{name}" needs exactly one of value and bitpos')
            definitions.add('enum', name, source)
            values.append(EnumValue(name=name, value=value,
                                    bitpos=int(bitpos) if bitpos is not None else None,
                                    comment=element.get('comment')))
        registry.enum_blocks.append(EnumBlock(
            name=block_name,
            values=tuple(values),
            is_bitmask=block_type == 'bitmask',
            vendor=block.get('vendor'),
            comment=block.get('comment'),
            range_start=block.get('start'),
            range_end=block.get('end'),
            supplementary=source.marker,
        ))


####### Commands #######


def _parse_return_value(proto: ET.Element, command_name: str) -> ReturnValue:
    context = f'{command_name}: return value'
    type_element = proto.find('type')
    if type_element is None or not type_element.text:
        raise RegistryError(f'{context}: missing <type>')
    is_const = _split_qualifiers(proto.text, context)
    base_type = type_element.text.strip()
    pointer_depth = _pointer_depth(type_element.tail, context)
    return ReturnValue(
        type=('const ' if is_const else '') + base_type + '*' * pointer_depth,
        base_type=base_type,
        pointer_depth=pointer_depth,
    )


def _parse_callback_param(element: ET.Element, name: str, context: str,
                          source: _Source) -> Parameter:
    """Parse 'void (CL_CALLBACK* <name>pfn_notify</name>)(const char* errinfo, ...)'.

    Khronos declares every callback with the calling convention macro, so a callback
    without it is not a shape of cl.xml. Drivers declare some of theirs without, and a
    supplementary registry states them as they are.
    """
    head = _CALLBACK_HEAD.fullmatch(element.text or '')
    name_element = element.find('name')
    assert name_element is not None
    tail = _CALLBACK_TAIL.fullmatch(name_element.tail or '')
    if (head is None or tail is None
            or (head.group(2) is None and not source.is_supplementary)):
        raise RegistryError(f'{context}: unsupported declaration "{_text(element)}"')
    return_type = normalize_declaration(head.group(1))
    pointer = f'{head.group(2)}*' if head.group(2) else '*'
    callback_params = normalize_declaration(tail.group(1))
    return Parameter(
        name=name,
        declaration=f'{return_type} ({pointer}{" " if head.group(2) else ""}{name})'
                    f'({callback_params})',
        type=f'{return_type} ({pointer})({callback_params})',
        base_type=return_type.removeprefix('const ').rstrip('*'),
        callback_params=callback_params,
    )


def _parse_param(element: ET.Element, command_name: str, source: _Source) -> Parameter:
    name = _child_text(element, 'name', f'{command_name}: parameter')
    context = f'{command_name}: parameter {name}'
    type_element = element.find('type')
    if type_element is None:
        return _parse_callback_param(element, name, context, source)

    is_const = _split_qualifiers(element.text, context)
    base_type = (type_element.text or '').strip()
    pointer_depth = _pointer_depth(type_element.tail, context)
    name_element = element.find('name')
    assert name_element is not None
    suffix = ''.join((name_element.tail or '').split())
    if suffix not in ('', '[]'):
        raise RegistryError(f'{context}: unsupported declarator suffix "{suffix}"')
    is_array = suffix == '[]'

    pointee = ('const ' if is_const else '') + base_type + '*' * pointer_depth
    return Parameter(
        name=name,
        declaration=f'{pointee} {name}{suffix}',
        type=pointee + suffix,
        base_type=base_type,
        pointer_depth=pointer_depth + (1 if is_array else 0),
        is_const=is_const,
        is_array=is_array,
    )


def _parse_commands(root: ET.Element, registry: Registry, source: _Source,
                    definitions: _Definitions) -> None:
    for element in root.findall('commands/*'):
        if element.tag == 'comment':
            continue
        if element.tag != 'command':
            raise RegistryError(f'<commands>: unexpected <{element.tag}>')
        proto = element.find('proto')
        if proto is None:
            raise RegistryError('<command> without <proto>')
        name = _child_text(proto, 'name', '<proto>')
        definitions.add('command', name, source)
        for child in element:
            if child.tag not in ('proto', 'param'):
                raise RegistryError(f'{name}: unexpected <{child.tag}>')
        prefix = element.get('prefix')
        suffix = element.get('suffix')
        registry.commands.append(Command(
            name=name,
            return_value=_parse_return_value(proto, name),
            params=[_parse_param(param, name, source)
                    for param in element.findall('param')],
            prefix=prefix,
            suffix=suffix,
            deprecated=any(macro is not None and macro.endswith('_DEPRECATED')
                           for macro in (prefix, suffix)),
            comment=element.get('comment'),
            supplementary=source.marker,
        ))


####### Core versions and extensions #######


def _parse_requires(element: ET.Element, context: str) -> tuple[Require, ...]:
    requires = []
    for require in element:
        if require.tag != 'require':
            raise RegistryError(f'{context}: unexpected <{require.tag}>')
        names: dict[str, list[str]] = {'type': [], 'enum': [], 'command': []}
        for item in require:
            if item.tag == 'comment':
                continue
            if item.tag not in names:
                raise RegistryError(f'{context}: unexpected <{item.tag}> in <require>')
            names[item.tag].append(_required(item, 'name'))
        requires.append(Require(
            types=tuple(names['type']),
            enums=tuple(names['enum']),
            commands=tuple(names['command']),
            comment=require.get('comment'),
            condition=require.get('condition'),
            depends=require.get('depends'),
        ))
    return tuple(requires)


def _parse_features(root: ET.Element, registry: Registry, source: _Source) -> None:
    for element in root.findall('feature'):
        name = _required(element, 'name')
        if source.is_supplementary:
            raise RegistryError(
                f'{source.name}: core version "{name}" cannot come from a supplementary '
                f'registry; core versions are defined by Khronos alone')
        if element.get('api') != _SUPPORTED_API:
            raise RegistryError(f'Feature "{name}": unsupported api "{element.get("api")}"')
        registry.features.append(Feature(
            name=name,
            number=_required(element, 'number'),
            requires=_parse_requires(element, f'Feature "{name}"'),
            comment=element.get('comment'),
        ))


def _parse_extensions(root: ET.Element, registry: Registry, source: _Source,
                      definitions: _Definitions) -> None:
    for element in root.findall('extensions/*'):
        if element.tag != 'extension':
            raise RegistryError(f'<extensions>: unexpected <{element.tag}>')
        name = _required(element, 'name')
        definitions.add('extension', name, source)
        if element.get('supported') != _SUPPORTED_API:
            # Registries mark withdrawn extensions this way. Whether their commands should
            # still be intercepted needs a decision once such an extension appears.
            raise RegistryError(
                f'Extension "{name}": unsupported value supported="{element.get("supported")}"')
        registry.extensions.append(Extension(
            name=name,
            revision=element.get('revision'),
            requires=_parse_requires(element, f'Extension "{name}"'),
            depends=element.get('depends'),
            condition=element.get('condition'),
            experimental=element.get('experimental') == 'true',
            ratified=element.get('ratified'),
            promoted_to=element.get('promotedto'),
            obsoleted_by=element.get('obsoletedby'),
            comment=element.get('comment'),
            supplementary=source.marker,
        ))


####### Derived data #######


def _external_headers(registry: Registry, type_name: str, visited: set[str]) -> set[str]:
    """Return the non-OpenCL headers needed to declare `type_name`, looking through typedefs
    and struct members."""
    declared = registry.types.get(type_name)
    if declared is None or type_name in visited:
        return set()
    visited.add(type_name)
    headers: set[str] = set()
    if declared.category == TypeCategory.EXTERNAL and declared.requires is not None:
        headers.add(declared.requires)
    if declared.alias_of is not None:
        headers |= _external_headers(registry, declared.alias_of, visited)
    for member in declared.members:
        if member.base_type is not None:
            headers |= _external_headers(registry, member.base_type, visited)
    return headers


def _command_types(command: Command) -> list[str]:
    return [command.return_value.base_type, *(param.base_type for param in command.params)]


def _command_headers(registry: Registry, command: Command) -> set[str]:
    """Return the non-OpenCL headers needed to declare the types `command` uses."""
    headers: set[str] = set()
    for type_name in _command_types(command):
        headers |= _external_headers(registry, type_name, set())
    return headers


def _check_command_types(registry: Registry) -> None:
    for command in registry.commands:
        for type_name in _command_types(command):
            if type_name not in registry.types:
                raise RegistryError(
                    f'{command.name}: type "{type_name}" is not declared in the registry')


def _platform_of(headers: set[str], context: str) -> Platform:
    platforms = set()
    for header in sorted(headers):
        if header not in EXTERNAL_HEADER_PLATFORMS:
            raise RegistryError(
                f'{context}: no platform is known for external header <{header}>; add it to '
                f'EXTERNAL_HEADER_PLATFORMS')
        platforms.add(EXTERNAL_HEADER_PLATFORMS[header])
    if len(platforms) > 1:
        raise RegistryError(f'{context}: needs headers of more than one platform: '
                            f'{", ".join(sorted(headers))}')
    return platforms.pop() if platforms else Platform.ALL


def _link_commands(registry: Registry) -> None:
    """Fill in where each command comes from and where it can be compiled."""
    by_name = {command.name: command for command in registry.commands}

    def lookup(name: str, context: str) -> Command:
        if name not in by_name:
            raise RegistryError(f'{context} requires undefined command "{name}"')
        return by_name[name]

    for feature in registry.features:
        for name in feature.commands:
            command = lookup(name, f'Feature "{feature.name}"')
            if command.feature is not None:
                raise RegistryError(f'{name}: required by both {command.feature} and '
                                    f'{feature.name}')
            command.feature = feature.name
            command.version = feature.number

    # A sharing extension's commands are declared in that extension's own header next to
    # the types it needs, so every command of an extension inherits the platform of the
    # extension as a whole, even one that takes OpenCL types only.
    extension_headers: dict[str, set[str]] = {}
    experimental = {extension.name: extension.experimental for extension in registry.extensions}
    for extension in registry.extensions:
        headers: set[str] = set()
        for require in extension.requires:
            for type_name in require.types:
                headers |= _external_headers(registry, type_name, set())
        for name in extension.commands:
            command = lookup(name, f'Extension "{extension.name}"')
            if extension.supplementary is not None and command.supplementary is None:
                # Otherwise a supplementary registry could change which extensions own a
                # Khronos command, and with that how the generator treats it.
                raise RegistryError(
                    f'{extension.supplementary}: extension "{extension.name}" requires '
                    f'command "{name}", which a supplementary registry does not define; '
                    f'supplementary extensions may only require supplementary commands')
            command.extensions += (extension.name,)
            headers |= _command_headers(registry, command)
        extension_headers[extension.name] = headers

    for command in registry.commands:
        if command.feature is None and not command.extensions:
            raise RegistryError(
                f'{command.name}: not required by any core version or extension')
        headers = _command_headers(registry, command)
        if command.feature is None:
            for extension_name in command.extensions:
                headers |= extension_headers[extension_name]
            command.experimental = all(experimental[name] for name in command.extensions)
        command.platform = _platform_of(headers, command.name)


####### Entry points #######


def _parse_registry(root: ET.Element, registry: Registry, source: _Source,
                    definitions: _Definitions) -> None:
    if root.tag != 'registry':
        raise RegistryError(
            f'{source.name}: expected a <registry> root element, got <{root.tag}>')
    _parse_types(root, registry, source, definitions)
    _parse_enum_blocks(root, registry, source, definitions)
    _parse_commands(root, registry, source, definitions)
    _parse_features(root, registry, source)
    _parse_extensions(root, registry, source, definitions)


def build_registry(root: ET.Element,
                   supplementary: Sequence[tuple[str, ET.Element]] = (),
                   name: str = 'cl.xml') -> Registry:
    """Build the IR from the root element of an OpenCL XML registry.

    `supplementary` lists further registries to merge into it, each as its file name and
    root element. `name` is the file name of the main registry, for messages.
    """
    registry = Registry()
    definitions = _Definitions()
    _parse_registry(root, registry, _Source(name), definitions)
    for supplementary_name, supplementary_root in supplementary:
        if supplementary_name in (name, *registry.supplementary):
            raise RegistryError(f'Registry "{supplementary_name}" is given more than once')
        _parse_registry(supplementary_root, registry,
                        _Source(supplementary_name, is_supplementary=True), definitions)
        registry.supplementary += (supplementary_name,)
    _check_command_types(registry)
    _link_commands(registry)
    return registry


def _read_root(xml_path: Path) -> ET.Element:
    try:
        return ET.parse(xml_path).getroot()
    except ET.ParseError as error:
        raise RegistryError(f'"{xml_path}" is not well-formed XML: {error}') from error


def load_registry(xml_path: Path, supplementary_paths: Sequence[Path] = ()) -> Registry:
    """Read cl.xml and the supplementary registries, and build the IR from them."""
    if not xml_path.is_file():
        raise FileNotFoundError(
            f'OpenCL XML registry not found at "{xml_path}". It comes from the OpenCL-Docs '
            f'third-party dependency (Scripts/install_dependencies.py --with-cldocs).')
    for path in supplementary_paths:
        if not path.is_file():
            raise FileNotFoundError(f'Supplementary OpenCL XML registry not found at "{path}".')
    return build_registry(
        _read_root(xml_path),
        [(path.name, _read_root(path)) for path in supplementary_paths],
        name=xml_path.name)

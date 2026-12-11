# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# The parameters of the OpenCL commands that name an object of OpenGL.
#
# A command of cl_khr_gl_sharing or cl_khr_gl_event takes an OpenGL buffer, texture or
# renderbuffer by its name, or a sync object by its handle, of the OpenGL context the OpenCL
# context was created with. cl.xml declares the name as a number and the handle as an object of
# OpenCL. The OpenGL backend records the object, and a stream holds the key it gave the object
# (GlObjectArgument); the player passes the name or handle of the object of the OpenGL replay.

from dataclasses import dataclass

from intermediates import Registry, StrEnum


class GlObject(StrEnum):
    """What kind of object of OpenGL a parameter names. The values are the names of the
    enumerators of gits::stream::OpenGLObjectKind (crossApiObjects.h), which glObjects.h names
    gits::opencl::GlObject."""

    BUFFER = 'Buffer'
    TEXTURE = 'Texture'
    RENDERBUFFER = 'Renderbuffer'
    SYNC = 'Sync'


@dataclass(frozen=True, kw_only=True)
class GlObjectParam:
    """A parameter that names an object of OpenGL."""

    kind: GlObject
    # The parameter of the OpenCL context, whose OpenGL context the object belongs to.
    context: str = 'context'


class GlObjectMetadataError(Exception):
    """GL_OBJECT_PARAMS disagrees with the registry."""


def _gl(kind: GlObject) -> GlObjectParam:
    return GlObjectParam(kind=kind)


# Parameters that name an object of OpenGL, by (command, parameter).
GL_OBJECT_PARAMS: dict[tuple[str, str], GlObjectParam] = {
    ('clCreateFromGLBuffer', 'bufobj'): _gl(GlObject.BUFFER),
    ('clCreateFromGLTexture', 'texture'): _gl(GlObject.TEXTURE),
    ('clCreateFromGLTexture2D', 'texture'): _gl(GlObject.TEXTURE),
    ('clCreateFromGLTexture3D', 'texture'): _gl(GlObject.TEXTURE),
    ('clCreateFromGLRenderbuffer', 'renderbuffer'): _gl(GlObject.RENDERBUFFER),
    ('clCreateEventFromGLsyncKHR', 'sync'): _gl(GlObject.SYNC),
}

# The type of a parameter of each kind.
_PARAM_TYPES = {GlObject.BUFFER: 'cl_GLuint', GlObject.TEXTURE: 'cl_GLuint',
                GlObject.RENDERBUFFER: 'cl_GLuint', GlObject.SYNC: 'cl_GLsync'}


def check_gl_object_metadata(
    registry: Registry,
    gl_object_params: dict[tuple[str, str], GlObjectParam] | None = None,
) -> None:
    """Raise GlObjectMetadataError if an entry does not fit the command it is for."""
    if gl_object_params is None:
        gl_object_params = GL_OBJECT_PARAMS
    commands = {command.name: command for command in registry.commands}
    for (command_name, param_name), entry in gl_object_params.items():
        command = commands.get(command_name)
        if command is None:
            raise GlObjectMetadataError(f'{command_name} is not a command of the registry')
        param = command.param(param_name)
        if param is None:
            raise GlObjectMetadataError(f'{command_name} has no parameter {param_name!r}')
        if param.type != _PARAM_TYPES[entry.kind]:
            raise GlObjectMetadataError(
                f'{command_name}.{param_name}: an OpenGL {entry.kind.value.lower()} is a '
                f'{_PARAM_TYPES[entry.kind]}, not a {param.type}')
        context = command.param(entry.context)
        if context is None or context.type != 'cl_context':
            raise GlObjectMetadataError(
                f'{command_name}.{param_name}: {entry.context!r} is not a context parameter '
                f'of {command_name}')

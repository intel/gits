// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"
#include "argumentCoders.h"
#include "command.h"
#include "commandSerializer.h"
#include "glTypes.h"

#include <cstdint>

namespace gits::opengl {

// One update to a buffer-relative range, optionally sparse (containing multiple ranges of one
// buffer). The stream stores the buffer key, not the driver's buffer name or mapped pointer.
class MappedDataMetaCommand : public Command {
public:
  MappedDataMetaCommand(uint32_t threadId) : Command(CommandId::ID_META_MAPPED_DATA, threadId) {}
  MappedDataMetaCommand() : Command(CommandId::ID_META_MAPPED_DATA) {}

public:
  HandleArgument<GLuint> m_Buffer{};
  Argument<uint64_t> m_Offset{};
  Argument<uint64_t> m_Length{};
  Argument<GLbitfield> m_Access{};
  // Pairs of an offset relative to m_Offset and a length, of the spans whose bytes m_Data holds
  // one after another; the bytes between them keep their contents, which may be newer GPU
  // results. Empty when m_Data holds the whole range.
  ArrayArgument<uint64_t> m_Spans{};
  ArrayArgument<uint8_t> m_Data{};
};

// Hand-assembled from the same generic, per-field GetSize/Encode/Decode overloads
// (argumentCoders.h) every generated command's own coder composes - there is simply no
// per-command loop to add this command to, since it has no gl.xml-derived counterpart. Field
// order (m_Key, m_ThreadId, then declaration order) matches every generated command's own
// convention.
//
// m_Data previously needed its own bespoke, hand-rolled 64-bit coder here (GetMappedPayloadSize/
// EncodeMappedPayload/DecodeMappedPayload), because argumentCoders.h's own generic
// ArrayArgument<T> overloads were 32-bit at the time - this field's length originates from a
// 64-bit GLsizeiptr (see mapTrackingService.cpp) and can legitimately approach or exceed 4 GiB
// on this x64-only backend, which the then-32-bit generic coder could silently truncate/
// corrupt. Now that argumentCoders.h's generic overloads are 64-bit throughout (see that
// header's own top-of-file comment - the same change also closed this gap for every
// OTHER command's own array-typed fields, e.g. glBufferData/glBufferSubData's `data`), this
// field uses the same generic GetSize/Encode/Decode(const ArrayArgument<T>&) overload as
// everything else below, with no bespoke coder of its own and no wire-format change (the
// generic overload already used this exact 1-byte-flag + 8-byte-count + raw-bytes layout).
inline uint64_t GetSize(const MappedDataMetaCommand& command) {
  return GetSize(command.m_Key) + GetSize(command.m_ThreadId) + GetSize(command.m_Buffer) +
         GetSize(command.m_Offset) + GetSize(command.m_Length) + GetSize(command.m_Access) +
         GetSize(command.m_Spans) + GetSize(command.m_Data);
}

inline void Encode(const MappedDataMetaCommand& command, char* dest) {
  uint64_t offset = 0;
  Encode(dest, offset, command.m_Key);
  Encode(dest, offset, command.m_ThreadId);
  Encode(dest, offset, command.m_Buffer);
  Encode(dest, offset, command.m_Offset);
  Encode(dest, offset, command.m_Length);
  Encode(dest, offset, command.m_Access);
  Encode(dest, offset, command.m_Spans);
  Encode(dest, offset, command.m_Data);
}

inline void Decode(const char* src, MappedDataMetaCommand& command) {
  uint64_t offset = 0;
  Decode(src, offset, command.m_Key);
  Decode(src, offset, command.m_ThreadId);
  Decode(src, offset, command.m_Buffer);
  Decode(src, offset, command.m_Offset);
  Decode(src, offset, command.m_Length);
  Decode(src, offset, command.m_Access);
  Decode(src, offset, command.m_Spans);
  Decode(src, offset, command.m_Data);
}

class MappedDataMetaSerializer : public stream::CommandSerializer {
public:
  explicit MappedDataMetaSerializer(const MappedDataMetaCommand& command) {
    m_DataSize = GetSize(command);
    m_Data.reset(new char[static_cast<size_t>(m_DataSize)]);
    Encode(command, m_Data.get());
  }

  unsigned Id() const override {
    return static_cast<unsigned>(CommandId::ID_META_MAPPED_DATA);
  }
};

} // namespace gits::opengl

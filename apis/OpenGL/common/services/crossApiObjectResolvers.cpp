// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "crossApiObjectResolvers.h"

#include "crossApiObjects.h"
#include "handleMapService.h"
#include "objectNameMapService.h"
#include "shareGroupService.h"

#include <optional>
#include <utility>

namespace gits::opengl {

namespace {

using stream::OpenGLObjectKind;

std::optional<GLObjectKind> NameKind(uint32_t kind) {
  switch (static_cast<OpenGLObjectKind>(kind)) {
  case OpenGLObjectKind::Buffer:
    return GLObjectKind::Buffer;
  case OpenGLObjectKind::Texture:
    return GLObjectKind::Texture;
  case OpenGLObjectKind::Renderbuffer:
    return GLObjectKind::Renderbuffer;
  default:
    return std::nullopt;
  }
}

uint64_t RecordedKey(uint32_t kind, uint64_t scope, uint64_t value) {
  if (value == 0) {
    return 0;
  }
  if (kind == static_cast<uint32_t>(OpenGLObjectKind::Context)) {
    return ContextHandleMapService::Get().GetKey(reinterpret_cast<HGLRC>(value));
  }
  if (scope == 0) {
    return 0;
  }
  const uint64_t shareGroup =
      ShareGroupService::Get().GroupFor(reinterpret_cast<const void*>(scope));
  if (kind == static_cast<uint32_t>(OpenGLObjectKind::Sync)) {
    return SyncHandleMapService::Get().GetKey(reinterpret_cast<GLsync>(value), shareGroup);
  }
  const auto nameKind = NameKind(kind);
  return nameKind ? ObjectNameMapService::Get().TryGetKey(*nameKind, shareGroup,
                                                          static_cast<GLuint>(value))
                  : 0;
}

} // namespace

void RegisterRecordedCrossApiObjects() {
  stream::CrossApiObjectRegistry::Get().SetRecordedKeyResolver(
      stream::StreamHeader::Api::API_OPENGL, RecordedKey);
}

void RegisterReplayedCrossApiObjects(std::function<uint64_t(uint64_t)> deviceContext) {
  stream::CrossApiObjectRegistry::Get().SetReplayedObjectResolver(
      stream::StreamHeader::Api::API_OPENGL,
      [deviceContext = std::move(deviceContext)](uint32_t kind, uint64_t key) -> uint64_t {
        switch (static_cast<OpenGLObjectKind>(kind)) {
        case OpenGLObjectKind::Context:
          return reinterpret_cast<uint64_t>(ContextHandleMapService::Get().GetHandle(key));
        case OpenGLObjectKind::DeviceContext:
          return key != 0 && deviceContext ? deviceContext(key) : 0;
        case OpenGLObjectKind::Sync:
          return reinterpret_cast<uint64_t>(SyncHandleMapService::Get().GetHandle(key));
        default:
          break;
        }
        const auto nameKind = NameKind(kind);
        return nameKind ? ObjectNameMapService::Get().GetHandle(*nameKind, key) : 0;
      });
}

} // namespace gits::opengl

// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "crossApiObjects.h"

#include <utility>

namespace gits {
namespace stream {

size_t ObjectIdHash::operator()(const ObjectId& object) const noexcept {
  const uint64_t api = static_cast<uint64_t>(object.Api);
  return std::hash<uint64_t>{}(object.Key ^ (api << 56) ^ (uint64_t{object.Kind} << 48));
}

CrossApiObjectRegistry& CrossApiObjectRegistry::Get() {
  static CrossApiObjectRegistry* registry = new CrossApiObjectRegistry();
  return *registry;
}

void CrossApiObjectRegistry::SetRecordedKeyResolver(StreamHeader::Api api,
                                                    RecordedKeyResolver resolver) {
  std::lock_guard lock(m_Mutex);
  m_RecordedKeyResolvers[api] = std::move(resolver);
}

void CrossApiObjectRegistry::SetReplayedObjectResolver(StreamHeader::Api api,
                                                       ReplayedObjectResolver resolver) {
  std::lock_guard lock(m_Mutex);
  m_ReplayedObjectResolvers[api] = std::move(resolver);
}

bool CrossApiObjectRegistry::HasRecordedKeyResolver(StreamHeader::Api api) const {
  std::lock_guard lock(m_Mutex);
  const auto it = m_RecordedKeyResolvers.find(api);
  return it != m_RecordedKeyResolvers.end() && it->second;
}

bool CrossApiObjectRegistry::HasReplayedObjectResolver(StreamHeader::Api api) const {
  std::lock_guard lock(m_Mutex);
  const auto it = m_ReplayedObjectResolvers.find(api);
  return it != m_ReplayedObjectResolvers.end() && it->second;
}

// The resolvers run without the lock: they take the locks of the services of their API, which
// may call the registry in turn.
uint64_t CrossApiObjectRegistry::GetRecordedKey(StreamHeader::Api api,
                                                uint32_t kind,
                                                uint64_t scope,
                                                uint64_t value) const {
  RecordedKeyResolver resolver;
  {
    std::lock_guard lock(m_Mutex);
    const auto it = m_RecordedKeyResolvers.find(api);
    if (it == m_RecordedKeyResolvers.end()) {
      return 0;
    }
    resolver = it->second;
  }
  return resolver ? resolver(kind, scope, value) : 0;
}

uint64_t CrossApiObjectRegistry::GetReplayedObject(const ObjectId& object) const {
  ReplayedObjectResolver resolver;
  {
    std::lock_guard lock(m_Mutex);
    const auto it = m_ReplayedObjectResolvers.find(object.Api);
    if (it == m_ReplayedObjectResolvers.end()) {
      return 0;
    }
    resolver = it->second;
  }
  return resolver ? resolver(object.Kind, object.Key) : 0;
}

} // namespace stream
} // namespace gits

// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "streamHeader.h"

#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <unordered_map>

namespace gits {
namespace stream {

// An object of one API of a stream as the other APIs know it: the API that recorded it, its kind
// in that API, and the key that API gave it. Each API counts the keys of its objects from 1, so
// only the three together identify an object across APIs. Command keys come from one sequence for
// all APIs of a stream (see recordingSession.h) and are unique by themselves.
struct ObjectId {
  StreamHeader::Api Api{StreamHeader::Api::API_NOT_SET};
  uint32_t Kind{};
  uint64_t Key{};

  auto operator<=>(const ObjectId&) const = default;
};

struct ObjectIdHash {
  size_t operator()(const ObjectId& object) const noexcept;
};

// The kinds of objects of an API that another API refers to, or that own handles another API
// imports. Streams do not hold these values: a command of another API names the kind of an object
// by the argument it takes it in.
enum class OpenGLObjectKind : uint32_t {
  Context = 1,
  // The device context of a window, which a stream holds as the application had it: the player
  // gives the device context of the window it created in its place.
  DeviceContext,
  Buffer,
  Texture,
  Renderbuffer,
  Sync,
};

enum class VulkanObjectKind : uint32_t {
  DeviceMemory = 1,
  Semaphore,
};

enum class OpenCLObjectKind : uint32_t {
  Semaphore = 1,
};

enum class LevelZeroObjectKind : uint32_t {
  // The recorder uses the allocation's range ID because concurrent frees may finish after
  // address reuse. The player uses the recorded base address in stream order.
  Memory = 1,
  Image,
};

constexpr StreamHeader::Api ApiOf(OpenGLObjectKind) {
  return StreamHeader::Api::API_OPENGL;
}

constexpr StreamHeader::Api ApiOf(VulkanObjectKind) {
  return StreamHeader::Api::API_VULKAN;
}

constexpr StreamHeader::Api ApiOf(OpenCLObjectKind) {
  return StreamHeader::Api::API_OPENCL;
}

constexpr StreamHeader::Api ApiOf(LevelZeroObjectKind) {
  return StreamHeader::Api::API_LEVELZERO;
}

template <typename KindT>
constexpr ObjectId MakeObjectId(KindT kind, uint64_t key) {
  return {ApiOf(kind), static_cast<uint32_t>(kind), key};
}

// Resolves the objects of one API that the commands of another API refer to. The API that owns
// the objects registers a resolver of its recorder, which tells the keys of the objects it
// recorded, and one of its player, which tells the objects it replayed for those keys; the API
// that refers to them holds the keys in its stream and asks the registry. Neither API needs the
// headers of the other.
class CrossApiObjectRegistry {
public:
  // The key the recorder gave the object `value` of the kind `kind`, which the API names within
  // `scope`, such as the context of OpenGL whose share group has the name; 0 if it recorded none.
  using RecordedKeyResolver =
      std::function<uint64_t(uint32_t kind, uint64_t scope, uint64_t value)>;
  // The object the player replayed for the object `key` of the kind `kind`, as a number: a name or
  // a handle. 0 if it replayed none.
  using ReplayedObjectResolver = std::function<uint64_t(uint32_t kind, uint64_t key)>;

  // Never destroyed, as recorders of other APIs may still record while static objects are
  // destroyed.
  static CrossApiObjectRegistry& Get();
  CrossApiObjectRegistry(const CrossApiObjectRegistry&) = delete;
  CrossApiObjectRegistry& operator=(const CrossApiObjectRegistry&) = delete;

  // The recorder of an API registers its resolver before it records an object another API may
  // refer to, the player before it replays the first command. A resolver replaces the earlier one
  // of its API.
  void SetRecordedKeyResolver(StreamHeader::Api api, RecordedKeyResolver resolver);
  void SetReplayedObjectResolver(StreamHeader::Api api, ReplayedObjectResolver resolver);
  // Whether GITS records, or replays, the objects of `api` in this process.
  bool HasRecordedKeyResolver(StreamHeader::Api api) const;
  bool HasReplayedObjectResolver(StreamHeader::Api api) const;

  // 0 also when no resolver of the API is registered.
  uint64_t GetRecordedKey(StreamHeader::Api api,
                          uint32_t kind,
                          uint64_t scope,
                          uint64_t value) const;
  uint64_t GetReplayedObject(const ObjectId& object) const;

  template <typename KindT>
  uint64_t GetRecordedKey(KindT kind, uint64_t scope, uint64_t value) const {
    return GetRecordedKey(ApiOf(kind), static_cast<uint32_t>(kind), scope, value);
  }
  template <typename KindT>
  uint64_t GetReplayedObject(KindT kind, uint64_t key) const {
    return GetReplayedObject(MakeObjectId(kind, key));
  }

private:
  CrossApiObjectRegistry() = default;

  mutable std::mutex m_Mutex;
  std::unordered_map<StreamHeader::Api, RecordedKeyResolver> m_RecordedKeyResolvers;
  std::unordered_map<StreamHeader::Api, ReplayedObjectResolver> m_ReplayedObjectResolvers;
};

} // namespace stream
} // namespace gits

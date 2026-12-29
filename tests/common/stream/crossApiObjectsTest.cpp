// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// Host-only tests for the identities of objects across the APIs of a stream, for the registry that
// resolves the objects of one API for the commands of another, and for the owners of exports.

#include "crossApiObjects.h"
#include "externalHandleService.h"
#include "subcaptureSession.h"

#include <cstdint>
#include <catch2/catch_test_macros.hpp>
#include <map>
#include <unordered_set>

namespace {

using gits::stream::CrossApiObjectRegistry;
using gits::stream::ExternalHandleService;
using gits::stream::MakeObjectId;
using gits::stream::ObjectId;
using gits::stream::ObjectIdHash;
using gits::stream::OpenGLObjectKind;
using gits::stream::StreamHeader;
using gits::stream::SubcaptureSession;
using gits::stream::VulkanObjectKind;

TEST_CASE("Object identity includes API and kind", "[common][crossApiObjects]") {
  const ObjectId glBuffer = MakeObjectId(OpenGLObjectKind::Buffer, 5);
  const ObjectId glTexture = MakeObjectId(OpenGLObjectKind::Texture, 5);
  const ObjectId vkMemory = MakeObjectId(VulkanObjectKind::DeviceMemory, 5);
  UNSCOPED_INFO("an identity holds the API of its kind and the key");
  CHECK((glBuffer.Api == StreamHeader::Api::API_OPENGL && glBuffer.Key == 5));
  UNSCOPED_INFO("the same key of two APIs names two objects");
  CHECK(glBuffer != vkMemory);
  UNSCOPED_INFO("the same key of two kinds names two objects");
  CHECK(glBuffer != glTexture);
  UNSCOPED_INFO("equal identities are equal");
  CHECK(glBuffer == MakeObjectId(OpenGLObjectKind::Buffer, 5));
  const std::unordered_set<ObjectId, ObjectIdHash> hashed{glBuffer, glTexture, vkMemory};
  UNSCOPED_INFO("identities are told apart by their hash");
  CHECK((hashed.size() == 3 && hashed.count(MakeObjectId(VulkanObjectKind::DeviceMemory, 5)) == 1));
  std::map<ObjectId, int> ordered{{glBuffer, 1}, {glTexture, 2}, {vkMemory, 3}};
  UNSCOPED_INFO("identities are ordered");
  CHECK((ordered.size() == 3 && ordered[vkMemory] == 3));
}

TEST_CASE("Resolvers are registered and replaced per API", "[common][crossApiObjects]") {
  auto& registry = CrossApiObjectRegistry::Get();
  const auto opengl = StreamHeader::Api::API_OPENGL;
  UNSCOPED_INFO("no resolver is registered at first");
  CHECK((!registry.HasRecordedKeyResolver(opengl) && !registry.HasReplayedObjectResolver(opengl)));
  UNSCOPED_INFO("without a recorder of the API no object has a key");
  CHECK(registry.GetRecordedKey(OpenGLObjectKind::Buffer, 1, 2) == 0);
  UNSCOPED_INFO("without a player of the API no object is replayed");
  CHECK(registry.GetReplayedObject(OpenGLObjectKind::Buffer, 1) == 0);

  registry.SetRecordedKeyResolver(opengl, [](uint32_t kind, uint64_t scope, uint64_t value) {
    return kind == static_cast<uint32_t>(OpenGLObjectKind::Texture) && scope == 7 ? value + 100 : 0;
  });
  UNSCOPED_INFO("the recorder registers its resolver only");
  CHECK((registry.HasRecordedKeyResolver(opengl) && !registry.HasReplayedObjectResolver(opengl)));
  UNSCOPED_INFO("the resolver gets the kind, the scope and the value");
  CHECK(registry.GetRecordedKey(OpenGLObjectKind::Texture, 7, 3) == 103);
  UNSCOPED_INFO("an object the recorder did not record has no key");
  CHECK(registry.GetRecordedKey(OpenGLObjectKind::Buffer, 7, 3) == 0);
  UNSCOPED_INFO("the resolver of one API does not resolve the objects of another");
  CHECK(registry.GetRecordedKey(StreamHeader::Api::API_VULKAN, 3, 7, 3) == 0);

  registry.SetReplayedObjectResolver(
      opengl, [](uint32_t kind, uint64_t key) { return kind == 1 ? key * 2 : 0; });
  UNSCOPED_INFO("the player resolves a key to its object");
  CHECK(registry.GetReplayedObject(OpenGLObjectKind::Context, 21) == 42);
  UNSCOPED_INFO("an API without a player resolves nothing");
  CHECK(registry.GetReplayedObject(MakeObjectId(VulkanObjectKind::Semaphore, 21)) == 0);

  registry.SetReplayedObjectResolver(opengl, [](uint32_t, uint64_t key) { return key; });
  UNSCOPED_INFO("a resolver replaces the earlier one of its API");
  CHECK(registry.GetReplayedObject(OpenGLObjectKind::Context, 21) == 21);
  registry.SetReplayedObjectResolver(opengl, nullptr);
  UNSCOPED_INFO("an empty resolver resolves nothing");
  CHECK((!registry.HasReplayedObjectResolver(opengl) &&
         registry.GetReplayedObject(OpenGLObjectKind::Context, 21) == 0));
}

// The objects of two APIs with the same key own their exports apart.
TEST_CASE("Export ownership is independent across APIs", "[common][crossApiObjects]") {
  auto& handles = ExternalHandleService::Get();
  const ObjectId vkSemaphore = MakeObjectId(VulkanObjectKind::Semaphore, 5);
  const ObjectId otherSemaphore{StreamHeader::Api::API_OPENCL, 1, 5};
  void* const vkHandle = reinterpret_cast<void*>(uintptr_t{0x1230});
  void* const otherHandle = reinterpret_cast<void*>(uintptr_t{0x4560});
  handles.AddRecordedExport(vkSemaphore, 10, vkHandle, false);
  handles.AddRecordedExport(otherSemaphore, 11, otherHandle, false);
  UNSCOPED_INFO("the recorded exports of both owners are found");
  CHECK((handles.GetRecordedExportKey(vkHandle, 12) == 10 &&
         handles.GetRecordedExportKey(otherHandle, 12) == 11));
  UNSCOPED_INFO("an export that follows the import is known but not matched");
  CHECK((handles.GetRecordedExportKey(otherHandle, 11) == 0 &&
         handles.HasRecordedExport(otherHandle)));
  handles.RemoveRecordedExports(otherSemaphore);
  UNSCOPED_INFO("destroying an owner keeps the recorded exports of the same key of another API");
  CHECK((handles.GetRecordedExportKey(vkHandle, 12) == 10 && handles.HasRecordedExport(vkHandle)));
  UNSCOPED_INFO("destroying an owner releases its KMT exports");
  CHECK(!handles.HasRecordedExport(otherHandle));
  handles.RemoveRecordedExports(vkSemaphore);
  UNSCOPED_INFO("no recorded export is left");
  CHECK(!handles.HasRecordedExport(vkHandle));

  handles.AddReplayedExport(vkSemaphore, 10, vkHandle, false);
  handles.AddReplayedExport(otherSemaphore, 11, otherHandle, false);
  handles.RemoveReplayedExports(otherSemaphore);
  UNSCOPED_INFO("destroying an owner keeps the replayed exports of the same key of another API");
  CHECK((handles.GetReplayedExport(10) == vkHandle && handles.GetReplayedExport(11) == nullptr));
  handles.RemoveReplayedExports(vkSemaphore);
  UNSCOPED_INFO("no replayed export is left");
  CHECK(handles.GetReplayedExport(10) == nullptr);

  auto& session = SubcaptureSession::Get();
  const ObjectId vkMemory = MakeObjectId(VulkanObjectKind::DeviceMemory, 7);
  const ObjectId otherMemory{StreamHeader::Api::API_OPENCL, 2, 7};
  session.AddExport(20, vkMemory);
  session.AddExport(21, otherMemory);
  session.SetContentsNotRestored(otherMemory, "not read back");
  session.SetHandBackLayout(20, 0, 3);
  session.SetHandBackLayout(21, 0, 4);
  UNSCOPED_INFO("the contents of owners with the same key are reported apart");
  CHECK((session.ContentsNotRestored(20) == nullptr && session.ContentsNotRestored(21) != nullptr));
  session.RemoveExports(otherMemory);
  UNSCOPED_INFO("destroying an owner keeps the subcapture exports of the same key of another API");
  CHECK((session.IsExportRestored(20) && !session.IsExportRestored(21)));
  UNSCOPED_INFO("destroying an owner keeps the layouts of the same key of another API");
  CHECK(
      (session.GetHandBackLayout(vkMemory, 0) == 3u && !session.GetHandBackLayout(otherMemory, 0)));
  session.RemoveExports(vkMemory);

  const ObjectId otherBinary{StreamHeader::Api::API_OPENCL, 1, 5};
  session.AddSemaphoreExport(30, vkSemaphore, false);
  session.AddSemaphoreExport(31, otherBinary, true);
  session.ImportSemaphore(30);
  session.ImportSemaphore(31);
  session.SetSemaphoreSignaled(otherBinary, false);
  session.SetSemaphoreSignaled(vkSemaphore, true);
  UNSCOPED_INFO("semaphores with the same key share no payload");
  CHECK((session.GetImportedSemaphoreSignaled(vkSemaphore) == true &&
         session.GetImportedSemaphoreSignaled(otherBinary) == false));
}

TEST_CASE("Required objects are tracked separately by kind", "[common][crossApiObjects]") {
  auto& session = SubcaptureSession::Get();
  const ObjectId buffer = MakeObjectId(OpenGLObjectKind::Buffer, 8);
  const ObjectId texture = MakeObjectId(OpenGLObjectKind::Texture, 8);
  UNSCOPED_INFO("no object is required at first");
  CHECK(!session.IsObjectRequired(buffer));
  session.RequireObject(buffer);
  UNSCOPED_INFO("objects of two kinds with the same key are required apart");
  CHECK((session.IsObjectRequired(buffer) && !session.IsObjectRequired(texture)));
  UNSCOPED_INFO("a required object is restored");
  CHECK(session.ObjectNotRestored(buffer) == nullptr);
  session.SetObjectNotRestored(buffer, "deleted");
  UNSCOPED_INFO("the reason an object is not restored is kept for it alone");
  CHECK((session.ObjectNotRestored(buffer) != nullptr &&
         *session.ObjectNotRestored(buffer) == "deleted" &&
         session.ObjectNotRestored(texture) == nullptr));
}

} // namespace

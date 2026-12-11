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
#include <cstdio>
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

int g_Failures = 0;

void Check(bool condition, const char* what) {
  if (!condition) {
    std::printf("FAIL: %s\n", what);
    ++g_Failures;
  }
}

void TestObjectIds() {
  const ObjectId glBuffer = MakeObjectId(OpenGLObjectKind::Buffer, 5);
  const ObjectId glTexture = MakeObjectId(OpenGLObjectKind::Texture, 5);
  const ObjectId vkMemory = MakeObjectId(VulkanObjectKind::DeviceMemory, 5);
  Check(glBuffer.Api == StreamHeader::Api::API_OPENGL && glBuffer.Key == 5,
        "an identity holds the API of its kind and the key");
  Check(glBuffer != vkMemory, "the same key of two APIs names two objects");
  Check(glBuffer != glTexture, "the same key of two kinds names two objects");
  Check(glBuffer == MakeObjectId(OpenGLObjectKind::Buffer, 5), "equal identities are equal");
  const std::unordered_set<ObjectId, ObjectIdHash> hashed{glBuffer, glTexture, vkMemory};
  Check(hashed.size() == 3 && hashed.count(MakeObjectId(VulkanObjectKind::DeviceMemory, 5)) == 1,
        "identities are told apart by their hash");
  std::map<ObjectId, int> ordered{{glBuffer, 1}, {glTexture, 2}, {vkMemory, 3}};
  Check(ordered.size() == 3 && ordered[vkMemory] == 3, "identities are ordered");
}

void TestRegistry() {
  auto& registry = CrossApiObjectRegistry::Get();
  const auto opengl = StreamHeader::Api::API_OPENGL;
  Check(!registry.HasRecordedKeyResolver(opengl) && !registry.HasReplayedObjectResolver(opengl),
        "no resolver is registered at first");
  Check(registry.GetRecordedKey(OpenGLObjectKind::Buffer, 1, 2) == 0,
        "without a recorder of the API no object has a key");
  Check(registry.GetReplayedObject(OpenGLObjectKind::Buffer, 1) == 0,
        "without a player of the API no object is replayed");

  registry.SetRecordedKeyResolver(opengl, [](uint32_t kind, uint64_t scope, uint64_t value) {
    return kind == static_cast<uint32_t>(OpenGLObjectKind::Texture) && scope == 7 ? value + 100 : 0;
  });
  Check(registry.HasRecordedKeyResolver(opengl) && !registry.HasReplayedObjectResolver(opengl),
        "the recorder registers its resolver only");
  Check(registry.GetRecordedKey(OpenGLObjectKind::Texture, 7, 3) == 103,
        "the resolver gets the kind, the scope and the value");
  Check(registry.GetRecordedKey(OpenGLObjectKind::Buffer, 7, 3) == 0,
        "an object the recorder did not record has no key");
  Check(registry.GetRecordedKey(StreamHeader::Api::API_VULKAN, 3, 7, 3) == 0,
        "the resolver of one API does not resolve the objects of another");

  registry.SetReplayedObjectResolver(
      opengl, [](uint32_t kind, uint64_t key) { return kind == 1 ? key * 2 : 0; });
  Check(registry.GetReplayedObject(OpenGLObjectKind::Context, 21) == 42,
        "the player resolves a key to its object");
  Check(registry.GetReplayedObject(MakeObjectId(VulkanObjectKind::Semaphore, 21)) == 0,
        "an API without a player resolves nothing");

  registry.SetReplayedObjectResolver(opengl, [](uint32_t, uint64_t key) { return key; });
  Check(registry.GetReplayedObject(OpenGLObjectKind::Context, 21) == 21,
        "a resolver replaces the earlier one of its API");
  registry.SetReplayedObjectResolver(opengl, nullptr);
  Check(!registry.HasReplayedObjectResolver(opengl) &&
            registry.GetReplayedObject(OpenGLObjectKind::Context, 21) == 0,
        "an empty resolver resolves nothing");
}

// The objects of two APIs with the same key own their exports apart.
void TestExportOwners() {
  auto& handles = ExternalHandleService::Get();
  const ObjectId vkSemaphore = MakeObjectId(VulkanObjectKind::Semaphore, 5);
  const ObjectId otherSemaphore{StreamHeader::Api::API_OPENCL, 1, 5};
  void* const vkHandle = reinterpret_cast<void*>(uintptr_t{0x1230});
  void* const otherHandle = reinterpret_cast<void*>(uintptr_t{0x4560});
  handles.AddRecordedExport(vkSemaphore, 10, vkHandle, false);
  handles.AddRecordedExport(otherSemaphore, 11, otherHandle, false);
  Check(handles.GetRecordedExportKey(vkHandle, 12) == 10 &&
            handles.GetRecordedExportKey(otherHandle, 12) == 11,
        "the recorded exports of both owners are found");
  Check(handles.GetRecordedExportKey(otherHandle, 11) == 0 &&
            handles.HasRecordedExport(otherHandle),
        "an export that follows the import is known but not matched");
  handles.RemoveRecordedExports(otherSemaphore);
  Check(handles.GetRecordedExportKey(vkHandle, 12) == 10 && handles.HasRecordedExport(vkHandle),
        "destroying an owner keeps the recorded exports of the same key of another API");
  Check(!handles.HasRecordedExport(otherHandle), "destroying an owner releases its KMT exports");
  handles.RemoveRecordedExports(vkSemaphore);
  Check(!handles.HasRecordedExport(vkHandle), "no recorded export is left");

  handles.AddReplayedExport(vkSemaphore, 10, vkHandle, false);
  handles.AddReplayedExport(otherSemaphore, 11, otherHandle, false);
  handles.RemoveReplayedExports(otherSemaphore);
  Check(handles.GetReplayedExport(10) == vkHandle && handles.GetReplayedExport(11) == nullptr,
        "destroying an owner keeps the replayed exports of the same key of another API");
  handles.RemoveReplayedExports(vkSemaphore);
  Check(handles.GetReplayedExport(10) == nullptr, "no replayed export is left");

  auto& session = SubcaptureSession::Get();
  const ObjectId vkMemory = MakeObjectId(VulkanObjectKind::DeviceMemory, 7);
  const ObjectId otherMemory{StreamHeader::Api::API_OPENCL, 2, 7};
  session.AddExport(20, vkMemory);
  session.AddExport(21, otherMemory);
  session.SetContentsNotRestored(otherMemory, "not read back");
  session.SetHandBackLayout(20, 0, 3);
  session.SetHandBackLayout(21, 0, 4);
  Check(session.ContentsNotRestored(20) == nullptr && session.ContentsNotRestored(21) != nullptr,
        "the contents of owners with the same key are reported apart");
  session.RemoveExports(otherMemory);
  Check(session.IsExportRestored(20) && !session.IsExportRestored(21),
        "destroying an owner keeps the subcapture exports of the same key of another API");
  Check(session.GetHandBackLayout(vkMemory, 0) == 3u && !session.GetHandBackLayout(otherMemory, 0),
        "destroying an owner keeps the layouts of the same key of another API");
  session.RemoveExports(vkMemory);

  const ObjectId otherBinary{StreamHeader::Api::API_OPENCL, 1, 5};
  session.AddSemaphoreExport(30, vkSemaphore, false);
  session.AddSemaphoreExport(31, otherBinary, true);
  session.ImportSemaphore(30);
  session.ImportSemaphore(31);
  session.SetSemaphoreSignaled(otherBinary, false);
  session.SetSemaphoreSignaled(vkSemaphore, true);
  Check(session.GetImportedSemaphoreSignaled(vkSemaphore) == true &&
            session.GetImportedSemaphoreSignaled(otherBinary) == false,
        "semaphores with the same key share no payload");
}

void TestRequiredObjects() {
  auto& session = SubcaptureSession::Get();
  const ObjectId buffer = MakeObjectId(OpenGLObjectKind::Buffer, 8);
  const ObjectId texture = MakeObjectId(OpenGLObjectKind::Texture, 8);
  Check(!session.IsObjectRequired(buffer), "no object is required at first");
  session.RequireObject(buffer);
  Check(session.IsObjectRequired(buffer) && !session.IsObjectRequired(texture),
        "objects of two kinds with the same key are required apart");
  Check(session.ObjectNotRestored(buffer) == nullptr, "a required object is restored");
  session.SetObjectNotRestored(buffer, "deleted");
  Check(session.ObjectNotRestored(buffer) != nullptr &&
            *session.ObjectNotRestored(buffer) == "deleted" &&
            session.ObjectNotRestored(texture) == nullptr,
        "the reason an object is not restored is kept for it alone");
}

} // namespace

int main() {
  TestObjectIds();
  TestRegistry();
  TestExportOwners();
  TestRequiredObjects();
  if (g_Failures != 0) {
    std::printf("%d checks failed\n", g_Failures);
    return 1;
  }
  std::printf("All cross-API object checks passed\n");
  return 0;
}

// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "directStorageLayer.h"
#include "arguments.h"
#include "configurationLib.h"
#include "log.h"
#include "exception.h"
#include "to_string/toStr.h"

#include <chrono>

namespace gits {
namespace DirectX {

DirectStorageLayer::DirectStorageLayer()
    : Layer("DirectStoragePlayer"),
      m_ResourcesFilePath(Configurator::Get().common.player.streamDir /
                          "DirectStorageResources.bin") {}

DirectStorageLayer::~DirectStorageLayer() {
  try {
    CompleteAllBatches();
    for (const auto& [queueKey, buffers] : m_Buffers) {
      LOG_WARNING << "DirectStorageLayer - Queue O" << keyToStr(queueKey) << " has "
                  << buffers.size() << " unsubmitted memory destination request(s) at shutdown";
    }
  } catch (...) {
    topmost_exception_handler("DirectStorageLayer::~DirectStorageLayer");
  }
}

void DirectStorageLayer::ClearCompletedBatches(ObjectKey queueKey) {
  auto itDeque = m_InflightBatches.find(queueKey);
  if (itDeque == m_InflightBatches.end()) {
    return;
  }
  auto& dq = itDeque->second;
  while (!dq.empty()) {
    HANDLE h = dq.front()->CompletionEvent.Get();
    if (WaitForSingleObject(h, 0) != WAIT_OBJECT_0) {
      break;
    }
    dq.pop_front();
  }
  if (dq.empty()) {
    m_InflightBatches.erase(itDeque);
  }
}

void DirectStorageLayer::CompleteAllBatches() {
  DWORD timeout = 60000; // 60 sec
  if (Configurator::Get().directx.player.infiniteWaitForFence) {
    timeout = INFINITE;
  }
  while (!m_InflightBatches.empty()) {
    auto itMap = m_InflightBatches.begin();
    auto& dq = itMap->second;
    while (!dq.empty()) {
      DWORD ret = WaitForSingleObject(dq.front()->CompletionEvent.Get(), timeout);
      if (ret == WAIT_TIMEOUT) {
        LOG_ERROR << "DirectStorageLayer - Timeout while waiting for queue " << itMap->first
                  << " completion";
      }
      dq.pop_front();
    }
    m_InflightBatches.erase(itMap);
  }
}

void DirectStorageLayer::WaitForStatusArray(IDStorageStatusArray* statusArray, UINT32 index) {
  if (!statusArray) {
    return;
  }
  const auto deadline = Configurator::Get().directx.player.infiniteWaitForFence
                            ? std::chrono::steady_clock::time_point::max()
                            : std::chrono::steady_clock::now() + std::chrono::milliseconds(60000);

  while (!statusArray->IsComplete(index)) {
    if (std::chrono::steady_clock::now() >= deadline) {
      LOG_ERROR << "DirectStorageLayer - Timeout waiting for status array index " << index;
      return;
    }
  }
}

void DirectStorageLayer::Pre(IDStorageFactoryOpenFileCommand& c) {
  c.m_path.Value = const_cast<LPWSTR>(m_ResourcesFilePath.c_str());
}

bool DirectStorageLayer::IsRequestSupported(const DSTORAGE_REQUEST& request) {
  // Custom compression is not supported
  // Memory source is not supported
  return !(request.Options.CompressionFormat & DSTORAGE_CUSTOM_COMPRESSION_0) &&
         request.Options.SourceType != DSTORAGE_REQUEST_SOURCE_MEMORY;
}

void DirectStorageLayer::PrepareRequest(ObjectKey queueKey,
                                        DSTORAGE_REQUEST& request,
                                        UINT64 newOffset) {
  if (request.Options.SourceType == DSTORAGE_REQUEST_SOURCE_FILE) {
    // Update the source file offset to the new offset
    request.Source.File.Offset = newOffset;
  }
  if (request.Options.DestinationType == DSTORAGE_REQUEST_DESTINATION_MEMORY) {
    // Allocate a buffer for the request and set it as the destination buffer
    m_Buffers[queueKey].emplace_back(request.Destination.Memory.Size);
    request.Destination.Memory.Buffer = m_Buffers[queueKey].back().data();
  }
}

void DirectStorageLayer::Pre(IDStorageQueueEnqueueRequestCommand& c) {
  GITS_ASSERT(c.m_request.Value);
  auto& request = *c.m_request.Value;
  if (!IsRequestSupported(request)) {
    c.Skip = true;
    return;
  }
  PrepareRequest(c.m_Object.Key, request, c.m_request.NewOffset);
}

void DirectStorageLayer::Pre(IDStorageQueue3EnqueueRequestsCommand& c) {
  auto& requests = c.m_requests;
  if (!requests.Value) {
    return;
  }

  // Unsupported requests are removed from the batch, the remaining ones are compacted in place
  unsigned count = 0;
  for (unsigned i = 0; i < requests.Size; ++i) {
    if (!IsRequestSupported(requests.Value[i])) {
      continue;
    }
    if (count != i) {
      requests.Value[count] = requests.Value[i];
      requests.FileKeys[count] = requests.FileKeys[i];
      requests.ResourceKeys[count] = requests.ResourceKeys[i];
      requests.NewOffsets[count] = requests.NewOffsets[i];
    }
    PrepareRequest(c.m_Object.Key, requests.Value[count], requests.NewOffsets[count]);
    ++count;
  }

  requests.Size = count;
  requests.FileKeys.resize(count);
  requests.ResourceKeys.resize(count);
  requests.NewOffsets.resize(count);
  c.m_numRequests.Value = count;
  if (count == 0) {
    // A skipped batch does not wait for its fence.
    c.m_fence.Key = 0;
    c.m_fence.Value = nullptr;
    c.m_value.Value = 0;
    c.Skip = true;
  }
}

void DirectStorageLayer::Pre(IDStorageQueue1EnqueueSetEventCommand& c) {
  // Synchronization is handled by this layer, not the original stream
  c.Skip = true;
}

void DirectStorageLayer::Pre(IDStorageCustomDecompressionQueueSetRequestResultsCommand& c) {
  c.Skip = true;
}

void DirectStorageLayer::Pre(IDStorageCompressionCodecCompressBufferCommand& c) {
  // Data buffers are recorded as capture-time addresses, not contents
  c.Skip = true;
}

void DirectStorageLayer::Pre(IDStorageCompressionCodecDecompressBufferCommand& c) {
  // Data buffers are recorded as capture-time addresses, not contents
  c.Skip = true;
}

void DirectStorageLayer::Pre(IDStorageQueueSubmitCommand& c) {
  auto queueKey = c.m_Object.Key;
  ClearCompletedBatches(queueKey);

  auto batch = std::make_unique<Batch>();
  batch->CompletionEvent.Attach(CreateEventA(nullptr, FALSE, FALSE, nullptr));
  auto itBuffers = m_Buffers.find(queueKey);
  if (itBuffers != m_Buffers.end()) {
    batch->Buffers = std::move(itBuffers->second);
    m_Buffers.erase(itBuffers);
  }

  auto* queue = static_cast<IDStorageQueue1*>(c.m_Object.Value);
  queue->EnqueueSetEvent(batch->CompletionEvent.Get());

  m_InflightBatches[queueKey].push_back(std::move(batch));
}

void DirectStorageLayer::Pre(IDStorageStatusArrayIsCompleteCommand& c) {
  if (c.Skip) {
    return;
  }
  if (c.m_Result.Value) {
    WaitForStatusArray(c.m_Object.Value, c.m_index.Value);
  }
}

void DirectStorageLayer::Pre(IDStorageStatusArrayGetHResultCommand& c) {
  if (c.Skip) {
    return;
  }
  if (c.m_Result.Value != E_PENDING) {
    WaitForStatusArray(c.m_Object.Value, c.m_index.Value);
  }
}

} // namespace DirectX
} // namespace gits

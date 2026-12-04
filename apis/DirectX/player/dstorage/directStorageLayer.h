// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "layerAuto.h"

#include <deque>
#include <list>
#include <memory>
#include <wrl.h>
#include <unordered_map>

namespace gits {
namespace DirectX {

class DirectStorageLayer : public Layer {
public:
  DirectStorageLayer();
  ~DirectStorageLayer();

  void Pre(IDStorageFactoryOpenFileCommand& c) override;
  void Pre(IDStorageQueueEnqueueRequestCommand& c) override;
  void Pre(IDStorageQueue3EnqueueRequestsCommand& c) override;
  void Pre(IDStorageQueueSubmitCommand& c) override;
  void Pre(IDStorageStatusArrayIsCompleteCommand& c) override;
  void Pre(IDStorageStatusArrayGetHResultCommand& c) override;

  // Skip
  void Pre(IDStorageQueue1EnqueueSetEventCommand& c) override;
  void Pre(IDStorageCustomDecompressionQueueSetRequestResultsCommand& c) override;
  void Pre(IDStorageCompressionCodecCompressBufferCommand& c) override;
  void Pre(IDStorageCompressionCodecDecompressBufferCommand& c) override;

private:
  using Buffer = std::vector<std::byte>;

  struct Batch {
    Microsoft::WRL::Wrappers::Event CompletionEvent;
    std::list<Buffer> Buffers;
  };

  static bool IsRequestSupported(const DSTORAGE_REQUEST& request);
  void PrepareRequest(ObjectKey queueKey, DSTORAGE_REQUEST& request, UINT64 newOffset);
  void ClearCompletedBatches(ObjectKey queueKey);
  void CompleteAllBatches();
  void WaitForStatusArray(IDStorageStatusArray* statusArray, UINT32 index);

  std::wstring m_ResourcesFilePath;
  std::unordered_map<ObjectKey, std::list<Buffer>> m_Buffers;
  std::unordered_map<ObjectKey, std::deque<std::unique_ptr<Batch>>> m_InflightBatches;
};

} // namespace DirectX
} // namespace gits

// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once
#include "arguments.h"

#include "commandsAuto.h"
#include "orderingRecorder.h"
#include "directx.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <filesystem>
#include <fstream>
#include <unordered_map>

namespace gits {
namespace DirectX {

class CaptureManager;

class DirectStorageService {
public:
  DirectStorageService(CaptureManager& manager, stream::OrderingRecorder& recorder);
  ~DirectStorageService();
  DirectStorageService(const DirectStorageService&) = delete;
  DirectStorageService& operator=(const DirectStorageService&) = delete;

  void OpenFile(IDStorageFactoryOpenFileCommand& c);
  void EnqueueRequest(IDStorageQueueEnqueueRequestCommand& c);
  void EnqueueRequests(IDStorageQueue3EnqueueRequestsCommand& c);

  void BeginQueueCall(ObjectKey queueKey, IDStorageQueue* queue);
  void EndQueueCall(ObjectKey queueKey,
                    IDStorageQueue* queue,
                    unsigned entryCount,
                    unsigned threadId);

private:
  void Close();
  void StoreRequestData(const DSTORAGE_REQUEST& request, ObjectKey fileKey, UINT64& newOffsetOut);

  struct QueueState {
    std::mutex Mutex;
    UINT16 RequestCountUntilAutoSubmit{};
  };
  QueueState& GetQueueState(ObjectKey queueKey);

  struct DataBlock {
    uint64_t NewOffset{};
    uint64_t Size{};
  };

  CaptureManager& m_Manager;
  stream::OrderingRecorder& m_Recorder;
  bool m_CaptureDirectStorage{};
  unsigned m_StreamSavedSubscription{};
  std::filesystem::path m_OutFilePath{};
  std::ofstream m_OutFile{};
  bool m_Closed{};
  std::mutex m_MapMutex{};
  std::unordered_map<ObjectKey, std::filesystem::path> m_StorageFiles{};
  std::unordered_map<std::filesystem::path, std::unordered_map<uint64_t, DataBlock>>
      m_FileBlockByPathByOffset;
  std::mutex m_QueueStatesMutex{};
  std::unordered_map<ObjectKey, std::unique_ptr<QueueState>> m_QueueStates{};
  std::atomic<bool> m_AutoSubmitLogged{};
  std::atomic<bool> m_CustomCompressionLogged{};
  std::atomic<bool> m_MemorySourceLogged{};
};

} // namespace DirectX
} // namespace gits

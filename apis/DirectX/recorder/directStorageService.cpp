// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "directStorageService.h"
#include "log.h"
#include "exception.h"
#include "configurationLib.h"
#include "messageBus.h"

#include <fstream>
#include <iostream>

namespace gits {
namespace DirectX {

DirectStorageService::DirectStorageService() {
  const auto& cfg = Configurator::Get();
  m_CaptureDirectStorage = cfg.directx.recorder.captureDirectStorage;
  if (m_CaptureDirectStorage) {
    const std::filesystem::path& outFileDir =
        Configurator::IsPlayer() ? cfg.common.player.subcapturePath : cfg.common.recorder.dumpPath;
    m_OutFilePath = outFileDir / "DirectStorageResources.bin";
    m_StreamSavedSubscription = MessageBus::get().subscribe(
        {PUBLISHER_RECORDER, TOPIC_STREAM_SAVED}, [this](Topic, const MessagePtr&) { Close(); });
  }
}

DirectStorageService::~DirectStorageService() {
  try {
    if (m_CaptureDirectStorage) {
      MessageBus::get().unsubscribe(m_StreamSavedSubscription);
    }
    Close();
  } catch (...) {
    topmost_exception_handler("DirectStorageService::~DirectStorageService");
  }
}

void DirectStorageService::Close() {
  std::lock_guard<std::mutex> lock(m_MapMutex);
  m_Closed = true;
  if (m_OutFile.is_open()) {
    m_OutFile.close();
    if (m_OutFile.fail()) {
      LOG_ERROR << "DirectStorage - Failed to write " << m_OutFilePath.string();
    }
  }
}

void DirectStorageService::OpenFile(IDStorageFactoryOpenFileCommand& c) {
  if (!m_CaptureDirectStorage) {
    return;
  }
  std::lock_guard<std::mutex> lock(m_MapMutex);
  if (m_Closed) {
    return;
  }
  if (!m_OutFile.is_open()) {
    m_OutFile.open(m_OutFilePath, std::ios::binary);
    if (!m_OutFile.is_open()) {
      LOG_ERROR << "DirectStorage - Failed to create " << m_OutFilePath.string();
    }
  }
  m_StorageFiles[c.m_ppv.Key] = c.m_path.Value;
}

void DirectStorageService::EnqueueRequest(IDStorageQueueEnqueueRequestCommand& c) {
  if (!m_CaptureDirectStorage) {
    return;
  }
  GITS_ASSERT(c.m_request.Value);
  StoreRequestData(*c.m_request.Value, c.m_request.FileKey, c.m_request.NewOffset);
}

void DirectStorageService::EnqueueRequests(IDStorageQueue3EnqueueRequestsCommand& c) {
  if (!m_CaptureDirectStorage || !c.m_requests.Value) {
    return;
  }
  for (unsigned i = 0; i < c.m_requests.Size; ++i) {
    StoreRequestData(c.m_requests.Value[i], c.m_requests.FileKeys[i], c.m_requests.NewOffsets[i]);
  }
}

void DirectStorageService::StoreRequestData(const DSTORAGE_REQUEST& request,
                                            ObjectKey fileKey,
                                            UINT64& newOffsetOut) {
  if ((request.Options.CompressionFormat & DSTORAGE_CUSTOM_COMPRESSION_0) ||
      (request.Options.SourceType == DSTORAGE_REQUEST_SOURCE_MEMORY) ||
      (request.Options.DestinationType == DSTORAGE_REQUEST_DESTINATION_MEMORY)) {
    return;
  }
  GITS_ASSERT(fileKey != ObjectKey{});

  std::lock_guard<std::mutex> lock(m_MapMutex);
  if (m_Closed) {
    return;
  }
  auto itFile = m_StorageFiles.find(fileKey);
  if (itFile == m_StorageFiles.end()) {
    LOG_ERROR << "DirectStorage - Request references unknown file O" << fileKey;
    return;
  }
  const std::filesystem::path& filePath = itFile->second;
  std::unordered_map<uint64_t, DataBlock>& dataBlocks = m_FileBlockByPathByOffset[filePath];

  const uint64_t offset = request.Source.File.Offset;
  const uint64_t size = request.Source.File.Size;
  auto itDataBlock = dataBlocks.find(offset);
  if (itDataBlock != dataBlocks.end() && size <= itDataBlock->second.Size) {
    newOffsetOut = itDataBlock->second.NewOffset;
    return;
  }

  std::vector<char> buffer(size);
  std::ifstream inputFile(filePath, std::ios::binary);
  inputFile.seekg(offset);
  inputFile.read(buffer.data(), size);
  if (!inputFile) {
    LOG_ERROR << "DirectStorage - Failed to read " << size << " bytes at offset " << offset
              << " from " << filePath.string();
    return;
  }

  const uint64_t newOffset = m_OutFile.tellp();
  m_OutFile.write(buffer.data(), size);
  if (!m_OutFile) {
    LOG_ERROR << "DirectStorage - Failed to write " << size << " bytes to "
              << m_OutFilePath.string();
    return;
  }
  dataBlocks[offset] = DataBlock{newOffset, size};
  newOffsetOut = newOffset;
}

} // namespace DirectX
} // namespace gits

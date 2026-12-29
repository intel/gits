// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "commandSerializer.h"
#include "streamWriter.h"
#include "tbb/concurrent_queue.h"

#include <array>
#include <queue>
#include <map>
#include <memory>
#include <mutex>
#include <atomic>
#include <thread>
#include <vector>

namespace gits {
namespace stream {

// Is given each command written to the stream, in stream order, on the writing thread.
class WriteObserver {
public:
  virtual ~WriteObserver() = default;
  virtual void Written(const CommandSerializer& serializer) = 0;
};

class OrderingRecorder {
public:
  OrderingRecorder();
  ~OrderingRecorder();
  OrderingRecorder(const OrderingRecorder&) = delete;
  OrderingRecorder& operator=(const OrderingRecorder&) = delete;

  void Record(size_t key, stream::CommandSerializer* serializer);
  void Skip(size_t key);
  // Writes all recorded commands and closes the stream. Commands recorded later are dropped. A
  // thread that calls it while another closes the recorder returns after that one has, so a
  // subscriber of the messages published while it closes must not wait for a thread that calls it.
  // The recorder logs and ignores an exception of such a subscriber.
  void Close();
  // Any thread may add an observer at any time; it sees the commands written after that and must
  // live until Close() returns, as it is never removed. At most one observer per recording API.
  void AddWriteObserver(WriteObserver& observer);

private:
  struct OrderedSerializer {
    size_t Key;
    stream::CommandSerializer* Serializer;

    bool operator>(const OrderedSerializer& other) const {
      return Key > other.Key;
    }
  };

  struct KeyRange {
    size_t StartKey;
    size_t EndKey;
  };

  struct RecorderTask {
    union {
      OrderedSerializer Serializer;
      size_t SkippedKey;
    };
    enum class Type {
      OrderedSerializer,
      SkippedKey
    } Type;
  };

  void ConditionalFlush();
  void ProcessQueue();
  void SkipImpl(size_t key);
  void OrderedRecord(OrderedSerializer serializer);
  void UpdateNextKey();
  void CheckPendingSerializers();
  void Write(const stream::CommandSerializer& serializer);
  std::map<size_t, KeyRange>::iterator GetSkippedRangeIt(size_t key);

  std::unique_ptr<stream::StreamWriter> m_Recorder;
  std::array<WriteObserver*, 4> m_WriteObservers{};
  std::atomic<size_t> m_WriteObserversNum{};
  std::mutex m_WriteObserversMutex;
  // Held while the recorder closes, by the thread that closes it, which a subscriber of the
  // messages it publishes may ask to close it again.
  std::recursive_mutex m_CloseMutex;
  std::atomic_flag m_Closing{};
  std::atomic<bool> m_Closed{};
  size_t m_NextKey{1};
  std::map<size_t, KeyRange> m_SkippedKeyRanges;
  std::priority_queue<OrderedSerializer,
                      std::vector<OrderedSerializer>,
                      std::greater<OrderedSerializer>>
      m_Serializers;

  tbb::concurrent_queue<RecorderTask> m_ConcurrentQueue;
  std::thread m_Thread;

  static constexpr size_t BYTES_CHECK_INTERVAL = 64 * 1024 * 1024;
  static constexpr size_t BYTES_ALLOWED_DIFFERENCE = 256 * 1024 * 1024;
  std::atomic<size_t> m_ScheduledBytes{};
  std::atomic<size_t> m_ProcessedBytes{};
  std::atomic<size_t> m_LastCheckedBytes{};
};

} // namespace stream
} // namespace gits

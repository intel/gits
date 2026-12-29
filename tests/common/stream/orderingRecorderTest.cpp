// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// Host-only tests for the observers of the commands the ordering recorder writes: they see the
// commands of the stream in stream order, and the stream is the same with and without them.

#include "orderingRecorder.h"
#include "commandId.h"
#include "configurator.h"
#include "messageBus.h"
#include "streamHeader.h"
#include "streamReader.h"

#include <catch2/catch_test_macros.hpp>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {

using gits::stream::CommandFactory;
using gits::stream::CommandRunner;
using gits::stream::CommandSerializer;
using gits::stream::OrderingRecorder;
using gits::stream::StreamHeader;
using gits::stream::StreamReader;
using gits::stream::WriteObserver;

constexpr unsigned kCommandId = static_cast<unsigned>(gits::stream::ApiId::ID_OPENGL) * 0x10000 + 1;
constexpr unsigned kFrameEndId = static_cast<unsigned>(gits::stream::CommonCommandId::ID_FRAME_END);
constexpr unsigned kThreads = 4;
// Keys up to kKeys are recorded or skipped, except kMissingKey, so no later key is written.
constexpr uint64_t kKeys = 20000;
constexpr uint64_t kMissingKey = 15001;

struct WrittenCommand {
  unsigned Id{};
  uint64_t Key{};
  bool operator==(const WrittenCommand& other) const {
    return Id == other.Id && Key == other.Key;
  }
};

class Serializer : public CommandSerializer {
public:
  Serializer(unsigned id, uint64_t key) : m_Id(id) {
    m_DataSize = sizeof(key);
    m_Data.reset(new char[sizeof(key)]);
    std::memcpy(m_Data.get(), &key, sizeof(key));
  }
  unsigned Id() const override {
    return m_Id;
  }

private:
  unsigned m_Id;
};

class Observer : public WriteObserver {
public:
  void Written(const CommandSerializer& serializer) override {
    uint64_t key{};
    std::memcpy(&key, serializer.Data(), sizeof(key));
    m_Written.push_back({serializer.Id(), key});
  }
  std::vector<WrittenCommand> m_Written;
};

class Runner : public CommandRunner {
public:
  Runner(unsigned id, std::vector<WrittenCommand>& written) : m_Id(id), m_Written(written) {}
  void Run() override {
    uint64_t key{};
    std::memcpy(&key, m_Data, sizeof(key));
    m_Written.push_back({m_Id, key});
  }

private:
  unsigned m_Id;
  std::vector<WrittenCommand>& m_Written;
};

class Factory : public CommandFactory {
public:
  explicit Factory(std::vector<WrittenCommand>& written) : m_Written(written) {}
  CommandRunner* CreateCommand(unsigned id) override {
    return new Runner(id, m_Written);
  }

private:
  std::vector<WrittenCommand>& m_Written;
};

unsigned IdOf(uint64_t key) {
  return key % 10 == 0 ? kFrameEndId : kCommandId;
}

bool IsSkipped(uint64_t key) {
  return key % 7 == 0;
}

std::vector<WrittenCommand> ExpectedStream() {
  std::vector<WrittenCommand> expected;
  for (uint64_t key = 1; key < kMissingKey; ++key) {
    if (!IsSkipped(key)) {
      expected.push_back({IdOf(key), key});
    }
  }
  return expected;
}

std::vector<WrittenCommand> ReadStream(const std::filesystem::path& path) {
  std::vector<WrittenCommand> written;
  std::ifstream file(path, std::ios::binary);
  StreamHeader::Get().ReadHeader(file);
  Factory factory(written);
  std::vector<CommandFactory*> factories{&factory};
  StreamReader reader(factories, file);
  reader.Run();
  return written;
}

// Records from several threads, so the commands reach the recorder out of key order.
std::vector<WrittenCommand> RecordStream(const std::filesystem::path& dir,
                                         const std::vector<Observer*>& observers) {
  std::filesystem::remove_all(dir);
  gits::Configurator::GetMutable().common.recorder.dumpPath = dir;
  {
    OrderingRecorder recorder;
    for (Observer* observer : observers) {
      recorder.AddWriteObserver(*observer);
    }
    std::vector<std::thread> threads;
    for (unsigned thread = 0; thread < kThreads; ++thread) {
      threads.emplace_back([&recorder, thread] {
        for (uint64_t key = 1 + thread; key <= kKeys; key += kThreads) {
          if (key == kMissingKey) {
            continue;
          }
          if (IsSkipped(key)) {
            recorder.Skip(key);
          } else {
            recorder.Record(key, new Serializer(IdOf(key), key));
          }
        }
      });
    }
    for (std::thread& thread : threads) {
      thread.join();
    }
    recorder.Close();
    recorder.Record(kMissingKey, new Serializer(kCommandId, kMissingKey));
  }
  return ReadStream(dir / "stream.gits");
}

void TestWithoutObservers(const std::filesystem::path& dir) {
  UNSCOPED_INFO(
      "without observers, the stream holds the commands up to the missing key in key order");
  CHECK(RecordStream(dir, {}) == ExpectedStream());
}

void TestObservers(const std::filesystem::path& dir) {
  Observer first;
  Observer second;
  const std::vector<WrittenCommand> stream = RecordStream(dir, {&first, &second});
  UNSCOPED_INFO("with observers, the stream is the same as without them");
  CHECK(stream == ExpectedStream());
  UNSCOPED_INFO("an observer sees the commands of the stream in stream order");
  CHECK(first.m_Written == stream);
  UNSCOPED_INFO("each observer sees the commands of the stream");
  CHECK(second.m_Written == stream);
}

class CountingObserver : public WriteObserver {
public:
  void Written(const CommandSerializer&) override {
    ++m_Written;
  }

  std::atomic<uint64_t> m_Written{};
};

// A thread that closes the recorder while another closes it returns after that one has.
void TestConcurrentClose(const std::filesystem::path& dir) {
  std::filesystem::remove_all(dir);
  gits::Configurator::GetMutable().common.recorder.dumpPath = dir;
  constexpr uint64_t commands = 20000;
  CountingObserver observer;
  std::vector<uint64_t> writtenAtReturn(kThreads, 0);
  {
    OrderingRecorder recorder;
    recorder.AddWriteObserver(observer);
    for (uint64_t key = 1; key <= commands; ++key) {
      recorder.Record(key, new Serializer(kCommandId, key));
    }
    std::atomic<bool> start{false};
    std::vector<std::thread> threads;
    for (unsigned thread = 0; thread < kThreads; ++thread) {
      threads.emplace_back([&, thread] {
        while (!start) {
          std::this_thread::yield();
        }
        recorder.Close();
        writtenAtReturn[thread] = observer.m_Written;
      });
    }
    start = true;
    for (std::thread& thread : threads) {
      thread.join();
    }
  }
  for (unsigned thread = 0; thread < kThreads; ++thread) {
    UNSCOPED_INFO("every thread returns from Close after it wrote all");
    CHECK(writtenAtReturn[thread] == commands);
  }
}

// A subscriber of the messages published while the recorder closes may throw, which keeps the
// recorder neither from writing the stream nor from the messages that follow.
void TestThrowingSubscriber(const std::filesystem::path& dir) {
  std::filesystem::remove_all(dir);
  gits::Configurator::GetMutable().common.recorder.dumpPath = dir;
  gits::MessageBus& bus = gits::MessageBus::get();
  unsigned failing = bus.subscribe(
      {gits::PUBLISHER_RECORDER, gits::TOPIC_RECORDER_CLOSING},
      [](gits::Topic, const gits::MessagePtr&) { throw std::runtime_error("stop failed"); });
  bool stopped = false;
  unsigned followingStop =
      bus.subscribe({gits::PUBLISHER_RECORDER, gits::TOPIC_RECORDER_CLOSING},
                    [&](gits::Topic, const gits::MessagePtr&) { stopped = true; });
  unsigned failingSaved = bus.subscribe(
      {gits::PUBLISHER_RECORDER, gits::TOPIC_STREAM_SAVED},
      [](gits::Topic, const gits::MessagePtr&) { throw std::runtime_error("save failed"); });
  bool saved = false;
  unsigned following = bus.subscribe({gits::PUBLISHER_RECORDER, gits::TOPIC_STREAM_SAVED},
                                     [&](gits::Topic, const gits::MessagePtr&) { saved = true; });
  {
    OrderingRecorder recorder;
    for (uint64_t key = 1; key <= 100; ++key) {
      recorder.Record(key, new Serializer(kCommandId, key));
    }
    recorder.Close();
  }
  bus.unsubscribe(failing);
  bus.unsubscribe(followingStop);
  bus.unsubscribe(failingSaved);
  bus.unsubscribe(following);
  UNSCOPED_INFO("the stream is written even when a subscriber throws during close");
  CHECK(ReadStream(dir / "stream.gits").size() == 100);
  UNSCOPED_INFO("the subscribers that follow a failing one get the messages");
  CHECK((stopped && saved));
}

} // namespace

TEST_CASE("Recorder observers see the stream in key order", "[common][orderingRecorder]") {
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / "gits_ordering_recorder_test";
  TestWithoutObservers(dir);
  TestObservers(dir);
  TestConcurrentClose(dir);
  TestThrowingSubscriber(dir);
  std::filesystem::remove_all(dir);
}

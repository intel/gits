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
#include "streamHeader.h"
#include "streamReader.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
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

int g_Failures = 0;

void Check(bool condition, const char* what) {
  if (!condition) {
    std::printf("FAIL: %s\n", what);
    ++g_Failures;
  }
}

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
  Check(RecordStream(dir, {}) == ExpectedStream(),
        "without observers, the stream holds the commands up to the missing key in key order");
}

void TestObservers(const std::filesystem::path& dir) {
  Observer first;
  Observer second;
  const std::vector<WrittenCommand> stream = RecordStream(dir, {&first, &second});
  Check(stream == ExpectedStream(), "with observers, the stream is the same as without them");
  Check(first.m_Written == stream, "an observer sees the commands of the stream in stream order");
  Check(second.m_Written == stream, "each observer sees the commands of the stream");
}

} // namespace

int main() {
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / "gits_ordering_recorder_test";
  TestWithoutObservers(dir);
  TestObservers(dir);
  std::filesystem::remove_all(dir);
  if (g_Failures) {
    std::printf("%d check(s) failed\n", g_Failures);
    return EXIT_FAILURE;
  }
  std::printf("All ordering recorder tests passed\n");
  return EXIT_SUCCESS;
}

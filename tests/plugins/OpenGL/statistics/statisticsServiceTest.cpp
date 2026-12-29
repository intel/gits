// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "statisticsLayerAuto.h"

#include "configurator.h"
#include "orderingRecorder.h"
#include "yaml-cpp/yaml.h"

#include <catch2/catch_test_macros.hpp>

#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

// Checks the statistics the player and the recorder write: those of the service with a message bus
// of the test's own, and those of the layer observing the stream an ordering recorder writes.

namespace gits::opengl {
namespace {

void EndFrame(MessageBus& bus, unsigned frame) {
  bus.publish({PUBLISHER_PLAYER, TOPIC_FRAME_END}, std::make_shared<FrameEndMessage>(frame));
}

struct Written {
  unsigned WritesNum{};
  // The statistics written last.
  YAML::Node Statistics;
};

// Runs `calls` on a service counting `names`, publishes `exitTopics` and returns what the service
// wrote.
Written Run(StatisticsConfig config,
            const std::vector<std::string>& names,
            const std::function<void(StatisticsService&, MessageBus&)>& calls,
            const std::vector<Topic>& exitTopics) {
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / "gits_opengl_statistics_test";
  std::error_code error;
  std::filesystem::remove_all(dir, error);
  // The recorder writes into a dump directory that may not exist.
  if (!config.IsCapture) {
    std::filesystem::create_directories(dir);
  }
  config.Output = (dir / "statistics.yml").string();
  Written written;
  MessageBus bus;
  const unsigned id = bus.subscribe({PUBLISHER_PLUGIN, TOPIC_STATISTICS_WRITTEN},
                                    [&written](Topic, const MessagePtr&) { ++written.WritesNum; });
  {
    StatisticsService service(config, bus, names);
    calls(service, bus);
    for (const Topic& topic : exitTopics) {
      bus.publish(topic, std::make_shared<Message>());
    }
  }
  bus.unsubscribe(id);
  if (written.WritesNum > 0) {
    written.Statistics = YAML::LoadFile(config.Output);
  }
  std::filesystem::remove_all(dir, error);
  return written;
}

// Replays `calls` on a service counting `names` and returns the written statistics.
YAML::Node Replay(const std::vector<std::string>& names,
                  const std::function<void(StatisticsService&, MessageBus&)>& calls) {
  return Run({}, names, calls, {{PUBLISHER_PLAYER, TOPIC_PROGRAM_EXIT}}).Statistics;
}

StatisticsConfig RecorderConfig(bool isRecording) {
  StatisticsConfig config;
  config.IsCapture = true;
  config.IsRecording = isRecording;
  return config;
}

// Each call of the statistics as "Name Num FrNum MinPFr MaxPFr".
std::vector<std::string> Calls(const YAML::Node& statistics) {
  std::vector<std::string> calls;
  for (const YAML::Node& call : statistics["ApiCalls"]["OpenGL"]) {
    calls.push_back(call["Name"].as<std::string>() + " " + call["Num"].as<std::string>() + " " +
                    call["FrNum"].as<std::string>() + " " + call["MinPFr"].as<std::string>() + " " +
                    call["MaxPFr"].as<std::string>());
  }
  return calls;
}

// Two frames of commands 0 to 3 of {"glVertex2f", "glBegin", "glEnd", "glFlush"}, and commands
// counted by name after the last frame end.
void ReplayFrames(StatisticsService& service, MessageBus& bus) {
  service.Command(1, STATE_RESTORE_KEY_MASK | 1);
  service.Command(0, 2);
  service.Command(0, 3);
  service.Command(0, 4);
  // The player ends the frames where the stream does.
  service.SwapBuffers();
  EndFrame(bus, 1);
  service.Command(0, 5);
  service.Command(3, 6);
  service.Command(3, 7);
  EndFrame(bus, 2);
  service.Command("glEnd", 8);
  service.Command("glNotInTheListEXT", 9);
}

void TestFrames() {
  const YAML::Node statistics = Replay({"glVertex2f", "glBegin", "glEnd", "glFlush"}, ReplayFrames);
  UNSCOPED_INFO(
      "commands are sorted by name, and those first called after some frames have no calls in "
      "the frames before");
  CHECK(Calls(statistics) ==
        std::vector<std::string>{"glBegin 1 1 0 1", "glEnd 1 0 0 0", "glFlush 2 1 0 2",
                                 "glNotInTheListEXT 1 0 0 0", "glVertex2f 4 2 1 3"});
  const YAML::Node summary = statistics["Statistics"];
  UNSCOPED_INFO("the summary counts the commands, frames and calls");
  CHECK((summary["ApiFunctionsNum"].as<unsigned>() == 5 &&
         summary["FramesNum"].as<unsigned>() == 2 && summary["CallsNum"].as<unsigned>() == 9 &&
         summary["StateInitCallsNum"].as<unsigned>() == 1));
}

void TestNoFrames() {
  const YAML::Node statistics =
      Replay({"glClear", "glBegin"}, [](StatisticsService& service, MessageBus&) {
        service.Command(1, 1);
        service.Command("glBegin", 2);
      });
  UNSCOPED_INFO("a command of a stream without frames has no calls per frame");
  CHECK(Calls(statistics) == std::vector<std::string>{"glBegin 2 0 0 0"});
}

// Two frames of {"glClear", "wglSwapBuffers"}, and a swap after the last frame end, as layers are
// given them.
void Record(StatisticsService& service, MessageBus& bus) {
  service.Command(0, 1);
  service.Command(1, 2);
  // The recorder ends the frames at swaps, not where a stream does.
  EndFrame(bus, 1);
  service.SwapBuffers();
  service.Command(0, 3);
  service.SwapBuffers();
  service.Command(1, 4);
}

// The same, as the recorder writes them.
void Write(StatisticsService& service) {
  service.WrittenCommand(0);
  service.WrittenCommand(1);
  service.WrittenFrameEnd();
  service.WrittenCommand(0);
  service.WrittenFrameEnd();
  service.WrittenCommand(1);
}

const std::vector<std::string> g_RecordedCalls{"glClear 2 2 1 1", "wglSwapBuffers 2 1 0 1"};

void CheckRecorded(const Written& written) {
  UNSCOPED_INFO("the recorder writes the statistics once");
  CHECK(written.WritesNum == 1);
  UNSCOPED_INFO("the recorder ends the frames at frame ends");
  CHECK(Calls(written.Statistics) == g_RecordedCalls);
  const YAML::Node summary = written.Statistics["Statistics"];
  UNSCOPED_INFO("the recorder counts the frames and calls");
  CHECK((summary["FramesNum"].as<unsigned>() == 2 && summary["CallsNum"].as<unsigned>() == 4));
}

// While recording, the commands written to the stream are counted, not those layers are given.
void TestRecordedStream() {
  const Written written = Run(RecorderConfig(true), {"glClear", "wglSwapBuffers"},
                              [](StatisticsService& service, MessageBus& bus) {
                                Record(service, bus);
                                Write(service);
                              },
                              {{PUBLISHER_PLUGIN, TOPIC_CLOSE_RECORDER},
                               {PUBLISHER_RECORDER, TOPIC_PROGRAM_EXIT},
                               {PUBLISHER_RECORDER, TOPIC_STREAM_SAVED},
                               {PUBLISHER_RECORDER, TOPIC_STREAM_SAVED}});
  CheckRecorded(written);
}

void TestNoRecordedStream() {
  const Written written = Run(RecorderConfig(false), {"glClear", "wglSwapBuffers"}, Record,
                              {{PUBLISHER_PLUGIN, TOPIC_CLOSE_RECORDER},
                               {PUBLISHER_RECORDER, TOPIC_PROGRAM_EXIT},
                               {PUBLISHER_RECORDER, TOPIC_STREAM_SAVED}});
  CheckRecorded(written);
}

void TestThreads() {
  constexpr unsigned threadsNum = 4;
  constexpr unsigned callsNum = 100000;
  const Written written = Run(RecorderConfig(false), {"glVertex2f", "glColor3f"},
                              [](StatisticsService& service, MessageBus&) {
                                std::vector<std::thread> threads;
                                for (unsigned i = 0; i < threadsNum; ++i) {
                                  threads.emplace_back([&service] {
                                    for (unsigned j = 0; j < callsNum; ++j) {
                                      service.Command(0, j);
                                      service.Command(1, j);
                                    }
                                    service.SwapBuffers();
                                  });
                                }
                                for (std::thread& thread : threads) {
                                  thread.join();
                                }
                              },
                              {{PUBLISHER_RECORDER, TOPIC_PROGRAM_EXIT}});
  const YAML::Node calls = written.Statistics["ApiCalls"]["OpenGL"];
  const YAML::Node summary = written.Statistics["Statistics"];
  UNSCOPED_INFO("the recorder counts the calls of every thread");
  CHECK((calls.size() == 2 && calls[0]["Num"].as<unsigned>() == threadsNum * callsNum &&
         calls[1]["Num"].as<unsigned>() == threadsNum * callsNum &&
         summary["FramesNum"].as<unsigned>() == threadsNum &&
         summary["CallsNum"].as<unsigned>() == 2 * threadsNum * callsNum));
}

// Threads count indexed commands while another counts names, most of them missing from the list.
void TestNamesWhileCounting() {
  constexpr unsigned runsNum = 20;
  constexpr unsigned threadsNum = 4;
  constexpr unsigned callsNum = 50000;
  constexpr unsigned namesNum = 1000;
  for (unsigned run = 0; run < runsNum; ++run) {
    CAPTURE(run);
    const Written written =
        Run(RecorderConfig(false), {"glVertex2f", "glColor3f"},
            [](StatisticsService& service, MessageBus&) {
              std::vector<std::thread> threads;
              for (unsigned i = 0; i < threadsNum; ++i) {
                threads.emplace_back([&service] {
                  for (unsigned j = 0; j < callsNum; ++j) {
                    service.Command(0, j);
                  }
                });
              }
              threads.emplace_back([&service] {
                for (unsigned i = 0; i < namesNum; ++i) {
                  service.Command("glNotInTheList" + std::to_string(i), i);
                  service.Command("glNotInTheList" + std::to_string(i), STATE_RESTORE_KEY_MASK);
                  service.Command("glColor3f", i);
                }
              });
              for (std::thread& thread : threads) {
                thread.join();
              }
            },
            {{PUBLISHER_RECORDER, TOPIC_PROGRAM_EXIT}});
    const YAML::Node calls = written.Statistics["ApiCalls"]["OpenGL"];
    bool namesCounted = calls.size() == namesNum + 2;
    for (const YAML::Node& call : calls) {
      const std::string name = call["Name"].as<std::string>();
      unsigned expectedNum = 2;
      if (name == "glVertex2f") {
        expectedNum = threadsNum * callsNum;
      } else if (name == "glColor3f") {
        expectedNum = namesNum;
      }
      namesCounted = namesCounted && call["Num"].as<unsigned>() == expectedNum;
    }
    const YAML::Node summary = written.Statistics["Statistics"];
    UNSCOPED_INFO("names missing from the list are counted while other threads count");
    CHECK((namesCounted &&
           summary["CallsNum"].as<unsigned>() == threadsNum * callsNum + 3 * namesNum &&
           summary["StateInitCallsNum"].as<unsigned>() == namesNum));
  }
}

// A command whose data is only its key, as the statistics count written commands by their ID.
class KeySerializer : public stream::CommandSerializer {
public:
  KeySerializer(unsigned id, uint64_t key) : m_Id(id) {
    m_DataSize = sizeof(key);
    m_Data.reset(new char[sizeof(key)]);
    std::memcpy(m_Data.get(), &key, sizeof(key));
  }
  KeySerializer(CommandId id, uint64_t key) : KeySerializer(static_cast<unsigned>(id), key) {}
  unsigned Id() const override {
    return m_Id;
  }

private:
  unsigned m_Id;
};

class LayerObserver : public stream::WriteObserver {
public:
  explicit LayerObserver(Layer& layer) : m_Layer(layer) {}
  void Written(const stream::CommandSerializer& serializer) override {
    m_Layer.Written(serializer);
  }

private:
  Layer& m_Layer;
};

// The recorders stay subscribed to the message bus of the process until it exits.
std::vector<std::unique_ptr<stream::OrderingRecorder>> g_Recorders;

// Records with `record` while a statistics layer observes the stream, publishes program exit, at
// which the recorder closes, then records with `recordAfterClose`, and returns what the layer
// wrote. The recorder subscribes to the message bus before or after the layer.
Written RecordStream(
    bool recorderFirst,
    const std::function<void(stream::OrderingRecorder&, StatisticsLayer&)>& record,
    const std::function<void(stream::OrderingRecorder&, StatisticsLayer&)>& recordAfterClose) {
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / "gits_opengl_statistics_test";
  std::error_code error;
  std::filesystem::remove_all(dir, error);
  Configurator::GetMutable().common.recorder.dumpPath = dir;
  StatisticsConfig config = RecorderConfig(true);
  config.Output = (dir / "statistics.yml").string();
  MessageBus& bus = MessageBus::get();
  Written written;
  const unsigned id = bus.subscribe({PUBLISHER_PLUGIN, TOPIC_STATISTICS_WRITTEN},
                                    [&written](Topic, const MessagePtr&) { ++written.WritesNum; });
  {
    std::unique_ptr<stream::OrderingRecorder> recorder;
    if (recorderFirst) {
      recorder = std::make_unique<stream::OrderingRecorder>();
    }
    StatisticsLayer layer(config, bus);
    if (!recorderFirst) {
      recorder = std::make_unique<stream::OrderingRecorder>();
    }
    LayerObserver observer(layer);
    UNSCOPED_INFO("the layer observes the stream while recording");
    CHECK(layer.ObservesStream());
    recorder->AddWriteObserver(observer);
    record(*recorder, layer);
    bus.publish({PUBLISHER_RECORDER, TOPIC_PROGRAM_EXIT}, std::make_shared<Message>());
    recordAfterClose(*recorder, layer);
    bus.publish({PUBLISHER_RECORDER, TOPIC_STREAM_SAVED}, std::make_shared<Message>());
    g_Recorders.push_back(std::move(recorder));
  }
  bus.unsubscribe(id);
  if (written.WritesNum > 0) {
    written.Statistics = YAML::LoadFile(config.Output);
  }
  std::filesystem::remove_all(dir, error);
  return written;
}

void GiveLayerCalls(StatisticsLayer& layer) {
  glClearCommand clear;
  layer.Post(clear);
  wglSwapBuffersCommand swap;
  swap.m_Return.Value = 1;
  layer.Post(swap);
}

// Two frames, then a command after a key that is never recorded, which the stream therefore does
// not hold. Layers are given more calls than the stream holds.
void RecordFrames(stream::OrderingRecorder& recorder, StatisticsLayer& layer) {
  GiveLayerCalls(layer);
  recorder.Record(1, new KeySerializer(CommandId::ID_GLCLEAR, 1));
  recorder.Record(2, new KeySerializer(CommandId::ID_WGLSWAPBUFFERS, 2));
  recorder.Record(3, new KeySerializer(CommandId::ID_FRAME_END, 3));
  recorder.Record(4, new KeySerializer(CommandId::ID_META_WINDOW_GEOMETRY, 4));
  recorder.Record(5, new UnsupportedCommandSerializer(UnsupportedCommand(1, "glNotInTheListEXT")));
  recorder.Skip(6);
  recorder.Record(7, new KeySerializer(CommandId::ID_GLCLEAR, 7));
  // A command of another API.
  recorder.Record(
      8, new KeySerializer(static_cast<unsigned>(stream::ApiId::ID_VULKAN) * 0x10000 + 1, 8));
  recorder.Record(9, new KeySerializer(CommandId::ID_WGLSWAPBUFFERS, 9));
  recorder.Record(10, new KeySerializer(CommandId::ID_FRAME_END, 10));
  recorder.Record(11, new KeySerializer(CommandId::ID_GLCLEAR, 11));
  GiveLayerCalls(layer);
  recorder.Record(13, new KeySerializer(CommandId::ID_GLCLEAR, 13));
}

void RecordAfterClose(stream::OrderingRecorder& recorder, StatisticsLayer& layer) {
  GiveLayerCalls(layer);
  recorder.Record(12, new KeySerializer(CommandId::ID_GLCLEAR, 12));
}

void TestStreamContents(bool recorderFirst) {
  CAPTURE(recorderFirst);
  const Written written = RecordStream(recorderFirst, RecordFrames, RecordAfterClose);
  UNSCOPED_INFO("the recorder writes the statistics of a stream once");
  CHECK(written.WritesNum == 1);
  UNSCOPED_INFO("the recorder counts the commands the stream holds, whichever subscribes first");
  CHECK(Calls(written.Statistics) ==
        std::vector<std::string>{"WindowGeometryMeta 1 1 0 1", "glClear 3 2 1 1",
                                 "glNotInTheListEXT 1 1 0 1", "wglSwapBuffers 2 2 1 1"});
  const YAML::Node summary = written.Statistics["Statistics"];
  UNSCOPED_INFO("the recorder counts the frames the stream holds");
  CHECK((summary["FramesNum"].as<unsigned>() == 2 && summary["CallsNum"].as<unsigned>() == 7));
}

// Two threads record out of key order: one the glClear of odd keys, from the last one, the other
// the glFlush of even keys and a frame end every 100 keys.
void TestWrittenFrames() {
  constexpr uint64_t keysNum = 10000;
  const Written written = RecordStream(
      true,
      [](stream::OrderingRecorder& recorder, StatisticsLayer& layer) {
        std::thread clears([&recorder, &layer] {
          for (uint64_t i = 0; i < keysNum / 2; ++i) {
            const uint64_t key = keysNum - 1 - 2 * i;
            GiveLayerCalls(layer);
            recorder.Record(key, new KeySerializer(CommandId::ID_GLCLEAR, key));
          }
        });
        std::thread flushes([&recorder] {
          for (uint64_t key = 2; key <= keysNum; key += 2) {
            const CommandId id = key % 100 == 0 ? CommandId::ID_FRAME_END : CommandId::ID_GLFLUSH;
            recorder.Record(key, new KeySerializer(id, key));
          }
        });
        clears.join();
        flushes.join();
      },
      [](stream::OrderingRecorder&, StatisticsLayer&) {});
  UNSCOPED_INFO("the recorder counts the commands in the frames the stream places them in");
  CHECK(Calls(written.Statistics) ==
        std::vector<std::string>{"glClear 5000 100 50 50", "glFlush 4900 100 49 49"});
  UNSCOPED_INFO("the recorder counts the frames of the stream");
  CHECK(written.Statistics["Statistics"]["FramesNum"].as<unsigned>() == 100);
}

// A layer that uses the arguments of commands, as layers do unless they say otherwise.
class ArgumentsLayer : public Layer {
public:
  ArgumentsLayer() : Layer("Arguments") {}
};

void TestCommandArguments() {
  MessageBus bus;
  StatisticsLayer statistics(RecorderConfig(false), bus);
  ArgumentsLayer arguments;
  UNSCOPED_INFO("the statistics use no command arguments");
  CHECK(!statistics.UsesCommandArguments());
  UNSCOPED_INFO("commands have their arguments while recording");
  CHECK((BuildsCommandArguments(true, std::vector<Layer*>{&statistics}) &&
         BuildsCommandArguments(true, std::vector<Layer*>{&arguments})));
  UNSCOPED_INFO("commands have no arguments while not recording if no layer uses them");
  CHECK((!BuildsCommandArguments(false, std::vector<Layer*>{}) &&
         !BuildsCommandArguments(false, std::vector<Layer*>{&statistics})));
  UNSCOPED_INFO("commands have their arguments while not recording if a layer uses them");
  CHECK(BuildsCommandArguments(false, std::vector<Layer*>{&statistics, &arguments}));
  UNSCOPED_INFO("commands have their arguments while not recording if only a Post layer uses them");
  CHECK(BuildsCommandArguments(false, std::vector<Layer*>{&statistics},
                               std::vector<Layer*>{&statistics, &arguments}));
}

// Gives `layer` a command with only its key, thread, m_Skip and m_Return, as the recorder does
// while not recording if no layer uses command arguments.
template <typename CommandT>
void GiveWithoutArguments(Layer& layer, CommandT& command, uint64_t key) {
  command.m_ThreadId = 1;
  command.m_Key = key;
  layer.Pre(command);
  layer.Post(command);
}

void TestCommandsWithoutArguments() {
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / "gits_opengl_statistics_test";
  std::error_code error;
  std::filesystem::remove_all(dir, error);
  std::filesystem::create_directories(dir);
  StatisticsConfig config = RecorderConfig(false);
  config.Output = (dir / "statistics.yml").string();
  MessageBus bus;
  Written written;
  const unsigned id = bus.subscribe({PUBLISHER_PLUGIN, TOPIC_STATISTICS_WRITTEN},
                                    [&written](Topic, const MessagePtr&) { ++written.WritesNum; });
  {
    StatisticsLayer layer(config, bus);
    uint64_t key = 0;
    const auto clear = [&layer, &key] {
      glClearCommand command;
      GiveWithoutArguments(layer, command, ++key);
    };
    const auto swap = [&layer, &key](int result, bool skip) {
      wglSwapBuffersCommand command;
      command.m_Skip = skip;
      command.m_Return.Value = result;
      GiveWithoutArguments(layer, command, ++key);
    };
    clear();
    clear();
    swap(1, false);
    clear();
    // Neither a failed nor a skipped swap ends a frame.
    swap(0, false);
    swap(1, true);
    clear();
    swap(1, false);
    bus.publish({PUBLISHER_RECORDER, TOPIC_PROGRAM_EXIT}, std::make_shared<Message>());
  }
  bus.unsubscribe(id);
  if (written.WritesNum > 0) {
    written.Statistics = YAML::LoadFile(config.Output);
  }
  std::filesystem::remove_all(dir, error);
  UNSCOPED_INFO("the statistics of commands without arguments are written once");
  CHECK(written.WritesNum == 1);
  UNSCOPED_INFO("commands without arguments are counted by their ID");
  CHECK(Calls(written.Statistics) ==
        std::vector<std::string>{"glClear 4 2 2 2", "wglSwapBuffers 4 2 1 3"});
  const YAML::Node summary = written.Statistics["Statistics"];
  UNSCOPED_INFO("swaps without arguments end the frames");
  CHECK((summary["FramesNum"].as<unsigned>() == 2 && summary["CallsNum"].as<unsigned>() == 8));
}

// These scenarios use the same recorder dump directory and must not run in parallel.
TEST_CASE("OpenGL statistics counts player and recorder commands", "[OpenGL][statistics]") {
  SECTION("Frames in the player") {
    TestFrames();
  }
  SECTION("Commands without frames") {
    TestNoFrames();
  }
  SECTION("Recorder with a stream") {
    TestRecordedStream();
  }
  SECTION("Recorder without a stream") {
    TestNoRecordedStream();
  }
  SECTION("Calls from multiple threads") {
    TestThreads();
  }
  SECTION("Concurrent indexed and named commands") {
    TestNamesWhileCounting();
  }
  SECTION("Stream contents in either subscription order") {
    TestStreamContents(true);
    TestStreamContents(false);
  }
  SECTION("Commands written out of key order") {
    TestWrittenFrames();
  }
  SECTION("Argument requirements of layers") {
    TestCommandArguments();
  }
  SECTION("Commands recorded without arguments") {
    TestCommandsWithoutArguments();
  }
}

} // namespace
} // namespace gits::opengl

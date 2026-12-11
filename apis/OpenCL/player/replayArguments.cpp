// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "replayArguments.h"

#include "buildOptions.h"
#include "clDispatchAuto.h"
#include "configurator.h"
#include "contextProperties.h"
#include "externalHandleService.h"
#include "log.h"
#include "playerManager.h"
#include "programBinaryQuery.h"
#include "queryText.h"
#include "svmService.h"

#include <process.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace gits::opencl {

namespace {

// Writes the files of include directories that a stream holds, to new directories in a
// directory of the player under that for temporary files, which it removes when it exits.
// The directory is named after the process, which no other running player is; one that a
// player that did not exit normally left there with that name is removed first.
class IncludeDirectoryWriter {
public:
  ~IncludeDirectoryWriter() {
    if (!m_Root.empty()) {
      std::error_code error;
      std::filesystem::remove_all(m_Root, error);
    }
  }

  // A new directory, or nothing if the player cannot create it.
  std::optional<std::filesystem::path> NewDirectory() {
    const std::lock_guard lock(m_Mutex);
    std::error_code error;
    if (m_Root.empty() && !CreateRoot(error)) {
      LOG_ERROR << "The player cannot create a directory for the include files the stream "
                   "holds: "
                << error.message() << ". The build reads the include directories as recorded.";
      return std::nullopt;
    }
    std::filesystem::path directory = m_Root / std::to_string(m_Directories++);
    std::filesystem::create_directories(directory, error);
    if (error) {
      LOG_ERROR << "The player cannot create the directory " << directory.string()
                << " for the include files the stream holds: " << error.message()
                << ". The build reads the include directories as recorded.";
      return std::nullopt;
    }
    return directory;
  }

  // Writes `files` to `directory`, which is in one NewDirectory created; returns false if the
  // player cannot.
  bool Write(const std::filesystem::path& directory, const std::vector<IncludeFile>& files) {
    const std::lock_guard lock(m_Mutex);
    std::error_code error;
    for (const IncludeFile& file : files) {
      const std::filesystem::path name = std::filesystem::path(file.Name).lexically_normal();
      if (name.empty() || name.has_root_path() || *name.begin() == "..") {
        LOG_ERROR << "The stream holds an include file named " << file.Name
                  << ", which is not in its directory. The build reads the include directory "
                     "as recorded.";
        return false;
      }
      const std::filesystem::path path = directory / name;
      std::filesystem::create_directories(path.parent_path(), error);
      std::ofstream stream(path, std::ios::binary);
      stream.write(reinterpret_cast<const char*>(file.Data.data()),
                   static_cast<std::streamsize>(file.Data.size()));
      if (!stream) {
        LOG_ERROR << "The player cannot write the include file " << path.string()
                  << ". The build reads the include directory as recorded.";
        return false;
      }
    }
    std::filesystem::create_directories(directory, error);
    if (error) {
      LOG_ERROR << "The player cannot create the include directory " << directory.string() << ": "
                << error.message() << ". The build reads it as recorded.";
      return false;
    }
    return true;
  }

private:
  bool CreateRoot(std::error_code& error) {
    const std::filesystem::path temporary = std::filesystem::temp_directory_path(error);
    if (error) {
      return false;
    }
    const std::filesystem::path root =
        temporary / ("gitsOpenCLIncludes" + std::to_string(_getpid()));
    std::filesystem::remove_all(root, error);
    if (error) {
      return false;
    }
    if (!std::filesystem::create_directory(root, error)) {
      if (!error) {
        error = std::make_error_code(std::errc::file_exists);
      }
      return false;
    }
    m_Root = root;
    return true;
  }

  std::mutex m_Mutex;
  std::filesystem::path m_Root;
  unsigned m_Directories{};
};

IncludeDirectoryWriter& IncludeDirectories() {
  static IncludeDirectoryWriter writer;
  return writer;
}

// Translates addresses with `translate`, as TranslateAddresses describes, and logs it; `what`
// names the words that `translate` is given.
template <typename What, typename Translate>
void TranslateAndLog(const char* command, What what, Translate translate) {
  if (!Configurator::Get().opencl.player.translateStoredSvmAddresses) {
    static std::once_flag informed;
    std::call_once(informed, [] {
      LOG_INFO << "OpenCL.Player.TranslateStoredSvmAddresses is false: the player writes data "
                  "to shared virtual memory and to unified shared memory, and passes the values "
                  "of kernel arguments, as recorded, so kernels that follow addresses stored in "
                  "them read memory at the addresses of the recording.";
    });
    return;
  }
  size_t ambiguous = 0;
  const size_t translated = translate(&ambiguous);
  if (ambiguous != 0) {
    static std::once_flag warned;
    std::call_once(warned, [&] {
      LOG_WARNING << command << ": " << ambiguous << " words of " << what()
                  << " are both the start of shared virtual or unified shared memory of the "
                     "stream and the end of other such memory, which do not adjoin in the "
                     "replay. Each is taken for the start, so a kernel that takes it for the end "
                     "of an array reads other memory (logged once; the debug log counts the "
                     "words of each command).";
    });
    LOG_DEBUG << command << ": " << ambiguous << " words of " << what()
              << " were taken for the start of memory that the end of other memory adjoins "
                 "in the stream.";
  }
  if (translated == 0) {
    return;
  }
  static std::once_flag informed;
  std::call_once(informed, [] {
    LOG_INFO << "The player replaces each 8-byte word of data it writes to shared virtual "
                "memory or unified shared memory, and of the value of a kernel argument, that "
                "is an address in such memory of the stream by the address in the replay, also "
                "a number that has the bytes of such an address. The debug log counts the "
                "words of each command.";
  });
  LOG_DEBUG << command << ": " << translated << " words of " << what()
            << " were taken for addresses in shared virtual or unified shared memory of the "
               "stream.";
}

// The device context of WGL among the properties a context of the replay was created with is
// one of the OpenGL replay; the stream names the device context of the recorded application,
// as the OpenGL backend does.
void RestoreRecordedDeviceContexts(InfoQueryArgument& arg) {
  const size_t count =
      std::min(arg.Data.size(), arg.Recorded.size()) / sizeof(cl_context_properties);
  for (size_t i = 0; i + 1 < count; i += 2) {
    cl_context_properties name{};
    std::memcpy(&name, arg.Data.data() + i * sizeof(name), sizeof(name));
    if (name == 0) {
      break;
    }
    if (name == CL_WGL_HDC_KHR &&
        std::memcmp(arg.Recorded.data() + i * sizeof(name), &name, sizeof(name)) == 0) {
      std::memcpy(arg.Data.data() + (i + 1) * sizeof(name),
                  arg.Recorded.data() + (i + 1) * sizeof(name), sizeof(name));
    }
  }
  arg.Recorded.clear();
}

} // namespace

void UpdateHandle(ContextPropertiesArgument& arg) {
  if (const char* property =
          InteropContextPropertyName(arg.Value.data(), arg.Value.size(), GlObjectsReplayed())) {
    throw std::runtime_error(
        std::string("The stream creates an OpenCL context with ") + property +
        ", which shares an object of another API with it. GITS did not record that API, so "
        "the player has no such object to give the driver: the stream cannot be replayed.");
  }
  arg.Replayed = arg.Value;
  for (size_t i = 1; i < arg.Replayed.size(); i += 2) {
    cl_context_properties& value = arg.Replayed[i];
    if (arg.Replayed[i - 1] == CL_CONTEXT_PLATFORM) {
      value = reinterpret_cast<cl_context_properties>(
          HandleMapService::Get().GetHandle<cl_platform_id>(arg.PlatformKey));
    } else if (arg.Replayed[i - 1] == CL_GL_CONTEXT_KHR) {
      void* const glContext = ReplayedGlContext(arg.GlContextKey);
      if (glContext == nullptr) {
        throw std::runtime_error(
            "The stream creates an OpenCL context with CL_GL_CONTEXT_KHR, which shares the "
            "objects of the OpenGL context GL:O" +
            std::to_string(arg.GlContextKey) +
            " with it, and the OpenGL replay created no such context: the stream cannot be "
            "replayed. A stream holds it only if it was recorded with the OpenGL interceptor of "
            "GITS as well.");
      }
      value = reinterpret_cast<cl_context_properties>(glContext);
    } else if (arg.Replayed[i - 1] == CL_WGL_HDC_KHR) {
      value = reinterpret_cast<cl_context_properties>(
          ReplayedGlDeviceContext(reinterpret_cast<void*>(arg.Value[i])));
    }
  }
}

void* ReplayedExport(GITSKey exportKey) {
  if (exportKey == 0) {
    return nullptr;
  }
  void* const handle = stream::ExternalHandleService::Get().GetReplayedExport(exportKey);
  if (handle == nullptr) {
    throw std::runtime_error(
        "The stream passes OpenCL a Windows handle that the command " + std::to_string(exportKey) +
        " exported, and that command exported no handle in the replay: the stream cannot be "
        "replayed. The commands of the API that exported it have to be replayed with it.");
  }
  return handle;
}

void UpdateHandle(ImageDescArgument& arg) {
  arg.Value.buffer = HandleMapService::Get().GetHandle<cl_mem>(arg.MemObjectKey);
}

void UpdateHandle(KernelArgValueArgument& arg) {
  void* handle = nullptr;
  switch (arg.ContentType) {
  case KernelArgValueArgument::Content::MemObject:
    handle = HandleMapService::Get().GetHandle<cl_mem>(arg.Key);
    break;
  case KernelArgValueArgument::Content::Sampler:
    handle = HandleMapService::Get().GetHandle<cl_sampler>(arg.Key);
    break;
  default:
    TranslateAndLog(
        "clSetKernelArg", [] { return std::string("the value of a kernel argument"); },
        [&](size_t* ambiguous) { return TranslateKernelArgAddresses(arg, ambiguous); });
    return;
  }
  const uint8_t* bytes = reinterpret_cast<const uint8_t*>(&handle);
  arg.Data.assign(bytes, bytes + sizeof(handle));
}

namespace {

// The binaries of programs in the replay, by the keys of the programs, which a query of each
// kept (KeepProgramBinaries). They are kept until the player exits, also after the program was
// released, since a later command may create a program from a binary of it.
class ReplayedProgramBinaries {
public:
  static ReplayedProgramBinaries& Get() {
    static ReplayedProgramBinaries binaries;
    return binaries;
  }

  void Set(GITSKey program, std::vector<std::vector<uint8_t>> binaries) {
    const std::lock_guard lock(m_Mutex);
    m_Binaries[program] = std::move(binaries);
  }

  void Remove(GITSKey program) {
    const std::lock_guard lock(m_Mutex);
    m_Binaries.erase(program);
  }

  // The binary of the program `program` for its device `index`; empty if there is none.
  std::vector<uint8_t> Find(GITSKey program, uint32_t index) {
    const std::lock_guard lock(m_Mutex);
    const auto it = m_Binaries.find(program);
    if (it == m_Binaries.end() || index >= it->second.size()) {
      return {};
    }
    return it->second[index];
  }

private:
  std::mutex m_Mutex;
  std::unordered_map<GITSKey, std::vector<std::vector<uint8_t>>> m_Binaries;
};

} // namespace

void UpdateHandle(ProgramBinariesArgument& arg) {
  arg.Replaced.assign(arg.Value.size(), false);
  for (size_t i = 0; i < arg.Value.size() && i < arg.SourcePrograms.size(); ++i) {
    const GITSKey program = arg.SourcePrograms[i];
    if (program == 0) {
      continue;
    }
    std::vector<uint8_t> binary =
        ReplayedProgramBinaries::Get().Find(program, arg.SourceIndices[i]);
    if (binary.empty()) {
      LOG_WARNING << "clCreateProgramWithBinary: the binary " << i << " came from the program O"
                  << program << " when the stream was recorded, but the replay has no binary of "
                  << "that program for its device " << arg.SourceIndices[i]
                  << ". The binary is passed as recorded; it is specific to the device and the "
                     "driver that recorded the stream.";
      continue;
    }
    arg.Value[i].Data = std::move(binary);
    arg.Value[i].HasValue = true;
    arg.Replaced[i] = true;
  }
}

void KeepProgramBinaries(const HandleArgument<cl_program>& program,
                         cl_program_info name,
                         const InfoQueryArgument& value,
                         cl_int result) {
  if (name != CL_PROGRAM_BINARIES || !value.HasValue || result != CL_SUCCESS || program.Key == 0) {
    return;
  }
  std::vector<std::vector<uint8_t>> binaries;
  if (QueryProgramBinaries(program.Value, binaries)) {
    ReplayedProgramBinaries::Get().Set(program.Key, std::move(binaries));
  } else {
    ReplayedProgramBinaries::Get().Remove(program.Key);
  }
}

void ReportProgramBinaryResult(GITSKey recorded,
                               cl_program replayed,
                               const ProgramBinariesArgument& binaries,
                               const ArrayArgument<cl_int>& status,
                               const ArrayArgument<cl_int>& errorCode) {
  if (recorded == 0 || replayed != nullptr) {
    return;
  }
  const auto code = [](cl_int value) {
    return std::to_string(value) + (value == CL_INVALID_BINARY ? " (CL_INVALID_BINARY)" : "");
  };
  std::string message = "clCreateProgramWithBinary returned no program in the replay";
  if (errorCode.HasValue && !errorCode.Data.empty()) {
    message += ", error " + code(errorCode.Data[0]);
  }
  message += ", where it created the program O" + std::to_string(recorded) +
             " when the stream was recorded.";
  size_t recordedBinaries = 0;
  for (size_t i = 0; i < binaries.Value.size(); ++i) {
    message += " Binary " + std::to_string(i) + ": ";
    if (i < binaries.Replaced.size() && binaries.Replaced[i]) {
      message +=
          "built by the replay for the program O" + std::to_string(binaries.SourcePrograms[i]);
    } else {
      message += "as recorded";
      ++recordedBinaries;
    }
    if (status.HasValue && i < status.Data.size() && status.Data[i] != CL_SUCCESS) {
      message += ", status " + code(status.Data[i]);
    }
    message += ".";
  }
  if (recordedBinaries != 0) {
    message += " The stream holds a device-specific binary from the device or the driver that "
               "recorded it, which this device or driver rejects. Replay the stream with the "
               "device and the driver it was recorded with, or record it on this machine.";
  } else {
    message += " The driver rejects the binaries it built itself in the replay.";
  }
  throw std::runtime_error(message);
}

void* SvmAddress(uint64_t recorded) {
  if (recorded == 0) {
    return nullptr;
  }
  if (void* replayed = SvmService::Get().FindIncludingEnd(recorded)) {
    return replayed;
  }
  static std::mutex warnedMutex;
  static std::unordered_set<uint64_t> warned;
  const std::lock_guard lock(warnedMutex);
  if (warned.insert(recorded).second) {
    LOG_WARNING << "The address " << reinterpret_cast<void*>(recorded)
                << " is in no shared virtual memory that clSVMAlloc allocated in the stream, nor "
                   "in unified shared memory that clDeviceMemAllocINTEL, clHostMemAllocINTEL or "
                   "clSharedMemAllocINTEL allocated, and is passed as recorded (logged once per "
                   "address). GITS does not record fine-grained system shared virtual memory, "
                   "or other memory of the host that a device shares.";
  }
  return reinterpret_cast<void*>(recorded);
}

void TranslateAddresses(const char* command, uint8_t* data, size_t size, const void* destination) {
  const auto what = [&] {
    std::ostringstream text;
    text << "the data written to " << destination;
    return text.str();
  };
  TranslateAndLog(command, what, [&](size_t* ambiguous) {
    return SvmService::Get().TranslateAddresses(data, size, destination, ambiguous);
  });
}

void TranslateBufferAddresses(const char* command, std::vector<uint8_t>& data) {
  const auto what = [] { return std::string("the contents of a buffer"); };
  TranslateAndLog(command, what, [&](size_t* ambiguous) {
    return SvmService::Get().TranslateValueAddresses(data.data(), data.size(), ambiguous);
  });
}

size_t StreamAddresses(uint8_t* data, size_t size, const void* source, size_t* ambiguous) {
  if (!Configurator::Get().opencl.player.translateStoredSvmAddresses) {
    return 0;
  }
  return SvmService::Get().RecordedAddresses(data, size, source, ambiguous);
}

const void** InputPointer(SvmPointerArrayArgument& arg) {
  if (!arg.HasValue) {
    return nullptr;
  }
  arg.Replayed.clear();
  for (const uint64_t recorded : arg.Value) {
    arg.Replayed.push_back(SvmAddress(recorded));
  }
  return const_cast<const void**>(arg.Replayed.empty() ? detail::EmptyArray<void*>()
                                                       : arg.Replayed.data());
}

void* InputPointer(AddressArgument& arg) {
  static uint8_t notAllocated{};
  void* replayed = arg.Value != 0 ? SvmService::Get().Find(arg.Value) : nullptr;
  if (replayed == nullptr && arg.Value != 0) {
    replayed = &notAllocated;
  }
  arg.Replayed = replayed;
  return replayed;
}

void KeepExportedHandle(const HandleArgument<cl_semaphore_khr>& semaphore,
                        cl_external_semaphore_handle_type_khr type,
                        const ExportedHandleArgument& handle,
                        uint64_t commandKey) {
  void* const exported = handle.GetHandle();
  if (semaphore.Key == 0 || exported == nullptr ||
      (type != CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_KHR &&
       type != CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_KMT_KHR)) {
    return;
  }
  stream::ExternalHandleService::Get().AddReplayedExport(
      stream::MakeObjectId(stream::OpenCLObjectKind::Semaphore, semaphore.Key), commandKey,
      exported, type == CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_KHR);
}

void ObjectReleased(GITSKey key) {
  PlayerManager::Get().GetHostMemoryService().Released(key);
  // The keys of all objects of OpenCL are distinct, so only a semaphore owns exports of `key`.
  stream::ExternalHandleService::Get().RemoveReplayedExports(
      stream::MakeObjectId(stream::OpenCLObjectKind::Semaphore, key));
}

void WarnNoObjectReturned(const char* command, GITSKey key) {
  LOG_WARNING << command << " returned no object in the place of the object O" << key
              << " of the stream. The commands that use that object fail.";
}

void UpdateInfoQueryOutput(InfoQueryArgument& arg, size_t capacity, const uint64_t* written) {
  if (!arg.HasValue) {
    return;
  }
  arg.Data.resize(written != nullptr ? std::min(capacity, static_cast<size_t>(*written))
                                     : capacity);
  auto& handleMap = HandleMapService::Get();
  switch (arg.ContentType) {
  case InfoQueryArgument::Content::Handles: {
    const std::vector<void*> handles = arg.GetElements<void*>();
    for (size_t i = 0; i < arg.Keys.size() && i < handles.size(); ++i) {
      if (arg.Keys[i] != 0 && handles[i] != nullptr) {
        handleMap.SetHandle(arg.Keys[i], handles[i]);
      }
    }
    break;
  }
  case InfoQueryArgument::Content::ContextProperties: {
    const cl_platform_id platform = arg.GetPlatform();
    if (!arg.Keys.empty() && arg.Keys[0] != 0 && platform != nullptr) {
      handleMap.SetHandle(arg.Keys[0], platform);
    }
    RestoreRecordedDeviceContexts(arg);
    break;
  }
  default:
    break;
  }
}

const char* InputPointer(BuildOptionsArgument& arg) {
  if (!arg.HasValue) {
    return nullptr;
  }
  if (!arg.Replayed.has_value()) {
    // The directories keep their places among each other, so that the headers in one find
    // those of another by their relative paths (see PlaceIncludeDirectories).
    const std::vector<IncludeDirectoryOption> named = FindIncludeDirectories(arg.Data.data());
    std::vector<std::string> recorded;
    std::vector<bool> held;
    for (size_t i = 0; i < arg.Directories.size(); ++i) {
      recorded.push_back(i < named.size() ? named[i].Path : std::string());
      held.push_back(arg.Directories[i].HasValue);
    }
    const auto places = PlaceIncludeDirectories(recorded, held);
    std::vector<std::optional<std::filesystem::path>> groups;
    std::vector<std::optional<std::string>> paths(arg.Directories.size());
    for (size_t i = 0; i < arg.Directories.size(); ++i) {
      if (!places[i]) {
        continue;
      }
      if (places[i]->Group == groups.size()) {
        groups.push_back(IncludeDirectories().NewDirectory());
      }
      const std::optional<std::filesystem::path>& group = groups[places[i]->Group];
      if (!group) {
        continue;
      }
      const std::filesystem::path directory =
          places[i]->Relative == "." ? *group : (*group / places[i]->Relative).lexically_normal();
      if (IncludeDirectories().Write(directory, arg.Directories[i].Files)) {
        paths[i] = directory.generic_string();
      }
    }
    arg.Replayed = ReplaceIncludeDirectories(arg.Data.data(), paths);
  }
  return arg.Replayed->c_str();
}

namespace {

// Waits until `event` has the status `target`, or a later one, for at most EVENT_STATUS_TIMEOUT,
// before the query `command`, which found `found` when the stream was recorded. Returns the
// status of the replay, or nothing if the driver does not report it, in which case the query
// fails in the same way, or if the event did not get there, which is reported as an error.
std::optional<cl_int> WaitForStatus(const char* command,
                                    const HandleArgument<cl_event>& event,
                                    cl_int target,
                                    const std::string& found) {
  const auto getEventInfo = g_DispatchTable.clGetEventInfo.load(std::memory_order_acquire);
  // A driver need not start a command that was enqueued without blocking before its queue is
  // flushed. A user event has no queue.
  cl_command_queue queue = nullptr;
  if (getEventInfo(event.Value, CL_EVENT_COMMAND_QUEUE, sizeof(queue), &queue, nullptr) ==
          CL_SUCCESS &&
      queue != nullptr) {
    g_DispatchTable.clFlush.load(std::memory_order_acquire)(queue);
  }
  const auto deadline = std::chrono::steady_clock::now() + EVENT_STATUS_TIMEOUT;
  cl_int status = CL_QUEUED;
  for (;;) {
    if (getEventInfo(event.Value, CL_EVENT_COMMAND_EXECUTION_STATUS, sizeof(status), &status,
                     nullptr) != CL_SUCCESS) {
      return std::nullopt;
    }
    if (status <= target) {
      return status;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      LOG_ERROR << command << ": the event O" << event.Key << " has the status " << status
                << " after " << EVENT_STATUS_TIMEOUT.count()
                << " seconds in the replay, but the application found " << found
                << " when the stream was recorded. The commands after it may use results "
                   "that are not complete.";
      return std::nullopt;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

} // namespace

void WaitForEventStatus(const HandleArgument<cl_event>& event,
                        cl_event_info name,
                        const InfoQueryArgument& recordedValue,
                        cl_int recordedResult) {
  if (name != CL_EVENT_COMMAND_EXECUTION_STATUS || recordedResult != CL_SUCCESS ||
      !recordedValue.HasValue || recordedValue.Data.size() < sizeof(cl_int)) {
    return;
  }
  cl_int recorded = CL_COMPLETE;
  std::memcpy(&recorded, recordedValue.Data.data(), sizeof(recorded));
  // The status goes down from CL_QUEUED to CL_COMPLETE; an error is negative and ends an event.
  const auto status =
      WaitForStatus("clGetEventInfo", event, std::max<cl_int>(recorded, CL_COMPLETE),
                    "the status " + std::to_string(recorded));
  if (!status) {
    return;
  }
  if ((*status < 0 || recorded < 0) && *status != recorded) {
    LOG_ERROR << "clGetEventInfo: the event O" << event.Key << " ended with the status " << *status
              << " in the replay, but the application found the status " << recorded
              << " when the stream was recorded.";
  }
  if (*status == CL_COMPLETE && recorded == CL_COMPLETE) {
    PlayerManager::Get().GetHostMemoryService().Waited();
  }
}

void WaitForEventEnd(const HandleArgument<cl_event>& event,
                     cl_profiling_info name,
                     cl_int recordedResult) {
  if ((name != CL_PROFILING_COMMAND_END && name != CL_PROFILING_COMMAND_COMPLETE) ||
      recordedResult != CL_SUCCESS) {
    return;
  }
  const auto status =
      WaitForStatus("clGetEventProfilingInfo", event, CL_COMPLETE, "the end of its command");
  if (!status) {
    return;
  }
  if (*status != CL_COMPLETE) {
    LOG_ERROR << "clGetEventProfilingInfo: the event O" << event.Key << " ended with the status "
              << *status
              << " in the replay, but the application found the end of its command when the "
                 "stream was recorded.";
    return;
  }
  PlayerManager::Get().GetHostMemoryService().Waited();
}

namespace {

void LogBuildLogs(const char* command, cl_program program) {
  const auto getProgramInfo = g_DispatchTable.clGetProgramInfo.load(std::memory_order_acquire);
  const auto getBuildInfo = g_DispatchTable.clGetProgramBuildInfo.load(std::memory_order_acquire);
  const auto getDeviceInfo = g_DispatchTable.clGetDeviceInfo.load(std::memory_order_acquire);
  cl_uint count = 0;
  if (program == nullptr || getProgramInfo(program, CL_PROGRAM_NUM_DEVICES, sizeof(count), &count,
                                           nullptr) != CL_SUCCESS) {
    return;
  }
  std::vector<cl_device_id> devices(count);
  if (count == 0 || getProgramInfo(program, CL_PROGRAM_DEVICES, count * sizeof(cl_device_id),
                                   devices.data(), nullptr) != CL_SUCCESS) {
    return;
  }
  for (const cl_device_id device : devices) {
    const std::string log = QueryText(QueryTextEnd::TrimWhitespace, getBuildInfo, program, device,
                                      CL_PROGRAM_BUILD_LOG);
    if (!log.empty()) {
      LOG_ERROR << "The build log of " << command << " in the replay for "
                << QueryText(QueryTextEnd::TrimWhitespace, getDeviceInfo, device, CL_DEVICE_NAME)
                << ":\n"
                << log;
    }
  }
}

} // namespace

void ReportBuildResult(const char* command,
                       cl_program program,
                       cl_int recorded,
                       cl_int replayed,
                       const BuildOptionsArgument* options) {
  if (recorded == replayed) {
    return;
  }
  LOG_ERROR << command << " returned " << replayed << " in the replay and " << recorded
            << " when it was recorded; the commands that use its program will fail.";
  std::string notHeld;
  if (options != nullptr && options->HasValue) {
    const std::vector<IncludeDirectoryOption> named = FindIncludeDirectories(options->Data.data());
    for (size_t i = 0; i < named.size(); ++i) {
      if (i < options->Directories.size() && options->Directories[i].HasValue) {
        continue;
      }
      notHeld += (notHeld.empty() ? "" : ", ") + named[i].Path;
    }
  }
  if (!notHeld.empty()) {
    LOG_ERROR << "Its options name include directories whose files the stream does not hold ("
              << notHeld << "): they have to exist on this machine at the same paths.";
  }
  LogBuildLogs(command, program);
}

} // namespace gits::opencl

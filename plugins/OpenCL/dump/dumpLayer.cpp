// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "dumpLayer.h"

#include "imageSize.h"
#include "log.h"

#include <xxhash.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <set>
#include <stdexcept>
#include <thread>
#include <utility>

namespace gits::opencl {

namespace {

const char* const SKIPPED_OUT_OF_ORDER_NO_EVENT = "OutOfOrderNoEvent";
const char* const SKIPPED_OUT_OF_ORDER_WAIT_LIST = "OutOfOrderWaitList";
const char* const SKIPPED_OUT_OF_HOST_MEMORY = "OutOfHostMemory";
const char* const SKIPPED_MEMORY_LIMIT = "MemoryLimit";
const char* const SKIPPED_AMBIGUOUS_ADDRESS = "AmbiguousAddress";
const char* const SKIPPED_NOT_COMPLETE_AT_EXIT = "NotCompleteAtExit";
const char* const SKIPPED_NOT_COMPLETE_AT_UNMAP = "NotCompleteAtUnmap";
// What the entries call the lists of CL_KERNEL_EXEC_INFO_USM_PTRS_INTEL and
// CL_KERNEL_EXEC_INFO_SVM_PTRS.
const char* const EXEC_INFO_USM = "ExecInfo";
const char* const EXEC_INFO_SVM = "SvmExecInfo";
// How often a wait for the reads of memory the application releases, frees or writes warns that
// it waits.
constexpr std::chrono::seconds RELEASE_WARNING_INTERVAL{5};

// Whether the thread checks the reads, which it leaves to itself when a driver function calls
// back into the application meanwhile.
thread_local bool g_Polling = false;

struct PollingScope {
  PollingScope() : Previous(g_Polling) {
    g_Polling = true;
  }
  ~PollingScope() {
    g_Polling = Previous;
  }
  PollingScope(const PollingScope&) = delete;
  PollingScope& operator=(const PollingScope&) = delete;
  const bool Previous;
};

std::string Hex(uint64_t value) {
  char text[19];
  std::snprintf(text, sizeof(text), "0x%016llx", static_cast<unsigned long long>(value));
  return text;
}

// A name in double quotes, as YAML has it.
std::string Quoted(const std::string& text) {
  std::string quoted = "\"";
  for (const char c : text) {
    if (c == '"' || c == '\\') {
      quoted += '\\';
    }
    quoted += (static_cast<unsigned char>(c) < 32) ? '?' : c;
  }
  return quoted + "\"";
}

std::string Object(GITSKey key) {
  return "O" + std::to_string(key);
}

// The handle a kernel argument that is a memory object holds.
cl_mem MemObjectOf(const KernelArgValueArgument& arg) {
  cl_mem handle = nullptr;
  if (arg.ContentType == KernelArgValueArgument::Content::MemObject &&
      arg.Data.size() == sizeof(handle)) {
    std::memcpy(&handle, arg.Data.data(), sizeof(handle));
  }
  return handle;
}

const char* TypeName(cl_mem_object_type type) {
  switch (type) {
  case CL_MEM_OBJECT_BUFFER:
    return "Buffer";
  case CL_MEM_OBJECT_IMAGE1D:
    return "Image1D";
  case CL_MEM_OBJECT_IMAGE1D_BUFFER:
    return "Image1DBuffer";
  case CL_MEM_OBJECT_IMAGE1D_ARRAY:
    return "Image1DArray";
  case CL_MEM_OBJECT_IMAGE2D:
    return "Image2D";
  case CL_MEM_OBJECT_IMAGE2D_ARRAY:
    return "Image2DArray";
  case CL_MEM_OBJECT_IMAGE3D:
    return "Image3D";
  default:
    return "Other";
  }
}

// The memory a read filled: that of the application in the recorder, that of the replayed
// command in the player.
template <typename ReadCommand>
const void* ReadMemory(const ReadCommand& command, bool isPlayer) {
  return isPlayer ? command.m_HostMemory : reinterpret_cast<const void*>(command.m_ptr.Value);
}

// A pitch of zero means no padding: the rows lie `rowBytes` apart, and the slices `rows` rows.
void DefaultPitches(size_t rowBytes, size_t rows, size_t& rowPitch, size_t& slicePitch) {
  if (rowPitch == 0) {
    rowPitch = rowBytes;
  }
  if (slicePitch == 0) {
    slicePitch = rowPitch * rows;
  }
}

// What `map` holds of `source` goes to `target`, which holds nothing if `source` held nothing.
template <typename Map>
void CopyOrErase(Map& map, typename Map::key_type source, typename Map::key_type target) {
  const auto found = map.find(source);
  if (found != map.end()) {
    map[target] = found->second;
  } else {
    map.erase(target);
  }
}

// What `map` holds of `key`, or nothing.
template <typename Map>
typename Map::mapped_type ValueOf(const Map& map, typename Map::key_type key) {
  const auto found = map.find(key);
  return found != map.end() ? found->second : typename Map::mapped_type{};
}

// What the entry of a kernel launch calls the argument: its index, after the name of the list
// it is in if it came from one.
template <typename Read>
std::string ArgumentName(const Read& read) {
  return (read.ExecInfo != nullptr ? read.ExecInfo : "") + std::to_string(read.Index);
}

} // namespace

DumpLayer::DumpLayer(const DumpConfig& config, const PluginDriverFunctions& driver, bool isPlayer)
    : Layer("DumpPlugin"),
      m_Config(config),
      m_Driver(driver),
      m_IsPlayer(isPlayer),
      m_Kernels(config.Kernels) {
  std::error_code error;
  const std::filesystem::path directory = std::filesystem::path(config.Output).parent_path();
  if (!directory.empty()) {
    std::filesystem::create_directories(directory, error);
  }
  m_File.open(config.Output, std::ios::trunc);
  if (!m_File) {
    LOG_ERROR << "Dump - cannot write " << config.Output;
  }
  if (m_Config.RawData || m_Config.Images) {
    std::filesystem::create_directories(config.Output + ".data", error);
  }
}

DumpLayer::~DumpLayer() {
  // The reads that did not complete may still write into the memory of their launches, which is
  // left to them; a leak checker reports it.
  for (auto& [key, queue] : m_Pending) {
    for (auto& launch : queue.Launches) {
      static_cast<void>(launch.release());
    }
  }
  // The events of maps made after the exit began are left too: a release calls the driver, which
  // may hang at the detach of the DLL.
  m_LeaveMapEvents = true;
}

void DumpLayer::Append(const std::string& line) {
  // One line at a time, flushed: a process that is killed leaves what it dumped.
  m_File << line << '\n';
  m_File.flush();
}

void DumpLayer::WriteRaw(const std::string& name, const std::vector<uint8_t>& bytes) {
  if (!m_Config.RawData) {
    return;
  }
  std::ofstream file(m_Config.Output + ".data/" + name, std::ios::binary | std::ios::trunc);
  file.write(reinterpret_cast<const char*>(bytes.data()),
             static_cast<std::streamsize>(bytes.size()));
}

void DumpLayer::Post(clCreateKernelCommand& command) {
  Poll();
  const std::lock_guard lock(m_Mutex);
  // A new kernel starts without arguments, whatever an earlier kernel at its address had.
  ForgetKernel(command.m_Return.Value);
}

void DumpLayer::Post(clCreateKernelsInProgramCommand& command) {
  Poll();
  const std::lock_guard lock(m_Mutex);
  for (const cl_kernel kernel : command.m_kernels.Value) {
    ForgetKernel(kernel);
  }
}

void DumpLayer::Post(clCloneKernelCommand& command) {
  Poll();
  const std::lock_guard lock(m_Mutex);
  if (command.m_Return.Value == nullptr) {
    return;
  }
  CopyOrErase(m_KernelArguments, command.m_source_kernel.Value, command.m_Return.Value);
  CopyOrErase(m_KernelUsmPointers, command.m_source_kernel.Value, command.m_Return.Value);
  CopyOrErase(m_KernelSvmPointers, command.m_source_kernel.Value, command.m_Return.Value);
}

void DumpLayer::Post(clSetKernelExecInfoCommand& command) {
  Poll();
  const auto& pointers = command.m_param_value.Pointers;
  const cl_kernel_exec_info name = command.m_param_name.Value;
  const bool svm = name == CL_KERNEL_EXEC_INFO_SVM_PTRS;
  if (command.m_Return.Value != CL_SUCCESS ||
      (name != CL_KERNEL_EXEC_INFO_USM_PTRS_INTEL && !svm)) {
    return;
  }
  // Each setting replaces the list before.
  std::vector<KernelArgument> usm;
  for (size_t i = 0; i < pointers.Value.size(); ++i) {
    const uint64_t address = pointers.Value[i];
    const void* replayed = !m_IsPlayer
                               ? reinterpret_cast<const void*>(static_cast<uintptr_t>(address))
                           : i < pointers.Replayed.size() ? pointers.Replayed[i]
                                                          : nullptr;
    if (address == 0 || replayed == nullptr) {
      continue;
    }
    if (!svm) {
      usm.push_back({nullptr, 0, address, replayed});
    } else if (const auto argument = FineGrainedSvmArgument(address, replayed)) {
      usm.push_back(*argument);
    }
  }
  const std::lock_guard lock(m_Mutex);
  auto& lists = svm ? m_KernelSvmPointers : m_KernelUsmPointers;
  if (usm.empty()) {
    lists.erase(command.m_kernel.Value);
  } else {
    lists[command.m_kernel.Value] = std::move(usm);
  }
}

void DumpLayer::Post(clSVMAllocCommand& command) {
  if (command.m_Return.Value == 0 || (command.m_flags.Value & CL_MEM_SVM_FINE_GRAIN_BUFFER) == 0) {
    return;
  }
  const std::lock_guard lock(m_Mutex);
  m_FineGrainedSvm[command.m_Return.Value] = command.m_size.Value;
}

void DumpLayer::Post(clSVMFreeCommand& command) {
  const std::lock_guard lock(m_Mutex);
  m_FineGrainedSvm.erase(command.m_svm_pointer.Value);
}

void DumpLayer::Post(clEnqueueSVMFreeCommand& command) {
  if (command.m_Return.Value != CL_SUCCESS) {
    return;
  }
  const std::lock_guard lock(m_Mutex);
  for (const uint64_t address : command.m_svm_pointers.Value) {
    m_FineGrainedSvm.erase(address);
  }
}

std::optional<std::pair<uint64_t, uint64_t>> DumpLayer::FineGrainedSvmAt(uint64_t address) {
  const std::lock_guard lock(m_Mutex);
  auto found = m_FineGrainedSvm.upper_bound(address);
  if (found == m_FineGrainedSvm.begin()) {
    return std::nullopt;
  }
  --found;
  if (address - found->first >= found->second) {
    return std::nullopt;
  }
  return *found;
}

std::optional<DumpLayer::KernelArgument> DumpLayer::FineGrainedSvmArgument(uint64_t usm,
                                                                           const void* address) {
  if (usm == 0 || address == nullptr || !FineGrainedSvmAt(usm)) {
    return std::nullopt;
  }
  return KernelArgument{nullptr, 0, usm, address};
}

void DumpLayer::Post(clSetKernelArgCommand& command) {
  Poll();
  if (command.m_Return.Value != CL_SUCCESS) {
    return;
  }
  const std::lock_guard lock(m_Mutex);
  auto& arguments = m_KernelArguments[command.m_kernel.Value];
  const cl_mem object = MemObjectOf(command.m_arg_value);
  if (object != nullptr) {
    arguments[command.m_arg_index.Value] = {object, command.m_arg_value.Key};
  } else {
    // A value or a sampler takes the place of an object.
    arguments.erase(command.m_arg_index.Value);
  }
}

void DumpLayer::Post(clSetKernelArgSVMPointerCommand& command) {
  Poll();
  if (command.m_Return.Value != CL_SUCCESS) {
    return;
  }
  const uint64_t svm = command.m_arg_value.Value;
  const void* address = m_IsPlayer ? command.m_arg_value.Replayed
                                   : reinterpret_cast<const void*>(static_cast<uintptr_t>(svm));
  const auto argument = FineGrainedSvmArgument(svm, address);
  if (!argument) {
    ForgetArgument(command.m_kernel.Value, command.m_arg_index.Value);
    return;
  }
  const std::lock_guard lock(m_Mutex);
  m_KernelArguments[command.m_kernel.Value][command.m_arg_index.Value] = *argument;
}

void DumpLayer::Post(clSetKernelArgMemPointerINTELCommand& command) {
  Poll();
  if (command.m_Return.Value != CL_SUCCESS) {
    return;
  }
  const uint64_t usm = command.m_arg_value.Value;
  const void* address = m_IsPlayer ? command.m_arg_value.Replayed
                                   : reinterpret_cast<const void*>(static_cast<uintptr_t>(usm));
  if (usm == 0 || address == nullptr) {
    ForgetArgument(command.m_kernel.Value, command.m_arg_index.Value);
    return;
  }
  const std::lock_guard lock(m_Mutex);
  m_KernelArguments[command.m_kernel.Value][command.m_arg_index.Value] = {nullptr, 0, usm, address};
}

void DumpLayer::ForgetKernel(cl_kernel kernel) {
  m_KernelArguments.erase(kernel);
  m_KernelUsmPointers.erase(kernel);
  m_KernelSvmPointers.erase(kernel);
}

void DumpLayer::ForgetArgument(cl_kernel kernel, cl_uint index) {
  const std::lock_guard lock(m_Mutex);
  const auto found = m_KernelArguments.find(kernel);
  if (found != m_KernelArguments.end()) {
    found->second.erase(index);
  }
}

void DumpLayer::Post(clEnqueueNDRangeKernelCommand& command) {
  Launched(command);
  Poll();
}

std::string DumpLayer::KernelName(cl_kernel kernel) {
  size_t size = 0;
  if (m_Driver.clGetKernelInfo(kernel, CL_KERNEL_FUNCTION_NAME, 0, nullptr, &size) != CL_SUCCESS ||
      size == 0) {
    return {};
  }
  std::string name(size, '\0');
  if (m_Driver.clGetKernelInfo(kernel, CL_KERNEL_FUNCTION_NAME, size, name.data(), nullptr) !=
      CL_SUCCESS) {
    return {};
  }
  name.resize(std::strlen(name.c_str()));
  return name;
}

bool DumpLayer::QueryImage(cl_mem image, size_t& elementSize, ImageLayout& layout) {
  // Only the image files need the format.
  if (m_Config.Images && m_Driver.clGetImageInfo(image, CL_IMAGE_FORMAT, sizeof(layout.Format),
                                                 &layout.Format, nullptr) != CL_SUCCESS) {
    layout.Format = {};
  }
  return m_Driver.clGetImageInfo(image, CL_IMAGE_ELEMENT_SIZE, sizeof(elementSize), &elementSize,
                                 nullptr) == CL_SUCCESS &&
         m_Driver.clGetMemObjectInfo(image, CL_MEM_TYPE, sizeof(layout.Type), &layout.Type,
                                     nullptr) == CL_SUCCESS;
}

bool DumpLayer::Reserve(uint64_t bytes, ObjectContents& contents) {
  uint64_t pending = m_PendingBytes.load(std::memory_order_relaxed);
  do {
    if (pending != 0 && pending + bytes > m_Config.MaxPendingBytes) {
      contents.Skipped = SKIPPED_MEMORY_LIMIT;
      ++m_SkippedObjects;
      if (!m_WarnedMemory.exchange(true)) {
        LOG_WARNING << "Dump - the reads that did not complete or failed hold " << pending
                    << " bytes, so objects that do not fit in " << m_Config.MaxPendingBytes
                    << " bytes beside them are not dumped; their entries say Skipped: "
                    << SKIPPED_MEMORY_LIMIT;
      }
      return false;
    }
  } while (!m_PendingBytes.compare_exchange_weak(pending, pending + bytes));
  try {
    contents.Bytes.resize(static_cast<size_t>(bytes));
  } catch (const std::exception&) {
    // std::bad_alloc, or std::length_error for more bytes than a vector holds.
    m_PendingBytes.fetch_sub(bytes);
    contents.Skipped = SKIPPED_OUT_OF_HOST_MEMORY;
    ++m_SkippedObjects;
    LOG_WARNING << "Dump - cannot allocate " << bytes
                << " bytes to read an object, so it is not dumped; its entry says Skipped: "
                << SKIPPED_OUT_OF_HOST_MEMORY;
    return false;
  }
  return true;
}

void DumpLayer::PrepareRead(cl_mem object, ObjectContents& contents) {
  cl_mem_object_type type = 0;
  contents.Error = m_Driver.clGetMemObjectInfo(object, CL_MEM_TYPE, sizeof(type), &type, nullptr);
  if (contents.Error != CL_SUCCESS) {
    contents.Type = "Other";
    return;
  }
  contents.Type = TypeName(type);
  if (type == CL_MEM_OBJECT_BUFFER) {
    size_t size = 0;
    contents.Error = m_Driver.clGetMemObjectInfo(object, CL_MEM_SIZE, sizeof(size), &size, nullptr);
    if (contents.Error == CL_SUCCESS && size != 0) {
      Reserve(size, contents);
    }
    return;
  }
  if (type < CL_MEM_OBJECT_IMAGE2D || type > CL_MEM_OBJECT_IMAGE1D_BUFFER) {
    // A pipe or another object that has no contents to read.
    return;
  }
  size_t elementSize = 0;
  size_t width = 0;
  size_t height = 0;
  size_t depth = 0;
  size_t arraySize = 0;
  const auto query = [&](cl_image_info name, size_t& value) {
    return contents.Error == CL_SUCCESS &&
           (contents.Error = m_Driver.clGetImageInfo(object, name, sizeof(value), &value,
                                                     nullptr)) == CL_SUCCESS;
  };
  if (!(query(CL_IMAGE_ELEMENT_SIZE, elementSize) && query(CL_IMAGE_WIDTH, width) &&
        query(CL_IMAGE_HEIGHT, height) && query(CL_IMAGE_DEPTH, depth) &&
        query(CL_IMAGE_ARRAY_SIZE, arraySize))) {
    return;
  }
  contents.Image.Type = type;
  if (m_Config.Images &&
      m_Driver.clGetImageInfo(object, CL_IMAGE_FORMAT, sizeof(contents.Image.Format),
                              &contents.Image.Format, nullptr) != CL_SUCCESS) {
    contents.Image.Format = {};
  }
  size_t* region = contents.Region;
  region[0] = width;
  region[1] = std::max<size_t>(height, 1);
  region[2] = std::max<size_t>(depth, 1);
  if (type == CL_MEM_OBJECT_IMAGE1D_ARRAY) {
    region[1] = arraySize;
    region[2] = 1;
  } else if (type == CL_MEM_OBJECT_IMAGE2D_ARRAY) {
    region[2] = arraySize;
  }
  size_t size = 0;
  try {
    size = ImageEnqueueExtent(elementSize, type, region, 0, 0);
  } catch (const std::exception& exception) {
    LOG_WARNING << "Dump - " << exception.what();
    contents.Error = CL_OUT_OF_RESOURCES;
    return;
  }
  if (size != 0 && Reserve(size, contents)) {
    contents.IsImage = true;
  }
}

void DumpLayer::PrepareUsmRead(cl_context context, const void* address, ObjectContents& contents) {
  contents.Type = "Other";
  if (context == nullptr) {
    contents.Error = CL_INVALID_CONTEXT;
    return;
  }
  cl_unified_shared_memory_type_intel type = 0;
  void* base = nullptr;
  size_t size = 0;
  contents.Error = m_Driver.clGetMemAllocInfoINTEL(context, address, CL_MEM_ALLOC_TYPE_INTEL,
                                                   sizeof(type), &type, nullptr);
  if (contents.Error != CL_SUCCESS) {
    return;
  }
  switch (type) {
  case CL_MEM_TYPE_DEVICE_INTEL:
    contents.Type = "DeviceUSM";
    break;
  case CL_MEM_TYPE_HOST_INTEL:
    contents.Type = "HostUSM";
    break;
  case CL_MEM_TYPE_SHARED_INTEL:
    contents.Type = "SharedUSM";
    break;
  default:
    // An address in no allocation of USM.
    return;
  }
  contents.Error = m_Driver.clGetMemAllocInfoINTEL(context, address, CL_MEM_ALLOC_BASE_PTR_INTEL,
                                                   sizeof(base), &base, nullptr);
  if (contents.Error == CL_SUCCESS) {
    contents.Error = m_Driver.clGetMemAllocInfoINTEL(context, address, CL_MEM_ALLOC_SIZE_INTEL,
                                                     sizeof(size), &size, nullptr);
  }
  if (contents.Error != CL_SUCCESS || base == nullptr || size == 0) {
    return;
  }
  contents.UsmBase = base;
  contents.UsmOffset = static_cast<const uint8_t*>(address) - static_cast<const uint8_t*>(base);
  Reserve(size, contents);
}

void DumpLayer::PrepareSvmRead(const void* address,
                               uint64_t offset,
                               uint64_t size,
                               ObjectContents& contents) {
  contents.Type = "FineGrainedSVM";
  contents.Svm = true;
  contents.UsmBase = static_cast<const uint8_t*>(address) - offset;
  contents.UsmOffset = offset;
  Reserve(size, contents);
}

void DumpLayer::Pre(clMemFreeINTELCommand& command) {
  WaitForUsmReads(command.m_ptr.Value, "clMemFreeINTEL");
}

void DumpLayer::Pre(clMemBlockingFreeINTELCommand& command) {
  WaitForUsmReads(command.m_ptr.Value, "clMemBlockingFreeINTEL");
}

void DumpLayer::Pre(clSVMFreeCommand& command) {
  WaitForUsmReads(command.m_svm_pointer.Value, "clSVMFree");
}

void DumpLayer::Pre(clEnqueueSVMFreeCommand& command) {
  for (const uint64_t address : command.m_svm_pointers.Value) {
    WaitForUsmReads(address, "clEnqueueSVMFree", command.m_command_queue.Value,
                    command.m_command_queue.Key);
  }
}

void DumpLayer::Pre(UsmMemoryUpdateCommand& command) {
  WaitForUsmReads(command.m_Address, "the write of what the host wrote");
}

bool DumpLayer::ReadsUsm(const PendingLaunch& launch, uint64_t allocation) {
  return std::any_of(launch.Reads.begin(), launch.Reads.end(), [&](const ArgumentRead& read) {
    return read.Contents.UsmBase != nullptr && read.Contents.UsmAllocation == allocation;
  });
}

void DumpLayer::WaitForUsmReads(uint64_t allocation,
                                const char* command,
                                cl_command_queue queue,
                                GITSKey queueKey) {
  // A command that the driver calls back for while this thread checks the reads cannot wait for
  // the queues the thread claimed.
  if (allocation == 0 || g_Polling || !m_HasPending.load(std::memory_order_acquire)) {
    return;
  }
  const PollingScope polling;
  const auto start = std::chrono::steady_clock::now();
  auto nextWarning = start + RELEASE_WARNING_INTERVAL;
  bool flushed = false;
  // The keys of the launches whose reads the commands enqueued to `queue` from now on wait for.
  std::set<uint64_t> ordered;
  const auto waitsFor = [&](GITSKey key, const PendingLaunch& launch) {
    // The reads on the queue of the command precede it, and so do those on an out-of-order queue,
    // through the barrier after them (see Launched).
    const bool sameQueue = queue != nullptr && key == queueKey && launch.Error == CL_SUCCESS;
    return ReadsUsm(launch, allocation) && !sameQueue && ordered.count(launch.Key) == 0;
  };
  while (true) {
    bool othersClaimed = false;
    std::vector<GITSKey> queues;
    std::vector<std::pair<GITSKey, PendingLaunch*>> reading;
    {
      const std::lock_guard lock(m_PendingMutex);
      for (auto& [key, pendingQueue] : m_Pending) {
        const bool reads =
            std::any_of(pendingQueue.Launches.begin(), pendingQueue.Launches.end(),
                        [&, key = key](const auto& launch) { return waitsFor(key, *launch); });
        if (!reads) {
          continue;
        }
        if (pendingQueue.Claimed) {
          othersClaimed = true;
          continue;
        }
        pendingQueue.Claimed = true;
        queues.push_back(key);
        for (const auto& launch : pendingQueue.Launches) {
          if (waitsFor(key, *launch)) {
            reading.emplace_back(key, launch.get());
          }
        }
      }
    }
    std::vector<std::unique_ptr<QueueClaim>> claims;
    for (const GITSKey key : queues) {
      claims.push_back(std::make_unique<QueueClaim>(*this, key));
    }
    std::vector<const PendingLaunch*> incomplete;
    for (const auto& [key, launch] : reading) {
      if (HasCompleted(*launch)) {
        Retire(*launch);
        Remove(key, launch);
      } else {
        incomplete.push_back(launch);
      }
    }
    if (!incomplete.empty() && !flushed) {
      // The application may have left the reads unflushed.
      Flush(queues);
      flushed = true;
    }
    if (queue != nullptr && !incomplete.empty()) {
      // The command waits for the reads on the other queues through a barrier before it, rather
      // than by blocking the application, whose launches may wait for it to set a user event.
      std::vector<cl_event> events;
      for (const PendingLaunch* launch : incomplete) {
        for (size_t i = launch->Completed; i < launch->Reads.size(); ++i) {
          if (launch->Reads[i].Contents.Event != nullptr) {
            events.push_back(launch->Reads[i].Contents.Event);
          }
        }
      }
      if (m_Driver.clEnqueueBarrierWithWaitList(queue, static_cast<cl_uint>(events.size()),
                                                events.data(), nullptr) == CL_SUCCESS) {
        for (const PendingLaunch* launch : incomplete) {
          ordered.insert(launch->Key);
        }
        incomplete.clear();
      }
    }
    std::string waiting;
    for (const PendingLaunch* launch : incomplete) {
      waiting += (waiting.empty() ? "" : ", ") + Describe(*launch);
    }
    claims.clear();
    if (waiting.empty() && !othersClaimed) {
      return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (!waiting.empty() && now >= nextWarning) {
      LOG_WARNING << "Dump - waiting "
                  << std::chrono::duration_cast<std::chrono::seconds>(now - start).count()
                  << " s for the reads after " << waiting << " of the allocation at "
                  << Hex(allocation) << " before " << command;
      nextWarning = now + RELEASE_WARNING_INTERVAL;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

size_t DumpLayer::MapToStreamAddresses(ObjectContents& contents) {
  if (m_Driver.StreamAddresses == nullptr || contents.IsImage || contents.Bytes.empty() ||
      contents.Error != CL_SUCCESS || contents.Skipped != nullptr) {
    return 0;
  }
  size_t ambiguous = 0;
  m_Driver.StreamAddresses(contents.Bytes.data(), contents.Bytes.size(), contents.UsmBase,
                           &ambiguous);
  if (ambiguous != 0) {
    contents.Skipped = SKIPPED_AMBIGUOUS_ADDRESS;
  }
  return ambiguous;
}

void DumpLayer::Ambiguous(size_t words, const std::string& entry) {
  if (m_AmbiguousEntries++ == 0) {
    LOG_WARNING << "Dump - " << words << " words of " << entry
                << " are both the end of an allocation of shared virtual or unified shared "
                   "memory of the replay and the start of another, which do not adjoin in the "
                   "stream, so what they were in the stream is not known. Such entries are not "
                   "compared; they say Skipped: "
                << SKIPPED_AMBIGUOUS_ADDRESS;
  }
}

void DumpLayer::EnqueueRead(cl_command_queue queue,
                            cl_mem object,
                            cl_event after,
                            ObjectContents& contents) {
  if (contents.Error != CL_SUCCESS || contents.Skipped != nullptr || contents.Bytes.empty()) {
    return;
  }
  if (contents.Svm) {
    contents.Error =
        m_Driver.clEnqueueSVMMemcpy(queue, CL_FALSE, contents.Bytes.data(), contents.UsmBase,
                                    contents.Bytes.size(), 1, &after, &contents.Event);
    return;
  }
  if (contents.UsmBase != nullptr) {
    contents.Error =
        m_Driver.clEnqueueMemcpyINTEL(queue, CL_FALSE, contents.Bytes.data(), contents.UsmBase,
                                      contents.Bytes.size(), 1, &after, &contents.Event);
    return;
  }
  if (!contents.IsImage) {
    contents.Error =
        m_Driver.clEnqueueReadBuffer(queue, object, CL_FALSE, 0, contents.Bytes.size(),
                                     contents.Bytes.data(), 1, &after, &contents.Event);
    return;
  }
  const size_t origin[3] = {0, 0, 0};
  contents.Error =
      m_Driver.clEnqueueReadImage(queue, object, CL_FALSE, origin, contents.Region, 0, 0,
                                  contents.Bytes.data(), 1, &after, &contents.Event);
}

void DumpLayer::Launched(const clEnqueueNDRangeKernelCommand& command) {
  const cl_kernel kernel = command.m_kernel.Value;
  uint64_t launch = 0;
  std::map<cl_uint, KernelArgument> arguments;
  std::vector<KernelArgument> usmPointers;
  std::vector<KernelArgument> svmPointers;
  {
    const std::lock_guard lock(m_Mutex);
    launch = m_Launches.Count(command.GetId());
    if (m_Stopped.load(std::memory_order_relaxed) || command.m_Return.Value != CL_SUCCESS ||
        !m_Kernels[static_cast<size_t>(launch)]) {
      return;
    }
    arguments = ValueOf(m_KernelArguments, kernel);
    usmPointers = ValueOf(m_KernelUsmPointers, kernel);
    svmPointers = ValueOf(m_KernelSvmPointers, kernel);
    if (arguments.empty() && usmPointers.empty() && svmPointers.empty()) {
      return;
    }
  }
  auto pending = std::make_unique<PendingLaunch>();
  pending->Key = command.m_Key;
  pending->Launch = launch;
  pending->Name = Quoted(KernelName(kernel));
  bool anyUsm = false;
  for (const auto& [index, argument] : arguments) {
    cl_mem_flags flags = 0;
    if (m_Config.OmitReadOnly && argument.Object != nullptr &&
        m_Driver.clGetMemObjectInfo(argument.Object, CL_MEM_FLAGS, sizeof(flags), &flags,
                                    nullptr) == CL_SUCCESS &&
        (flags & CL_MEM_READ_ONLY) != 0) {
      continue;
    }
    pending->Reads.push_back(
        {index, argument.Object, argument.Key, {}, argument.Usm, argument.UsmAddress});
    anyUsm = anyUsm || argument.Object == nullptr;
  }
  for (size_t i = 0; i < usmPointers.size(); ++i) {
    pending->Reads.push_back({static_cast<cl_uint>(i),
                              nullptr,
                              0,
                              {},
                              usmPointers[i].Usm,
                              usmPointers[i].UsmAddress,
                              EXEC_INFO_USM});
    anyUsm = true;
  }
  for (size_t i = 0; i < svmPointers.size(); ++i) {
    pending->Reads.push_back({static_cast<cl_uint>(i),
                              nullptr,
                              0,
                              {},
                              svmPointers[i].Usm,
                              svmPointers[i].UsmAddress,
                              EXEC_INFO_SVM});
  }
  if (pending->Reads.empty()) {
    return;
  }

  const cl_event launchEvent = command.m_event.Value.empty() ? nullptr : command.m_event.Value[0];
  const auto prepare = [&](PendingLaunch& launched) {
    cl_context context = nullptr;
    if (anyUsm && m_Driver.clGetKernelInfo(kernel, CL_KERNEL_CONTEXT, sizeof(context), &context,
                                           nullptr) != CL_SUCCESS) {
      context = nullptr;
    }
    bool anyRead = false;
    for (ArgumentRead& read : launched.Reads) {
      if (read.Handle != nullptr) {
        PrepareRead(read.Handle, read.Contents);
      } else if (const auto svm = FineGrainedSvmAt(read.Usm)) {
        PrepareSvmRead(read.UsmAddress, read.Usm - svm->first, svm->second, read.Contents);
        read.Contents.UsmAllocation = svm->first;
      } else {
        PrepareUsmRead(context, read.UsmAddress, read.Contents);
        read.Contents.UsmAllocation = read.Usm - read.Contents.UsmOffset;
      }
      launched.Bytes += read.Contents.Bytes.size();
      anyRead = anyRead || !read.Contents.Bytes.empty();
    }
    return anyRead;
  };
  const auto enqueue = [this](PendingLaunch& launched, cl_command_queue queue, cl_event after) {
    for (ArgumentRead& read : launched.Reads) {
      EnqueueRead(queue, read.Handle, after, read.Contents);
    }
  };
  Schedule(std::move(pending), command.m_command_queue, launchEvent,
           command.m_num_events_in_wait_list.Value, prepare, enqueue);
}

std::string DumpLayer::Describe(const PendingLaunch& launch) {
  return launch.Read ? "the read of command " + std::to_string(launch.Key)
                     : "launch " + std::to_string(launch.Launch);
}

template <typename Prepare, typename Enqueue>
void DumpLayer::Schedule(std::unique_ptr<PendingLaunch> pending,
                         const HandleArgument<cl_command_queue>& queue,
                         cl_event event,
                         cl_uint waitCount,
                         Prepare prepare,
                         Enqueue enqueue) {
  cl_command_queue_properties properties = 0;
  const cl_int queueError = m_Driver.clGetCommandQueueInfo(
      queue.Value, CL_QUEUE_PROPERTIES, sizeof(properties), &properties, nullptr);
  if (queueError != CL_SUCCESS) {
    LOG_ERROR << "Dump - cannot query the queue of " << Describe(*pending) << " (error "
              << queueError << "), so the objects are not read";
    pending->Error = queueError;
    Retire(*pending);
    return;
  }
  const bool outOfOrder = (properties & CL_QUEUE_OUT_OF_ORDER_EXEC_MODE_ENABLE) != 0;
  if (outOfOrder && (event == nullptr || waitCount != 0)) {
    // On an out-of-order queue, the reads need the barrier after them, which makes every later
    // command wait for the command they follow. Without its event, the reads could only wait for
    // a marker of all earlier commands; and a command that waits for events may wait for the
    // application, which may wait for a later command. Either could hang the application.
    pending->Skipped =
        event == nullptr ? SKIPPED_OUT_OF_ORDER_NO_EVENT : SKIPPED_OUT_OF_ORDER_WAIT_LIST;
    ++m_SkippedLaunches;
    if (!m_WarnedOutOfOrder.exchange(true)) {
      LOG_WARNING << "Dump - on an out-of-order queue, the objects are dumped only after a launch "
                     "or a read that has an event and waits for no events, so that the reads "
                     "cannot make the application wait. "
                  << Describe(*pending)
                  << " is the first not dumped; the entries of such launches and reads say "
                     "Skipped: "
                  << SKIPPED_OUT_OF_ORDER_NO_EVENT << " or " << SKIPPED_OUT_OF_ORDER_WAIT_LIST;
    }
    Retire(*pending);
    return;
  }
  if (!prepare(*pending)) {
    Retire(*pending);
    return;
  }
  // The reads wait for the command through its event, or for a marker after it, rather than
  // through the order of the queue alone, which has not kept every read from starting before a
  // launch that waits for an event.
  cl_event after = event;
  cl_event marker = nullptr;
  if (after == nullptr) {
    const cl_int error = m_Driver.clEnqueueMarkerWithWaitList(queue.Value, 0, nullptr, &marker);
    if (error != CL_SUCCESS) {
      LOG_ERROR << "Dump - cannot enqueue a marker after " << Describe(*pending) << " (error "
                << error << "), so the objects are not read";
      pending->Error = error;
      Retire(*pending);
      return;
    }
    after = marker;
  }
  enqueue(*pending, queue.Value, after);
  std::vector<cl_event> events;
  for (const ArgumentRead& read : pending->Reads) {
    if (read.Contents.Event != nullptr) {
      events.push_back(read.Contents.Event);
    }
  }
  if (marker == nullptr && m_Driver.clRetainEvent(after) != CL_SUCCESS) {
    after = nullptr;
  }
  pending->After = after;
  if (events.empty()) {
    Retire(*pending);
    return;
  }
  if (outOfOrder) {
    // The later commands wait for the reads, which wait only for the command, which waits for no
    // event, so the barrier makes no command wait for the application.
    const cl_int error = m_Driver.clEnqueueBarrierWithWaitList(
        queue.Value, static_cast<cl_uint>(events.size()), events.data(), nullptr);
    if (error != CL_SUCCESS) {
      LOG_ERROR << "Dump - cannot enqueue a barrier after the reads of " << Describe(*pending)
                << " (error " << error
                << "), so later commands may change the objects first; they are not dumped";
      pending->Error = error;
    }
  }
  const std::lock_guard lock(m_PendingMutex);
  PendingQueue& pendingQueue = m_Pending[queue.Key];
  pendingQueue.Handle = queue.Value;
  auto& launches = pendingQueue.Launches;
  // In the order of the stream, also when threads enqueue to the queue at once.
  const uint64_t key = pending->Key;
  const auto position = std::find_if(launches.rbegin(), launches.rend(), [&](const auto& other) {
                          return other->Key < key;
                        }).base();
  launches.insert(position, std::move(pending));
  m_HasPending.store(true, std::memory_order_release);
}

// Querying the status of an event is not a host synchronization point, so what a completed read or
// map wrote may not be in the host memory yet. The wait does not block for a completed command.
cl_int DumpLayer::SynchronizeWithHost(cl_event completed) {
  // In a callback of the application the recorder does not pass the wait to the driver.
  if (InApplicationCallback() && !m_WarnedCallbackWait.exchange(true)) {
    LOG_WARNING << "Dump - cannot wait for a completed command in a callback of the application, "
                   "so a hash taken there relies on the event status and may be wrong.";
  }
  return m_Driver.clWaitForEvents(1, &completed);
}

bool DumpLayer::HasCompleted(PendingLaunch& launch) {
  // A callback of the application cannot wait, so it takes the reads only once all of them ended:
  // one it took while another is left would be hashed later with no wait.
  const auto isRunning = [&](const ArgumentRead& read) {
    cl_int status = CL_COMPLETE;
    return read.Contents.Event != nullptr &&
           m_Driver.clGetEventInfo(read.Contents.Event, CL_EVENT_COMMAND_EXECUTION_STATUS,
                                   sizeof(status), &status, nullptr) == CL_SUCCESS &&
           status > CL_COMPLETE;
  };
  if (InApplicationCallback() && std::ranges::any_of(launch.Reads, isRunning)) {
    return false;
  }
  for (; launch.Completed < launch.Reads.size(); ++launch.Completed) {
    ObjectContents& contents = launch.Reads[launch.Completed].Contents;
    if (contents.Event == nullptr) {
      continue;
    }
    cl_int status = CL_QUEUED;
    const cl_int error = m_Driver.clGetEventInfo(contents.Event, CL_EVENT_COMMAND_EXECUTION_STATUS,
                                                 sizeof(status), &status, nullptr);
    if (error == CL_SUCCESS && status > CL_COMPLETE) {
      return false;
    }
    bool queryOrWaitFailed = false;
    if (error != CL_SUCCESS) {
      contents.Error = error;
      queryOrWaitFailed = true;
    } else if (status < 0) {
      contents.Error = status;
    } else {
      contents.Error = SynchronizeWithHost(contents.Event);
      queryOrWaitFailed = contents.Error != CL_SUCCESS;
    }
    if (queryOrWaitFailed) {
      // The query or the wait failed: whether the read still writes into the bytes is not known,
      // so they are left to it, and keep counting against MaxPendingBytes.
      launch.Bytes -= contents.Bytes.size();
      static_cast<void>(new std::vector<uint8_t>(std::move(contents.Bytes)));
    }
    m_Driver.clReleaseEvent(contents.Event);
    contents.Event = nullptr;
  }
  return true;
}

void DumpLayer::Retire(PendingLaunch& launch) {
  // RecordRead maps the addresses in a read of the application back.
  if (!launch.Read && launch.Error == CL_SUCCESS && launch.Skipped == nullptr) {
    for (ArgumentRead& read : launch.Reads) {
      const size_t ambiguous = MapToStreamAddresses(read.Contents);
      if (ambiguous != 0) {
        Ambiguous(ambiguous, "argument " + ArgumentName(read) + " of kernel launch " +
                                 std::to_string(launch.Launch));
      }
    }
  }
  WriteLaunch(launch);
  m_PendingBytes.fetch_sub(launch.Bytes);
  launch.Bytes = 0;
  if (launch.After != nullptr) {
    m_Driver.clReleaseEvent(launch.After);
    launch.After = nullptr;
  }
}

void DumpLayer::WriteLaunch(const PendingLaunch& launch) {
  if (launch.Read) {
    const ObjectContents& contents = launch.Reads.front().Contents;
    const char* skipped = launch.Skipped != nullptr ? launch.Skipped : contents.Skipped;
    const cl_int error = launch.Error != CL_SUCCESS ? launch.Error : contents.Error;
    if (skipped != nullptr || error != CL_SUCCESS) {
      WriteUnread(*launch.Read, skipped, error);
    } else {
      RecordRead(*launch.Read, contents.Bytes.data(), 0, 0);
    }
    return;
  }
  std::vector<std::string> lines;
  std::vector<std::pair<std::string, const std::vector<uint8_t>*>> rawFiles;
  std::vector<const ArgumentRead*> images;
  for (const ArgumentRead& read : launch.Reads) {
    const ObjectContents& contents = read.Contents;
    std::string line = "- {Kind: Kernel, Key: " + std::to_string(launch.Key) +
                       ", Launch: " + std::to_string(launch.Launch) + ", Kernel: " + launch.Name +
                       ", Arg: " + ArgumentName(read) + ", Object: " +
                       (read.Handle != nullptr ? Object(read.Object) : Hex(read.Usm));
    if (contents.UsmBase != nullptr) {
      line += ", Offset: " + std::to_string(contents.UsmOffset);
    }
    const char* skipped = launch.Skipped != nullptr ? launch.Skipped : contents.Skipped;
    const cl_int error = launch.Error != CL_SUCCESS ? launch.Error : contents.Error;
    if (skipped != nullptr) {
      line += std::string(", Skipped: ") + skipped + "}";
    } else if (error != CL_SUCCESS) {
      if (!contents.Type.empty()) {
        line += ", Type: " + contents.Type;
      }
      line += ", Error: " + std::to_string(error) + "}";
    } else if (contents.Type == "Other") {
      line += ", Type: " + contents.Type + "}";
    } else {
      line += ", Type: " + contents.Type + ", Size: " + std::to_string(contents.Bytes.size()) +
              ", Hash: " + Hex(XXH3_64bits(contents.Bytes.data(), contents.Bytes.size())) + "}";
      if (m_Config.RawData) {
        const char* list = read.ExecInfo == nullptr         ? "_A"
                           : read.ExecInfo == EXEC_INFO_SVM ? "_S"
                                                            : "_E";
        rawFiles.emplace_back("K" + std::to_string(launch.Key) + list + std::to_string(read.Index) +
                                  ".bin",
                              &contents.Bytes);
      }
      if (m_Config.Images && contents.IsImage) {
        images.push_back(&read);
      }
    }
    lines.push_back(std::move(line));
  }
  const std::lock_guard lock(m_Mutex);
  for (const auto& [fileName, bytes] : rawFiles) {
    WriteRaw(fileName, *bytes);
  }
  for (const ArgumentRead* read : images) {
    WriteImages(launch.Key, read->Object, read->Contents.Image, read->Contents.Bytes.data(),
                read->Contents.Region, 0);
  }
  for (const std::string& line : lines) {
    Append(line);
  }
}

DumpLayer::QueueClaim::~QueueClaim() {
  const std::lock_guard lock(m_Layer.m_PendingMutex);
  const auto queue = m_Layer.m_Pending.find(m_Queue);
  GITS_ASSERT(queue != m_Layer.m_Pending.end());
  if (queue->second.Launches.empty()) {
    m_Layer.m_Pending.erase(queue);
    m_Layer.m_HasPending.store(!m_Layer.m_Pending.empty(), std::memory_order_release);
  } else {
    queue->second.Claimed = false;
  }
}

std::unique_ptr<DumpLayer::PendingLaunch> DumpLayer::Remove(GITSKey key,
                                                            const PendingLaunch* launch) {
  const std::lock_guard lock(m_PendingMutex);
  const auto queue = m_Pending.find(key);
  GITS_ASSERT(queue != m_Pending.end());
  auto& launches = queue->second.Launches;
  const auto found = std::find_if(launches.begin(), launches.end(),
                                  [&](const auto& other) { return other.get() == launch; });
  GITS_ASSERT(found != launches.end());
  std::unique_ptr<PendingLaunch> removed = std::move(*found);
  launches.erase(found);
  if (!removed->Released.empty()) {
    --m_ReleasedLaunches;
  }
  return removed;
}

bool DumpLayer::InApplicationCallback() const {
  return m_Driver.InApplicationCallback != nullptr && m_Driver.InApplicationCallback();
}

void DumpLayer::Poll() {
  // A callback of the application cannot wait for what the completed reads and maps wrote, so a
  // command outside of callbacks records them.
  if (g_Polling || InApplicationCallback()) {
    return;
  }
  if (m_HasPendingMaps.load(std::memory_order_acquire)) {
    PollMaps();
  }
  if (!m_HasPending.load(std::memory_order_acquire)) {
    return;
  }
  const PollingScope polling;
  for (const GITSKey queue : ClaimQueues()) {
    PollQueue(queue);
  }
}

std::vector<GITSKey> DumpLayer::ClaimQueues() {
  std::vector<GITSKey> queues;
  const std::lock_guard lock(m_PendingMutex);
  for (auto& [key, queue] : m_Pending) {
    if (!queue.Claimed) {
      queue.Claimed = true;
      queues.push_back(key);
    }
  }
  return queues;
}

bool DumpLayer::ReadsObject(const PendingLaunch& launch, GITSKey object) {
  return std::any_of(launch.Reads.begin(), launch.Reads.end(),
                     [&](const ArgumentRead& read) { return read.Object == object; });
}

void DumpLayer::PollQueue(GITSKey key) {
  const QueueClaim claim(*this, key);
  while (true) {
    PendingLaunch* launch = nullptr;
    {
      const std::lock_guard lock(m_PendingMutex);
      const auto queue = m_Pending.find(key);
      GITS_ASSERT(queue != m_Pending.end());
      if (queue->second.Launches.empty()) {
        return;
      }
      launch = queue->second.Launches.front().get();
    }
    if (!HasCompleted(*launch)) {
      // The application may wait only for its own events, which flushes no queue the reads are
      // left in once the launch ended.
      cl_int status = CL_QUEUED;
      if (!launch->Flushed &&
          (launch->After == nullptr ||
           m_Driver.clGetEventInfo(launch->After, CL_EVENT_COMMAND_EXECUTION_STATUS, sizeof(status),
                                   &status, nullptr) != CL_SUCCESS ||
           status <= CL_COMPLETE)) {
        launch->Flushed = true;
        Flush({key});
      }
      return;
    }
    Retire(*launch);
    Remove(key, launch);
  }
}

bool DumpLayer::DrainQueue(GITSKey key) {
  std::vector<PendingLaunch*> launches;
  {
    const std::lock_guard lock(m_PendingMutex);
    const auto queue = m_Pending.find(key);
    GITS_ASSERT(queue != m_Pending.end());
    for (const auto& launch : queue->second.Launches) {
      launches.push_back(launch.get());
    }
  }
  bool left = false;
  for (PendingLaunch* launch : launches) {
    if (HasCompleted(*launch)) {
      Retire(*launch);
      Remove(key, launch);
    } else {
      left = true;
    }
  }
  return !left;
}

void DumpLayer::Flush(const std::vector<GITSKey>& queues) {
  const std::lock_guard flushing(m_QueueMutex);
  std::vector<cl_command_queue> handles;
  {
    const std::lock_guard lock(m_PendingMutex);
    for (const GITSKey key : queues) {
      const auto queue = m_Pending.find(key);
      if (queue != m_Pending.end() && queue->second.Handle != nullptr) {
        handles.push_back(queue->second.Handle);
      }
    }
  }
  // A flush does not call back into the application, so m_QueueMutex may be held across it.
  for (const cl_command_queue handle : handles) {
    m_Driver.clFlush(handle);
  }
}

std::vector<GITSKey> DumpLayer::QueuesReading(GITSKey object) {
  std::vector<GITSKey> queues;
  const std::lock_guard lock(m_PendingMutex);
  for (const auto& [key, queue] : m_Pending) {
    for (const auto& launch : queue.Launches) {
      if (ReadsObject(*launch, object)) {
        queues.push_back(key);
        break;
      }
    }
  }
  return queues;
}

void DumpLayer::StopDumping() {
  m_Stopped.store(true, std::memory_order_relaxed);
}

size_t DumpLayer::Drain(std::chrono::milliseconds wait) {
  const PollingScope polling;
  const auto deadline = std::chrono::steady_clock::now() + wait;
  const std::vector<GITSKey> queues = ClaimQueues();
  std::vector<std::unique_ptr<QueueClaim>> claims;
  for (const GITSKey queue : queues) {
    claims.push_back(std::make_unique<QueueClaim>(*this, queue));
  }
  // The application may have left commands that the reads wait for unflushed.
  Flush(queues);
  while (true) {
    bool left = false;
    for (const GITSKey queue : queues) {
      left = !DrainQueue(queue) || left;
    }
    if (!left || std::chrono::steady_clock::now() >= deadline) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  std::vector<std::unique_ptr<PendingLaunch>> lost;
  {
    const std::lock_guard lock(m_PendingMutex);
    for (const GITSKey key : queues) {
      const auto queue = m_Pending.find(key);
      GITS_ASSERT(queue != m_Pending.end());
      for (auto& launch : queue->second.Launches) {
        if (!launch->Released.empty()) {
          --m_ReleasedLaunches;
        }
        lost.push_back(std::move(launch));
      }
      queue->second.Launches.clear();
    }
  }
  claims.clear();
  std::string numbers;
  for (const auto& launch : lost) {
    numbers += (numbers.empty() ? "" : ", ") + Describe(*launch);
    launch->Skipped = SKIPPED_NOT_COMPLETE_AT_EXIT;
    WriteLaunch(*launch);
  }
  if (!lost.empty()) {
    LOG_ERROR << "Dump - the reads after " << lost.size()
              << " kernel launches and reads did not complete before the exit, so they are not "
                 "dumped: "
              << numbers << "; their entries say Skipped: " << SKIPPED_NOT_COMPLETE_AT_EXIT;
  }
  size_t others = 0;
  {
    const std::lock_guard lock(m_PendingMutex);
    for (const auto& [key, queue] : m_Pending) {
      others += queue.Launches.size();
    }
  }
  if (others != 0) {
    LOG_ERROR << "Dump - " << others
              << " kernel launches and reads that another thread was checking, or that were "
                 "made after the exit began, are not dumped";
  }
  const size_t maps = PollMaps(SKIPPED_NOT_COMPLETE_AT_EXIT);
  if (m_SkippedLaunches != 0 || m_SkippedObjects != 0) {
    LOG_WARNING
        << "Dump - not dumped: the objects of " << m_SkippedLaunches.load()
        << " kernel launches and reads on out-of-order queues and " << m_SkippedObjects.load()
        << " objects that did not fit in the memory for pending reads or in the memory of the "
           "host";
  }
  // The reads that did not complete may still write into the memory of their launches, which is
  // left to them; a leak checker reports it.
  for (auto& launch : lost) {
    static_cast<void>(launch.release());
  }
  return lost.size() + others + maps;
}

void DumpLayer::Synchronized(bool waits) {
  Poll();
  if (waits) {
    WaitForReleasedReads();
  }
}

std::string DumpLayer::ReleasedLaunches() {
  std::string launches;
  const std::lock_guard lock(m_PendingMutex);
  for (const auto& [key, queue] : m_Pending) {
    for (const auto& launch : queue.Launches) {
      if (!launch->Released.empty()) {
        launches += (launches.empty() ? "" : ", ") + Describe(*launch);
      }
    }
  }
  return launches;
}

void DumpLayer::WaitForReleasedReads() {
  // A command that the driver calls back for while this thread checks the reads cannot wait for
  // the queues the thread claimed; the next command that may wait does.
  if (m_IsPlayer || g_Polling || m_ReleasedLaunches.load(std::memory_order_acquire) == 0) {
    return;
  }
  const PollingScope polling;
  const auto start = std::chrono::steady_clock::now();
  auto nextWarning = start + RELEASE_WARNING_INTERVAL;
  bool flushed = false;
  while (true) {
    // The queues of the launches that read a released object, other than those another thread
    // claimed, which it leaves soon.
    bool othersClaimed = false;
    std::vector<GITSKey> queues;
    std::vector<std::pair<GITSKey, PendingLaunch*>> released;
    {
      const std::lock_guard lock(m_PendingMutex);
      for (auto& [key, queue] : m_Pending) {
        const bool releases =
            std::any_of(queue.Launches.begin(), queue.Launches.end(),
                        [](const auto& launch) { return !launch->Released.empty(); });
        if (!releases) {
          continue;
        }
        if (queue.Claimed) {
          othersClaimed = true;
          continue;
        }
        queue.Claimed = true;
        queues.push_back(key);
        for (const auto& launch : queue.Launches) {
          if (!launch->Released.empty()) {
            released.emplace_back(key, launch.get());
          }
        }
      }
    }
    std::vector<std::unique_ptr<QueueClaim>> claims;
    for (const GITSKey queue : queues) {
      claims.push_back(std::make_unique<QueueClaim>(*this, queue));
    }
    std::string waiting;
    for (const auto& [key, launch] : released) {
      cl_int status = CL_QUEUED;
      const bool ended = launch->After == nullptr ||
                         m_Driver.clGetEventInfo(launch->After, CL_EVENT_COMMAND_EXECUTION_STATUS,
                                                 sizeof(status), &status, nullptr) != CL_SUCCESS ||
                         status <= CL_COMPLETE;
      if (!ended) {
        continue;
      }
      if (HasCompleted(*launch)) {
        Retire(*launch);
        Remove(key, launch);
      } else {
        waiting += (waiting.empty() ? "" : ", ") + Describe(*launch);
      }
    }
    if (!waiting.empty() && !flushed) {
      // The application may have left the reads unflushed.
      Flush(queues);
      flushed = true;
    }
    claims.clear();
    if (waiting.empty() && !othersClaimed) {
      return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (!waiting.empty() && now >= nextWarning) {
      LOG_WARNING << "Dump - waiting "
                  << std::chrono::duration_cast<std::chrono::seconds>(now - start).count()
                  << " s for the reads after " << waiting
                  << " of objects created with CL_MEM_USE_HOST_PTR that the application "
                     "released, whose memory it may free once they ended";
      nextWarning = now + RELEASE_WARNING_INTERVAL;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

bool DumpLayer::HasPendingCallbacks() {
  std::vector<cl_event> events;
  {
    const std::lock_guard lock(m_PendingMutex);
    events.swap(m_CallbackEvents);
  }
  std::vector<cl_event> pending;
  for (const cl_event event : events) {
    cl_int status = CL_QUEUED;
    // A status the driver does not report does not show that the callback ran.
    if (m_Driver.clGetEventInfo(event, CL_EVENT_COMMAND_EXECUTION_STATUS, sizeof(status), &status,
                                nullptr) != CL_SUCCESS ||
        status > CL_COMPLETE) {
      pending.push_back(event);
    } else {
      m_Driver.clReleaseEvent(event);
    }
  }
  const std::lock_guard lock(m_PendingMutex);
  m_CallbackEvents.insert(m_CallbackEvents.end(), pending.begin(), pending.end());
  return !m_CallbackEvents.empty();
}

void DumpLayer::Post(clSetEventCallbackCommand& command) {
  Poll();
  if (m_IsPlayer || m_Kernels.empty() || command.m_Return.Value != CL_SUCCESS) {
    return;
  }
  const std::string launches = ReleasedLaunches();
  if (!launches.empty()) {
    throw std::runtime_error(
        "Dump - the application sets an event callback while the plugin reads objects created "
        "with CL_MEM_USE_HOST_PTR that it released, after " +
        launches +
        ": the callback may free their memory while the reads read it, and the plugin cannot "
        "wait in a callback. Leave these launches out of Kernels (or, for reads, turn off Reads).");
  }
  HasPendingCallbacks();
  if (m_Driver.clRetainEvent(command.m_event.Value) == CL_SUCCESS) {
    const std::lock_guard lock(m_PendingMutex);
    m_CallbackEvents.push_back(command.m_event.Value);
  }
}

void DumpLayer::Post(clFinishCommand&) {
  Synchronized(true);
}

void DumpLayer::Post(clWaitForEventsCommand&) {
  Synchronized(true);
}

void DumpLayer::Post(clGetEventInfoCommand& command) {
  Synchronized(command.m_param_name.Value == CL_EVENT_COMMAND_EXECUTION_STATUS);
}

void DumpLayer::Post(clGetEventProfilingInfoCommand& command) {
  Synchronized(command.m_Return.Value == CL_SUCCESS);
}

void DumpLayer::Post(clEnqueueWriteBufferCommand& command) {
  Synchronized(command.m_blocking_write.Value != CL_FALSE);
}

void DumpLayer::Post(clEnqueueWriteImageCommand& command) {
  Synchronized(command.m_blocking_write.Value != CL_FALSE);
}

void DumpLayer::Post(clEnqueueWriteBufferRectCommand& command) {
  Synchronized(command.m_blocking_write.Value != CL_FALSE);
}

void DumpLayer::Post(clEnqueueSVMMemcpyCommand& command) {
  Synchronized(command.m_blocking_copy.Value != CL_FALSE);
}

void DumpLayer::Post(clEnqueueMemcpyINTELCommand& command) {
  Synchronized(command.m_blocking.Value != CL_FALSE);
}

void DumpLayer::Post(clMemBlockingFreeINTELCommand& command) {
  Synchronized(command.m_Return.Value == CL_SUCCESS);
}

void DumpLayer::Pre(clReleaseCommandQueueCommand& command) {
  if (!m_HasPending.load(std::memory_order_acquire)) {
    return;
  }
  cl_uint references = 0;
  if (m_Driver.clGetCommandQueueInfo(command.m_command_queue.Value, CL_QUEUE_REFERENCE_COUNT,
                                     sizeof(references), &references, nullptr) == CL_SUCCESS &&
      references > 1) {
    return;
  }
  // The last reference, which also flushes the queue: it is not flushed again.
  const std::lock_guard flushing(m_QueueMutex);
  const std::lock_guard lock(m_PendingMutex);
  const auto queue = m_Pending.find(command.m_command_queue.Key);
  if (queue != m_Pending.end()) {
    queue->second.Handle = nullptr;
  }
}

void DumpLayer::Pre(clReleaseMemObjectCommand& command) {
  if (!m_HasPending.load(std::memory_order_acquire)) {
    return;
  }
  cl_mem_flags flags = 0;
  if (m_Driver.clGetMemObjectInfo(command.m_memobj.Value, CL_MEM_FLAGS, sizeof(flags), &flags,
                                  nullptr) != CL_SUCCESS ||
      (flags & CL_MEM_USE_HOST_PTR) == 0) {
    return;
  }
  cl_uint references = 0;
  if (m_Driver.clGetMemObjectInfo(command.m_memobj.Value, CL_MEM_REFERENCE_COUNT,
                                  sizeof(references), &references, nullptr) == CL_SUCCESS &&
      references > 1) {
    return;
  }
  const GITSKey object = command.m_memobj.Key;
  if (QueuesReading(object).empty()) {
    return;
  }
  // A driver may fail when an object that a pending read reads is destroyed, so the layer holds
  // a reference until the reads complete; the application, which released its last one, cannot
  // see it.
  std::shared_ptr<_cl_mem> held;
  if (m_Driver.clRetainMemObject(command.m_memobj.Value) == CL_SUCCESS) {
    held.reset(command.m_memobj.Value,
               [driver = m_Driver.clReleaseMemObject](cl_mem object) { driver(object); });
  }
  std::string launches;
  {
    const std::lock_guard lock(m_PendingMutex);
    for (auto& [key, queue] : m_Pending) {
      for (auto& launch : queue.Launches) {
        if (ReadsObject(*launch, object)) {
          if (launch->Released.empty()) {
            ++m_ReleasedLaunches;
          }
          launch->Released.insert(object);
          if (held) {
            launch->Held.push_back(held);
          }
          launches += (launches.empty() ? "" : ", ") + Describe(*launch);
        }
      }
    }
  }
  if (launches.empty() || m_IsPlayer) {
    return;
  }
  if (g_Polling) {
    throw std::runtime_error(
        "Dump - the application releases " + Object(object) +
        ", created with CL_MEM_USE_HOST_PTR, in a callback that the driver runs while the plugin "
        "checks its reads, after " +
        launches +
        ": the application may free its memory while they read it, and the plugin cannot wait "
        "there. Leave these launches out of Kernels (or, for reads, turn off Reads).");
  }
  WaitForReleasedReads();
  // The application may free the memory once the launches left ended, which it learns where the
  // layer waits for the reads, or in an event callback, where it cannot.
  launches.clear();
  {
    const std::lock_guard lock(m_PendingMutex);
    for (const auto& [key, queue] : m_Pending) {
      for (const auto& launch : queue.Launches) {
        if (launch->Released.count(object) != 0) {
          launches += (launches.empty() ? "" : ", ") + Describe(*launch);
        }
      }
    }
  }
  if (!launches.empty() && HasPendingCallbacks()) {
    throw std::runtime_error(
        "Dump - the application releases " + Object(object) +
        ", created with CL_MEM_USE_HOST_PTR, before the launches after which the plugin reads it "
        "ended (" +
        launches +
        "), while an event callback of the application may still run: the callback may free the "
        "memory of the object while the reads read it, and the plugin cannot wait in a "
        "callback. Leave these launches out of Kernels (or, for reads, turn off Reads).");
  }
}

void DumpLayer::Post(Command&) {
  Poll();
}

void DumpLayer::RecordRead(const ReadEntry& entry,
                           const uint8_t* memory,
                           size_t rowPitch,
                           size_t slicePitch) {
  DefaultPitches(entry.RowBytes, entry.Rows, rowPitch, slicePitch);
  XXH3_state_t* state = XXH3_createState();
  XXH3_64bits_reset(state);
  // The rows without the padding between them, for the files.
  const bool images = m_Config.Images && entry.Image.has_value();
  std::vector<uint8_t> packed;
  std::vector<uint8_t> mapped;
  uint64_t size = 0;
  size_t ambiguous = 0;
  const std::optional<BufferRows>& buffer = entry.Buffer;
  for (size_t slice = 0; slice < entry.Slices; ++slice) {
    for (size_t row = 0; row < entry.Rows; ++row) {
      const uint8_t* bytes = memory + slice * slicePitch + row * rowPitch;
      if (buffer && m_Driver.StreamAddresses != nullptr) {
        mapped.assign(bytes, bytes + entry.RowBytes);
        const uint64_t at = buffer->Offset + slice * buffer->SlicePitch + row * buffer->RowPitch;
        m_Driver.StreamAddresses(mapped.data(), entry.RowBytes,
                                 reinterpret_cast<const void*>(static_cast<uintptr_t>(at)),
                                 &ambiguous);
        bytes = mapped.data();
      }
      XXH3_64bits_update(state, bytes, entry.RowBytes);
      size += entry.RowBytes;
      if (m_Config.RawData || images) {
        packed.insert(packed.end(), bytes, bytes + entry.RowBytes);
      }
    }
  }
  const uint64_t hash = XXH3_64bits_digest(state);
  XXH3_freeState(state);
  std::string line = "- {Kind: Read, Key: " + std::to_string(entry.Key) +
                     ", Command: " + entry.Command + ", Object: " + entry.Object +
                     ", Offset: " + std::to_string(entry.Offset);
  if (ambiguous != 0) {
    Ambiguous(ambiguous,
              "the read of command " + std::to_string(entry.Key) + " (" + entry.Command + ")");
    line += std::string(", Skipped: ") + SKIPPED_AMBIGUOUS_ADDRESS + "}";
    packed.clear();
  } else {
    line += ", Size: " + std::to_string(size) + ", Hash: " + Hex(hash) + "}";
  }
  const std::lock_guard lock(m_Mutex);
  WriteRaw("R" + std::to_string(entry.Key) + ".bin", packed);
  if (images && !packed.empty()) {
    WriteImages(entry.Key, entry.ImageKey, *entry.Image, packed.data(), entry.Region,
                entry.FirstSlice);
  }
  Append(line);
}

void DumpLayer::WriteUnread(const ReadEntry& entry, const char* skipped, cl_int error) {
  std::string line = "- {Kind: Read, Key: " + std::to_string(entry.Key) +
                     ", Command: " + entry.Command + ", Object: " + entry.Object +
                     ", Offset: " + std::to_string(entry.Offset);
  if (skipped != nullptr) {
    line += std::string(", Skipped: ") + skipped + "}";
  } else {
    line += ", Error: " + std::to_string(error) + "}";
  }
  const std::lock_guard lock(m_Mutex);
  Append(line);
}

void DumpLayer::WriteImages(uint64_t key,
                            GITSKey object,
                            const ImageLayout& image,
                            const uint8_t* texels,
                            const size_t (&region)[3],
                            size_t firstSlice) {
  const std::filesystem::path name =
      std::filesystem::path(m_Config.Output + ".data") /
      ("command_" + std::to_string(key) + "_image_O" + std::to_string(object));
  switch (WriteImageFiles(name, image, m_Config.ImageFormat, texels, region[0], region[1],
                          region[2], firstSlice)) {
  case ImageFileResult::Written:
  case ImageFileResult::NotTwoDimensional:
    break;
  case ImageFileResult::NoConversion:
    if (m_UnconvertedFormats
            .insert({image.Format.image_channel_order, image.Format.image_channel_data_type})
            .second) {
      LOG_INFO << "Dump - images of channel order 0x" << std::hex
               << image.Format.image_channel_order << " and channel type 0x"
               << image.Format.image_channel_data_type << std::dec
               << " have no conversion to an image file, so they are written to none; RawData "
                  "writes their bytes";
    }
    break;
  case ImageFileResult::WriteFailed:
    LOG_ERROR << "Dump - cannot write the image files of " << name.string();
    break;
  }
}

template <typename ReadCommand>
bool DumpLayer::IsRecordedRead(const ReadCommand& command, bool& filled) {
  Synchronized(command.m_blocking_read.Value != CL_FALSE);
  if (!m_Config.Reads || m_Stopped.load(std::memory_order_relaxed) ||
      command.m_Return.Value != CL_SUCCESS) {
    return false;
  }
  // The stream holds shared virtual or unified shared memory by address, which the memory of
  // the host may not reach.
  filled = command.m_blocking_read.Value != CL_FALSE && command.m_ptr.InHostMemory;
  return true;
}

template <typename ReadCommand, typename Enqueue>
void DumpLayer::ReadAgain(const ReadCommand& command,
                          ReadEntry entry,
                          GITSKey object,
                          Enqueue enqueue) {
  auto pending = std::make_unique<PendingLaunch>();
  pending->Key = entry.Key;
  pending->Read = std::move(entry);
  ArgumentRead read;
  read.Object = object;
  pending->Reads.push_back(std::move(read));
  const auto prepare = [this](PendingLaunch& launch) {
    const ReadEntry& region = *launch.Read;
    const uint64_t bytes = static_cast<uint64_t>(region.RowBytes) * region.Rows * region.Slices;
    if (bytes == 0 || !Reserve(bytes, launch.Reads.front().Contents)) {
      return false;
    }
    launch.Bytes = bytes;
    return true;
  };
  const auto enqueueRead = [&enqueue](PendingLaunch& launch, cl_command_queue queue,
                                      cl_event after) {
    ObjectContents& contents = launch.Reads.front().Contents;
    contents.Error = enqueue(queue, contents.Bytes.data(), after, &contents.Event);
  };
  const cl_event event = command.m_event.Value.empty() ? nullptr : command.m_event.Value[0];
  Schedule(std::move(pending), command.m_command_queue, event,
           command.m_num_events_in_wait_list.Value, prepare, enqueueRead);
}

void DumpLayer::Post(clEnqueueReadBufferCommand& command) {
  bool filled = false;
  if (!IsRecordedRead(command, filled)) {
    return;
  }
  const uint64_t offset = command.m_offset.Value;
  const size_t size = static_cast<size_t>(command.m_size.Value);
  ReadEntry entry;
  entry.Key = command.m_Key;
  entry.Command = "clEnqueueReadBuffer";
  entry.Object = Object(command.m_buffer.Key);
  entry.Offset = offset;
  entry.RowBytes = size;
  entry.Rows = 1;
  entry.Slices = 1;
  entry.Buffer = BufferRows{offset};
  if (filled) {
    if (const void* memory = ReadMemory(command, m_IsPlayer)) {
      RecordRead(entry, static_cast<const uint8_t*>(memory), 0, 0);
    }
    return;
  }
  const cl_mem buffer = command.m_buffer.Value;
  ReadAgain(command, std::move(entry), command.m_buffer.Key,
            [&](cl_command_queue queue, void* bytes, cl_event after, cl_event* event) {
              return m_Driver.clEnqueueReadBuffer(queue, buffer, CL_FALSE,
                                                  static_cast<size_t>(offset), size, bytes, 1,
                                                  &after, event);
            });
}

std::optional<DumpLayer::ReadEntry> DumpLayer::ImageReadEntry(
    uint64_t key,
    const char* command,
    const HandleArgument<cl_mem>& image,
    const ArrayArgument<uint64_t>& origin,
    const ArrayArgument<uint64_t>& region) {
  size_t elementSize = 0;
  ImageLayout layout;
  if (!region.HasValue || region.Data.size() < 3 || !QueryImage(image.Value, elementSize, layout)) {
    return std::nullopt;
  }
  const auto& size = region.Data;
  // The region of a 1D array counts its images in the second coordinate, which lie a slice
  // pitch apart.
  const bool oneDimensionalArray = layout.Type == CL_MEM_OBJECT_IMAGE1D_ARRAY;
  ReadEntry entry;
  entry.Key = key;
  entry.Command = command;
  entry.Object = Object(image.Key);
  entry.RowBytes = static_cast<size_t>(size[0]) * elementSize;
  entry.Rows = oneDimensionalArray ? 1 : static_cast<size_t>(size[1]);
  entry.Slices = oneDimensionalArray ? static_cast<size_t>(size[1]) : static_cast<size_t>(size[2]);
  entry.Image = layout;
  entry.ImageKey = image.Key;
  for (size_t i = 0; i < 3; ++i) {
    entry.Region[i] = static_cast<size_t>(size[i]);
  }
  if (origin.HasValue && origin.Data.size() >= 3) {
    entry.FirstSlice = static_cast<size_t>(origin.Data[2]);
  }
  return entry;
}

void DumpLayer::Post(clEnqueueReadImageCommand& command) {
  bool filled = false;
  if (!IsRecordedRead(command, filled)) {
    return;
  }
  std::optional<ReadEntry> entry = ImageReadEntry(
      command.m_Key, "clEnqueueReadImage", command.m_image, command.m_origin, command.m_region);
  if (!entry) {
    return;
  }
  if (filled) {
    if (const void* memory = ReadMemory(command, m_IsPlayer)) {
      RecordRead(*entry, static_cast<const uint8_t*>(memory),
                 static_cast<size_t>(command.m_row_pitch.Value),
                 static_cast<size_t>(command.m_slice_pitch.Value));
    }
    return;
  }
  size_t origin[3]{};
  for (size_t i = 0; i < 3 && i < command.m_origin.Data.size(); ++i) {
    origin[i] = static_cast<size_t>(command.m_origin.Data[i]);
  }
  const size_t region[3] = {entry->Region[0], entry->Region[1], entry->Region[2]};
  const cl_mem image = command.m_image.Value;
  ReadAgain(command, std::move(*entry), command.m_image.Key,
            [&](cl_command_queue queue, void* bytes, cl_event after, cl_event* event) {
              return m_Driver.clEnqueueReadImage(queue, image, CL_FALSE, origin, region, 0, 0,
                                                 bytes, 1, &after, event);
            });
}

void DumpLayer::Post(clEnqueueReadBufferRectCommand& command) {
  bool filled = false;
  if (!IsRecordedRead(command, filled) || command.m_region.Data.size() < 3 ||
      command.m_host_origin.Data.size() < 3 || command.m_buffer_origin.Data.size() < 3) {
    return;
  }
  size_t region[3]{};
  size_t bufferOrigin[3]{};
  for (size_t i = 0; i < 3; ++i) {
    region[i] = static_cast<size_t>(command.m_region.Data[i]);
    bufferOrigin[i] = static_cast<size_t>(command.m_buffer_origin.Data[i]);
  }
  const auto& origin = command.m_host_origin.Data;
  size_t rowPitch = static_cast<size_t>(command.m_host_row_pitch.Value);
  size_t slicePitch = static_cast<size_t>(command.m_host_slice_pitch.Value);
  DefaultPitches(region[0], region[1], rowPitch, slicePitch);
  // Only the rows of the region: the memory around them is not filled by the command.
  const size_t start = static_cast<size_t>(origin[2]) * slicePitch +
                       static_cast<size_t>(origin[1]) * rowPitch + static_cast<size_t>(origin[0]);
  BufferRows buffer{0, static_cast<size_t>(command.m_buffer_row_pitch.Value),
                    static_cast<size_t>(command.m_buffer_slice_pitch.Value)};
  DefaultPitches(region[0], region[1], buffer.RowPitch, buffer.SlicePitch);
  buffer.Offset =
      bufferOrigin[2] * buffer.SlicePitch + bufferOrigin[1] * buffer.RowPitch + bufferOrigin[0];
  ReadEntry entry;
  entry.Key = command.m_Key;
  entry.Command = "clEnqueueReadBufferRect";
  entry.Object = Object(command.m_buffer.Key);
  entry.Offset = start;
  entry.RowBytes = region[0];
  entry.Rows = region[1];
  entry.Slices = region[2];
  entry.Buffer = buffer;
  if (filled) {
    if (const void* memory = ReadMemory(command, m_IsPlayer)) {
      RecordRead(entry, static_cast<const uint8_t*>(memory) + start, rowPitch, slicePitch);
    }
    return;
  }
  const cl_mem handle = command.m_buffer.Value;
  ReadAgain(command, std::move(entry), command.m_buffer.Key,
            [&](cl_command_queue queue, void* bytes, cl_event after, cl_event* event) {
              const size_t hostOrigin[3] = {0, 0, 0};
              return m_Driver.clEnqueueReadBufferRect(
                  queue, handle, CL_FALSE, bufferOrigin, hostOrigin, region, buffer.RowPitch,
                  buffer.SlicePitch, 0, 0, bytes, 1, &after, event);
            });
}

template <typename MapCommand>
const void* DumpLayer::MappedReadMemory(const MapCommand& command) {
  if (!m_Config.Reads || m_Stopped.load(std::memory_order_relaxed) ||
      (command.m_map_flags.Value & CL_MAP_READ) == 0) {
    return nullptr;
  }
  if (m_IsPlayer) {
    // A map that failed when recorded has no entry there, and no address by which its unmap
    // would be found.
    return command.m_Return.Value != 0 ? command.m_HostMemory : nullptr;
  }
  if (command.GetErrorCode().value_or(CL_SUCCESS) != CL_SUCCESS) {
    return nullptr;
  }
  return reinterpret_cast<const void*>(static_cast<uintptr_t>(command.m_Return.Value));
}

template <typename MapCommand>
void DumpLayer::RecordMap(const MapCommand& command,
                          ReadEntry entry,
                          const void* memory,
                          size_t rowPitch,
                          size_t slicePitch,
                          uint64_t mapped,
                          GITSKey memObject) {
  const auto* bytes = static_cast<const uint8_t*>(memory);
  if (command.m_blocking_map.Value != CL_FALSE) {
    RecordRead(entry, bytes, rowPitch, slicePitch);
    return;
  }
  cl_event event = command.m_event.Value.empty() ? nullptr : command.m_event.Value[0];
  if (event != nullptr && m_Driver.clRetainEvent(event) != CL_SUCCESS) {
    event = nullptr;
  }
  if (event == nullptr) {
    const cl_int error =
        m_Driver.clEnqueueMarkerWithWaitList(command.m_command_queue.Value, 0, nullptr, &event);
    if (error != CL_SUCCESS) {
      WriteUnread(entry, nullptr, error);
      return;
    }
  }
  std::shared_ptr<_cl_event> held(event, [this](cl_event completed) {
    if (!m_LeaveMapEvents) {
      m_Driver.clReleaseEvent(completed);
    }
  });
  // Declared before the lock, so that a failure to add it releases the event, a call of the
  // driver, after the unlock.
  const auto pending = std::make_shared<PendingMap>(PendingMap{
      std::move(entry), bytes, rowPitch, slicePitch, mapped, memObject, std::move(held)});
  const std::lock_guard lock(m_MapMutex);
  m_PendingMaps.push_back(pending);
  m_HasPendingMaps.store(true, std::memory_order_release);
}

size_t DumpLayer::PollMaps(const char* skipped, uint64_t unmapped, GITSKey memObject) {
  const PollingScope polling;
  // A buffer with CL_MEM_USE_HOST_PTR in shared virtual memory maps to addresses of that memory,
  // so the address alone does not tell which map an unmap is of.
  const auto isUnmapped = [&](const PendingMap& map) {
    return map.Mapped == unmapped && map.MemObject == memObject;
  };
  // In a callback of the application, an unmap checks only its region, which cannot wait for a
  // command outside of callbacks.
  const bool unmapOnly = unmapped != 0 && InApplicationCallback();
  std::vector<std::shared_ptr<PendingMap>> checked;
  {
    const std::lock_guard lock(m_MapMutex);
    std::copy_if(m_PendingMaps.begin(), m_PendingMaps.end(), std::back_inserter(checked),
                 [&](const auto& map) { return !unmapOnly || isUnmapped(*map); });
  }
  for (const std::shared_ptr<PendingMap>& map : checked) {
    cl_int status = CL_QUEUED;
    cl_int error = m_Driver.clGetEventInfo(map->Event.get(), CL_EVENT_COMMAND_EXECUTION_STATUS,
                                           sizeof(status), &status, nullptr);
    if (error == CL_SUCCESS && status == CL_COMPLETE) {
      error = SynchronizeWithHost(map->Event.get());
    }
    const bool skip = skipped != nullptr && (unmapped == 0 || isUnmapped(*map));
    if (error == CL_SUCCESS && status > CL_COMPLETE && !skip) {
      continue;
    }
    // Held while the region is read, so that no thread unmaps it meanwhile.
    const std::lock_guard lock(m_MapMutex);
    if (map->Done) {
      // Recorded or skipped meanwhile, such as at an unmap.
      continue;
    }
    if (error != CL_SUCCESS || status < 0) {
      WriteUnread(map->Entry, nullptr, error != CL_SUCCESS ? error : status);
    } else if (status == CL_COMPLETE) {
      RecordRead(map->Entry, map->Memory, map->RowPitch, map->SlicePitch);
    } else {
      WriteUnread(map->Entry, skipped, CL_SUCCESS);
    }
    map->Done = true;
  }
  const std::lock_guard lock(m_MapMutex);
  std::erase_if(m_PendingMaps, [](const auto& map) { return map->Done; });
  m_HasPendingMaps.store(!m_PendingMaps.empty(), std::memory_order_release);
  return m_PendingMaps.size();
}

void DumpLayer::Post(clEnqueueMapBufferCommand& command) {
  Synchronized(command.m_blocking_map.Value != CL_FALSE);
  const void* memory = MappedReadMemory(command);
  if (memory == nullptr) {
    return;
  }
  ReadEntry entry;
  entry.Key = command.m_Key;
  entry.Command = "clEnqueueMapBuffer";
  entry.Object = Object(command.m_buffer.Key);
  entry.Offset = command.m_offset.Value;
  entry.RowBytes = static_cast<size_t>(command.m_size.Value);
  entry.Rows = 1;
  entry.Slices = 1;
  entry.Buffer = BufferRows{command.m_offset.Value};
  RecordMap(command, std::move(entry), memory, 0, 0, command.m_Return.Value, command.m_buffer.Key);
}

void DumpLayer::Post(clEnqueueMapImageCommand& command) {
  Synchronized(command.m_blocking_map.Value != CL_FALSE);
  const void* memory = MappedReadMemory(command);
  if (memory == nullptr) {
    return;
  }
  std::optional<ReadEntry> entry = ImageReadEntry(
      command.m_Key, "clEnqueueMapImage", command.m_image, command.m_origin, command.m_region);
  if (!entry) {
    return;
  }
  const auto pitch = [](const ArrayArgument<uint64_t>& arg) {
    return arg.HasValue && !arg.Data.empty() ? static_cast<size_t>(arg.Data[0]) : 0;
  };
  RecordMap(command, std::move(*entry), memory, pitch(command.m_image_row_pitch),
            pitch(command.m_image_slice_pitch), command.m_Return.Value, command.m_image.Key);
}

void DumpLayer::Post(clEnqueueSVMMapCommand& command) {
  Synchronized(command.m_blocking_map.Value != CL_FALSE);
  if (!m_Config.Reads || m_Stopped.load(std::memory_order_relaxed) ||
      (command.m_flags.Value & CL_MAP_READ) == 0 || command.m_Return.Value != CL_SUCCESS) {
    return;
  }
  const uint64_t address = command.m_svm_ptr.Value;
  const void* memory = m_IsPlayer ? command.m_svm_ptr.Replayed
                                  : reinterpret_cast<const void*>(static_cast<uintptr_t>(address));
  if (memory == nullptr) {
    return;
  }
  ReadEntry entry;
  entry.Key = command.m_Key;
  entry.Command = "clEnqueueSVMMap";
  entry.Object = Hex(address);
  entry.RowBytes = static_cast<size_t>(command.m_size.Value);
  entry.Rows = 1;
  entry.Slices = 1;
  entry.Buffer = BufferRows{reinterpret_cast<uintptr_t>(memory)};
  RecordMap(command, std::move(entry), memory, 0, 0, address, 0);
}

void DumpLayer::Pre(clEnqueueUnmapMemObjectCommand& command) {
  // The driver rejects a null pointer, which PollMaps takes for every region.
  if (command.m_mapped_ptr.Value != 0 && m_HasPendingMaps.load(std::memory_order_acquire)) {
    PollMaps(SKIPPED_NOT_COMPLETE_AT_UNMAP, command.m_mapped_ptr.Value, command.m_memobj.Key);
  }
}

void DumpLayer::Pre(clEnqueueSVMUnmapCommand& command) {
  if (command.m_svm_ptr.Value != 0 && m_HasPendingMaps.load(std::memory_order_acquire)) {
    PollMaps(SKIPPED_NOT_COMPLETE_AT_UNMAP, command.m_svm_ptr.Value);
  }
}

} // namespace gits::opencl

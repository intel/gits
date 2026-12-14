// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"
#include "clTypes.h"
#include "glObjects.h"
#include "handleMapService.h"
#include "referenceCountService.h"
#include "svmService.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

// What the runners pass to the driver for the arguments of a command, and what they take
// from what the driver wrote. An object of the stream has the handle of the object that
// the command returned in its place when the player ran it (HandleMapService); a command
// that takes an object no command returned throws.
//
// An argument that stands for a pointer the application passed null for is passed as null.
// A pointer to no elements is passed as a pointer all the same.

namespace gits::opencl {

namespace detail {

// The address passed for an array without elements.
template <typename T>
T* EmptyArray() {
  static T element{};
  return &element;
}

// The address passed for the elements of `elements`: EmptyArray() if there are none.
template <typename T>
T* DataOrEmpty(std::vector<T>& elements) {
  return elements.empty() ? EmptyArray<T>() : elements.data();
}

} // namespace detail

// The objects the command takes.

template <typename T>
void UpdateHandle(HandleArgument<T>& arg) {
  arg.Value = HandleMapService::Get().GetHandle<T>(arg.Key);
}

template <typename T>
void UpdateHandle(HandleArrayArgument<T>& arg) {
  for (size_t i = 0; i < arg.Key.size(); ++i) {
    arg.Value[i] = HandleMapService::Get().GetHandle<T>(arg.Key[i]);
  }
}

// The properties of a context the player passes (Replayed): the platform, and the OpenGL context
// and the device context of WGL of the OpenGL replay, in the places of those of the stream.
// Throws for a property that shares an object of an API the stream does not hold.
void UpdateHandle(ContextPropertiesArgument& arg);

// The object of the OpenGL replay in the place of the object of OpenGL of the stream, of the
// kind `kind`. An object of the stream that the OpenGL replay did not create is passed as none,
// with a warning of the OpenGL backend; so is one the recorder found no key for, which a command
// that failed took.
template <typename T>
void UpdateGlObject(GlObjectArgument<T>& arg, GlObject kind) {
  const uint64_t replayed = arg.Key != 0 ? ReplayedGlObject(kind, arg.Key) : 0;
  if constexpr (std::is_pointer_v<T>) {
    arg.Value = reinterpret_cast<T>(static_cast<uintptr_t>(replayed));
  } else {
    arg.Value = static_cast<T>(replayed);
  }
}

// The Windows handle that the command `exportKey` of another API exported in the replay, for a
// handle among properties; null for the key 0, which stands for a null handle. Throws if that
// command exported no handle.
void* ReplayedExport(GITSKey exportKey);

// The devices and the Windows handles among the properties of an object.
template <typename Kind>
void UpdateHandle(PropertiesArgument<Kind>& arg) {
  using Type = typename Kind::Type;
  const std::vector<size_t> devices = arg.DevicePlaces();
  for (size_t i = 0; i < devices.size() && i < arg.DeviceKeys.size(); ++i) {
    arg.Value[devices[i]] =
        reinterpret_cast<Type>(HandleMapService::Get().GetHandle<cl_device_id>(arg.DeviceKeys[i]));
  }
  const std::vector<size_t> handles = arg.HandlePlaces();
  for (size_t i = 0; i < handles.size() && i < arg.ExportKeys.size(); ++i) {
    arg.Value[handles[i]] = reinterpret_cast<Type>(ReplayedExport(arg.ExportKeys[i]));
  }
}

// The buffer or image an image is made of.
void UpdateHandle(ImageDescArgument& arg);

// The memory object or sampler passed as the value of a kernel argument. The addresses in
// another value are translated as TranslateKernelArgAddresses says, and logged as
// TranslateAddresses logs them.
void UpdateHandle(KernelArgValueArgument& arg);

// A kernel follows an address in a value passed to it, such as a struct that holds a pointer,
// as it follows one stored in memory. So the words of a value at least as wide as an address
// that is not a memory object or a sampler are translated as SvmService::TranslateValueAddresses
// says. Returns how many words changed and adds those that may be either of two addresses to
// `ambiguous`. OpenCL.Player.TranslateStoredSvmAddresses is not checked here.
inline size_t TranslateKernelArgAddresses(KernelArgValueArgument& arg, size_t* ambiguous) {
  if (!arg.HasValue || arg.ContentType != KernelArgValueArgument::Content::Data ||
      arg.Data.size() < sizeof(uint64_t)) {
    return 0;
  }
  return SvmService::Get().TranslateValueAddresses(arg.Data.data(), arg.Data.size(), ambiguous);
}

// The binaries that came from a program of the stream: each is replaced with the binary the
// replay built for that program, which a query of it kept (KeepProgramBinaries). A binary of
// no program is passed as recorded.
void UpdateHandle(ProgramBinariesArgument& arg);

// What the command reads.

template <typename T>
T* InputPointer(ArrayArgument<T>& arg) {
  if (!arg.HasValue) {
    return nullptr;
  }
  return detail::DataOrEmpty(arg.Data);
}

template <typename T>
T* InputPointer(HandleArrayArgument<T>& arg) {
  if (!arg.HasValue) {
    return nullptr;
  }
  return detail::DataOrEmpty(arg.Value);
}

// The strings an array of arrays holds, each with the terminator it was captured with.
inline const char** InputPointer(ArrayOfArrays<char>& arg) {
  if (!arg.HasValue) {
    return nullptr;
  }
  arg.Pointers.clear();
  for (ArrayArgument<char>& string : arg.Value) {
    arg.Pointers.push_back(InputPointer(string));
  }
  return detail::DataOrEmpty(arg.Pointers);
}

// The properties with the objects of the replay (see UpdateHandle).
inline const cl_context_properties* InputPointer(const ContextPropertiesArgument& arg) {
  if (!arg.HasValue) {
    return nullptr;
  }
  return arg.Replayed.empty() ? arg.Value.data() : arg.Replayed.data();
}

template <typename Kind>
const typename Kind::Type* InputPointer(const PropertiesArgument<Kind>& arg) {
  return arg.HasValue ? arg.Value.data() : nullptr;
}

template <typename Kind>
const typename Kind::Type* InputPointer(const PartitionPropertiesArgument<Kind>& arg) {
  return arg.HasValue ? arg.Value.data() : nullptr;
}

// Memory of the player of the size the application passed, to which the command writes the
// handle it exports.
inline void* InputPointer(ExportedHandleArgument& arg) {
  if (!arg.HasValue) {
    return nullptr;
  }
  arg.Replayed.assign(arg.Size, uint8_t{0});
  arg.Value = detail::DataOrEmpty(arg.Replayed);
  return arg.Value;
}

inline const cl_image_format* InputPointer(const ImageFormatArgument& arg) {
  return arg.HasValue ? &arg.Value : nullptr;
}

inline const cl_image_desc* InputPointer(const ImageDescArgument& arg) {
  return arg.HasValue ? &arg.Value : nullptr;
}

inline const cl_buffer_region* InputPointer(const BufferRegionArgument& arg) {
  return arg.HasValue ? &arg.Value : nullptr;
}

inline const void* InputPointer(KernelArgValueArgument& arg) {
  if (!arg.HasValue) {
    return nullptr;
  }
  return detail::DataOrEmpty(arg.Data);
}

// The address in an allocation of the replay at the offset of the recorded one in the allocation
// of the stream, shared virtual memory or unified shared memory (see svmService.h). An address
// in no such allocation of the stream is passed as recorded, with a warning: the driver refuses
// it as it did when it was recorded, unless the address is in memory that GITS does not record.
void* SvmAddress(uint64_t recorded);

// Translates the addresses in the `size` bytes at `data`, which `command` writes to `destination`
// (see SvmService::TranslateAddresses), and logs how many words changed: a word is taken for an
// address by its value alone. A warning, once, tells of words that may be either the start of
// one allocation or the end of another. OpenCL.Player.TranslateStoredSvmAddresses turns it off.
void TranslateAddresses(const char* command, uint8_t* data, size_t size, const void* destination);

inline void TranslateAddresses(const char* command,
                               std::vector<uint8_t>& data,
                               const void* destination) {
  TranslateAddresses(command, data.data(), data.size(), destination);
}

// The same for `data`, which `command` writes to the start of a memory object, which is no
// shared virtual memory or unified shared memory and is aligned at least as an address is (see
// SvmService::TranslateValueAddresses).
void TranslateBufferAddresses(const char* command, std::vector<uint8_t>& data);

// The inverse for the `size` bytes at `data`, read from `source`, which a plugin compares with
// what the recorder read (see SvmService::RecordedAddresses); nothing changes when
// OpenCL.Player.TranslateStoredSvmAddresses is off. Returns how many words changed and adds the
// words that may be either of two addresses of the stream to `ambiguous`.
size_t StreamAddresses(uint8_t* data, size_t size, const void* source, size_t* ambiguous);

inline void* InputPointer(SvmPointerArgument& arg) {
  arg.Replayed = SvmAddress(arg.Value);
  return arg.Replayed;
}

// Each address as SvmAddress gives it.
const void** InputPointer(SvmPointerArrayArgument& arg);

// The address at the same offset in the allocation of the replay, without a warning for an
// address in no allocation of the stream: that is in no allocation of the replay either, and
// the command gets memory of the player, which is in none, rather than the recorded address,
// which may be in one.
void* InputPointer(AddressArgument& arg);

// An address in an allocation as SvmAddress gives it. One in the memory of the host is
// the bytes the stream holds of it, as memory of the player.
inline void* InputPointer(SvmOrHostPointerArgument& arg) {
  if (!arg.InHostMemory) {
    return SvmAddress(arg.Value);
  }
  return detail::DataOrEmpty(arg.Data);
}

// The addresses as SvmAddress gives them, or the bytes.
inline const void* InputPointer(KernelExecInfoArgument& arg) {
  if (!arg.HasValue) {
    return nullptr;
  }
  if (arg.Pointers.HasValue) {
    return InputPointer(arg.Pointers);
  }
  return detail::DataOrEmpty(arg.Data);
}

// The options, with each directory they name with -I whose files the stream holds replaced by
// a directory of the player to which it writes those files. The player removes its
// directories when it exits; a build may read them until it completes.
const char* InputPointer(BuildOptionsArgument& arg);

// The arrays of an array of arrays and their lengths. The stream holds each array without
// a terminator, so the command gets the length of each.
template <typename T>
class ArrayPointers {
public:
  explicit ArrayPointers(ArrayOfArrays<T>& arg) : m_HasValue(arg.HasValue) {
    for (ArrayArgument<T>& array : arg.Value) {
      m_Pointers.push_back(InputPointer(array));
      m_Lengths.push_back(array.Data.size());
    }
  }

  const T** Pointers() {
    if (!m_HasValue) {
      return nullptr;
    }
    return detail::DataOrEmpty(m_Pointers);
  }

  const size_t* Lengths() {
    if (!m_HasValue) {
      return nullptr;
    }
    return detail::DataOrEmpty(m_Lengths);
  }

private:
  std::vector<const T*> m_Pointers;
  std::vector<size_t> m_Lengths;
  bool m_HasValue;
};

// A callback of the application, which the player does not have. A command given one gets
// a function that does nothing instead; one given none gets none.
class ReplayCallback {
public:
  explicit ReplayCallback(const PointerArgument& arg) : m_HasValue(arg.Value != 0) {}

  template <typename... Args>
  using Function = void(CL_CALLBACK*)(Args...);

  template <typename... Args>
  operator Function<Args...>() const {
    return m_HasValue ? &Ignore<Args...> : nullptr;
  }

private:
  template <typename... Args>
  static void CL_CALLBACK Ignore(Args...) {}

  bool m_HasValue;
};

// The pointer a command passes back to a callback. The callbacks of the player do not read
// it, but a command refuses one without a callback: where the application passed a pointer,
// the command gets one to memory of the player, so that it fails or succeeds as it did.
inline void* ReplayUserData(const PointerArgument& arg) {
  static uint8_t userData{};
  return arg.Value != 0 ? &userData : nullptr;
}

// The same for a command the player gives no callback (COMMANDS_WITHOUT_CALLBACK in
// codegen/generator_player.py) in place of `callback`: only a pointer the application passed
// without a callback is passed, so that the command fails as it did.
inline void* ReplayUserDataWithoutCallback(const PointerArgument& arg,
                                           const PointerArgument& callback) {
  return callback.Value == 0 ? ReplayUserData(arg) : nullptr;
}

// What the command writes, into the argument that holds it in the stream: room for
// `capacity` elements.

template <typename T>
T* OutputPointer(ArrayArgument<T>& arg, size_t capacity) {
  if (!arg.HasValue) {
    return nullptr;
  }
  arg.Data.assign(capacity, T{});
  return detail::DataOrEmpty(arg.Data);
}

inline void* OutputPointer(InfoQueryArgument& arg, size_t capacity) {
  if (!arg.HasValue) {
    return nullptr;
  }
  if (arg.ContentType == InfoQueryArgument::Content::ContextProperties) {
    arg.Recorded = arg.Data;
  }
  arg.Data.assign(capacity, uint8_t{0});
  return detail::DataOrEmpty(arg.Data);
}

// The count of the elements of an array the command writes, as OutputPointer gives it.
// Where the application passed no pointer for the count but one for the array,
// `arrayRequested`, the driver writes the count to `written`.
template <typename T>
T* OutputCount(ArrayArgument<T>& arg, T& written, bool arrayRequested) {
  if (arg.HasValue) {
    return OutputPointer(arg, 1);
  }
  return arrayRequested ? &written : nullptr;
}

// The elements of an array the command wrote, after it succeeded: as many as `written` says
// if it is not null, and at most `capacity`.
template <typename T, typename Count>
void TrimOutput(ArrayArgument<T>& arg, size_t capacity, const Count* written) {
  const size_t count = written ? std::min(capacity, static_cast<size_t>(*written)) : capacity;
  if (arg.HasValue && count < arg.Data.size()) {
    arg.Data.resize(count);
  }
}

// The objects the command writes: room for `capacity` handles, and at least for as many
// as the stream has keys.
template <typename T>
T* OutputHandles(HandleArrayArgument<T>& arg, size_t capacity) {
  if (!arg.HasValue) {
    return nullptr;
  }
  arg.Value.assign(std::max(capacity, arg.Key.size()), nullptr);
  return detail::DataOrEmpty(arg.Value);
}

// What a command that failed wrote through a pointer it writes through only on success.
// The stream holds whether the application passed the pointer and nothing it points to.
template <typename T>
void DiscardOutput(ArrayArgument<T>& arg) {
  arg.Data.clear();
}

template <typename T>
void DiscardOutput(HandleArrayArgument<T>& arg) {
  arg.Value.clear();
}

inline void DiscardOutput(InfoQueryArgument& arg) {
  arg.Data.clear();
}

// The object the command returned.
template <typename T>
void UpdateOutputHandle(HandleArgument<T>& arg) {
  if (arg.Key != 0 && arg.Value != nullptr) {
    HandleMapService::Get().SetHandle(arg.Key, arg.Value);
  }
}

// The object the command created, to which the application holds one reference.
template <typename T>
void UpdateCreatedHandle(HandleArgument<T>& arg) {
  if (arg.Key != 0 && arg.Value != nullptr) {
    HandleMapService::Get().SetHandle(arg.Key, arg.Value);
    ReferenceCountService::Get().Create(arg.Key);
  }
}

// The object of a clRetain* command that succeeded.
template <typename T>
void RetainHandle(const HandleArgument<T>& arg) {
  ReferenceCountService::Get().Retain(arg.Key);
}

// The application released its last reference to the object `key`.
void ObjectReleased(GITSKey key);

// After clGetSemaphoreHandleForTypeKHR, the command `commandKey`, exported a handle of the type
// `type` of `semaphore` into `handle`: another API imports it by the key of the command. The
// handle can be imported until the application released the semaphore.
void KeepExportedHandle(const HandleArgument<cl_semaphore_khr>& semaphore,
                        cl_external_semaphore_handle_type_khr type,
                        const ExportedHandleArgument& handle,
                        uint64_t commandKey);

// The object `arg` the command created holds a reference to the object `parent` (see
// referenceCountService.h).
template <typename T, typename ParentT>
void HoldParent(const HandleArgument<T>& arg, const HandleArgument<ParentT>& parent) {
  if (arg.Key != 0 && arg.Value != nullptr) {
    ReferenceCountService::Get().HoldParent(arg.Key, parent.Key);
  }
}

// An image made of a buffer or of another image holds a reference to it, as a sub-buffer does.
inline void HoldParent(const HandleArgument<cl_mem>& image, const ImageDescArgument& desc) {
  if (image.Key != 0 && image.Value != nullptr && desc.MemObjectKey != 0) {
    ReferenceCountService::Get().HoldParent(image.Key, desc.MemObjectKey);
  }
}

// The object of a clRelease* command that succeeded, and the parents it may have held the
// last reference to, each to the next, as an image of a sub-buffer holds the sub-buffer.
template <typename T>
void ReleaseHandle(const HandleArgument<T>& arg) {
  auto& counts = ReferenceCountService::Get();
  if (!counts.Release(arg.Key)) {
    return;
  }
  ObjectReleased(arg.Key);
  HandleMapService::Get().RemoveKey<T>(arg.Key);
  for (GITSKey parent = counts.ReleaseParent(arg.Key); parent != 0;
       parent = counts.ReleaseParent(parent)) {
    ObjectReleased(parent);
    HandleMapService::Get().RemoveKey<T>(parent);
  }
}

// Warns that the command `command` returned no object in the place of the object `key` of
// the stream.
void WarnNoObjectReturned(const char* command, GITSKey key);

// The objects the command wrote, after it succeeded. `command` names it.
template <typename T>
void UpdateOutputHandles(const char* command, HandleArrayArgument<T>& arg) {
  for (size_t i = 0; i < arg.Key.size(); ++i) {
    if (arg.Key[i] == 0) {
      continue;
    }
    if (arg.Value[i] != nullptr) {
      HandleMapService::Get().SetHandle(arg.Key[i], arg.Value[i]);
    } else {
      WarnNoObjectReturned(command, arg.Key[i]);
    }
  }
}

// The objects the command found, which existed before it returned them, after it succeeded.
template <typename T>
void UpdateFoundHandles(const char* command, HandleArrayArgument<T>& arg) {
  UpdateOutputHandles(command, arg);
}

// The platforms or devices the command found. Each platform of the stream is the platform
// the rule of platformChoice.h or OpenCL.Player.PlatformOverride selects, and with
// OpenCL.Player.DeviceOverride enabled, each device the one it selects (see
// platformSelection.h).
void UpdateFoundHandles(const char* command, HandleArrayArgument<cl_platform_id>& arg);
void UpdateFoundHandles(const char* command, HandleArrayArgument<cl_device_id>& arg);

// The objects the command created, after it succeeded.
template <typename T>
void UpdateCreatedHandles(const char* command, HandleArrayArgument<T>& arg) {
  UpdateOutputHandles(command, arg);
  for (size_t i = 0; i < arg.Key.size(); ++i) {
    if (arg.Key[i] != 0 && arg.Value[i] != nullptr) {
      ReferenceCountService::Get().Create(arg.Key[i]);
    }
  }
}

// The value of an information query, after the command succeeded: what the driver wrote of
// the `capacity` bytes it had, as many as `written` says if it is not null. The objects
// among the value are those the stream has keys for.
void UpdateInfoQueryOutput(InfoQueryArgument& arg, size_t capacity, const uint64_t* written);

// How long the player waits for an event to reach the status the application found.
inline constexpr std::chrono::seconds EVENT_STATUS_TIMEOUT{60};

// Before a query of CL_EVENT_COMMAND_EXECUTION_STATUS of `event` that succeeded when it was
// recorded (`recordedResult`), waits until the event of the replay has the status the query
// found then (`recordedValue`), or a later one: the application relied on it. A recorded error
// waits for the event to end. An event that ended otherwise than the recorded status says, and
// one that did not reach it within EVENT_STATUS_TIMEOUT, are reported as errors; the query
// then returns the status of the replay. An event found complete is a point at which the
// application waited (see hostMemoryService.h).
void WaitForEventStatus(const HandleArgument<cl_event>& event,
                        cl_event_info name,
                        const InfoQueryArgument& recordedValue,
                        cl_int recordedResult);

// Before a query of CL_PROFILING_COMMAND_END or CL_PROFILING_COMMAND_COMPLETE of `event` that
// succeeded when it was recorded (`recordedResult`), waits until the event of the replay is
// complete, as WaitForEventStatus does for CL_COMPLETE: the driver tells the end of a command
// once the command completed, and the application relied on that. The query is a point at
// which the application waited.
void WaitForEventEnd(const HandleArgument<cl_event>& event,
                     cl_profiling_info name,
                     cl_int recordedResult);

// Reports a build, compilation or link of `program` that returned `replayed` where the
// recording has `recorded`, with the build log the driver has for each device of the program
// in the replay and the directories `options` name with -I whose files the stream does not
// hold. A link has no such options: `options` is null.
void ReportBuildResult(const char* command,
                       cl_program program,
                       cl_int recorded,
                       cl_int replayed,
                       const BuildOptionsArgument* options);

// After a query of `program` for `name` into `value` that returned `result`: keeps the binaries
// of the program in the replay, for CL_PROGRAM_BINARIES, unless the query asked only for the
// size of the value, as the recorder does (see ProgramBinaryService). A binary that came from
// the program is replaced with them, also after the program was released.
void KeepProgramBinaries(const HandleArgument<cl_program>& program,
                         cl_program_info name,
                         const InfoQueryArgument& value,
                         cl_int result);

// Stops the replay where a creation of a program from `binaries` returned no program
// (`replayed`) and created the program `recorded` when the stream was recorded. A binary is
// specific to the device and the driver that built it; `status` and `errorCode` hold what the
// command wrote in the replay.
void ReportProgramBinaryResult(GITSKey recorded,
                               cl_program replayed,
                               const ProgramBinariesArgument& binaries,
                               const ArrayArgument<cl_int>& status,
                               const ArrayArgument<cl_int>& errorCode);

// The commands of a stream use the sub-devices clCreateSubDevices created by their keys, in the
// order in which the driver returned them, so the replay has to partition its device in the
// same way. Says why it did not, given the result of the command and the number of sub-devices
// it created or counted when it was recorded and in the replay; a count the application did not
// ask for is not compared. Empty if it did, or if the command failed when it was recorded.
inline std::string SubDevicesMismatch(cl_int recordedResult,
                                      std::optional<uint64_t> recordedCount,
                                      cl_int replayedResult,
                                      std::optional<uint64_t> replayedCount) {
  if (recordedResult != CL_SUCCESS) {
    return {};
  }
  if (replayedResult != CL_SUCCESS) {
    return "the device of the replay cannot be partitioned as the device of the stream: the "
           "command returned " +
           std::to_string(replayedResult) + " in the replay and succeeded when it was recorded.";
  }
  if (recordedCount && replayedCount && *recordedCount != *replayedCount) {
    return "the device of the replay is partitioned into " + std::to_string(*replayedCount) +
           " sub-devices, the device of the stream into " + std::to_string(*recordedCount) + ".";
  }
  return {};
}

// The error code a command wrote to `arg`; CL_SUCCESS where the application passed no pointer
// for it, as the stream then holds no result of the command to compare with.
inline cl_int WrittenErrorCode(const ArrayArgument<cl_int>& arg) {
  return arg.HasValue && !arg.Data.empty() ? arg.Data[0] : CL_SUCCESS;
}

} // namespace gits::opencl

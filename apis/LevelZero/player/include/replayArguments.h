// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "argumentResolver.h"
#include "customArguments.h"
#include "imageService.h"
#include "replayStructuresAuto.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <type_traits>

// Turns the arguments of a command, as a stream holds them, back into what the driver
// takes. The generated ResolveStructure of each structure (replayStructuresAuto.cpp) fills
// each of its members with ResolveMember, chosen by the type of the member and the class of
// its argument. Pointers in structures point to copies in the memory of the resolver, which
// the driver may write through, so what a command object holds is left as it was.
//
// The runners (commandRunnersAuto.cpp) pass the parameters of a call with Resolve, and the
// pointers a command writes through with ResolveOutput.

namespace gits::levelzero {

// The number of elements decoded from the stream, independent of the count the driver takes.
template <typename T>
size_t InputCount(const ArrayArgument<T>& arg) {
  return arg.Data.size();
}

template <typename T>
size_t InputCount(const HandleArrayArgument<T>& arg) {
  return arg.Key.size();
}

template <typename T>
size_t InputCount(const T& arg) {
  return arg.Value.size();
}

// A null pointer has no elements to check, even when another array shares its count.
template <typename T>
void CheckInputRange(const char* name, const T& arg, size_t count) {
  if (arg.HasValue && InputCount(arg) != count) {
    throw std::runtime_error(std::string("Level Zero stream: ") + name + " has " +
                             std::to_string(InputCount(arg)) + " elements, expected " +
                             std::to_string(count) + ".");
  }
}

inline void CheckInputRange(const char* name, const KernelArgumentValue& arg, size_t argSize) {
  // A null value can request local memory. Images and samplers always pass one handle.
  if (arg.Object != KernelArgumentObject::None &&
      (!arg.Bytes.HasValue || argSize != sizeof(void*))) {
    throw std::runtime_error(std::string("Level Zero stream: ") + name +
                             " must contain one image or sampler handle.");
  }
  CheckInputRange(name, arg.Bytes, argSize);
}

inline void CheckInputString(const char* name, const ArrayArgument<char>& arg) {
  if (arg.HasValue && (arg.Data.empty() || arg.Data.back() != '\0')) {
    throw std::runtime_error(std::string("Level Zero stream: ") + name +
                             " is not a null-terminated string.");
  }
}

inline void CheckInputString(const char* name, const StringArrayArgument& arg) {
  if (arg.HasValue) {
    for (const auto& text : arg.Value) {
      CheckInputString(name, text);
    }
  }
}

// The driver reads as many bytes of each specialization constant as its type in the SPIR-V
// module takes, which the stream does not state, so each value must have them.
template <typename FormatT, typename SizeT>
void CheckInputConstants(const char* name,
                         const ModuleConstantsArgument& arg,
                         const FormatT& format,
                         const SizeT& inputSize,
                         const ArrayArgument<uint8_t>& module) {
  if (!arg.HasValue) {
    return;
  }
  const std::string prefix = std::string("Level Zero stream: ") + name;
  if (arg.Ids.size() != arg.Values.size()) {
    throw std::runtime_error(prefix + " has " + std::to_string(arg.Ids.size()) +
                             " constant identifiers and " + std::to_string(arg.Values.size()) +
                             " values.");
  }
  if (arg.Ids.empty()) {
    return;
  }
  if (static_cast<ze_module_format_t>(format.Value) != ZE_MODULE_FORMAT_IL_SPIRV ||
      !module.HasValue || module.Data.size() != static_cast<size_t>(inputSize.Value)) {
    throw std::runtime_error(prefix + " has specialization constants without the SPIR-V "
                                      "module they belong to.");
  }
  const auto sizes = SpecializationConstantSizes(module.Data.data(), module.Data.size());
  for (size_t i = 0; i < arg.Ids.size(); ++i) {
    const auto size = sizes.find(arg.Ids[i]);
    if (size == sizes.end()) {
      throw std::runtime_error(prefix + " has the constant " + std::to_string(arg.Ids[i]) +
                               ", which its module does not have.");
    }
    if (!arg.Values[i].HasValue || arg.Values[i].Data.size() != size->second) {
      throw std::runtime_error(prefix + " has a value of the constant " +
                               std::to_string(arg.Ids[i]) + " that is not " +
                               std::to_string(size->second) + " bytes.");
    }
  }
}

// One module per count, each of the size of its entry in `inputSizes`.
template <typename CountT, typename SizeT>
void CheckInputModules(const char* name,
                       const ModuleInputsArgument& arg,
                       const CountT& count,
                       const ArrayArgument<SizeT>& inputSizes) {
  if (!arg.HasValue) {
    return;
  }
  const size_t modules = static_cast<size_t>(count.Value);
  if (arg.Modules.size() != modules || (modules != 0 && inputSizes.Data.size() != modules)) {
    throw std::runtime_error(std::string("Level Zero stream: ") + name + " has " +
                             std::to_string(arg.Modules.size()) + " modules, expected " +
                             std::to_string(modules) + ".");
  }
  for (size_t i = 0; i < modules; ++i) {
    if (arg.Modules[i].HasValue && arg.Modules[i].Data.size() != inputSizes.Data[i]) {
      throw std::runtime_error(std::string("Level Zero stream: ") + name + " has a module " +
                               std::to_string(i) + " of " +
                               std::to_string(arg.Modules[i].Data.size()) + " bytes, expected " +
                               std::to_string(inputSizes.Data[i]) + ".");
    }
  }
}

// The specialization constants of each module of a program, which is SPIR-V.
template <typename CountT, typename SizeT>
void CheckInputProgramConstants(const char* name,
                                const ModuleProgramConstantsArgument& arg,
                                const CountT& count,
                                const ArrayArgument<SizeT>& inputSizes,
                                const ModuleInputsArgument& modules) {
  if (!arg.HasValue) {
    return;
  }
  const size_t entries = static_cast<size_t>(count.Value);
  if (arg.Modules.size() != entries) {
    throw std::runtime_error(std::string("Level Zero stream: ") + name + " has " +
                             std::to_string(arg.Modules.size()) + " entries, expected " +
                             std::to_string(entries) + ".");
  }
  const ArrayArgument<uint8_t> noModule;
  for (size_t i = 0; i < entries; ++i) {
    const bool hasModule =
        modules.HasValue && i < modules.Modules.size() && i < inputSizes.Data.size();
    CheckInputConstants(
        name, arg.Modules[i], Argument<ze_module_format_t>(ZE_MODULE_FORMAT_IL_SPIRV),
        Argument<uint64_t>(hasModule ? static_cast<uint64_t>(inputSizes.Data[i]) : uint64_t{0}),
        hasModule ? modules.Modules[i] : noModule);
  }
}

template <typename T>
void ResolveHandle(ArgumentResolver& resolver, HandleArgument<T>& arg) {
  arg.Value = static_cast<T>(resolver.ResolveHandle(typeid(T), arg.Key));
}

template <typename T>
void ResolveHandle(ArgumentResolver& resolver, HandleArrayArgument<T>& arg) {
  arg.Value.resize(arg.Key.size());
  for (size_t i = 0; i < arg.Key.size(); ++i) {
    arg.Value[i] = static_cast<T>(resolver.ResolveHandle(typeid(T), arg.Key[i]));
  }
}

// The handles ResolveHandle gave `arg`, or null.
template <typename T>
T* Resolve(ArgumentResolver& /*resolver*/, HandleArrayArgument<T>& arg) {
  return arg.HasValue ? arg.Value.data() : nullptr;
}

// Numbers, bytes or text, or null.
template <typename T>
const T* Resolve(ArgumentResolver& /*resolver*/, const ArrayArgument<T>& arg) {
  return arg.HasValue ? arg.Data.data() : nullptr;
}

// A structure passed by value.
template <typename T>
T Resolve(ArgumentResolver& resolver, const Structure<T>& arg) {
  T structure{};
  ResolveStructure(resolver, arg, structure);
  return structure;
}

// The value of a kernel argument, of which an image or a sampler is its handle in the replay,
// and an 8-byte value is translated as an address.
inline const void* Resolve(ArgumentResolver& resolver, const KernelArgumentValue& arg) {
  if (arg.Object == KernelArgumentObject::None) {
    if (!arg.Bytes.HasValue) {
      return nullptr;
    }
    if (arg.Bytes.Data.size() != sizeof(uint64_t)) {
      return arg.Bytes.Data.data();
    }
    uint64_t value = 0;
    std::memcpy(&value, arg.Bytes.Data.data(), sizeof(value));
    const uint64_t translated = resolver.TranslateStoredAddress(value);
    if (translated == value) {
      return arg.Bytes.Data.data();
    }
    auto* replay = resolver.Allocate<uint64_t>(1);
    *replay = translated;
    return replay;
  }
  const std::type_index type = arg.Object == KernelArgumentObject::Image
                                   ? std::type_index(typeid(ze_image_handle_t))
                                   : std::type_index(typeid(ze_sampler_handle_t));
  auto* handle = resolver.Allocate<void*>(1);
  *handle = resolver.ResolveHandle(type, arg.Key);
  return handle;
}

// The identifier in the replay of a mutable command.
inline uint64_t ResolveCommandId(ArgumentResolver& resolver, const Argument<uint64_t>& arg) {
  return resolver.ResolveCommandId(arg.Value);
}

inline void ResolveCommandId(ArgumentResolver& resolver,
                             uint64_t& member,
                             const Argument<uint64_t>& arg) {
  member = resolver.ResolveCommandId(arg.Value);
}

inline uint64_t* ResolveCommandIds(ArgumentResolver& resolver, const ArrayArgument<uint64_t>& arg) {
  if (!arg.HasValue) {
    return nullptr;
  }
  auto* ids = resolver.Allocate<uint64_t>(arg.Data.size());
  for (size_t i = 0; i < arg.Data.size(); ++i) {
    ids[i] = resolver.ResolveCommandId(arg.Data[i]);
  }
  return ids;
}

// Memory of which the command uses `size` bytes, or UNKNOWN_BYTES.
inline void* Resolve(ArgumentResolver& resolver,
                     const MemoryArgument& arg,
                     size_t size = UNKNOWN_BYTES) {
  return resolver.ResolveAddress(arg.Value, size);
}

// The pattern a fill repeats, with addresses translated in words aligned at its recorded
// destination. A pattern large enough to hold an address repeats at a multiple of 8 bytes.
const void* ResolveFillPattern(ArgumentResolver& resolver,
                               const MemoryArgument& destination,
                               const ArrayArgument<uint8_t>& pattern);

// Memory of which a copy uses the bytes of `region`, in rows of `pitch` bytes and slices of
// `slicePitch` bytes, which the recorder knows by these bytes (UsmRegionRange).
inline void* ResolveRegion(ArgumentResolver& resolver,
                           const MemoryArgument& arg,
                           const ze_copy_region_t* region,
                           uint32_t pitch,
                           uint32_t slicePitch) {
  if (arg.Value == 0 || region == nullptr) {
    return resolver.ResolveAddress(arg.Value, UNKNOWN_BYTES);
  }
  const auto [offset, size] = CopyRegionHostBytes(*region, pitch, slicePitch);
  auto* first =
      static_cast<uint8_t*>(resolver.ResolveAddress(arg.Value + offset, static_cast<size_t>(size)));
  return first - offset;
}

// Memory of which a copy between it and `region` of `image` uses the bytes ImageHostBytes tells,
// with rows `rowPitch` bytes apart and slices `slicePitch` bytes apart, which the recorder knows
// by these bytes (UsmImageRange).
inline void* ResolveImageCopy(ArgumentResolver& resolver,
                              const MemoryArgument& arg,
                              ze_image_handle_t image,
                              const ze_image_region_t* region,
                              uint32_t rowPitch,
                              uint32_t slicePitch) {
  const size_t size = ImageService::Get().HostBytes(image, region, rowPitch, slicePitch);
  return resolver.ResolveAddress(arg.Value, size == UNKNOWN_IMAGE_BYTES ? UNKNOWN_BYTES : size);
}

inline const void** Resolve(ArgumentResolver& resolver, const MemoryArrayArgument& arg) {
  if (!arg.HasValue) {
    return nullptr;
  }
  auto* addresses = resolver.Allocate<const void*>(arg.Value.size());
  for (size_t i = 0; i < arg.Value.size(); ++i) {
    addresses[i] = resolver.ResolveAddress(arg.Value[i], UNKNOWN_BYTES);
  }
  return addresses;
}

// The count behind a pointer the command reads and writes, as the stream holds it: the count
// the driver wrote, which is the capacity the replay offers.
template <typename T>
size_t Count(const ArrayArgument<T>& arg) {
  return arg.HasValue && !arg.Data.empty() ? static_cast<size_t>(arg.Data[0]) : 0;
}

inline void** ResolveOutput(ArgumentResolver& resolver, const OutputPointerArgument& arg) {
  return arg.HasValue ? resolver.Allocate<void*>(1) : nullptr;
}

// Keep the driver's copy alive when the runner replaces `arg` with the replayed output.
// Later outputs may still read it, e.g. the size of a module's native binary.
template <typename T>
T* ResolveOutput(ArgumentResolver& resolver, const ArrayArgument<T>& arg, size_t capacity) {
  if (!arg.HasValue) {
    return nullptr;
  }
  T* elements = resolver.Allocate<T>(std::max(arg.Data.size(), capacity));
  std::copy(arg.Data.begin(), arg.Data.end(), elements);
  return elements;
}

// Room for at least `capacity` elements in a buffer the command writes, which the application
// passes by reference, and the pointer to the buffer the command takes; null where the stream
// holds no buffer.
template <typename T>
T** ResolveIndirectOutput(ArgumentResolver& resolver,
                          const ArrayArgument<T>& arg,
                          size_t capacity) {
  if (!arg.HasValue) {
    return nullptr;
  }
  T** buffer = resolver.Allocate<T*>(1);
  *buffer = ResolveOutput(resolver, arg, capacity);
  return buffer;
}

// Room for the handles the command writes, which RegisterHandles maps to the keys of `arg`.
template <typename T>
T* ResolveOutput(ArgumentResolver& resolver, HandleArrayArgument<T>& arg, size_t capacity) {
  if (!arg.HasValue) {
    return nullptr;
  }
  arg.Value.assign(std::max(arg.Key.size(), capacity), T{});
  return arg.Value.empty() ? resolver.Allocate<T>(0) : arg.Value.data();
}

inline const char** ResolveOutput(ArgumentResolver& resolver,
                                  const StringArrayArgument& arg,
                                  size_t capacity) {
  if (!arg.HasValue) {
    return nullptr;
  }
  return resolver.Allocate<const char*>(std::max(arg.Value.size(), capacity));
}

// The texts the command reads, each with its terminator.
inline const char** Resolve(ArgumentResolver& resolver, const StringArrayArgument& arg) {
  if (!arg.HasValue) {
    return nullptr;
  }
  auto* texts = resolver.Allocate<const char*>(arg.Value.size());
  for (size_t i = 0; i < arg.Value.size(); ++i) {
    texts[i] = arg.Value[i].HasValue ? arg.Value[i].Data.data() : nullptr;
  }
  return texts;
}

// `pointer` as the type P of the parameter it is passed for. A stream may hold the elements
// in another type of the same size, as uint64_t for size_t.
template <typename P, typename T>
P AsParameter(T* pointer) {
  using Element = std::remove_pointer_t<P>;
  if constexpr (!std::is_void_v<T> && !std::is_void_v<Element>) {
    static_assert(sizeof(T) == sizeof(Element));
  }
  return static_cast<P>(const_cast<void*>(static_cast<const void*>(pointer)));
}

// Room for at least `capacity` structures the command writes, of which those the stream holds
// keep what the command reads, or null.
template <typename T>
T* ResolveOutput(ArgumentResolver& resolver, const StructArrayArgument<T>& arg, size_t capacity) {
  if (!arg.HasValue) {
    return nullptr;
  }
  T* structures = resolver.Allocate<T>(std::max(arg.Value.size(), capacity));
  for (size_t i = 0; i < arg.Value.size(); ++i) {
    ResolveStructure(resolver, arg.Value[i], structures[i]);
  }
  return structures;
}

// The structures `arg` holds, or null.
template <typename T>
T* Resolve(ArgumentResolver& resolver, const StructArrayArgument<T>& arg) {
  return ResolveOutput(resolver, arg, 0);
}

// ResolveOutput, where the structures the stream does not hold are of the type `type`.
template <typename T, typename StypeT>
T* ResolveOutput(ArgumentResolver& resolver,
                 const StructArrayArgument<T>& arg,
                 size_t capacity,
                 StypeT type) {
  T* structures = ResolveOutput(resolver, arg, capacity);
  for (size_t i = arg.Value.size(); structures != nullptr && i < capacity; ++i) {
    structures[i].stype = type;
  }
  return structures;
}

// The structures chained through a pNext, or null.
template <typename StypeT>
void* Resolve(ArgumentResolver& resolver, const ChainArgument<StypeT>& arg) {
  return arg.Next ? ResolveChain(resolver, *arg.Next) : nullptr;
}

// The structure zeEventQueryKernelTimestampsExt writes its results to, with buffers for at
// least `count` results, the count the replay passes, and as many as the recording got, or
// null.
inline ze_event_query_kernel_timestamps_results_ext_properties_t* Resolve(
    ArgumentResolver& resolver, const KernelTimestampsResultsArgument& arg, size_t count) {
  if (!arg.HasValue) {
    return nullptr;
  }
  auto* results = resolver.Allocate<ze_event_query_kernel_timestamps_results_ext_properties_t>(1);
  results->stype = arg.Type.Value;
  results->pNext = Resolve(resolver, arg.Next);
  if (arg.KernelTimestamps.HasValue) {
    results->pKernelTimestampsBuffer = resolver.Allocate<ze_kernel_timestamp_result_t>(
        std::max(arg.KernelTimestamps.Data.size(), count));
  }
  if (arg.SynchronizedTimestamps.HasValue) {
    results->pSynchronizedTimestampsBuffer =
        resolver.Allocate<ze_synchronized_timestamp_result_ext_t>(
            std::max(arg.SynchronizedTimestamps.Data.size(), count));
  }
  return results;
}

template <typename T, typename U>
void ResolveMember(ArgumentResolver& /*resolver*/, T& member, const Argument<U>& arg) {
  member = static_cast<T>(arg.Value);
}

template <typename T>
void ResolveMember(ArgumentResolver& resolver, T& member, const HandleArgument<T>& arg) {
  member = static_cast<T>(resolver.ResolveHandle(typeid(T), arg.Key));
}

template <typename T>
void ResolveMember(ArgumentResolver& resolver, T& member, const Structure<T>& arg) {
  ResolveStructure(resolver, arg, member);
}

// A member array.
template <typename T, typename U, size_t N>
void ResolveMember(ArgumentResolver& /*resolver*/, T (&member)[N], const ArrayArgument<U>& arg) {
  const size_t count = std::min(N, arg.Data.size());
  for (size_t i = 0; i < count; ++i) {
    member[i] = static_cast<T>(arg.Data[i]);
  }
}

template <typename T, size_t N>
void ResolveMember(ArgumentResolver& resolver, T (&member)[N], const StructArrayArgument<T>& arg) {
  const size_t count = std::min(N, arg.Value.size());
  for (size_t i = 0; i < count; ++i) {
    ResolveStructure(resolver, arg.Value[i], member[i]);
  }
}

// A pointer to numbers or to text.
template <typename T, typename U>
void ResolveMember(ArgumentResolver& resolver, T*& member, const ArrayArgument<U>& arg) {
  if (!arg.HasValue) {
    member = nullptr;
    return;
  }
  using Element = std::remove_const_t<T>;
  Element* elements = resolver.Allocate<Element>(arg.Data.size());
  for (size_t i = 0; i < arg.Data.size(); ++i) {
    elements[i] = static_cast<Element>(arg.Data[i]);
  }
  member = elements;
}

// A pointer to bytes.
inline void ResolveMember(ArgumentResolver& resolver,
                          const void*& member,
                          const ArrayArgument<uint8_t>& arg) {
  const uint8_t* bytes = nullptr;
  ResolveMember(resolver, bytes, arg);
  member = bytes;
}

template <typename T>
void ResolveMember(ArgumentResolver& resolver, T*& member, const StructArrayArgument<T>& arg) {
  member = Resolve(resolver, arg);
}

template <typename T>
void ResolveMember(ArgumentResolver& resolver,
                   const T*& member,
                   const StructArrayArgument<T>& arg) {
  member = Resolve(resolver, arg);
}

inline void ResolveMember(ArgumentResolver& resolver,
                          const char**& member,
                          const StringArrayArgument& arg) {
  member = Resolve(resolver, arg);
}

template <typename T>
void ResolveMember(ArgumentResolver& resolver, T*& member, const MemoryArgument& arg) {
  member = static_cast<T*>(resolver.ResolveAddress(arg.Value, UNKNOWN_BYTES));
}

inline void ResolveMember(ArgumentResolver& resolver,
                          const void*& member,
                          const KernelArgumentValue& arg) {
  member = Resolve(resolver, arg);
}

// The Windows handle the replay of the command with the key `exportKey` exported. Throws if it
// exported none.
void* ReplayedExport(uint64_t exportKey);

// Keeps the Windows handle that the replay of the command with the key `commandKey` exported
// from the memory at `replayed` of `context`, which the stream names by `recorded`, through the
// chain of `properties`, for the players of other APIs until the memory is freed
// (MemoryExportsReleased).
void KeepMemoryExports(const ze_memory_allocation_properties_t* properties,
                       ze_context_handle_t context,
                       const MemoryArgument& recorded,
                       const void* replayed,
                       GITSKey commandKey);
// The same for the image `image`, until it is destroyed (ImageExportsReleased).
void KeepImageExports(const ze_image_allocation_ext_properties_t* properties,
                      GITSKey image,
                      GITSKey commandKey);
// The memory the stream allocated at `recorded` was freed.
void MemoryExportsReleased(const MemoryArgument& recorded);
void ImageExportsReleased(GITSKey image);

inline void ResolveMember(ArgumentResolver& /*resolver*/,
                          void*& member,
                          const ExternalHandleArgument& arg) {
  member = arg.HasValue && arg.ExportKey != ExternalHandleArgument::NO_EXPORT
               ? ReplayedExport(arg.ExportKey)
               : nullptr;
}

inline void ResolveMember(ArgumentResolver& /*resolver*/,
                          const void*& member,
                          const ExternalNameArgument& /*arg*/) {
  member = nullptr;
}

inline void ResolveMember(ArgumentResolver& /*resolver*/,
                          void*& member,
                          const ExportedHandleArgument& /*arg*/) {
  member = nullptr;
}

template <typename T, typename StypeT>
void ResolveMember(ArgumentResolver& resolver, T*& member, const ChainArgument<StypeT>& arg) {
  member = Resolve(resolver, arg);
}

inline void ResolveMember(ArgumentResolver& resolver,
                          const ze_module_constants_t*& member,
                          const ModuleConstantsArgument& arg) {
  if (!arg.HasValue) {
    member = nullptr;
    return;
  }
  const size_t count = arg.Ids.size();
  auto* constants = resolver.Allocate<ze_module_constants_t>(1);
  auto* ids = resolver.Allocate<uint32_t>(count);
  auto* values = resolver.Allocate<const void*>(count);
  for (size_t i = 0; i < count; ++i) {
    ids[i] = arg.Ids[i];
    values[i] = arg.Values[i].Data.data();
  }
  constants->numConstants = static_cast<uint32_t>(count);
  constants->pConstantIds = ids;
  constants->pConstantValues = values;
  member = constants;
}

inline void ResolveMember(ArgumentResolver& resolver,
                          const uint8_t**& member,
                          const ModuleInputsArgument& arg) {
  if (!arg.HasValue) {
    member = nullptr;
    return;
  }
  auto* modules = resolver.Allocate<const uint8_t*>(arg.Modules.size());
  for (size_t i = 0; i < arg.Modules.size(); ++i) {
    modules[i] = arg.Modules[i].HasValue ? arg.Modules[i].Data.data() : nullptr;
  }
  member = modules;
}

inline void ResolveMember(ArgumentResolver& resolver,
                          const ze_module_constants_t**& member,
                          const ModuleProgramConstantsArgument& arg) {
  if (!arg.HasValue) {
    member = nullptr;
    return;
  }
  auto* constants = resolver.Allocate<const ze_module_constants_t*>(arg.Modules.size());
  for (size_t i = 0; i < arg.Modules.size(); ++i) {
    ResolveMember(resolver, constants[i], arg.Modules[i]);
  }
  member = constants;
}

} // namespace gits::levelzero

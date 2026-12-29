// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "spirvModule.h"
#include "zeTypes.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <typeindex>
#include <vector>

// The argument classes: how a command object holds each argument of a call, in the form a
// stream keeps it. codegen/command_support.py says which class each parameter and each
// member of a structure gets.

namespace gits::levelzero {

// Identifies a Level Zero object in a stream. The handle of an object differs from run to
// run, its key does not. Zero is the key of a null handle.
typedef uint64_t GITSKey;

// What of an argument is copied. Before the driver is called, a member or an element that
// the command only writes may hold anything, even a pointer that points nowhere, so only
// what the command reads is copied (Read). After the call, everything is (All).
enum class CaptureScope {
  Read,
  All,
};

// A number: an integer, a floating point value, an enumerant, a set of flags. T is the type
// a stream holds it in, which for a size_t is a type of 64 bits (see argumentCoders.h).
template <typename T>
struct Argument {
  T Value{};
  Argument() {}
  Argument(T v) : Value(v) {}
};

// An object. Value is its handle in this process; the stream holds Key.
template <typename T>
struct HandleArgument {
  T Value{};
  GITSKey Key{};
  HandleArgument() {}
  HandleArgument(T v) : Value(v) {}
};

// Selects the constructor for text that ends with a null character.
struct NullTerminatedTag {};
inline constexpr NullTerminatedTag NullTerminated{};

// Selects the constructor that records only whether a pointer was null, for a pointer the
// command writes through, before the driver is called.
struct PresenceTag {};
inline constexpr PresenceTag Presence{};

// The numbers or bytes a pointer or a member array holds, as a copy. HasValue tells a null
// pointer from a pointer to no elements.
template <typename T>
struct ArrayArgument {
  std::vector<T> Data{};
  bool HasValue{false};

  ArrayArgument() {}

  ArrayArgument(const T* v, size_t count) {
    Capture(v, count);
  }

  // Numbers the stream holds in another type, such as size_t in uint64_t.
  template <typename U, typename = std::enable_if_t<!std::is_same_v<U, T>>>
  ArrayArgument(const U* v, size_t count) {
    Capture(v, count);
  }

  // The terminator is part of the copy.
  ArrayArgument(const T* v, NullTerminatedTag) {
    if (v) {
      const T* end = v;
      while (!(*end == T{})) {
        ++end;
      }
      Capture(v, static_cast<size_t>(end - v) + 1);
    }
  }

  ArrayArgument(PresenceTag, const void* v) : HasValue(v != nullptr) {}

  template <typename U>
  void Capture(const U* v, size_t count) {
    Data.clear();
    HasValue = v != nullptr;
    if (v) {
      Data.assign(v, v + count);
    }
  }
};

// The objects a pointer points to. Value holds their handles in this process; the stream
// holds Key, which has an element for each handle.
template <typename T>
struct HandleArrayArgument {
  std::vector<T> Value{};
  std::vector<GITSKey> Key{};
  bool HasValue{false};

  HandleArrayArgument() {}

  HandleArrayArgument(const T* v, size_t count) {
    if (v) {
      HasValue = true;
      Value.assign(v, v + count);
      Key.assign(count, GITSKey{0});
    }
  }

  HandleArrayArgument(PresenceTag, const void* v) : HasValue(v != nullptr) {}
};

// A structure, member by member. The generator specializes it for every structure it
// captures (structuresAuto.h): a structure of numbers only holds a copy of itself in
// m_Value, any other one an argument object for each member, named after the member.
template <typename T>
struct Structure;

// The structures a pointer or a member array holds.
template <typename T>
struct StructArrayArgument {
  std::vector<Structure<T>> Value{};
  bool HasValue{false};

  StructArrayArgument() {}

  StructArrayArgument(const T* v, size_t count, CaptureScope scope) {
    if (v) {
      HasValue = true;
      Value.reserve(count);
      for (size_t i = 0; i < count; ++i) {
        Value.emplace_back(v[i], scope);
      }
    }
  }

  StructArrayArgument(PresenceTag, const void* v) : HasValue(v != nullptr) {}
};

// Texts the driver owns, which the command returns through an array of pointers. Each one
// is held with its terminator; a null pointer in the array is held as an ArrayArgument
// without a value.
struct StringArrayArgument {
  std::vector<ArrayArgument<char>> Value{};
  bool HasValue{false};

  StringArrayArgument() {}

  StringArrayArgument(const char* const* v, size_t count) {
    if (v) {
      HasValue = true;
      Value.reserve(count);
      for (size_t i = 0; i < count; ++i) {
        Value.emplace_back(v[i], NullTerminated);
      }
    }
  }

  StringArrayArgument(PresenceTag, const void* v) : HasValue(v != nullptr) {}
};

// An address in memory that the application allocated through Level Zero or on the host.
// The stream holds the address; what the memory holds is followed apart from the command.
struct MemoryArgument {
  uint64_t Value{};
  MemoryArgument() {}
  explicit MemoryArgument(const void* v) : Value(reinterpret_cast<uintptr_t>(v)) {}
};

// An address or function returned through a pointer. HasValue describes the output slot,
// even when the call failed or the driver returned a null pointer.
struct OutputPointerArgument : MemoryArgument {
  bool HasValue{};
  OutputPointerArgument() = default;
  OutputPointerArgument(PresenceTag, const void* slot) : HasValue(slot != nullptr) {}
  explicit OutputPointerArgument(const void* const* slot)
      : MemoryArgument(slot ? *slot : nullptr), HasValue(slot != nullptr) {}
};

// The addresses a pointer points to, each as a MemoryArgument holds it.
struct MemoryArrayArgument {
  std::vector<uint64_t> Value{};
  bool HasValue{false};

  MemoryArrayArgument() {}

  MemoryArrayArgument(const void* const* v, size_t count) {
    if (v) {
      HasValue = true;
      Value.reserve(count);
      for (size_t i = 0; i < count; ++i) {
        Value.push_back(reinterpret_cast<uintptr_t>(v[i]));
      }
    }
  }
};

// The value of a pointer that is not read through: a callback, the data the application
// gets back in one, or a function the driver returns. It identifies the function or the
// memory in the process that recorded the stream and has no meaning in another.
typedef Argument<uint64_t> PointerArgument;

// The objects a kernel argument may be.
enum class KernelArgumentObject : uint8_t {
  None,
  Image,
  Sampler,
};

// The value of a kernel argument, as its bytes. A kernel takes an image or a sampler as the
// value of its handle, which the bytes alone do not tell from other values of that size:
// the recorder gives Object and Key to a value that is the handle of an image or a sampler
// it knows (HandleVisitor::Visit), and the stream holds them after the bytes.
struct KernelArgumentValue {
  ArrayArgument<uint8_t> Bytes;
  KernelArgumentObject Object{KernelArgumentObject::None};
  GITSKey Key{};

  KernelArgumentValue() {}

  KernelArgumentValue(const void* v, size_t size, CaptureScope /*scope*/)
      : Bytes(static_cast<const uint8_t*>(v), size) {}

  // The handle the bytes hold, or null if they are not as many as those of a handle.
  const void* Handle() const {
    const void* handle = nullptr;
    if (Bytes.Data.size() == sizeof(handle)) {
      std::memcpy(&handle, Bytes.Data.data(), sizeof(handle));
    }
    return handle;
  }
};

// A Windows handle the application imports, which another API exported. The handle means nothing
// outside the process that recorded the stream, so the stream holds the key of the command that
// exported it (see externalHandleService.h), which the recorder finds once the import succeeded
// (HandleVisitor::Visit). Value and ByName, an object the application named instead, are not in
// a stream.
struct ExternalHandleArgument {
  // No command has this key, so it is the key of an import that failed in the recording.
  static constexpr GITSKey NO_EXPORT = 0;

  const void* Value{};
  bool ByName{};
  bool HasValue{false};
  GITSKey ExportKey{NO_EXPORT};

  ExternalHandleArgument() {}

  ExternalHandleArgument(const void* v, const void* name, CaptureScope /*scope*/)
      : Value(v), ByName(name != nullptr), HasValue(v != nullptr) {}
};

// The name of an object to import, which a stream does not hold: the recorder refuses an import
// by name that succeeded (ExternalHandleArgument), and the replay of one that failed gets none.
struct ExternalNameArgument {
  bool HasValue{false};

  ExternalNameArgument() {}

  ExternalNameArgument(const void* v, CaptureScope /*scope*/) : HasValue(v != nullptr) {}
};

// A Windows handle the command exports for another API to import, which means nothing outside
// the process that exported it: the stream holds only whether the command wrote one, and the
// recorder and the player keep the handle their call exported with the key of the command (see
// externalHandleService.h).
struct ExportedHandleArgument {
  bool HasValue{false};

  ExportedHandleArgument() {}

  ExportedHandleArgument(const void* v, CaptureScope /*scope*/) : HasValue(v != nullptr) {}
};

// The structure through which the driver exported a Windows handle in the chain `chain` of the
// properties of memory or of an image, or null.
inline const ze_external_memory_export_win32_handle_t* FindWin32HandleExport(const void* chain) {
  for (auto node = static_cast<const ze_base_properties_t*>(chain); node != nullptr;
       node = static_cast<const ze_base_properties_t*>(node->pNext)) {
    if (node->stype == ZE_STRUCTURE_TYPE_EXTERNAL_MEMORY_EXPORT_WIN32) {
      return reinterpret_cast<const ze_external_memory_export_win32_handle_t*>(node);
    }
  }
  return nullptr;
}

// Whether a handle of the types `flags` is an NT handle rather than a global (KMT) one.
inline bool IsNtHandleExport(ze_external_memory_type_flags_t flags) {
  return (flags & (ZE_EXTERNAL_MEMORY_TYPE_FLAG_OPAQUE_WIN32_KMT |
                   ZE_EXTERNAL_MEMORY_TYPE_FLAG_D3D11_TEXTURE_KMT)) == 0;
}

// Receives the objects an argument holds, wherever they are in it: in arrays, in structures
// and in chains. VisitHandles walks an argument with it.
class HandleVisitor {
public:
  virtual ~HandleVisitor() = default;

  // `handle` is an object of the handle type `type`, and `key` its key in the argument.
  virtual void Visit(std::type_index type, const void* handle, GITSKey& key) = 0;

  // `arg` may be the handle of an image or a sampler.
  virtual void Visit(KernelArgumentValue& /*arg*/) {}

  virtual void Visit(ExternalHandleArgument& /*arg*/) {}

  virtual void Visit(ExportedHandleArgument& /*arg*/) {}
};

inline void VisitHandles(HandleVisitor& visitor, KernelArgumentValue& arg) {
  visitor.Visit(arg);
}

inline void VisitHandles(HandleVisitor& visitor, ExternalHandleArgument& arg) {
  visitor.Visit(arg);
}

inline void VisitHandles(HandleVisitor& visitor, ExportedHandleArgument& arg) {
  visitor.Visit(arg);
}

template <typename T>
void VisitHandles(HandleVisitor& visitor, HandleArgument<T>& arg) {
  visitor.Visit(typeid(T), arg.Value, arg.Key);
}

template <typename T>
void VisitHandles(HandleVisitor& visitor, HandleArrayArgument<T>& arg) {
  for (size_t i = 0; i < arg.Value.size(); ++i) {
    visitor.Visit(typeid(T), arg.Value[i], arg.Key[i]);
  }
}

// Only for structures that hold objects, for which the generator declares VisitHandles
// (structuresAuto.h).
template <typename T>
void VisitHandles(HandleVisitor& visitor, StructArrayArgument<T>& arg) {
  for (Structure<T>& structure : arg.Value) {
    VisitHandles(visitor, structure);
  }
}

class DecodeCursor;

// A structure of a chain, with the structures chained to it through its pNext. StypeT is
// the enumeration of the structure types of the namespace of the chain. The generated
// ChainNodeOf (structuresAuto.h) holds a structure of each type.
template <typename StypeT>
class ChainNode {
public:
  virtual ~ChainNode() = default;

  // The value of stype of the structure.
  virtual StypeT GetType() const = 0;
  virtual std::unique_ptr<ChainNode> Clone() const = 0;

  // The layout of the structure in a stream (see argumentCoders.h).
  virtual uint64_t GetSize() const = 0;
  virtual void Encode(char* dest, uint64_t& offset) const = 0;
  virtual void Decode(DecodeCursor& src) = 0;

  // Walks the objects of the structure and of those chained to it.
  virtual void VisitHandles(HandleVisitor& visitor) = 0;
};

// A copy of the structure `structure` points to, chosen by its stype. Refuses a structure
// GITS does not capture and a type it does not know. Specialized for each enumeration of
// structure types (structuresAuto.cpp).
template <typename StypeT>
std::unique_ptr<ChainNode<StypeT>> CaptureChainNode(const void* structure, CaptureScope scope);

// An empty structure of the type `type`, for a decoder to fill; null for a type GITS does
// not capture.
template <typename StypeT>
std::unique_ptr<ChainNode<StypeT>> CreateChainNode(StypeT type);

// The structures chained through a pNext; or such a structure and its chain, where a
// pointer to void points to one. Next is null for a null pointer.
template <typename StypeT>
struct ChainArgument {
  std::unique_ptr<ChainNode<StypeT>> Next;

  ChainArgument() {}

  ChainArgument(const void* v, CaptureScope scope) {
    if (v) {
      Next = CaptureChainNode<StypeT>(v, scope);
    }
  }

  ChainArgument(const ChainArgument& other) : Next(other.Next ? other.Next->Clone() : nullptr) {}
  ChainArgument(ChainArgument&&) = default;

  ChainArgument& operator=(const ChainArgument& other) {
    if (this != &other) {
      Next = other.Next ? other.Next->Clone() : nullptr;
    }
    return *this;
  }
  ChainArgument& operator=(ChainArgument&&) = default;
};

template <typename StypeT>
void VisitHandles(HandleVisitor& visitor, ChainArgument<StypeT>& arg) {
  if (arg.Next) {
    arg.Next->VisitHandles(visitor);
  }
}

// The specialization constants a module is created with (ze_module_constants_t): the
// identifier and the bytes of the value of each. The size of a value is that of the
// constant in the SPIR-V module, which the API does not pass.
struct ModuleConstantsArgument {
  std::vector<uint32_t> Ids{};
  std::vector<ArrayArgument<uint8_t>> Values{};
  bool HasValue{false};

  ModuleConstantsArgument() {}

  ModuleConstantsArgument(const ze_module_constants_t* v,
                          ze_module_format_t format,
                          size_t inputSize,
                          const uint8_t* pInputModule,
                          CaptureScope /*scope*/) {
    if (!v) {
      return;
    }
    HasValue = true;
    if (v->numConstants == 0) {
      return;
    }
    if (format != ZE_MODULE_FORMAT_IL_SPIRV) {
      throw std::runtime_error("Level Zero: a module that is not SPIR-V is created with "
                               "specialization constants, which GITS cannot size.");
    }
    const auto sizes = SpecializationConstantSizes(pInputModule, inputSize);
    for (uint32_t i = 0; i < v->numConstants; ++i) {
      const auto size = sizes.find(v->pConstantIds[i]);
      if (size == sizes.end()) {
        throw std::runtime_error("Level Zero: a module is created with the specialization "
                                 "constant " +
                                 std::to_string(v->pConstantIds[i]) +
                                 ", which its SPIR-V does not have.");
      }
      Ids.push_back(v->pConstantIds[i]);
      Values.emplace_back(static_cast<const uint8_t*>(v->pConstantValues[i]), size->second);
    }
  }
};

// Whether the chain of the description `desc`, which may be null, imports memory from a Windows
// handle, so that the memory holds what another API wrote to it before.
inline bool ChainImportsMemory(const void* desc) {
  for (auto* node = static_cast<const ze_base_desc_t*>(desc); node != nullptr;
       node = static_cast<const ze_base_desc_t*>(node->pNext)) {
    if (node->stype == ZE_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMPORT_WIN32) {
      return true;
    }
  }
  return false;
}

// The modules a program is created from (ze_module_program_exp_desc_t), each as many bytes
// as its size.
struct ModuleInputsArgument {
  std::vector<ArrayArgument<uint8_t>> Modules{};
  bool HasValue{false};

  ModuleInputsArgument() {}

  ModuleInputsArgument(const uint8_t* const* v,
                       uint32_t count,
                       const size_t* inputSizes,
                       CaptureScope /*scope*/) {
    if (!v) {
      return;
    }
    HasValue = true;
    if (count != 0 && inputSizes == nullptr) {
      throw std::runtime_error("Level Zero: a program is created from modules without their "
                               "sizes.");
    }
    Modules.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
      Modules.emplace_back(v[i], inputSizes[i]);
    }
  }
};

// The specialization constants of each module of a program (ze_module_program_exp_desc_t),
// which only a SPIR-V module has, each of the size of its type in that module.
struct ModuleProgramConstantsArgument {
  std::vector<ModuleConstantsArgument> Modules{};
  bool HasValue{false};

  ModuleProgramConstantsArgument() {}

  ModuleProgramConstantsArgument(const ze_module_constants_t* const* v,
                                 uint32_t count,
                                 const size_t* inputSizes,
                                 const uint8_t* const* pInputModules,
                                 CaptureScope scope) {
    if (!v) {
      return;
    }
    HasValue = true;
    Modules.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
      Modules.emplace_back(v[i], ZE_MODULE_FORMAT_IL_SPIRV,
                           inputSizes != nullptr ? inputSizes[i] : 0,
                           pInputModules != nullptr ? pInputModules[i] : nullptr, scope);
    }
  }
};

// Refuses a chain that holds a structure GITS does not capture, named `structure`.
[[noreturn]] inline void RefuseChainedStructure(const char* structure) {
  throw std::runtime_error(std::string("Level Zero: the application chains a ") + structure +
                           ", which GITS does not capture yet.");
}

// Refuses a chain that holds a structure of the type `type` of the enumeration
// `enumeration`, which this version of GITS does not know.
[[noreturn]] inline void RefuseUnknownStructureType(const char* enumeration, uint32_t type) {
  char hex[16]{};
  std::snprintf(hex, sizeof(hex), "0x%X", type);
  throw std::runtime_error("Level Zero: the application chains a structure of the type " +
                           std::string(hex) + " of " + enumeration +
                           ", which this version of GITS does not know.");
}

} // namespace gits::levelzero

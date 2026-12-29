// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "argumentCoders.h"
#include "arguments.h"
#include "command.h"
#include "commandSerializer.h"
#include "customArguments.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <random>
#include <vector>

// Test data for the coders of the Level Zero commands and the comparison of what was decoded
// with what was encoded. The test needs no Level Zero driver: it fills command objects with
// reproducible pseudo-random arguments.

namespace gits::levelzero {

// The bytes Encode writes for `arg`.
template <typename ArgumentT>
std::vector<char> EncodeArgument(const ArgumentT& arg) {
  std::vector<char> encoded(static_cast<size_t>(GetSize(arg)));
  uint64_t offset = 0;
  Encode(encoded.data(), offset, arg);
  if (offset != encoded.size()) {
    encoded.assign(1, '!');
  }
  return encoded;
}

// Whether a decoded argument holds what the stream keeps of the encoded one: the same
// bytes. A handle of the process that encoded is not in the stream, so it does not come
// back.

template <typename ArgumentT>
bool Equal(const ArgumentT& a, const ArgumentT& b) {
  return EncodeArgument(a) == EncodeArgument(b);
}

template <typename T>
bool Equal(const HandleArgument<T>& a, const HandleArgument<T>& b) {
  return a.Key == b.Key && b.Value == T{};
}

template <typename T>
bool Equal(const HandleArrayArgument<T>& a, const HandleArrayArgument<T>& b) {
  return a.HasValue == b.HasValue && a.Key == b.Key && b.Value.size() == b.Key.size() &&
         std::all_of(b.Value.begin(), b.Value.end(), [](T value) { return value == T{}; });
}

class CoderTest {
public:
  explicit CoderTest(uint64_t seed) : m_Random(seed) {}

  unsigned Failures() const {
    return m_Failures;
  }

  void Check(const char* test, const char* what, bool passed) {
    if (!passed) {
      ++m_Failures;
      std::cout << "FAILED " << test << ": " << what << std::endl;
    }
  }

  uint64_t Next() {
    return m_Random();
  }

  // Number of elements of an array: often none, sometimes many; few in a structure.
  size_t Count(unsigned depth) {
    const uint64_t pick = Next() % 8;
    if (depth > 0) {
      return static_cast<size_t>(pick % 3);
    }
    return pick < 2 ? 0 : pick < 7 ? static_cast<size_t>(pick) : static_cast<size_t>(Next() % 300);
  }

  bool Present() {
    return Next() % 4 != 0;
  }

  // Whether a chain at the depth `depth` of nested structures holds a structure.
  bool Chained(unsigned depth) {
    return depth < 4 && Next() % 3 != 0;
  }

  template <typename T>
  T Number() {
    T value{};
    FillBytes(&value, sizeof(value));
    return value;
  }

  void FillBytes(void* dest, size_t size) {
    uint8_t* bytes = static_cast<uint8_t*>(dest);
    for (size_t i = 0; i < size; ++i) {
      bytes[i] = static_cast<uint8_t>(Next());
    }
  }

  // A handle that is never null.
  template <typename T>
  T Handle() {
    return reinterpret_cast<T>(static_cast<uintptr_t>(Next() | 1));
  }

  void Fill(Command& command) {
    command.m_Key = Next();
    command.m_ThreadId = Number<uint32_t>();
  }

  // Encodes `command`, decodes the result into `decoded` and encodes that again. Checks
  // the size, that no byte beyond it is written, that both encodings are the same, and
  // that `serializer`, made from `command`, holds the same bytes under the identifier `id`.
  template <typename CommandT>
  void RoundTrip(const char* name,
                 CommandId id,
                 const CommandT& command,
                 CommandT& decoded,
                 const stream::CommandSerializer& serializer) {
    constexpr char GUARD = 0x5A;
    constexpr size_t GUARD_SIZE = 16;
    const size_t size = static_cast<size_t>(GetSize(command));
    std::vector<char> encoded(size + GUARD_SIZE, GUARD);
    Encode(command, encoded.data());
    Check(name, "bytes written beyond the size",
          std::all_of(encoded.begin() + size, encoded.end(), [](char c) { return c == GUARD; }));

    DecodeCursor src(encoded.data(), size);
    Decode(src, decoded);
    Check(name, "bytes left after decoding", src.Remaining() == 0);
    Check(name, "identifier", command.GetId() == id && decoded.GetId() == id);
    Check(name, "key", decoded.m_Key == command.m_Key);
    Check(name, "thread", decoded.m_ThreadId == command.m_ThreadId);

    const size_t decodedSize = static_cast<size_t>(GetSize(decoded));
    Check(name, "size of what was decoded", decodedSize == size);
    std::vector<char> encodedAgain(decodedSize + GUARD_SIZE, GUARD);
    Encode(decoded, encodedAgain.data());
    Check(name, "second encoding differs", encodedAgain == encoded);

    Check(name, "serializer",
          serializer.Id() == static_cast<unsigned>(id) && serializer.Size() == size &&
              (size == 0 || std::memcmp(serializer.Data(), encoded.data(), size) == 0));
  }

private:
  std::mt19937_64 m_Random;
  unsigned m_Failures{};
};

// Fill gives an argument test data. `depth` is the number of structures the argument is
// nested in. Those of the structures and of the chains are generated
// (commandCodersTestAuto.cpp).

template <typename T>
void Fill(CoderTest& test, Argument<T>& arg, unsigned /*depth*/) {
  arg.Value = test.Number<T>();
}

template <typename T>
void Fill(CoderTest& test, HandleArgument<T>& arg, unsigned /*depth*/) {
  if (test.Present()) {
    arg.Value = test.Handle<T>();
    arg.Key = test.Next();
  }
}

template <typename T>
void Fill(CoderTest& test, ArrayArgument<T>& arg, unsigned depth) {
  if (test.Present()) {
    arg.HasValue = true;
    arg.Data.resize(test.Count(depth));
    test.FillBytes(arg.Data.data(), arg.Data.size() * sizeof(T));
  }
}

template <typename T>
void Fill(CoderTest& test, HandleArrayArgument<T>& arg, unsigned depth) {
  if (test.Present()) {
    arg.HasValue = true;
    const size_t count = test.Count(depth);
    for (size_t i = 0; i < count; ++i) {
      arg.Value.push_back(test.Handle<T>());
      arg.Key.push_back(test.Next());
    }
  }
}

template <typename T>
void Fill(CoderTest& test, StructArrayArgument<T>& arg, unsigned depth) {
  if (test.Present()) {
    arg.HasValue = true;
    arg.Value.resize(test.Count(depth));
    for (Structure<T>& element : arg.Value) {
      Fill(test, element, depth);
    }
  }
}

inline void Fill(CoderTest& test, StringArrayArgument& arg, unsigned depth) {
  if (test.Present()) {
    arg.HasValue = true;
    arg.Value.resize(test.Count(depth));
    for (ArrayArgument<char>& element : arg.Value) {
      Fill(test, element, depth + 1);
    }
  }
}

inline void Fill(CoderTest& test, MemoryArgument& arg, unsigned /*depth*/) {
  arg.Value = test.Next();
}

inline void Fill(CoderTest& test, OutputPointerArgument& arg, unsigned /*depth*/) {
  arg.HasValue = test.Present();
  arg.Value = arg.HasValue ? test.Next() : 0;
}

inline void Fill(CoderTest& test, MemoryArrayArgument& arg, unsigned depth) {
  if (test.Present()) {
    arg.HasValue = true;
    arg.Value.resize(test.Count(depth));
    for (uint64_t& address : arg.Value) {
      address = test.Next();
    }
  }
}

inline void Fill(CoderTest& test, ModuleConstantsArgument& arg, unsigned depth) {
  if (test.Present()) {
    arg.HasValue = true;
    arg.Ids.resize(test.Count(depth + 1));
    arg.Values.resize(arg.Ids.size());
    for (size_t i = 0; i < arg.Ids.size(); ++i) {
      arg.Ids[i] = test.Number<uint32_t>();
      Fill(test, arg.Values[i], depth + 1);
    }
  }
}

inline void Fill(CoderTest& test, ModuleInputsArgument& arg, unsigned depth) {
  if (test.Present()) {
    arg.HasValue = true;
    arg.Modules.resize(test.Count(depth));
    for (ArrayArgument<uint8_t>& module : arg.Modules) {
      Fill(test, module, depth + 1);
    }
  }
}

inline void Fill(CoderTest& test, ModuleProgramConstantsArgument& arg, unsigned depth) {
  if (test.Present()) {
    arg.HasValue = true;
    arg.Modules.resize(test.Count(depth));
    for (ModuleConstantsArgument& constants : arg.Modules) {
      Fill(test, constants, depth + 1);
    }
  }
}

inline void Fill(CoderTest& test, KernelArgumentValue& arg, unsigned depth) {
  Fill(test, arg.Bytes, depth);
  arg.Object = static_cast<KernelArgumentObject>(test.Next() % 3);
  arg.Key = arg.Object != KernelArgumentObject::None ? test.Next() : 0;
}

inline void Fill(CoderTest& test, ExternalHandleArgument& arg, unsigned /*depth*/) {
  arg.HasValue = test.Present();
  arg.ExportKey = arg.HasValue ? test.Next() : 0;
}

inline void Fill(CoderTest& test, ExternalNameArgument& arg, unsigned /*depth*/) {
  arg.HasValue = test.Present();
}

inline void Fill(CoderTest& test, ExportedHandleArgument& arg, unsigned /*depth*/) {
  arg.HasValue = test.Present();
}

void Fill(CoderTest& test, ChainArgument<ze_structure_type_t>& arg, unsigned depth);

inline void Fill(CoderTest& test, KernelTimestampsResultsArgument& arg, unsigned depth) {
  if (test.Present()) {
    arg.HasValue = true;
    Fill(test, arg.Type, depth + 1);
    Fill(test, arg.Next, depth + 1);
    Fill(test, arg.KernelTimestamps, depth + 1);
    Fill(test, arg.SynchronizedTimestamps, depth + 1);
  }
}

// Runs one round trip of every command enabled for capture and returns their number.
unsigned RunCommandRoundTrips(CoderTest& test);

} // namespace gits::levelzero

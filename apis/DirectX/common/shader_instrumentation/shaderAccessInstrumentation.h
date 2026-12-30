// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"

#include <d3d12.h>
#include <array>
#include <atomic>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace gits {
namespace DirectX {

// Shader stages are indexed by D3D12_SHADER_VISIBILITY, a compute shader is the stage
// D3D12_SHADER_VISIBILITY_ALL.
constexpr unsigned ShaderAccessStageCount = D3D12_SHADER_VISIBILITY_MESH + 1;

// Register the buffer instrumented shaders record their accesses into is bound to. Fixed by the
// instrumentation pass of the shader compiler.
constexpr unsigned ShaderAccessBufferRegister = 0;
constexpr unsigned ShaderAccessBufferRegisterSpace = 0xFFFFFFFE;

// Sizes in bytes of what instrumented shaders record: a slot per register and a record per
// descriptor indexed directly in a descriptor heap.
constexpr unsigned ShaderAccessSlotSize = 3 * sizeof(uint32_t);
constexpr unsigned ShaderAccessRecordSize = 2 * sizeof(uint32_t);

// A value of a record tells how the shader uses the descriptor
constexpr unsigned ShaderAccessRecordUseShift = 24;
constexpr uint32_t ShaderAccessRecordUseMask = 0x7;

// The buffer instrumented shaders record into has a value for everything a command can access,
// which is far more than it accesses. So it is packed on the GPU and only the packed content is
// read back. Bits kept of a value, which are all the accesses are decoded from: one telling if
// the value is set and, for a value of a record, the use of the descriptor above it. The packed
// values of the slots are followed by the ones of the records, both padded to 32 bits.
constexpr unsigned ShaderAccessPackedSlotValueBits = 1;
constexpr unsigned ShaderAccessPackedRecordValueBits = 4;

struct ShaderAccess {
  bool Read{};
  bool Write{};
  // Counter of an unordered access view
  bool Counter{};
  // Bit per stage that accessed the descriptor
  unsigned Stages{};
  // Bit per D3D12_DESCRIPTOR_RANGE_TYPE the shaders use the descriptor as. Recorded only for
  // descriptors indexed directly in a descriptor heap.
  unsigned UsedAs{};

  explicit operator bool() const {
    return Read || Write || Counter;
  }
  void Merge(const ShaderAccess& access);
};

// Descriptors accessed by the shaders of a draw, a dispatch or a DispatchRays. Instrumented
// shaders record the accesses into a buffer, whose packed content is read back from the GPU. The
// shaders of a state object are a single stage, D3D12_SHADER_VISIBILITY_ALL.
class ShaderAccesses {
public:
  // Registers of a type and a register space the accesses of a stage are recorded for
  struct RegisterRange {
    D3D12_DESCRIPTOR_RANGE_TYPE Type{};
    unsigned Space{};
    // Registers from 0 up to the last one the root signature binds
    unsigned NumRegisters{};
    // Location of the register 0 in the buffer
    unsigned StartSlot{};
  };

  struct Stage {
    // The pipeline has a shader of the stage
    bool Present{};
    // The accesses of the stage are recorded
    bool Instrumented{};
    // Only some of the shaders of the stage record their accesses
    bool Partial{};
    // The shader of the stage is replaced by an instrumented one
    bool Replaced{};
    // Why the accesses of the stage are not recorded
    std::string Error;
    std::vector<RegisterRange> Ranges;
    // The shader of the stage indexes the descriptor heap directly
    bool ResourceHeapIndexing{};
    bool SamplerHeapIndexing{};
    // Records of descriptors indexed directly in the descriptor heaps. The first record of a
    // heap is used for the accesses out of the heap.
    unsigned ResourceHeapOffset{};
    unsigned ResourceHeapRecords{};
    unsigned SamplerHeapOffset{};
    unsigned SamplerHeapRecords{};
  };

public:
  // Configuration of the instrumentation pass for the shader of the stage
  std::string GetPassConfig(unsigned stage) const;

  // Set once the buffer is read back
  bool IsAvailable() const {
    return Error.empty() && Ready;
  }
  // Size of the packed content of the buffer, which is what is read back
  unsigned GetPackedSize() const;
  // Takes the packed content of the buffer once it is read back and makes the accesses available
  void SetData(std::vector<uint32_t> data);
  // Present stages a root parameter of the visibility is visible to
  unsigned GetStages(D3D12_SHADER_VISIBILITY visibility) const;
  // Stages with shaders whose accesses are not recorded, out of the ones the visibility applies
  // to
  unsigned GetUntrackedStages(D3D12_SHADER_VISIBILITY visibility) const;
  // Stages with recorded accesses
  unsigned GetTrackedStages() const;
  ShaderAccess GetAccess(D3D12_SHADER_VISIBILITY visibility,
                         D3D12_DESCRIPTOR_RANGE_TYPE type,
                         unsigned space,
                         unsigned shaderRegister) const;
  // Accessed registers starting at firstRegister
  std::map<unsigned, ShaderAccess> GetAccesses(D3D12_SHADER_VISIBILITY visibility,
                                               D3D12_DESCRIPTOR_RANGE_TYPE type,
                                               unsigned space,
                                               unsigned firstRegister) const;
  // Descriptors indexed directly in a descriptor heap, by their index in the heap
  std::map<unsigned, ShaderAccess> GetHeapAccesses(bool sampler) const;
  // Stages whose shaders index the descriptor heap directly
  unsigned GetHeapIndexingStages(bool sampler) const;
  // Stages that indexed a descriptor out of the descriptor heap
  unsigned GetOutOfHeapStages(bool sampler) const;
  // Access of a register out of the ones recorded
  bool HasOutOfRangeRegisterAccess() const;
  std::string GetStageNames(unsigned stages) const;
  // Names the shaders of the stages whose accesses are not recorded
  std::string GetUntrackedNames(unsigned stages) const;
  // anyShaderRecord - the access is through a local root argument, which is recorded for all
  // the shader records together
  std::string ToString(const ShaderAccess& access, bool anyShaderRecord = false) const;

public:
  std::array<Stage, ShaderAccessStageCount> Stages;
  bool Compute{};
  // The accesses are of the shaders of a state object
  bool Raytracing{};
  // Size of the buffer instrumented shaders record into
  unsigned BufferSize{};
  // Size of the slots the buffer starts with, the records of the descriptor heaps follow them
  unsigned SlotsSize{};
  // Descriptor heaps set for the command
  ObjectKey ResourceHeapKey{};
  ObjectKey SamplerHeapKey{};
  // The root signature lets shaders index the descriptor heaps directly
  bool ResourceHeapDirectlyIndexed{};
  bool SamplerHeapDirectlyIndexed{};
  // Why the accesses of the command are not recorded
  std::string Error;
  // Shaders whose accesses are not recorded, with the reasons
  std::vector<std::string> Notes;

private:
  friend class PipelineStateInstrumentation;

  // Packed content of the buffer. Filled by the readback thread, valid only when Ready is set.
  std::atomic<bool> Ready{};
  std::vector<uint32_t> Data;
  // Keeps the content counted in the memory budget of the instrumentation until it is released
  std::shared_ptr<void> Reservation;
};

struct InstrumentedShader {
  // Empty if the instrumentation or the conversion to DXIL failed
  std::vector<uint8_t> Bytecode;
  std::string Error;
};

// Shaders are instrumented as DXIL, a DXBC shader is converted to DXIL for that
bool IsDxilShader(const D3D12_SHADER_BYTECODE& bytecode);
bool IsDxbcShader(const D3D12_SHADER_BYTECODE& bytecode);

// Makes the shader record its accesses according to the configuration of the instrumentation
// pass. Results are cached by bytecode hash and configuration.
std::shared_ptr<const InstrumentedShader> InstrumentShaderAccesses(
    const D3D12_SHADER_BYTECODE& bytecode, const std::string& passConfig);

// Does the same for the shaders of a DXIL library. A library with a function that is not a
// shader and accesses resources is not instrumented, as the instrumentation pass crashes on it.
std::shared_ptr<const InstrumentedShader> InstrumentLibraryShaderAccesses(
    const D3D12_SHADER_BYTECODE& bytecode, const std::string& passConfig);

// Converts a DXBC shader to DXIL without instrumenting it, for a pipeline state with
// instrumented shaders - a pipeline state can't have both DXBC and DXIL shaders. Results are
// cached by bytecode hash.
std::shared_ptr<const InstrumentedShader> ConvertShaderToDxil(
    const D3D12_SHADER_BYTECODE& bytecode);

// Compiles a compute shader the instrumentation itself runs, with the entry point main.
// Returns false with the error set if the compilation fails.
bool CompileInstrumentationShader(const std::string& source,
                                  std::vector<uint8_t>& bytecode,
                                  std::string& error);

void ReleaseShaderAccessInstrumentation();

} // namespace DirectX
} // namespace gits

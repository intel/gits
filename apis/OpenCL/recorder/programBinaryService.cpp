// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "programBinaryService.h"

#include "xxhash.h"

#include <algorithm>

namespace gits::opencl {

ProgramBinaryService& ProgramBinaryService::Get() {
  static ProgramBinaryService* service = new ProgramBinaryService();
  return *service;
}

void ProgramBinaryService::Queried(GITSKey program,
                                   uint64_t generation,
                                   const std::vector<GITSKey>& devices,
                                   const unsigned char* const* binaries,
                                   const size_t* sizes,
                                   size_t count) {
  {
    // Sizes of another build may be larger than the binaries the application holds.
    const std::lock_guard lock(m_Mutex);
    if (!UnchangedLocked(program, generation)) {
      return;
    }
  }
  // The devices asked for, each with its binary if it has one.
  std::vector<std::pair<uint32_t, std::optional<Fingerprint>>> found;
  for (size_t i = 0; i < count; ++i) {
    if (binaries[i] == nullptr) {
      continue;
    }
    std::optional<Fingerprint> fingerprint;
    if (sizes[i] != 0) {
      fingerprint = Fingerprint{XXH3_64bits(binaries[i], sizes[i]), sizes[i]};
    }
    found.emplace_back(static_cast<uint32_t>(i), fingerprint);
  }
  const std::lock_guard lock(m_Mutex);
  if (!UnchangedLocked(program, generation)) {
    return;
  }
  std::map<uint32_t, Fingerprint>& known = m_Programs[program];
  for (const auto& [index, fingerprint] : found) {
    if (const auto it = known.find(index); it != known.end()) {
      ForgetLocked(it->second, {program, index});
      known.erase(it);
    }
    if (fingerprint) {
      const GITSKey device = index < devices.size() ? devices[index] : 0;
      m_Sources[*fingerprint].push_back({program, index, device});
      known.emplace(index, *fingerprint);
    }
  }
}

bool BuildChangesProgram(cl_int result) {
  switch (result) {
  case CL_INVALID_PROGRAM:
  case CL_INVALID_VALUE:
  case CL_INVALID_DEVICE:
  case CL_INVALID_CONTEXT:
  case CL_INVALID_BINARY:
  case CL_INVALID_BUILD_OPTIONS:
  case CL_INVALID_COMPILER_OPTIONS:
  case CL_INVALID_OPERATION:
  case CL_COMPILER_NOT_AVAILABLE:
    return false;
  default:
    return true;
  }
}

uint64_t ProgramBinaryService::Generation(GITSKey program) {
  const std::lock_guard lock(m_Mutex);
  const auto it = m_Builds.find(program);
  return it == m_Builds.end() ? 0 : it->second.Generation;
}

bool ProgramBinaryService::UnchangedLocked(GITSKey program, uint64_t generation) const {
  const auto it = m_Builds.find(program);
  return it == m_Builds.end() ? generation == 0
                              : it->second.Running == 0 && it->second.Generation == generation;
}

void ProgramBinaryService::BuildStarted(GITSKey program) {
  const std::lock_guard lock(m_Mutex);
  Builds& builds = m_Builds[program];
  ++builds.Running;
  ++builds.Generation;
}

void ProgramBinaryService::BuildEnded(GITSKey program, bool changed) {
  const std::lock_guard lock(m_Mutex);
  if (const auto it = m_Builds.find(program); it != m_Builds.end()) {
    if (it->second.Running != 0) {
      --it->second.Running;
    }
    ++it->second.Generation;
  }
  if (!changed) {
    return;
  }
  const auto it = m_Programs.find(program);
  if (it == m_Programs.end()) {
    return;
  }
  for (const auto& [index, fingerprint] : it->second) {
    ForgetLocked(fingerprint, {program, index});
  }
  m_Programs.erase(it);
}

void ProgramBinaryService::ForgetLocked(const Fingerprint& fingerprint, const Source& source) {
  const auto it = m_Sources.find(fingerprint);
  if (it == m_Sources.end()) {
    return;
  }
  std::erase_if(it->second, [&source](const Source& known) {
    return known.Program == source.Program && known.Index == source.Index;
  });
  if (it->second.empty()) {
    m_Sources.erase(it);
  }
}

std::optional<ProgramBinaryService::Source> ProgramBinaryService::Find(const uint8_t* binary,
                                                                       size_t size,
                                                                       GITSKey device) {
  if (binary == nullptr || size == 0) {
    return std::nullopt;
  }
  const Fingerprint fingerprint{XXH3_64bits(binary, size), size};
  const std::lock_guard lock(m_Mutex);
  const auto it = m_Sources.find(fingerprint);
  if (it == m_Sources.end()) {
    return std::nullopt;
  }
  const std::vector<Source>& sources = it->second;
  const auto ofDevice = std::find_if(sources.rbegin(), sources.rend(), [device](const Source& s) {
    return device != 0 && s.Device == device;
  });
  return ofDevice != sources.rend() ? *ofDevice : sources.back();
}

} // namespace gits::opencl

// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gits::opencl {

// Tells which program of the stream a binary came from, by the bytes clGetProgramInfo
// returned to the application for CL_PROGRAM_BINARIES. A binary is specific to the device and
// the driver that built it; the player replaces one that came from a program with the binary
// the replay built for that program (see ProgramBinariesArgument). The binaries are known by
// their hashes and sizes, of each device of a program the one the latest query of the device
// returned since the program was last built: a build changes them. They stay known after the
// application released the program, since an application may keep a binary to create a
// program from later.
//
// The player keeps the binaries of all devices of a program at each query that asked for any
// (see KeepProgramBinaries), as the stream does not tell which devices a query asked for.
// Between two builds, those are the binaries of the devices a query before asked for.
class ProgramBinaryService {
public:
  // Constructed by the first call that asks for it and never destroyed: other threads may
  // still be in a wrapper when the process exits.
  static ProgramBinaryService& Get();
  ProgramBinaryService(const ProgramBinaryService&) = delete;
  ProgramBinaryService& operator=(const ProgramBinaryService&) = delete;

  // The program a binary came from, and the place of the binary among those of its devices,
  // which the stream holds, and the key of that device, which it does not; 0 if unknown.
  struct Source {
    GITSKey Program{};
    uint32_t Index{};
    GITSKey Device{};
  };

  // The binaries a query of the program `program` returned: `count` of them with the sizes
  // `sizes`, null where the application asked for none, of the devices with the keys `devices`
  // in the order of CL_PROGRAM_DEVICES. Each replaces that of an earlier query of its device; a
  // device the query did not ask for keeps its binary. `generation` is the Generation of the
  // program before the query; if a build started or ended since, or is under way, the binaries
  // or their sizes may be from different builds, so the query is not kept.
  void Queried(GITSKey program,
               uint64_t generation,
               const std::vector<GITSKey>& devices,
               const unsigned char* const* binaries,
               const size_t* sizes,
               size_t count);
  // A number that each start and each end of a build or a compilation of the program `program`
  // changes.
  uint64_t Generation(GITSKey program);
  // The application calls a build or a compilation of the program `program`, which may change
  // its binaries.
  void BuildStarted(GITSKey program);
  // The call of BuildStarted returned. If it `changed` the binaries, those queries returned
  // before are no longer known as its binaries; a call the driver rejected before it built
  // anything leaves them known.
  void BuildEnded(GITSKey program, bool changed);
  // Where the binary `binary` of `size` bytes came from, if a query returned it. Programs and
  // devices may have the same binary, as identical devices do; of those the binary is taken for
  // that of the device with the key `device`, which the new program passes it to, if it was
  // that of the device, else for the binary returned last.
  std::optional<Source> Find(const uint8_t* binary, size_t size, GITSKey device);

private:
  ProgramBinaryService() = default;
  ~ProgramBinaryService() = default;

  using Fingerprint = std::pair<uint64_t, size_t>;

  // The builds and compilations of a program.
  struct Builds {
    // Those under way.
    size_t Running{};
    uint64_t Generation{};
  };

  // Forgets that the binary `fingerprint` came from `source`.
  void ForgetLocked(const Fingerprint& fingerprint, const Source& source);
  // Whether no build of the program `program` started or ended since it had the generation
  // `generation`, and none is under way.
  bool UnchangedLocked(GITSKey program, uint64_t generation) const;

  std::mutex m_Mutex;
  // The sources of each binary, the one returned last at the back.
  std::map<Fingerprint, std::vector<Source>> m_Sources;
  // The binaries of each program, by the index of the device.
  std::unordered_map<GITSKey, std::map<uint32_t, Fingerprint>> m_Programs;
  // The builds and compilations of each program that had any; kept, as a generation must not
  // repeat.
  std::unordered_map<GITSKey, Builds> m_Builds;
};

// Whether a clBuildProgram or clCompileProgram that returned `result` may have changed the
// binaries of its program. The errors with which the driver rejects the call before it builds
// anything leave them as they were; a build that failed, ran out of resources or returned an
// unknown error may have changed them, and one with a callback that returned CL_SUCCESS changes
// them later.
bool BuildChangesProgram(cl_int result);

} // namespace gits::opencl

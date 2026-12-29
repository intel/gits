// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "argumentCoders.h"
#include "structuresAuto.h"

// The hand-written argument classes of parameters (codegen/annotation_overrides.py), with
// their layout in a stream. Those of members are in arguments.h, which the generated
// structures need.

namespace gits::levelzero {

// The results of zeEventQueryKernelTimestampsExt: a structure whose two buffers hold *pCount
// results each. Before the call, the buffers hold nothing the command reads, so only whether
// the application passed them is recorded.
struct KernelTimestampsResultsArgument {
  bool HasValue{false};
  Argument<ze_structure_type_t> Type;
  ChainArgument<ze_structure_type_t> Next;
  ArrayArgument<ze_kernel_timestamp_result_t> KernelTimestamps;
  ArrayArgument<ze_synchronized_timestamp_result_ext_t> SynchronizedTimestamps;

  KernelTimestampsResultsArgument() {}

  KernelTimestampsResultsArgument(
      const ze_event_query_kernel_timestamps_results_ext_properties_t* v,
      const uint32_t* pCount,
      CaptureScope scope) {
    if (!v) {
      return;
    }
    HasValue = true;
    Type = v->stype;
    Next = ChainArgument<ze_structure_type_t>(v->pNext, scope);
    if (scope == CaptureScope::Read) {
      KernelTimestamps =
          ArrayArgument<ze_kernel_timestamp_result_t>(Presence, v->pKernelTimestampsBuffer);
      SynchronizedTimestamps = ArrayArgument<ze_synchronized_timestamp_result_ext_t>(
          Presence, v->pSynchronizedTimestampsBuffer);
      return;
    }
    const size_t count = pCount ? *pCount : 0;
    KernelTimestamps.Capture(v->pKernelTimestampsBuffer, count);
    SynchronizedTimestamps.Capture(v->pSynchronizedTimestampsBuffer, count);
  }
};

// KernelTimestampsResultsArgument: whether there is a structure, then its type, its chain
// and the two buffers.

inline uint64_t GetSize(const KernelTimestampsResultsArgument& arg) {
  return sizeof(uint8_t) +
         (arg.HasValue ? GetSize(arg.Type) + GetSize(arg.Next) + GetSize(arg.KernelTimestamps) +
                             GetSize(arg.SynchronizedTimestamps)
                       : 0);
}

inline void Encode(char* dest, uint64_t& offset, const KernelTimestampsResultsArgument& arg) {
  EncodeHasValue(dest, offset, arg.HasValue);
  if (!arg.HasValue) {
    return;
  }
  Encode(dest, offset, arg.Type);
  Encode(dest, offset, arg.Next);
  Encode(dest, offset, arg.KernelTimestamps);
  Encode(dest, offset, arg.SynchronizedTimestamps);
}

inline void Decode(DecodeCursor& src, KernelTimestampsResultsArgument& arg) {
  arg = KernelTimestampsResultsArgument();
  arg.HasValue = DecodeHasValue(src);
  if (!arg.HasValue) {
    return;
  }
  Decode(src, arg.Type);
  Decode(src, arg.Next);
  Decode(src, arg.KernelTimestamps);
  Decode(src, arg.SynchronizedTimestamps);
}

} // namespace gits::levelzero

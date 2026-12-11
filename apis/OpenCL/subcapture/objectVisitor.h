// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"
#include "command.h"
#include "handleTypeIndexAuto.h"

#include <cstddef>

namespace gits::opencl {

// What a command does with an object, as codegen/handle_metadata.py states it.
enum class ObjectRole {
  // Takes an existing object.
  Lookup,
  // Returns a new object, of which the application holds one reference.
  Create,
  // Returns an object that exists already, such as a platform, which is not counted.
  Get,
  // Takes an existing object and adds a reference to it.
  Retain,
  // Takes an existing object and takes a reference from it.
  Release,
  // Takes an existing object, which the object the command creates holds until it ends.
  Parent,
};

// Gets the objects of a command, by their keys in the stream.
class ObjectVisitor {
public:
  virtual ~ObjectVisitor() = default;
  // `type` is the HandleTypeIndex of the type of the object. Never called for the key 0, which
  // stands for no object.
  virtual void Object(ObjectRole role, size_t type, GITSKey key) = 0;
  // The value of the information `param` a query wrote, after the objects of the query.
  virtual void Query(uint64_t /*param*/, const InfoQueryArgument& /*value*/) {}
};

// Gives `visitor` the objects of `command`, in the order of its parameters and then the object
// it returned (objectVisitorAuto.cpp). A command that has none, or that is not enabled for
// capture, gives none.
void VisitObjects(const Command& command, ObjectVisitor& visitor);

// Gives `visitor` the object of the type T that `key` names, unless the key stands for no
// object.
template <typename T>
void VisitKey(ObjectVisitor& visitor, ObjectRole role, GITSKey key) {
  if (key != 0) {
    visitor.Object(role, HandleTypeIndex<T>(), key);
  }
}

template <typename T>
void Visit(ObjectVisitor& visitor, ObjectRole role, const HandleArgument<T>& arg) {
  VisitKey<T>(visitor, role, arg.Key);
}

template <typename T>
void Visit(ObjectVisitor& visitor, ObjectRole role, const HandleArrayArgument<T>& arg) {
  for (const GITSKey key : arg.Key) {
    VisitKey<T>(visitor, role, key);
  }
}

// The arguments written by hand that hold objects among other values. A command takes these
// objects as they are.

inline void Visit(ObjectVisitor& visitor, const ContextPropertiesArgument& arg) {
  VisitKey<cl_platform_id>(visitor, ObjectRole::Lookup, arg.PlatformKey);
}

template <typename Kind>
void Visit(ObjectVisitor& visitor, const PropertiesArgument<Kind>& arg) {
  for (const GITSKey key : arg.DeviceKeys) {
    VisitKey<cl_device_id>(visitor, ObjectRole::Lookup, key);
  }
}

inline void Visit(ObjectVisitor& visitor, const ImageDescArgument& arg) {
  VisitKey<cl_mem>(visitor, ObjectRole::Lookup, arg.MemObjectKey);
}

// A binary that came from a program of the stream is the binary the replay built for that
// program.
inline void Visit(ObjectVisitor& visitor, const ProgramBinariesArgument& arg) {
  for (const GITSKey key : arg.SourcePrograms) {
    VisitKey<cl_program>(visitor, ObjectRole::Lookup, key);
  }
}

inline void Visit(ObjectVisitor& visitor, const KernelArgValueArgument& arg) {
  if (arg.ContentType == KernelArgValueArgument::Content::MemObject) {
    VisitKey<cl_mem>(visitor, ObjectRole::Lookup, arg.Key);
  } else if (arg.ContentType == KernelArgValueArgument::Content::Sampler) {
    VisitKey<cl_sampler>(visitor, ObjectRole::Lookup, arg.Key);
  }
}

} // namespace gits::opencl

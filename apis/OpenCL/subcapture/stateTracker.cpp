// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "stateTracker.h"

#include "commandsAuto.h"
#include "objectVisitor.h"

#include <algorithm>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_set>

namespace gits::opencl {

namespace {

// The objects of a command, in its order.
class ObjectList : public ObjectVisitor {
public:
  struct Entry {
    ObjectRole Role{};
    size_t Type{};
    GITSKey Key{};
  };

  void Object(ObjectRole role, size_t type, GITSKey key) override {
    Entries.push_back({role, type, key});
  }

  void Query(uint64_t param, const InfoQueryArgument& value) override {
    QueryParam = param;
    QueryValue = &value;
  }

  // The first object of `role` and the type `type`, 0 for none.
  GITSKey First(ObjectRole role, size_t type) const {
    for (const Entry& entry : Entries) {
      if (entry.Role == role && entry.Type == type) {
        return entry.Key;
      }
    }
    return 0;
  }

  bool Has(ObjectRole role) const {
    return std::any_of(Entries.begin(), Entries.end(),
                       [role](const Entry& entry) { return entry.Role == role; });
  }

  // The objects the command takes as they are, which have to exist when it runs.
  std::vector<GITSKey> Taken() const {
    std::vector<GITSKey> keys;
    for (const Entry& entry : Entries) {
      if (entry.Role == ObjectRole::Lookup || entry.Role == ObjectRole::Parent) {
        keys.push_back(entry.Key);
      }
    }
    return keys;
  }

  std::vector<Entry> Entries;
  uint64_t QueryParam{};
  const InfoQueryArgument* QueryValue{};
};

constexpr size_t QUEUE = HandleTypeIndex<cl_command_queue>();
constexpr size_t CONTEXT = HandleTypeIndex<cl_context>();
constexpr size_t MEM = HandleTypeIndex<cl_mem>();
constexpr size_t KERNEL = HandleTypeIndex<cl_kernel>();
constexpr size_t PROGRAM = HandleTypeIndex<cl_program>();
constexpr size_t EVENT = HandleTypeIndex<cl_event>();

// A query whose value a later command depends on: one that returned objects the stream may not
// have from elsewhere, such as the devices of a context created from a type, or the binaries of
// a program, which the player keeps to create programs from (ProgramBinariesArgument).
bool IsKeptQuery(CommandId id, uint64_t param, const InfoQueryArgument& value) {
  if (id == CommandId::ID_CLGETPROGRAMINFO &&
      (param == CL_PROGRAM_BINARIES || param == CL_PROGRAM_BINARY_SIZES)) {
    return true;
  }
  return value.HasValue && (value.ContentType == InfoQueryArgument::Content::Handles ||
                            value.ContentType == InfoQueryArgument::Content::ContextProperties);
}

template <typename T>
uint64_t ArgumentIndex(const Command& command) {
  return static_cast<const T&>(command).m_arg_index.Value;
}

// Removes the region of `maps` mapped last at `address`.
void Unmap(std::vector<StateTracker::MappedRegion>& maps, uint64_t address) {
  const auto region = std::find_if(maps.rbegin(), maps.rend(),
                                   [address](const auto& map) { return map.Address == address; });
  if (region != maps.rend()) {
    maps.erase(std::next(region).base());
  }
}

// The keys of the objects that `predicate` holds for, in their order.
template <typename PredicateT>
std::vector<GITSKey> SortedKeys(const std::unordered_map<GITSKey, StateTracker::Object>& objects,
                                PredicateT predicate) {
  std::vector<GITSKey> keys;
  for (const auto& [key, object] : objects) {
    if (predicate(object)) {
      keys.push_back(key);
    }
  }
  std::sort(keys.begin(), keys.end());
  return keys;
}

// Gives `visit` each command that gives `object` its state.
template <typename VisitT>
void ForEachCommand(const StateTracker::Object& object, VisitT&& visit) {
  for (const StreamCommandPtr& kept : object.Commands) {
    visit(kept);
  }
  for (const auto* commands : {&object.Arguments, &object.ExecInfos, &object.Queries}) {
    for (const auto& [index, kept] : *commands) {
      visit(kept);
    }
  }
}

// Whether `command` failed when it was recorded, which changed no object.
bool Failed(const Command& command) {
  const std::optional<cl_int> error = command.GetErrorCode();
  return error && *error != CL_SUCCESS;
}

template <typename T>
GITSKey FirstExportKey(const T& properties) {
  for (const GITSKey key : properties.ExportKeys) {
    if (key != 0) {
      return key;
    }
  }
  return 0;
}

// The key of the export whose handle `command` imports a semaphore or memory from; 0 for none.
GITSKey ImportedExportOf(const Command& command) {
  switch (command.GetId()) {
  case CommandId::ID_CLCREATESEMAPHOREWITHPROPERTIESKHR:
    return FirstExportKey(
        static_cast<const clCreateSemaphoreWithPropertiesKHRCommand&>(command).m_sema_props);
  case CommandId::ID_CLCREATEBUFFERWITHPROPERTIES:
    return FirstExportKey(
        static_cast<const clCreateBufferWithPropertiesCommand&>(command).m_properties);
  case CommandId::ID_CLCREATEIMAGEWITHPROPERTIES:
    return FirstExportKey(
        static_cast<const clCreateImageWithPropertiesCommand&>(command).m_properties);
  case CommandId::ID_CLCREATEBUFFERWITHPROPERTIESINTEL:
    return FirstExportKey(
        static_cast<const clCreateBufferWithPropertiesINTELCommand&>(command).m_properties);
  case CommandId::ID_CLCREATEIMAGEWITHPROPERTIESINTEL:
    return FirstExportKey(
        static_cast<const clCreateImageWithPropertiesINTELCommand&>(command).m_properties);
  default:
    return 0;
  }
}

template <typename T>
const HandleArrayArgument<cl_mem>& MemObjects(const Command& command) {
  return static_cast<const T&>(command).m_mem_objects;
}

} // namespace

void StateTracker::Track(const Command& command, const char* data, uint64_t size) {
  if (Failed(command)) {
    return;
  }
  ObjectList objects;
  VisitObjects(command, objects);
  const CommandId id = command.GetId();
  const bool enqueue = objects.First(ObjectRole::Lookup, QUEUE) != 0;

  auto keep = [&]() {
    if (data == nullptr) {
      throw std::logic_error(std::string("Subcapture: the bytes of ") + command.GetName() +
                             " are not known.");
    }
    auto kept = std::make_shared<StreamCommand>();
    kept->Id = id;
    kept->Key = command.m_Key;
    kept->Data.assign(data, data + size);
    kept->Objects = objects.Taken();
    return StreamCommandPtr(std::move(kept));
  };
  TrackAllocations(command, objects.First(ObjectRole::Lookup, CONTEXT), keep);

  StreamCommandPtr creation;
  for (const ObjectList::Entry& entry : objects.Entries) {
    switch (entry.Role) {
    case ObjectRole::Create: {
      Object& object = m_Objects[entry.Key];
      object = Object{};
      object.Type = entry.Type;
      object.CreatedBy = id;
      object.CreatedAt = command.m_Key;
      object.References = 1;
      object.Context = objects.First(ObjectRole::Lookup, CONTEXT);
      object.Parent = objects.First(ObjectRole::Parent, MEM);
      if (object.Parent == 0 && entry.Type == MEM && !enqueue) {
        // An image made of a buffer or another image, by its description.
        object.Parent = objects.First(ObjectRole::Lookup, MEM);
      }
      if (const auto parent = m_Objects.find(object.Parent);
          object.Context == 0 && parent != m_Objects.end()) {
        object.Context = parent->second.Context;
      }
      if (enqueue) {
        // The event of an enqueued command, which the state restore synthesizes.
        object.Queue = objects.First(ObjectRole::Lookup, QUEUE);
        if (const auto queue = m_Objects.find(object.Queue); queue != m_Objects.end()) {
          object.Context = queue->second.Context;
        }
        break;
      }
      object.UserEvent = id == CommandId::ID_CLCREATEUSEREVENT;
      object.GlObject = GlObjectOf(command);
      object.ImportedExport = ImportedExportOf(command);
      if (id == CommandId::ID_CLCREATEEVENTFROMGLSYNCKHR) {
        // It completed once OpenGL finished; the state restore synthesizes it.
        break;
      }
      if (!creation) {
        creation = keep();
      }
      object.Commands.push_back(creation);
      if (id == CommandId::ID_CLCLONEKERNEL) {
        // A clone gets the arguments the kernel has when it is cloned.
        if (const auto source = m_Objects.find(objects.First(ObjectRole::Lookup, KERNEL));
            source != m_Objects.end()) {
          object.Arguments = source->second.Arguments;
          object.ExecInfos = source->second.ExecInfos;
        }
      }
      break;
    }
    case ObjectRole::Retain: {
      const auto object = m_Objects.find(entry.Key);
      if (object != m_Objects.end() && object->second.IsLive()) {
        ++object->second.References;
      }
      break;
    }
    case ObjectRole::Release:
      Release(entry.Key);
      break;
    default:
      break;
    }
  }
  if (creation || enqueue) {
    if (enqueue) {
      for (const GITSKey event : objects.Taken()) {
        const auto waited = m_Objects.find(event);
        if (waited != m_Objects.end() && waited->second.UserEvent && !waited->second.StatusSet &&
            waited->second.WaitedBy == 0) {
          waited->second.WaitedBy = command.m_Key;
        }
      }
    }
    const auto memory = m_Objects.find(objects.First(ObjectRole::Lookup, MEM));
    auto setPayloads = [&](const HandleArrayArgument<cl_semaphore_khr>& semaphores, bool signaled) {
      for (const GITSKey key : semaphores.Key) {
        if (const auto owner = m_Objects.find(PayloadOwner(key)); owner != m_Objects.end()) {
          owner->second.Signaled = signaled;
          if (signaled) {
            owner->second.Queue = objects.First(ObjectRole::Lookup, QUEUE);
          }
        }
      }
    };
    auto setAcquired = [&](const HandleArrayArgument<cl_mem>& memory, bool acquired) {
      for (const GITSKey key : memory.Key) {
        if (const auto object = m_Objects.find(key); object != m_Objects.end()) {
          object->second.AcquiredOn = acquired ? objects.First(ObjectRole::Lookup, QUEUE) : 0;
        }
      }
    };
    switch (id) {
    case CommandId::ID_CLENQUEUEACQUIREGLOBJECTS:
      setAcquired(MemObjects<clEnqueueAcquireGLObjectsCommand>(command), true);
      break;
    case CommandId::ID_CLENQUEUERELEASEGLOBJECTS:
      setAcquired(MemObjects<clEnqueueReleaseGLObjectsCommand>(command), false);
      break;
    case CommandId::ID_CLENQUEUEACQUIREEXTERNALMEMOBJECTSKHR:
      setAcquired(MemObjects<clEnqueueAcquireExternalMemObjectsKHRCommand>(command), true);
      break;
    case CommandId::ID_CLENQUEUERELEASEEXTERNALMEMOBJECTSKHR:
      setAcquired(MemObjects<clEnqueueReleaseExternalMemObjectsKHRCommand>(command), false);
      break;
    case CommandId::ID_CLENQUEUESIGNALSEMAPHORESKHR:
      setPayloads(static_cast<const clEnqueueSignalSemaphoresKHRCommand&>(command).m_sema_objects,
                  true);
      break;
    case CommandId::ID_CLENQUEUEWAITSEMAPHORESKHR:
      setPayloads(static_cast<const clEnqueueWaitSemaphoresKHRCommand&>(command).m_sema_objects,
                  false);
      break;
    case CommandId::ID_CLENQUEUEMAPBUFFER:
      if (memory != m_Objects.end()) {
        const auto& map = static_cast<const clEnqueueMapBufferCommand&>(command);
        memory->second.Maps.push_back(
            {map.m_Return.Value, std::make_shared<clEnqueueMapBufferCommand>(map)});
      }
      break;
    case CommandId::ID_CLENQUEUEMAPIMAGE:
      if (memory != m_Objects.end()) {
        const auto& map = static_cast<const clEnqueueMapImageCommand&>(command);
        memory->second.Maps.push_back(
            {map.m_Return.Value, std::make_shared<clEnqueueMapImageCommand>(map)});
      }
      break;
    case CommandId::ID_CLENQUEUEUNMAPMEMOBJECT:
      if (memory != m_Objects.end()) {
        Unmap(memory->second.Maps,
              static_cast<const clEnqueueUnmapMemObjectCommand&>(command).m_mapped_ptr.Value);
      }
      break;
    default:
      break;
    }
    if (!m_RangeStarted) {
      if (const auto program = m_Objects.find(ProgramOf(EnqueuedKernel(command)));
          program != m_Objects.end()) {
        program->second.LaunchedBeforeRange = true;
      }
    }
    Compact();
    return;
  }

  // clGetGLContextInfoKHR returns the devices of an OpenGL context, as clGetDeviceIDs does.
  if (objects.Has(ObjectRole::Get) || id == CommandId::ID_CLGETEXTENSIONFUNCTIONADDRESS ||
      id == CommandId::ID_CLGETEXTENSIONFUNCTIONADDRESSFORPLATFORM ||
      id == CommandId::ID_CLGETGLCONTEXTINFOKHR) {
    m_Commands.push_back(keep());
    return;
  }

  // The object a command that changes an object changes is the first it takes.
  const GITSKey changed = objects.Entries.empty() ? 0 : objects.Entries.front().Key;
  const auto found = m_Objects.find(changed);
  if (found == m_Objects.end()) {
    return;
  }
  Object& object = found->second;
  switch (id) {
  case CommandId::ID_CLBUILDPROGRAM:
  case CommandId::ID_CLCOMPILEPROGRAM:
  case CommandId::ID_CLSETPROGRAMSPECIALIZATIONCONSTANT:
    object.Commands.push_back(keep());
    break;
  case CommandId::ID_CLSETKERNELARG:
    object.Arguments[ArgumentIndex<clSetKernelArgCommand>(command)] = keep();
    break;
  case CommandId::ID_CLSETKERNELARGSVMPOINTER:
    object.Arguments[ArgumentIndex<clSetKernelArgSVMPointerCommand>(command)] = keep();
    break;
  case CommandId::ID_CLSETKERNELARGMEMPOINTERINTEL:
    object.Arguments[ArgumentIndex<clSetKernelArgMemPointerINTELCommand>(command)] = keep();
    break;
  case CommandId::ID_CLSETKERNELEXECINFO:
    object.ExecInfos[static_cast<const clSetKernelExecInfoCommand&>(command).m_param_name.Value] =
        keep();
    break;
  case CommandId::ID_CLSETUSEREVENTSTATUS:
    object.Commands.push_back(keep());
    object.StatusSet = true;
    object.WaitedBy = 0;
    break;
  case CommandId::ID_CLGETSEMAPHOREHANDLEFORTYPEKHR:
    // The player keeps the handle by the key of the command, which the importers name.
    object.Commands.push_back(keep());
    object.Exports.push_back(command.m_Key);
    m_SemaphoreExports[command.m_Key] = changed;
    break;
  default:
    // The state restore synthesizes events after the commands it writes again.
    if (object.Type != EVENT && objects.QueryValue != nullptr &&
        IsKeptQuery(id, objects.QueryParam, *objects.QueryValue)) {
      object.Queries[objects.QueryParam] = keep();
    }
    break;
  }
}

template <typename KeepT>
void StateTracker::TrackAllocations(const Command& command, GITSKey context, KeepT&& keep) {
  auto allocated = [&](const auto& alloc) {
    if (alloc.m_Return.Value != 0) {
      m_Allocations[alloc.m_Return.Value] = {alloc.m_size.Value, context, keep(), {}};
    }
  };
  switch (command.GetId()) {
  case CommandId::ID_CLSVMALLOC:
    allocated(static_cast<const clSVMAllocCommand&>(command));
    break;
  case CommandId::ID_CLHOSTMEMALLOCINTEL:
    allocated(static_cast<const clHostMemAllocINTELCommand&>(command));
    break;
  case CommandId::ID_CLDEVICEMEMALLOCINTEL:
    allocated(static_cast<const clDeviceMemAllocINTELCommand&>(command));
    break;
  case CommandId::ID_CLSHAREDMEMALLOCINTEL:
    allocated(static_cast<const clSharedMemAllocINTELCommand&>(command));
    break;
  case CommandId::ID_CLSVMFREE:
    Freed(static_cast<const clSVMFreeCommand&>(command).m_svm_pointer.Value);
    break;
  case CommandId::ID_CLMEMFREEINTEL:
    Freed(static_cast<const clMemFreeINTELCommand&>(command).m_ptr.Value);
    break;
  case CommandId::ID_CLMEMBLOCKINGFREEINTEL:
    Freed(static_cast<const clMemBlockingFreeINTELCommand&>(command).m_ptr.Value);
    break;
  case CommandId::ID_CLENQUEUESVMFREE:
    for (const uint64_t address :
         static_cast<const clEnqueueSVMFreeCommand&>(command).m_svm_pointers.Value) {
      Freed(address);
    }
    break;
  case CommandId::ID_CLENQUEUESVMMAP: {
    const auto& map = static_cast<const clEnqueueSVMMapCommand&>(command);
    if (Allocation* allocation = AllocationOf(map.m_svm_ptr.Value)) {
      allocation->Maps.push_back(
          {map.m_svm_ptr.Value, std::make_shared<clEnqueueSVMMapCommand>(map)});
    }
    break;
  }
  case CommandId::ID_CLENQUEUESVMUNMAP: {
    const uint64_t address = static_cast<const clEnqueueSVMUnmapCommand&>(command).m_svm_ptr.Value;
    if (Allocation* allocation = AllocationOf(address)) {
      Unmap(allocation->Maps, address);
    }
    break;
  }
  default:
    break;
  }
}

void StateTracker::Freed(uint64_t address) {
  m_Allocations.erase(address);
}

StateTracker::Allocation* StateTracker::AllocationOf(uint64_t address) {
  auto allocation = m_Allocations.upper_bound(address);
  if (allocation == m_Allocations.begin()) {
    return nullptr;
  }
  --allocation;
  return address - allocation->first < std::max<uint64_t>(allocation->second.Size, 1)
             ? &allocation->second
             : nullptr;
}

std::vector<GITSKey> StateTracker::Roots() const {
  std::vector<GITSKey> keys;
  for (const auto& [key, object] : m_Objects) {
    if (object.IsLive()) {
      keys.push_back(key);
    }
  }
  for (const auto& [address, allocation] : m_Allocations) {
    for (const GITSKey key : allocation.AllocatedBy->Objects) {
      if (m_Objects.contains(key)) {
        keys.push_back(key);
      }
    }
  }
  std::sort(keys.begin(), keys.end());
  keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
  return keys;
}

bool StateTracker::Object::IsImage() const {
  switch (CreatedBy) {
  case CommandId::ID_CLCREATEIMAGE:
  case CommandId::ID_CLCREATEIMAGEWITHPROPERTIES:
  case CommandId::ID_CLCREATEIMAGE2D:
  case CommandId::ID_CLCREATEIMAGE3D:
  case CommandId::ID_CLCREATEIMAGEWITHPROPERTIESINTEL:
    return true;
  default:
    return false;
  }
}

bool StateTracker::Object::IsShared() const {
  return GlObject.Api != stream::StreamHeader::Api::API_NOT_SET ||
         (Type == MEM && ImportedExport != 0);
}

std::vector<GITSKey> StateTracker::Uses(const Command& command) const {
  ObjectList objects;
  VisitObjects(command, objects);
  std::vector<GITSKey> used;
  std::unordered_set<GITSKey> seen;
  auto use = [&](GITSKey key) {
    if (seen.insert(key).second) {
      used.push_back(key);
    }
  };
  for (const GITSKey key : objects.Taken()) {
    use(key);
  }
  const bool enqueue = objects.First(ObjectRole::Lookup, QUEUE) != 0;
  for (size_t i = 0; i < used.size(); ++i) {
    const auto object = m_Objects.find(used[i]);
    if (object == m_Objects.end()) {
      continue;
    }
    if (object->second.Parent != 0) {
      use(object->second.Parent);
    }
    if (enqueue && object->second.Type == KERNEL) {
      for (const auto& [index, argument] : object->second.Arguments) {
        for (const GITSKey key : argument->Objects) {
          use(key);
        }
      }
    }
  }
  std::sort(used.begin(), used.end());
  return used;
}

void StateTracker::MarkRangeStart() {
  for (auto& [key, object] : m_Objects) {
    object.BeforeRange = true;
  }
  m_RangeStarted = true;
}

GITSKey StateTracker::EnqueuedKernel(const Command& command) {
  switch (command.GetId()) {
  case CommandId::ID_CLENQUEUENDRANGEKERNEL:
    return static_cast<const clEnqueueNDRangeKernelCommand&>(command).m_kernel.Key;
  case CommandId::ID_CLENQUEUETASK:
    return static_cast<const clEnqueueTaskCommand&>(command).m_kernel.Key;
  default:
    return 0;
  }
}

GITSKey StateTracker::ProgramOf(GITSKey kernel) const {
  std::unordered_set<GITSKey> seen;
  for (GITSKey key = kernel; key != 0 && seen.insert(key).second;) {
    const auto object = m_Objects.find(key);
    if (object == m_Objects.end() || object->second.Commands.empty()) {
      return 0;
    }
    key = 0;
    for (const GITSKey taken : object->second.Commands.front()->Objects) {
      const auto found = m_Objects.find(taken);
      if (found == m_Objects.end()) {
        continue;
      }
      if (found->second.Type == PROGRAM) {
        return taken;
      }
      if (found->second.Type == KERNEL) {
        key = taken;
      }
    }
  }
  return 0;
}

std::vector<GITSKey> StateTracker::Mapped() const {
  return SortedKeys(m_Objects, [](const Object& object) { return !object.Maps.empty(); });
}

void StateTracker::Release(GITSKey key) {
  const auto object = m_Objects.find(key);
  if (object == m_Objects.end() || !object->second.IsLive()) {
    return;
  }
  if (--object->second.References == 0) {
    ++m_Released;
  }
}

void StateTracker::Compact() {
  if (m_Released < 1024 || m_Released < m_Objects.size() - m_Released) {
    return;
  }
  std::vector<GITSKey> kept = PendingUserEvents();
  for (const GITSKey key : Roots()) {
    kept.push_back(key);
  }
  const std::vector<GITSKey> needed = Needed(std::move(kept));
  const std::unordered_set<GITSKey> keep(needed.begin(), needed.end());
  std::erase_if(m_Objects, [&keep](const auto& entry) { return !keep.contains(entry.first); });
  m_Released = 0;
  for (const auto& [key, object] : m_Objects) {
    m_Released += object.IsLive() ? 0 : 1;
  }
}

std::vector<GITSKey> StateTracker::Needed(std::vector<GITSKey> keys) const {
  std::unordered_set<GITSKey> seen(keys.begin(), keys.end());
  std::vector<GITSKey> pending = keys;
  auto need = [&](GITSKey key) {
    if (m_Objects.contains(key) && seen.insert(key).second) {
      keys.push_back(key);
      pending.push_back(key);
    }
  };
  while (!pending.empty()) {
    const GITSKey key = pending.back();
    pending.pop_back();
    const auto object = m_Objects.find(key);
    if (object == m_Objects.end()) {
      continue;
    }
    // A semaphore that imported a payload needs the semaphore that exported it.
    const GITSKey owner = object->second.ImportedExport != 0 ? PayloadOwner(key) : 0;
    for (const GITSKey other : {object->second.Parent, owner}) {
      if (other != 0) {
        need(other);
      }
    }
    ForEachCommand(object->second, [&](const StreamCommandPtr& kept) {
      for (const GITSKey taken : kept->Objects) {
        need(taken);
      }
    });
  }
  return keys;
}

StateTracker::RestorePlan StateTracker::Plan() const {
  RestorePlan plan;
  std::vector<GITSKey> needed = Needed(Roots());
  std::sort(needed.begin(), needed.end());
  std::set<const StreamCommand*> written;
  auto write = [&](const StreamCommandPtr& kept) {
    if (written.insert(kept.get()).second) {
      plan.Commands.push_back(kept);
    }
  };
  for (const auto& kept : m_Commands) {
    write(kept);
  }
  for (const auto& [address, allocation] : m_Allocations) {
    write(allocation.AllocatedBy);
  }
  for (const GITSKey key : needed) {
    const Object& object = m_Objects.at(key);
    (object.IsLive() ? plan.Live : plan.Released).push_back(key);
    ForEachCommand(object, write);
  }
  std::stable_sort(plan.Commands.begin(), plan.Commands.end(),
                   [](const StreamCommandPtr& left, const StreamCommandPtr& right) {
                     return left->Key < right->Key;
                   });
  return plan;
}

const StateTracker::Object* StateTracker::Find(GITSKey key) const {
  const auto object = m_Objects.find(key);
  return object != m_Objects.end() ? &object->second : nullptr;
}

std::vector<GITSKey> StateTracker::Live(size_t type) const {
  return SortedKeys(
      m_Objects, [type](const Object& object) { return object.Type == type && object.IsLive(); });
}

std::vector<GITSKey> StateTracker::ContentsOwners() const {
  std::vector<GITSKey> keys = Live(MEM);
  std::erase_if(keys, [&](GITSKey key) {
    for (const Object* owner = Find(Find(key)->Parent); owner != nullptr;
         owner = Find(owner->Parent)) {
      if (owner->IsLive()) {
        return true;
      }
    }
    return false;
  });
  return keys;
}

std::vector<GITSKey> StateTracker::Acquired() const {
  return SortedKeys(m_Objects, [](const Object& object) { return object.AcquiredOn != 0; });
}

stream::ObjectId StateTracker::GlObjectOf(const Command& command) {
  using stream::OpenGLObjectKind;
  switch (command.GetId()) {
  case CommandId::ID_CLCREATEFROMGLBUFFER:
    return stream::MakeObjectId(
        OpenGLObjectKind::Buffer,
        static_cast<const clCreateFromGLBufferCommand&>(command).m_bufobj.Key);
  case CommandId::ID_CLCREATEFROMGLTEXTURE:
    return stream::MakeObjectId(
        OpenGLObjectKind::Texture,
        static_cast<const clCreateFromGLTextureCommand&>(command).m_texture.Key);
  case CommandId::ID_CLCREATEFROMGLTEXTURE2D:
    return stream::MakeObjectId(
        OpenGLObjectKind::Texture,
        static_cast<const clCreateFromGLTexture2DCommand&>(command).m_texture.Key);
  case CommandId::ID_CLCREATEFROMGLTEXTURE3D:
    return stream::MakeObjectId(
        OpenGLObjectKind::Texture,
        static_cast<const clCreateFromGLTexture3DCommand&>(command).m_texture.Key);
  case CommandId::ID_CLCREATEFROMGLRENDERBUFFER:
    return stream::MakeObjectId(
        OpenGLObjectKind::Renderbuffer,
        static_cast<const clCreateFromGLRenderbufferCommand&>(command).m_renderbuffer.Key);
  default:
    return {};
  }
}

GITSKey StateTracker::PayloadOwner(GITSKey key) const {
  const Object* semaphore = Find(key);
  if (semaphore == nullptr || semaphore->ImportedExport == 0) {
    return semaphore != nullptr ? key : 0;
  }
  const auto exporter = m_SemaphoreExports.find(semaphore->ImportedExport);
  return exporter != m_SemaphoreExports.end() ? exporter->second : 0;
}

std::vector<GITSKey> StateTracker::PendingUserEvents() const {
  return SortedKeys(m_Objects, [](const Object& object) { return object.WaitedBy != 0; });
}

size_t StateTracker::ReleasedCount() const {
  return m_Released;
}

} // namespace gits::opencl

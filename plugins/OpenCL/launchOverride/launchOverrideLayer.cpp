// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "launchOverrideLayer.h"

#include "log.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <stdexcept>

namespace gits::opencl {

namespace {

std::string Trim(const std::string& text) {
  const size_t begin = text.find_first_not_of(" \t");
  if (begin == std::string::npos) {
    return {};
  }
  return text.substr(begin, text.find_last_not_of(" \t") - begin + 1);
}

std::string Describe(const ArrayArgument<uint64_t>& size) {
  if (!size.HasValue) {
    return "null";
  }
  std::string text;
  for (const uint64_t value : size.Data) {
    text += (text.empty() ? "" : "x") + std::to_string(value);
  }
  return text;
}

} // namespace

WorkSizeOverride ParseWorkSize(const std::string& text, bool allowNull) {
  WorkSizeOverride workSize;
  const std::string trimmed = Trim(text);
  if (trimmed.empty()) {
    return workSize;
  }
  workSize.Set = true;
  if (trimmed == "null") {
    if (!allowNull) {
      throw std::invalid_argument("a global work size cannot be null");
    }
    workSize.Null = true;
    return workSize;
  }
  size_t begin = 0;
  while (begin <= trimmed.size()) {
    const size_t end = std::min(trimmed.find(',', begin), trimmed.size());
    const std::string item = Trim(trimmed.substr(begin, end - begin));
    if (item.empty() ||
        !std::all_of(item.begin(), item.end(), [](unsigned char c) { return std::isdigit(c); })) {
      throw std::invalid_argument("'" + text + "' is not a work size such as 64 or 256,4");
    }
    const uint64_t size = std::stoull(item);
    if (size == 0) {
      throw std::invalid_argument("'" + text + "' has a work size of 0");
    }
    workSize.Sizes.push_back(size);
    begin = end + 1;
  }
  return workSize;
}

bool ApplyWorkSize(const WorkSizeOverride& workSize,
                   uint32_t dimensions,
                   ArrayArgument<uint64_t>& size) {
  if (!workSize.Set) {
    return true;
  }
  if (workSize.Null) {
    size.HasValue = false;
    size.Data.clear();
    return true;
  }
  if (workSize.Sizes.size() == 1) {
    size.HasValue = true;
    size.Data.assign(dimensions, workSize.Sizes[0]);
    return true;
  }
  if (!size.HasValue && workSize.Sizes.size() < dimensions) {
    return false;
  }
  size.HasValue = true;
  size.Data.resize(dimensions);
  for (size_t i = 0; i < dimensions && i < workSize.Sizes.size(); ++i) {
    size.Data[i] = workSize.Sizes[i];
  }
  return true;
}

LaunchOverrideLayer::LaunchOverrideLayer(const LaunchOverrideConfig& config,
                                         const PluginDriverFunctions& driver,
                                         bool execute)
    : Layer("LaunchOverridePlugin"),
      m_Driver(driver),
      m_Execute(execute),
      m_SkipLaunches(config.SkipLaunches),
      m_WorkSizeLaunches(config.WorkSizeLaunches),
      m_GlobalWorkSize(ParseWorkSize(config.GlobalWorkSize, false)),
      m_LocalWorkSize(ParseWorkSize(config.LocalWorkSize, true)) {}

void LaunchOverrideLayer::Pre(clEnqueueNDRangeKernelCommand& command) {
  uint64_t launch = 0;
  {
    std::lock_guard<std::mutex> lock(m_Mutex);
    launch = m_LaunchCounter.Count(command.GetId());
  }
  if (!m_Execute) {
    return;
  }
  if (m_SkipLaunches[launch]) {
    command.m_Skip = true;
    LOG_INFO << "LaunchOverride - launch " << launch << " (command " << command.m_Key << ", kernel "
             << KernelName(command.m_kernel.Value) << ") skipped: a marker takes its place";
    return;
  }
  if (!m_WorkSizeLaunches[launch] || (!m_GlobalWorkSize.Set && !m_LocalWorkSize.Set)) {
    return;
  }
  const uint32_t dimensions = command.m_work_dim.Value;
  const std::string global = Describe(command.m_global_work_size);
  const std::string local = Describe(command.m_local_work_size);
  ArrayArgument<uint64_t> newGlobal = command.m_global_work_size;
  ArrayArgument<uint64_t> newLocal = command.m_local_work_size;
  if (!ApplyWorkSize(m_GlobalWorkSize, dimensions, newGlobal) ||
      !ApplyWorkSize(m_LocalWorkSize, dimensions, newLocal)) {
    LOG_WARNING << "LaunchOverride - launch " << launch << " (command " << command.m_Key << ") has "
                << dimensions << " dimensions and no recorded size for those the "
                << "configured work sizes leave out; its work sizes are not changed";
    return;
  }
  command.m_global_work_size = std::move(newGlobal);
  command.m_local_work_size = std::move(newLocal);
  LOG_INFO << "LaunchOverride - launch " << launch << " (command " << command.m_Key << ", kernel "
           << KernelName(command.m_kernel.Value) << "): global work size " << global << " -> "
           << Describe(command.m_global_work_size) << ", local work size " << local << " -> "
           << Describe(command.m_local_work_size);
}

std::string LaunchOverrideLayer::KernelName(cl_kernel kernel) const {
  size_t size = 0;
  if (m_Driver.clGetKernelInfo == nullptr ||
      m_Driver.clGetKernelInfo(kernel, CL_KERNEL_FUNCTION_NAME, 0, nullptr, &size) != CL_SUCCESS ||
      size == 0) {
    return "?";
  }
  std::string name(size, '\0');
  if (m_Driver.clGetKernelInfo(kernel, CL_KERNEL_FUNCTION_NAME, size, name.data(), nullptr) !=
      CL_SUCCESS) {
    return "?";
  }
  name.resize(std::strlen(name.c_str()));
  return name;
}

} // namespace gits::opencl

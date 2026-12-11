// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "launchRange.h"

#include <cctype>
#include <optional>
#include <stdexcept>

namespace gits::opencl {

namespace {

// The number `text` is all digits of, if it is a number from 1 up that fits.
std::optional<uint64_t> LaunchNumber(const std::string& text) {
  if (text.empty() || text.size() > 19) {
    return std::nullopt;
  }
  uint64_t number = 0;
  for (const char digit : text) {
    if (!std::isdigit(static_cast<unsigned char>(digit))) {
      return std::nullopt;
    }
    number = number * 10 + static_cast<uint64_t>(digit - '0');
  }
  if (number == 0) {
    return std::nullopt;
  }
  return number;
}

} // namespace

LaunchRange LaunchRange::Parse(const std::string& text) {
  const size_t dash = text.find('-');
  const std::optional<uint64_t> first = LaunchNumber(text.substr(0, dash));
  const std::optional<uint64_t> last =
      dash == std::string::npos ? first : LaunchNumber(text.substr(dash + 1));
  if (!first || !last || *last < *first) {
    throw std::invalid_argument("Common.Player.Subcapture.OpenCL.Launches is '" + text +
                                "'; it takes a launch 'N' or a range of launches 'N-M', "
                                "numbered from 1, with M not below N.");
  }
  return {*first, *last};
}

std::optional<LaunchRange> LaunchRangeToSubcapture(const SubcaptureSettings& settings) {
  if (!settings.Enabled) {
    return std::nullopt;
  }
  if (settings.OtherApis) {
    if (!settings.Launches.empty()) {
      throw std::invalid_argument(
          "Common.Player.Subcapture.OpenCL.Launches is set, but the stream holds the commands "
          "of another API besides OpenCL. Ranges of launches are supported only in streams "
          "with OpenCL only.");
    }
    throw std::invalid_argument(
        "Common.Player.Subcapture is enabled, but the stream holds OpenCL commands and those "
        "of another API. The subcapture of such a stream does not hold its OpenCL commands "
        "yet, so it would replay differently. Subcapture a stream recorded with one API.");
  }
  if (!settings.Frames.empty()) {
    throw std::invalid_argument(
        "Common.Player.Subcapture.Frames is set, but the stream holds OpenCL commands only, "
        "which have no frames. Set Common.Player.Subcapture.OpenCL.Launches to a range of "
        "kernel launches instead, and leave Frames empty.");
  }
  if (settings.Launches.empty()) {
    throw std::invalid_argument(
        "Common.Player.Subcapture is enabled, but Common.Player.Subcapture.OpenCL.Launches, "
        "the range of kernel launches to subcapture, is empty.");
  }
  const LaunchRange range = LaunchRange::Parse(settings.Launches);
  if (!settings.Execute) {
    throw std::invalid_argument(
        "Common.Player.Subcapture needs the OpenCL commands executed to read the state the "
        "range starts with back; set Common.Player.Execute to true.");
  }
  return range;
}

} // namespace gits::opencl

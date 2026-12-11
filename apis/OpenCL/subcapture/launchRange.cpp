// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "launchRange.h"

#include <cctype>
#include <limits>
#include <optional>
#include <stdexcept>
#include <utility>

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

// The ends of the range `text` of the option `option`, which counts `one` and `many`, up to
// `max`; throws for a text that is not a range.
std::pair<uint64_t, uint64_t> ParseRange(
    const std::string& text, const char* option, const char* one, const char* many, uint64_t max) {
  const size_t dash = text.find('-');
  const std::optional<uint64_t> first = LaunchNumber(text.substr(0, dash));
  const std::optional<uint64_t> last =
      dash == std::string::npos ? first : LaunchNumber(text.substr(dash + 1));
  if (!first || !last || *last < *first || *last > max) {
    throw std::invalid_argument(std::string(option) + " is '" + text + "'; it takes a " + one +
                                " 'N' or a range of " + many +
                                " 'N-M', numbered from 1, with M not below N.");
  }
  return {*first, *last};
}

void CheckExecute(const SubcaptureSettings& settings) {
  if (!settings.Execute) {
    throw std::invalid_argument(
        "Common.Player.Subcapture needs the OpenCL commands executed to read the state the "
        "range starts with back; set Common.Player.Execute to true.");
  }
}

} // namespace

LaunchRange LaunchRange::Parse(const std::string& text) {
  const auto [first, last] = ParseRange(text, "Common.Player.Subcapture.OpenCL.Launches", "launch",
                                        "launches", std::numeric_limits<uint64_t>::max());
  return {first, last};
}

FrameRange FrameRange::Parse(const std::string& text) {
  const auto [first, last] = ParseRange(text, "Common.Player.Subcapture.Frames", "frame", "frames",
                                        std::numeric_limits<uint32_t>::max());
  return {static_cast<uint32_t>(first), static_cast<uint32_t>(last)};
}

std::optional<LaunchRange> LaunchRangeToSubcapture(const SubcaptureSettings& settings) {
  if (!settings.Enabled) {
    return std::nullopt;
  }
  if (settings.OtherApis && settings.Launches.empty()) {
    return std::nullopt;
  }
  if (settings.OtherApis && !settings.Frames.empty()) {
    throw std::invalid_argument(
        "Common.Player.Subcapture.Frames and Common.Player.Subcapture.OpenCL.Launches are both "
        "set. A stream shared with another API is cut either by the frames of that API or by a "
        "range of kernel launches; set only one of them.");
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
  CheckExecute(settings);
  return range;
}

std::optional<FrameRange> FrameRangeToSubcapture(const SubcaptureSettings& settings) {
  if (!settings.Enabled || !settings.OtherApis || !settings.Launches.empty()) {
    return std::nullopt;
  }
  if (settings.Frames.empty()) {
    throw std::invalid_argument(
        "Common.Player.Subcapture is enabled, but neither Common.Player.Subcapture.Frames, the "
        "range of frames to subcapture, nor Common.Player.Subcapture.OpenCL.Launches, the range "
        "of kernel launches, is set. A stream shared with another API is cut by the frames of "
        "that API or by a range of kernel launches.");
  }
  const FrameRange range = FrameRange::Parse(settings.Frames);
  CheckExecute(settings);
  return range;
}

} // namespace gits::opencl

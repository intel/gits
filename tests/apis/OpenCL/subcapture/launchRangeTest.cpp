// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "launchNumbering.h"
#include "launchRange.h"

#include <catch2/catch_test_macros.hpp>

#include <stdexcept>
#include <string>

// Tests the range of launches a subcapture keeps and the numbers of the launches.

namespace gits::opencl {

namespace {

bool Refused(const std::string& text) {
  try {
    LaunchRange::Parse(text);
  } catch (const std::invalid_argument& error) {
    return std::string(error.what()).find("Common.Player.Subcapture.OpenCL.Launches") !=
           std::string::npos;
  }
  return false;
}

TEST_CASE("OpenCL launch range: ranges", "[OpenCL][launchRange]") {
  const LaunchRange single = LaunchRange::Parse("3");
  UNSCOPED_INFO("a launch is a range of one");
  CHECK((single.First == 3 && single.Last == 3));
  UNSCOPED_INFO("a range of one has its launch only");
  CHECK((single.Contains(3) && !single.Contains(2) && !single.Contains(4)));
  const LaunchRange range = LaunchRange::Parse("2-5");
  UNSCOPED_INFO("a range has both ends");
  CHECK((range.First == 2 && range.Last == 5 && range.Contains(2) && range.Contains(5) &&
         !range.Contains(6)));
  for (const char* text :
       {"", "0", "0-2", "5-3", "-3", "3-", "a", "1-b", "1 - 2", "+", "99999999999999999999"}) {
    UNSCOPED_INFO(("the range '" + std::string(text) + "' is refused naming the option").c_str());
    CHECK(Refused(text));
  }
}

TEST_CASE("OpenCL launch range: launch numbers", "[OpenCL][launchRange]") {
  LaunchCounter counter;
  UNSCOPED_INFO("a command that is not a launch takes no number");
  CHECK((counter.Count(CommandId::ID_CLENQUEUETASK) == 0 &&
         counter.Count(CommandId::ID_CLFINISH) == 0));
  UNSCOPED_INFO("launches are numbered from 1");
  CHECK((counter.Count(CommandId::ID_CLENQUEUENDRANGEKERNEL) == 1 &&
         counter.Count(CommandId::ID_CLENQUEUENDRANGEKERNEL) == 2 && counter.Launches() == 2));
}

// Whether the settings are refused with a message that holds `option`.
bool SettingsRefused(const SubcaptureSettings& settings, const std::string& option) {
  try {
    LaunchRangeToSubcapture(settings);
    FrameRangeToSubcapture(settings);
  } catch (const std::invalid_argument& error) {
    return std::string(error.what()).find(option) != std::string::npos;
  }
  return false;
}

TEST_CASE("OpenCL launch range: settings", "[OpenCL][launchRange]") {
  SubcaptureSettings settings{true, "", "2-3", true, false};
  const std::optional<LaunchRange> range = LaunchRangeToSubcapture(settings);
  UNSCOPED_INFO("a range of launches of a stream with OpenCL only is subcaptured");
  CHECK((range && range->First == 2 && range->Last == 3));
  UNSCOPED_INFO("nothing is subcaptured when subcapture is off");
  CHECK(!LaunchRangeToSubcapture({false, "1", "x", false, true}));
  UNSCOPED_INFO("frames of a stream with OpenCL only are refused naming Launches");
  CHECK(SettingsRefused({true, "1", "", true, false}, "OpenCL.Launches"));
  UNSCOPED_INFO("frames and launches together are refused");
  CHECK(SettingsRefused({true, "1", "1", true, false}, "leave Frames empty"));
  UNSCOPED_INFO("no range is refused");
  CHECK(SettingsRefused({true, "", "", true, false}, "is empty"));
  const SubcaptureSettings sharedLaunches{true, "", "3-4", true, true};
  const std::optional<LaunchRange> launches = LaunchRangeToSubcapture(sharedLaunches);
  UNSCOPED_INFO("launches of a stream with another API are subcaptured, not by frames");
  CHECK((launches && launches->First == 3 && launches->Last == 4 &&
         !FrameRangeToSubcapture(sharedLaunches)));
  UNSCOPED_INFO("launches and frames of a stream with another API are refused");
  CHECK(SettingsRefused({true, "2", "1", true, true}, "set only one"));
  UNSCOPED_INFO("a stream with another API without a range is refused");
  CHECK(SettingsRefused({true, "", "", true, true}, "Subcapture.Frames, the range"));
  UNSCOPED_INFO("launches of a stream with another API without executing the commands are refused");
  CHECK(SettingsRefused({true, "", "1", false, true}, "Common.Player.Execute"));
  UNSCOPED_INFO("a subcapture without executing the commands is refused");
  CHECK((SettingsRefused({true, "", "1", false, false}, "Common.Player.Execute") &&
         SettingsRefused({true, "2", "", false, true}, "Common.Player.Execute")));
  UNSCOPED_INFO("invalid frames are refused naming the option");
  CHECK(SettingsRefused({true, "3-2", "", true, true}, "Common.Player.Subcapture.Frames is"));

  const SubcaptureSettings shared{true, "2-4", "", true, true};
  const std::optional<FrameRange> frames = FrameRangeToSubcapture(shared);
  UNSCOPED_INFO("frames of a stream with another API are subcaptured");
  CHECK((!LaunchRangeToSubcapture(shared) && frames && frames->First == 2 && frames->Last == 4));
  UNSCOPED_INFO("a stream with OpenCL only has no frames to subcapture");
  CHECK(!FrameRangeToSubcapture({true, "", "2", true, false}));
  UNSCOPED_INFO("no frames are subcaptured when subcapture is off");
  CHECK(!FrameRangeToSubcapture({false, "2", "", true, true}));
}

} // namespace
} // namespace gits::opencl

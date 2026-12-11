// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "launchNumbering.h"
#include "launchRange.h"

#include <iostream>
#include <stdexcept>
#include <string>

// Tests the range of launches a subcapture keeps and the numbers of the launches.

namespace gits::opencl {

namespace {

unsigned g_Failures = 0;

void Check(const char* what, bool passed) {
  if (!passed) {
    ++g_Failures;
    std::cout << "FAILED: " << what << std::endl;
  }
}

bool Refused(const std::string& text) {
  try {
    LaunchRange::Parse(text);
  } catch (const std::invalid_argument& error) {
    return std::string(error.what()).find("Common.Player.Subcapture.OpenCL.Launches") !=
           std::string::npos;
  }
  return false;
}

void TestRanges() {
  const LaunchRange single = LaunchRange::Parse("3");
  Check("a launch is a range of one", single.First == 3 && single.Last == 3);
  Check("a range of one has its launch only",
        single.Contains(3) && !single.Contains(2) && !single.Contains(4));
  const LaunchRange range = LaunchRange::Parse("2-5");
  Check("a range has both ends", range.First == 2 && range.Last == 5 && range.Contains(2) &&
                                     range.Contains(5) && !range.Contains(6));
  for (const char* text :
       {"", "0", "0-2", "5-3", "-3", "3-", "a", "1-b", "1 - 2", "+", "99999999999999999999"}) {
    Check(("the range '" + std::string(text) + "' is refused naming the option").c_str(),
          Refused(text));
  }
}

void TestLaunchNumbers() {
  LaunchCounter counter;
  Check("a command that is not a launch takes no number",
        counter.Count(CommandId::ID_CLENQUEUETASK) == 0 &&
            counter.Count(CommandId::ID_CLFINISH) == 0);
  Check("launches are numbered from 1",
        counter.Count(CommandId::ID_CLENQUEUENDRANGEKERNEL) == 1 &&
            counter.Count(CommandId::ID_CLENQUEUENDRANGEKERNEL) == 2 && counter.Launches() == 2);
}

// Whether the settings are refused with a message that holds `option`.
bool SettingsRefused(const SubcaptureSettings& settings, const std::string& option) {
  try {
    LaunchRangeToSubcapture(settings);
  } catch (const std::invalid_argument& error) {
    return std::string(error.what()).find(option) != std::string::npos;
  }
  return false;
}

void TestSettings() {
  SubcaptureSettings settings{true, "", "2-3", true, false};
  const std::optional<LaunchRange> range = LaunchRangeToSubcapture(settings);
  Check("a range of launches of a stream with OpenCL only is subcaptured",
        range && range->First == 2 && range->Last == 3);
  Check("nothing is subcaptured when subcapture is off",
        !LaunchRangeToSubcapture({false, "1", "x", false, true}));
  Check("frames of a stream with OpenCL only are refused naming Launches",
        SettingsRefused({true, "1", "", true, false}, "OpenCL.Launches"));
  Check("frames and launches together are refused",
        SettingsRefused({true, "1", "1", true, false}, "leave Frames empty"));
  Check("no range is refused", SettingsRefused({true, "", "", true, false}, "is empty"));
  Check("launches of a stream with another API are refused",
        SettingsRefused({true, "", "1", true, true}, "OpenCL only"));
  Check("frames of a stream with another API are refused",
        SettingsRefused({true, "1", "", true, true}, "recorded with one API"));
  Check("a subcapture without executing the commands is refused",
        SettingsRefused({true, "", "1", false, false}, "Common.Player.Execute"));
}

} // namespace
} // namespace gits::opencl

int main() {
  using namespace gits::opencl;
  TestRanges();
  TestLaunchNumbers();
  TestSettings();
  if (g_Failures != 0) {
    std::cout << g_Failures << " checks failed" << std::endl;
    return 1;
  }
  std::cout << "All launch range tests passed" << std::endl;
  return 0;
}

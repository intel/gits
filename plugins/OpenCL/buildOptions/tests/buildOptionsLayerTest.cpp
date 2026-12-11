// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "buildOptionsLayer.h"
#include "buildOptions.h"

#include <iostream>
#include <optional>
#include <string>
#include <vector>

// Checks the build options layer. It needs no OpenCL driver.

namespace gits::opencl {
namespace {

unsigned g_Failures = 0;

void Check(const char* what, bool passed) {
  if (!passed) {
    ++g_Failures;
    std::cout << "FAILED " << what << std::endl;
  }
}

void CheckApply(const char* what,
                const std::string& recorded,
                const BuildOptionsConfig& config,
                size_t kept,
                const std::string& expected) {
  const std::string applied = ApplyBuildOptions(recorded, config, kept);
  if (applied != expected) {
    std::cout << "  got \"" << applied << "\", expected \"" << expected << "\"" << std::endl;
  }
  Check(what, applied == expected);
}

std::string Text(const ArrayArgument<char>& options) {
  return options.HasValue ? std::string(options.Data.data()) : std::string("(null)");
}

void TestApply() {
  CheckApply("nothing to do keeps the text as it is", "-DA=1   -cl-mad-enable", {}, 0,
             "-DA=1   -cl-mad-enable");
  CheckApply("remove", "-cl-mad-enable -DFACTOR=2 -cl-fast-relaxed-math",
             {"-cl-mad-enable -cl-fast-relaxed-math", "", false}, 0, "-DFACTOR=2");
  CheckApply("remove an option that is not there", "-DA", {"-DB", "", false}, 0, "-DA");
  CheckApply("a separate value is one option", "-D A -DB -x spir", {"-DA -x spir", "", false}, 0,
             "-DB");
  CheckApply("remove by prefix", "-cl-std=CL2.0 -DN=4 -DNAME", {"-cl-std=* -DN=*", "", false}, 0,
             "-DNAME");
  CheckApply("append", "-DA", {"", "-cl-opt-disable  -g", false}, 0, "-DA -cl-opt-disable -g");
  CheckApply("append to no options", "", {"", "-cl-opt-disable", false}, 0, "-cl-opt-disable");
  CheckApply("remove and append", "-DFACTOR=2 -cl-mad-enable", {"-DFACTOR=*", "-DFACTOR=3", false},
             0, "-cl-mad-enable -DFACTOR=3");
  CheckApply("replace", "-DA -cl-mad-enable", {"", "-cl-opt-disable", true}, 0, "-cl-opt-disable");
  CheckApply("replace with nothing", "-DA", {"", "", true}, 0, "");
  CheckApply("an option in quotes is one option", "-DS=\"a b\" -DT", {"-DT", "", false}, 0,
             "-DS=\"a b\"");
  CheckApply("an escaped quote opens no quotes", "-DQ=\\\" -DT", {"-DT", "", false}, 0, "-DQ=\\\"");
}

void TestIncludeDirectories() {
  const std::string recorded = "-I \"C:/my dir\" -DA -Iinc2 -I inc3";
  CheckApply("recorded -I options are kept", recorded, {"-I* -DA", "", false}, 3,
             "-I \"C:/my dir\" -Iinc2 -I inc3");
  CheckApply("replace keeps the recorded -I options in their order", recorded,
             {"", "-DB -Iextra", true}, 3, "-I \"C:/my dir\" -Iinc2 -I inc3 -DB -Iextra");
  CheckApply("an -I whose headers the stream does not hold can be removed", recorded,
             {"-Iinc3", "", false}, 2, "-I \"C:/my dir\" -DA -Iinc2");

  // The player still replaces the nth -I by the directory of the nth element of Directories.
  const std::string replayed = ApplyBuildOptions(recorded, {"", "-DB -Iextra", true}, 3);
  const std::vector<std::optional<std::string>> paths = {"D:/a", "D:/b", "D:/c"};
  Check("the player finds the recorded directories",
        ReplaceIncludeDirectories(replayed.c_str(), paths) == "-I D:/a -ID:/b -I D:/c -DB -Iextra");
}

void TestLayer() {
  BuildOptionsLayer layer({"-cl-mad-enable", "-DEXTRA", false});

  clBuildProgramCommand build(1, nullptr, 0, nullptr, "-cl-mad-enable -I inc", nullptr, nullptr);
  build.m_options.Directories.resize(1);
  layer.Pre(build);
  Check("clBuildProgram", Text(build.m_options) == "-I inc -DEXTRA");
  Check("the options end with a terminator",
        !build.m_options.Data.empty() && build.m_options.Data.back() == '\0');

  clCompileProgramCommand compile(1, nullptr, 0, nullptr, nullptr, 0, nullptr, nullptr, nullptr,
                                  nullptr);
  layer.Pre(compile);
  Check("clCompileProgram without options", Text(compile.m_options) == "-DEXTRA");

  clLinkProgramCommand link(1, nullptr, 0, nullptr, "-cl-mad-enable", 0, nullptr, nullptr, nullptr);
  layer.Pre(link);
  Check("clLinkProgram", Text(link.m_options) == "-DEXTRA");

  BuildOptionsLayer compilerOnly({"", "-cl-opt-disable", false, true, true, false});
  clLinkProgramCommand linkOnly(1, nullptr, 0, nullptr, "-cl-denorms-are-zero", 0, nullptr, nullptr,
                                nullptr);
  compilerOnly.Pre(linkOnly);
  Check("a command left out of Commands", Text(linkOnly.m_options) == "-cl-denorms-are-zero");

  BuildOptionsLayer inert({});
  clLinkProgramCommand unchanged(1, nullptr, 0, nullptr, nullptr, 0, nullptr, nullptr, nullptr);
  inert.Pre(unchanged);
  Check("no options stay null", !unchanged.m_options.HasValue);
}

} // namespace
} // namespace gits::opencl

int main() {
  gits::opencl::TestApply();
  gits::opencl::TestIncludeDirectories();
  gits::opencl::TestLayer();
  if (gits::opencl::g_Failures != 0) {
    std::cout << gits::opencl::g_Failures << " checks failed" << std::endl;
    return 1;
  }
  std::cout << "All checks passed" << std::endl;
  return 0;
}

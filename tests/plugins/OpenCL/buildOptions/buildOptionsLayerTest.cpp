// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "buildOptionsLayer.h"
#include "buildOptions.h"

#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <string>
#include <vector>

// Checks the build options layer. It needs no OpenCL driver.

namespace gits::opencl {
namespace {

void CheckApply(const char* what,
                const std::string& recorded,
                const BuildOptionsConfig& config,
                size_t kept,
                const std::string& expected) {
  const std::string applied = ApplyBuildOptions(recorded, config, kept);
  UNSCOPED_INFO(what);
  CHECK(applied == expected);
}

std::string Text(const ArrayArgument<char>& options) {
  return options.HasValue ? std::string(options.Data.data()) : std::string("(null)");
}

TEST_CASE("OpenCL build options edits compiler flags", "[OpenCL][buildOptions]") {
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

TEST_CASE("OpenCL build options preserves recorded include paths", "[OpenCL][buildOptions]") {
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
  UNSCOPED_INFO("the player finds the recorded directories");
  CHECK(ReplaceIncludeDirectories(replayed.c_str(), paths) == "-I D:/a -ID:/b -I D:/c -DB -Iextra");
}

TEST_CASE("OpenCL build options updates selected commands", "[OpenCL][buildOptions]") {
  BuildOptionsLayer layer({"-cl-mad-enable", "-DEXTRA", false});

  clBuildProgramCommand build(1, nullptr, 0, nullptr, "-cl-mad-enable -I inc", nullptr, nullptr);
  build.m_options.Directories.resize(1);
  layer.Pre(build);
  UNSCOPED_INFO("clBuildProgram");
  CHECK(Text(build.m_options) == "-I inc -DEXTRA");
  UNSCOPED_INFO("the options end with a terminator");
  CHECK((!build.m_options.Data.empty() && build.m_options.Data.back() == '\0'));

  clCompileProgramCommand compile(1, nullptr, 0, nullptr, nullptr, 0, nullptr, nullptr, nullptr,
                                  nullptr);
  layer.Pre(compile);
  UNSCOPED_INFO("clCompileProgram without options");
  CHECK(Text(compile.m_options) == "-DEXTRA");

  clLinkProgramCommand link(1, nullptr, 0, nullptr, "-cl-mad-enable", 0, nullptr, nullptr, nullptr);
  layer.Pre(link);
  UNSCOPED_INFO("clLinkProgram");
  CHECK(Text(link.m_options) == "-DEXTRA");

  BuildOptionsLayer compilerOnly({"", "-cl-opt-disable", false, true, true, false});
  clLinkProgramCommand linkOnly(1, nullptr, 0, nullptr, "-cl-denorms-are-zero", 0, nullptr, nullptr,
                                nullptr);
  compilerOnly.Pre(linkOnly);
  UNSCOPED_INFO("a command left out of Commands");
  CHECK(Text(linkOnly.m_options) == "-cl-denorms-are-zero");

  BuildOptionsLayer inert({});
  clLinkProgramCommand unchanged(1, nullptr, 0, nullptr, nullptr, 0, nullptr, nullptr, nullptr);
  inert.Pre(unchanged);
  UNSCOPED_INFO("no options stay null");
  CHECK(!unchanged.m_options.HasValue);
}

} // namespace
} // namespace gits::opencl

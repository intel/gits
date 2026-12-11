// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// Host-only tests for what the player reports about a file it cannot replay from its start: one
// it cannot open, one that is not a GITS stream, and a stream that ends within its version.

#include "removedApis.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace {

using gits::stream::FindRemovedApiError;

int g_Failures = 0;

void Check(bool condition, const char* what) {
  if (!condition) {
    std::printf("FAIL: %s\n", what);
    ++g_Failures;
  }
}

// Whether the error for the file `path` has `text` in it.
bool Reports(const std::filesystem::path& path, const char* text) {
  const auto error = FindRemovedApiError(path);
  return error && error->find(text) != std::string::npos;
}

std::filesystem::path WriteFile(const std::filesystem::path& dir,
                                const char* name,
                                const std::string& contents) {
  const std::filesystem::path path = dir / name;
  std::ofstream(path, std::ios::binary) << contents;
  return path;
}

} // namespace

int main() {
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / "gits_removed_apis_test";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);

  Check(Reports(dir / "missing.gits2", "cannot be opened"), "a missing file cannot be opened");
  Check(
      Reports(WriteFile(dir, "text.gits2", "This is not a stream at all."), "is not a GITS stream"),
      "a file of other contents is not a GITS stream");
  Check(Reports(WriteFile(dir, "letters.gits2", "GITS_0x.00.11.000 and more bytes"),
                "is not a GITS stream"),
        "a file whose version is not one is not a GITS stream");
  Check(Reports(WriteFile(dir, "empty.gits2", ""), "is incomplete"), "an empty stream");
  Check(Reports(WriteFile(dir, "magic.gits2", "GITS"), "is incomplete"),
        "a stream that ends within GITS_");
  Check(Reports(WriteFile(dir, "version.gits2", "GITS_02.00.1"), "is incomplete"),
        "a stream that ends within its version");
  Check(Reports(WriteFile(dir, "header.gits2", "GITS_02.00.10.000\x01"), "is incomplete"),
        "a stream that ends after its version");

  std::filesystem::remove_all(dir);
  if (g_Failures != 0) {
    std::printf("%d removed API checks failed\n", g_Failures);
    return 1;
  }
  std::printf("All removed API tests passed\n");
  return 0;
}

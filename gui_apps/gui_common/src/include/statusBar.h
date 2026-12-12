// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "basePanel.h"

namespace gits::gui {

class StatusBar : public BasePanel {
public:
  static float GetHeight();
  void Render() override;
};

} // namespace gits::gui

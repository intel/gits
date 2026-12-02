// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "descriptorUpdateTemplateService.h"
#include "layerAuto.h"

namespace gits {
namespace vulkan {

class DescriptorUpdateTemplateCaptureLayer : public Layer {
public:
  DescriptorUpdateTemplateCaptureLayer() : Layer("DescriptorUpdateTemplateCapture") {}

  void Post(vkCreateDescriptorUpdateTemplateCommand& command) override;
  void Post(vkCreateDescriptorUpdateTemplateKHRCommand& command) override;
  void Pre(vkDestroyDescriptorUpdateTemplateCommand& command) override;
  void Pre(vkDestroyDescriptorUpdateTemplateKHRCommand& command) override;
  void Pre(vkUpdateDescriptorSetWithTemplateCommand& command) override;
  void Pre(vkUpdateDescriptorSetWithTemplateKHRCommand& command) override;
  void Pre(vkCmdPushDescriptorSetWithTemplateCommand& command) override;
  void Pre(vkCmdPushDescriptorSetWithTemplateKHRCommand& command) override;

private:
  DescriptorUpdateTemplateService m_Service;
};

} // namespace vulkan
} // namespace gits

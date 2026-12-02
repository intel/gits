// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "descriptorUpdateTemplateCaptureLayer.h"

namespace gits {
namespace vulkan {

void DescriptorUpdateTemplateCaptureLayer::Post(vkCreateDescriptorUpdateTemplateCommand& command) {
  if (command.m_Return.Value == VK_SUCCESS && command.m_pDescriptorUpdateTemplate.Value) {
    m_Service.StoreTemplate(*command.m_pDescriptorUpdateTemplate.Value,
                            command.m_pCreateInfo.Value);
  }
}

void DescriptorUpdateTemplateCaptureLayer::Post(
    vkCreateDescriptorUpdateTemplateKHRCommand& command) {
  if (command.m_Return.Value == VK_SUCCESS && command.m_pDescriptorUpdateTemplate.Value) {
    m_Service.StoreTemplate(*command.m_pDescriptorUpdateTemplate.Value,
                            command.m_pCreateInfo.Value);
  }
}

void DescriptorUpdateTemplateCaptureLayer::Pre(vkDestroyDescriptorUpdateTemplateCommand& command) {
  m_Service.RemoveTemplate(command.m_descriptorUpdateTemplate.Value);
}

void DescriptorUpdateTemplateCaptureLayer::Pre(
    vkDestroyDescriptorUpdateTemplateKHRCommand& command) {
  m_Service.RemoveTemplate(command.m_descriptorUpdateTemplate.Value);
}

void DescriptorUpdateTemplateCaptureLayer::Pre(vkUpdateDescriptorSetWithTemplateCommand& command) {
  m_Service.SerializeData(command.m_descriptorUpdateTemplate.Value, command.m_pData.Value,
                          command.m_pData);
}

void DescriptorUpdateTemplateCaptureLayer::Pre(
    vkUpdateDescriptorSetWithTemplateKHRCommand& command) {
  m_Service.SerializeData(command.m_descriptorUpdateTemplate.Value, command.m_pData.Value,
                          command.m_pData);
}

void DescriptorUpdateTemplateCaptureLayer::Pre(vkCmdPushDescriptorSetWithTemplateCommand& command) {
  m_Service.SerializeData(command.m_descriptorUpdateTemplate.Value, command.m_pData.Value,
                          command.m_pData);
}

void DescriptorUpdateTemplateCaptureLayer::Pre(
    vkCmdPushDescriptorSetWithTemplateKHRCommand& command) {
  m_Service.SerializeData(command.m_descriptorUpdateTemplate.Value, command.m_pData.Value,
                          command.m_pData);
}

} // namespace vulkan
} // namespace gits

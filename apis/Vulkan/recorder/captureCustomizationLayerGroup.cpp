// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "captureCustomizationLayerGroup.h"
#include "capabilitySuppressionLayer.h"
#include "captureCustomizationLayer.h"
#include "captureManager.h"
#include "descriptorCaptureLayer.h"
#include "descriptorUpdateTemplateCaptureLayer.h"
#include "memoryRequirementsCaptureLayer.h"
#include "rayTracingCaptureLayer.h"
#include "windowCaptureLayer.h"
#include "configurator.h"
namespace gits {
namespace vulkan {

void CaptureCustomizationLayerGroup::loadLayers() {
  auto rayTracingLayer = std::make_unique<RayTracingCaptureLayer>(m_Manager);
  auto descriptorLayer = std::make_unique<DescriptorCaptureLayer>(m_Manager);

  auto capabilitySuppressionLayer = std::make_unique<CapabilitySuppressionLayer>(m_Manager);
  m_PreLayers.push_back(capabilitySuppressionLayer.get());
  m_PostLayers.push_back(capabilitySuppressionLayer.get());
  addLayer(std::move(capabilitySuppressionLayer));

  m_PostLayers.push_back(rayTracingLayer.get());
  m_PostLayers.push_back(descriptorLayer.get());

  auto customizationLayer = std::make_unique<CaptureCustomizationLayer>(
      m_Manager, m_Recorder, rayTracingLayer->GetService(),
      descriptorLayer->GetDescriptorBufferService(), descriptorLayer->GetDescriptorHeapService());
  m_PreLayers.push_back(customizationLayer.get());
  m_PostLayers.push_back(customizationLayer.get());
  addLayer(std::move(customizationLayer));

  m_PreLayers.push_back(descriptorLayer.get());
  addLayer(std::move(descriptorLayer));

  auto windowLayer = std::make_unique<WindowCaptureLayer>(m_Manager, m_Recorder);
  m_PreLayers.push_back(windowLayer.get());
  m_PostLayers.push_back(windowLayer.get());
  addLayer(std::move(windowLayer));

  m_PreLayers.push_back(rayTracingLayer.get());
  addLayer(std::move(rayTracingLayer));

  auto descriptorUpdateTemplateLayer = std::make_unique<DescriptorUpdateTemplateCaptureLayer>();
  m_PreLayers.push_back(descriptorUpdateTemplateLayer.get());
  m_PostLayers.push_back(descriptorUpdateTemplateLayer.get());
  addLayer(std::move(descriptorUpdateTemplateLayer));

  const auto& config = Configurator::Get().vulkan.recorder;
  const auto& sizeIncrease = config.portability.imageMemoryRequirementIncrease.size;
  const auto alignment = config.portability.imageMemoryRequirementIncrease.alignment;

  if (sizeIncrease.fixedAmount != 0 || sizeIncrease.percent != 0 || alignment != 0) {
    auto memoryRequirementsLayer = std::make_unique<MemoryRequirementsCaptureLayer>(
        sizeIncrease.fixedAmount, sizeIncrease.percent, alignment);
    m_PreLayers.push_back(memoryRequirementsLayer.get());
    m_PostLayers.push_back(memoryRequirementsLayer.get());
    addLayer(std::move(memoryRequirementsLayer));
  }
}

} // namespace vulkan
} // namespace gits

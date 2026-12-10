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
#include "memoryMappingCaptureLayer.h"
#include "memoryRequirementsCaptureLayer.h"
#include "rayTracingCaptureLayer.h"
#include "windowCaptureLayer.h"
#include "configurator.h"

#include <vector>

namespace gits {
namespace vulkan {

void CaptureCustomizationLayerGroup::loadLayers() {
  auto* capabilitySuppressionLayer =
      addLayer(std::make_unique<CapabilitySuppressionLayer>(m_Manager));
  auto* rayTracingLayer = addLayer(std::make_unique<RayTracingCaptureLayer>(m_Manager));
  auto* descriptorLayer = addLayer(std::make_unique<DescriptorCaptureLayer>(m_Manager));
  auto* memoryMappingLayer = static_cast<MemoryMappingCaptureLayer*>(
      addLayer(std::make_unique<MemoryMappingCaptureLayer>(m_Manager.GetMapTrackingService())));

  auto* customizationLayer =
      addLayer(std::make_unique<CaptureCustomizationLayer>(m_Manager, m_Recorder));

  auto* windowLayer = addLayer(std::make_unique<WindowCaptureLayer>(m_Manager, m_Recorder));
  auto* descriptorUpdateTemplateLayer =
      addLayer(std::make_unique<DescriptorUpdateTemplateCaptureLayer>());

  Layer* memoryRequirementsLayer = nullptr;
  const auto& config = Configurator::Get().vulkan.recorder;
  const auto& sizeIncrease = config.portability.imageMemoryRequirementIncrease.size;
  const auto alignment = config.portability.imageMemoryRequirementIncrease.alignment;

  if (sizeIncrease.fixedAmount != 0 || sizeIncrease.percent != 0 || alignment != 0) {
    memoryRequirementsLayer = addLayer(std::make_unique<MemoryRequirementsCaptureLayer>(
        sizeIncrease.fixedAmount, sizeIncrease.percent, alignment));
  }

  const auto appendLayers = [](std::vector<Layer*>& destination,
                               const std::vector<Layer*>& layers) {
    for (Layer* layer : layers) {
      if (layer) {
        destination.push_back(layer);
      }
    }
  };

  // Pre hooks run in insertion order.
  appendLayers(m_PreLayers, {capabilitySuppressionLayer, customizationLayer, rayTracingLayer,
                             descriptorLayer, memoryMappingLayer});
  appendLayers(m_PreLayers, {windowLayer, descriptorUpdateTemplateLayer, memoryRequirementsLayer});

  // Post hooks run in insertion order; mapping must unlink its import before address capture.
  appendLayers(m_PostLayers, {capabilitySuppressionLayer, memoryMappingLayer, rayTracingLayer,
                              descriptorLayer, customizationLayer});
  appendLayers(m_PostLayers, {windowLayer, descriptorUpdateTemplateLayer, memoryRequirementsLayer});
}

} // namespace vulkan
} // namespace gits

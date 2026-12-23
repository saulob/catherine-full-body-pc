// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// Colour blending of one render target: what the shader scales and what the pipeline blends.
#pragma once

#include "video_core/renderer_vulkan/vk_blend_rewrite.h"
#include "video_core/renderer_vulkan/vk_graphics_pipeline.h"

namespace Vulkan {

struct BlendAttachment {
    vk::PipelineColorBlendAttachmentState native;
    /// Squares the destination after `native`, when `needs_square` is set.
    vk::PipelineColorBlendAttachmentState square;
    bool needs_square{};
};

/// What the fragment shader needs to know of colour target `index` before it is compiled.
void DescribeColorTarget(GraphicsPipelineKey& key, u32 index, const AmdGpu::ColorBuffer& buffer,
                         const AmdGpu::BlendControl& control,
                         AmdGpu::ShaderExportFormat export_format);

/// The blend equations and write mask of a described target.
void SetBlendState(GraphicsPipelineKey& key, u32 index, const AmdGpu::ColorBuffer& buffer,
                   const AmdGpu::BlendControl& control, u32 target_mask);

/// Blending of colour target `index` of a complete key.
[[nodiscard]] BlendAttachment BuildBlendAttachment(const GraphicsPipelineKey& key, u32 index,
                                                   bool dynamic_write_mask);

} // namespace Vulkan

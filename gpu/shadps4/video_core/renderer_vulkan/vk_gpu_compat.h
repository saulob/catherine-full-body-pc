// SPDX-License-Identifier: GPL-2.0-or-later
// Renderer decisions that depend on the GPU or its driver, free of Vulkan headers so they can be tested headless.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

namespace Vulkan::GpuCompat {

inline constexpr std::uint32_t kNvidiaProprietaryDriverId = 4;       // VK_DRIVER_ID_NVIDIA_PROPRIETARY
inline constexpr std::uint32_t kIntelProprietaryWindowsDriverId = 5; // VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS
inline constexpr const char* kVertexInputVariable = "CFB_VERTEX_INPUT";

struct Capabilities {
    std::uint32_t vendor_id{};
    std::uint32_t device_id{};
    std::uint32_t driver_id{};
    bool amd_explicit_vertex_parameter{};
    bool fragment_shader_barycentric{};
    bool packed_float_vertex_buffer{}; // B10G11R11 has VK_FORMAT_FEATURE_2_VERTEX_BUFFER_BIT
};

enum class VertexInput : std::uint8_t {
    Dynamic,        // formats and strides set per draw
    DynamicStrides, // formats in the pipeline, strides set with the buffers
};

struct VertexInputChoice {
    VertexInput mode{};
    const char* reason = "default";
};

/// Intel's Windows driver draws wrong vertex data with VK_EXT_vertex_input_dynamic_state (Arc, HD 630).
constexpr VertexInputChoice ChooseVertexInput(std::uint32_t driver_id, bool extension_supported,
                                              std::string_view requested) {
    if (!extension_supported) {
        return {VertexInput::DynamicStrides, "extension unavailable"};
    }
    if (requested == "static") {
        return {VertexInput::DynamicStrides, kVertexInputVariable};
    }
    if (requested == "dynamic") {
        return {VertexInput::Dynamic, kVertexInputVariable};
    }
    if (driver_id == kIntelProprietaryWindowsDriverId) {
        return {VertexInput::DynamicStrides, "Intel Windows driver"};
    }
    return {};
}

inline std::string_view RequestedVertexInput() {
    const char* value = std::getenv(kVertexInputVariable);
    return value ? std::string_view{value} : std::string_view{};
}

struct InterpolationRoute {
    const char* name{};
    bool manual{};
    bool integer_fix{};
};

/// Only AMD's interpolation and the manual path return equal vertex values exactly; Vulkan leaves the precision of
/// the driver's own interpolation open.
constexpr InterpolationRoute ChooseInterpolation(const Capabilities& caps) {
    if (caps.amd_explicit_vertex_parameter) {
        return {"amd-explicit", false, false};
    }
    if (!caps.fragment_shader_barycentric) {
        return {"driver", false, true};
    }
    const bool manual = caps.driver_id == kNvidiaProprietaryDriverId;
    return {"barycentric", manual, !manual};
}

constexpr bool UnpacksPackedVertexFloats(const Capabilities& caps) {
    return !caps.packed_float_vertex_buffer;
}

constexpr const char* ProfileName(const Capabilities& caps) {
    return caps.driver_id == kIntelProprietaryWindowsDriverId ? "intel-windows" : "default";
}

inline std::string Describe(const Capabilities& caps, const VertexInputChoice& vertex_input,
                            std::string_view driver_version) {
    const InterpolationRoute route = ChooseInterpolation(caps);
    char line[384];
    std::snprintf(line, sizeof(line),
                  "GPU: compatibility vendor=%#06x device=%#06x driver_id=%u driver=%.*s profile=%s "
                  "vertex_input=%s (%s) packed_vertex_decode=%s interpolation=%s integer_fix=%s "
                  "render_pass=dynamic_rendering",
                  unsigned(caps.vendor_id), unsigned(caps.device_id), unsigned(caps.driver_id),
                  int(driver_version.size()), driver_version.data(), ProfileName(caps),
                  vertex_input.mode == VertexInput::Dynamic ? "dynamic" : "static", vertex_input.reason,
                  UnpacksPackedVertexFloats(caps) ? "shader" : "native", route.name,
                  route.integer_fix ? "on" : "off");
    return line;
}

} // namespace Vulkan::GpuCompat

// The headless Vulkan device of the GPU suites (no window, no surface) and their checks. Validation errors fail a
// suite when the layer is installed; without a usable device it exits with 78, skipped.
#pragma once

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "vertex_input_fixtures.h"

namespace Offscreen {

inline int g_checks = 0;
inline int g_failures = 0;
inline int g_validation_errors = 0;

inline void Check(bool ok, const std::string& name) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("FAIL %s\n", name.c_str());
    }
}

inline void Expect(vk::Result result, const char* what) {
    if (result != vk::Result::eSuccess) {
        std::printf("FAIL %s: %s\n", what, vk::to_string(result).c_str());
        std::exit(1);
    }
}

template <typename T>
T Expect(vk::ResultValue<T> result, const char* what) {
    Expect(result.result, what);
    return std::move(result.value);
}

inline VKAPI_ATTR vk::Bool32 VKAPI_CALL OnValidation(vk::DebugUtilsMessageSeverityFlagBitsEXT,
                                                     vk::DebugUtilsMessageTypeFlagsEXT,
                                                     const vk::DebugUtilsMessengerCallbackDataEXT* data, void*) {
    ++g_validation_errors;
    std::printf("VALIDATION %s\n", data->pMessage ? data->pMessage : "");
    return VK_FALSE;
}

struct Device {
    vk::PhysicalDevice physical;
    vk::Device device;
    vk::Queue queue;
    u32 family{};
    bool dynamic_input{};
    bool push_descriptor{};
    Shader::Profile profile; // of the local GPU, on the driver interpolation route
};

struct Allocation {
    vk::Buffer buffer;
    vk::DeviceMemory memory;
};

inline vk::DeviceMemory Allocate(const Device& gpu, const vk::MemoryRequirements& requirements,
                                 vk::MemoryPropertyFlags wanted) {
    const auto properties = gpu.physical.getMemoryProperties();
    for (u32 i = 0; i < properties.memoryTypeCount; ++i) {
        if ((requirements.memoryTypeBits >> i & 1) && (properties.memoryTypes[i].propertyFlags & wanted) == wanted) {
            return Expect(gpu.device.allocateMemory({.allocationSize = requirements.size, .memoryTypeIndex = i}),
                          "memory");
        }
    }
    Expect(vk::Result::eErrorFeatureNotPresent, "memory type");
    return {};
}

inline Allocation MakeBuffer(const Device& gpu, vk::DeviceSize size, vk::BufferUsageFlags usage,
                             vk::MemoryPropertyFlags wanted) {
    Allocation out;
    out.buffer = Expect(gpu.device.createBuffer({.size = size, .usage = usage}), "buffer");
    out.memory = Allocate(gpu, gpu.device.getBufferMemoryRequirements(out.buffer), wanted);
    Expect(gpu.device.bindBufferMemory(out.buffer, out.memory, 0), "bind buffer");
    return out;
}

inline bool HasExtension(vk::PhysicalDevice physical, const char* name) {
    const auto [result, extensions] = physical.enumerateDeviceExtensionProperties();
    return result == vk::Result::eSuccess && std::ranges::any_of(extensions, [&](const auto& extension) {
               return std::strcmp(extension.extensionName, name) == 0;
           });
}

inline bool HasValidationLayer(const char* name) {
    const auto [result, layers] = vk::enumerateInstanceLayerProperties();
    return result == vk::Result::eSuccess &&
           std::ranges::any_of(layers, [&](const auto& layer) { return std::strcmp(layer.layerName, name) == 0; });
}

inline int Skip(const char* title, const char* why) {
    std::printf("%s: SKIPPED (%s), nothing was rendered\n", title, why);
    return 78;
}

/// Runs `suite` on the first hardware device that has the renderer's Vulkan version, else on a software one.
inline int Run(const char* title, const char* app_name, void (*suite)(Device&)) {
    vk::detail::DynamicLoader loader;
    if (!loader.success()) {
        return Skip(title, "no Vulkan loader");
    }
    auto& dispatcher = VULKAN_HPP_DEFAULT_DISPATCHER;
    dispatcher.init(loader.getProcAddress<PFN_vkGetInstanceProcAddr>("vkGetInstanceProcAddr"));
    const char* layer = "VK_LAYER_KHRONOS_validation";
    const char* debug_utils = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    const bool validate = HasValidationLayer(layer);
    const vk::ApplicationInfo app{.pApplicationName = app_name, .apiVersion = VK_API_VERSION_1_3};
    const auto [instance_result, instance] = vk::createInstance({.pApplicationInfo = &app,
                                                                 .enabledLayerCount = validate ? 1u : 0u,
                                                                 .ppEnabledLayerNames = &layer,
                                                                 .enabledExtensionCount = validate ? 1u : 0u,
                                                                 .ppEnabledExtensionNames = &debug_utils});
    if (instance_result != vk::Result::eSuccess) {
        return Skip(title, "no Vulkan 1.3 instance");
    }
    dispatcher.init(instance);
    vk::DebugUtilsMessengerEXT messenger;
    if (validate) {
        messenger = Expect(instance.createDebugUtilsMessengerEXT(
                               {.messageSeverity = vk::DebugUtilsMessageSeverityFlagBitsEXT::eError,
                                .messageType = vk::DebugUtilsMessageTypeFlagBitsEXT::eValidation,
                                .pfnUserCallback = &OnValidation}),
                           "validation messenger");
    }

    Device gpu;
    for (const auto physical : Expect(instance.enumeratePhysicalDevices(), "devices")) {
        const auto properties = physical.getProperties();
        const bool software = properties.deviceType == vk::PhysicalDeviceType::eCpu;
        if (properties.apiVersion >= VK_API_VERSION_1_3 && (!gpu.physical || !software)) {
            gpu.physical = physical;
            if (!software) {
                break;
            }
        }
    }
    int exit_code = 0;
    if (!gpu.physical) {
        exit_code = Skip(title, "no Vulkan 1.3 device");
    } else {
        const auto families = gpu.physical.getQueueFamilyProperties();
        while (gpu.family < families.size() && !(families[gpu.family].queueFlags & vk::QueueFlagBits::eGraphics)) {
            ++gpu.family;
        }
        std::vector<const char*> extensions;
        auto features =
            gpu.physical.getFeatures2<vk::PhysicalDeviceFeatures2, vk::PhysicalDeviceVulkan11Features,
                                      vk::PhysicalDeviceVulkan12Features, vk::PhysicalDeviceVulkan13Features,
                                      vk::PhysicalDeviceVertexInputDynamicStateFeaturesEXT>();
        gpu.dynamic_input =
            HasExtension(gpu.physical, VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME) &&
            features.get<vk::PhysicalDeviceVertexInputDynamicStateFeaturesEXT>().vertexInputDynamicState;
        if (gpu.dynamic_input) {
            extensions.push_back(VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME);
        } else {
            features.unlink<vk::PhysicalDeviceVertexInputDynamicStateFeaturesEXT>();
        }
        gpu.push_descriptor = HasExtension(gpu.physical, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME);
        if (gpu.push_descriptor) {
            extensions.push_back(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME);
        }
        const float priority = 1.f;
        const vk::DeviceQueueCreateInfo queue{
            .queueFamilyIndex = gpu.family, .queueCount = 1, .pQueuePriorities = &priority};
        gpu.device = Expect(gpu.physical.createDevice({.pNext = &features.get<vk::PhysicalDeviceFeatures2>(),
                                                       .queueCreateInfoCount = 1,
                                                       .pQueueCreateInfos = &queue,
                                                       .enabledExtensionCount = u32(extensions.size()),
                                                       .ppEnabledExtensionNames = extensions.data()}),
                            "device");
        dispatcher.init(gpu.device);
        if (!validate) {
            // The renderer names its objects; without the extension there is nothing to call.
            dispatcher.vkSetDebugUtilsObjectNameEXT = [](VkDevice, const VkDebugUtilsObjectNameInfoEXT*) {
                return VK_SUCCESS;
            };
        }
        gpu.queue = gpu.device.getQueue(gpu.family, 0);
        gpu.profile = Fixtures::MakeProfile(Fixtures::kReportedGpu);
        const auto& core = features.get<vk::PhysicalDeviceFeatures2>().features;
        gpu.profile.support_int16 = core.shaderInt16;
        gpu.profile.support_int64 = core.shaderInt64;
        gpu.profile.support_float64 = core.shaderFloat64;
        suite(gpu);
        Expect(gpu.device.waitIdle(), "idle");
        gpu.device.destroy();
        Check(g_validation_errors == 0, "no validation error");
        std::printf("%s: %d checks, %d failures, validation layer %s\n", title, g_checks, g_failures,
                    validate ? "on" : "not installed");
        exit_code = g_failures == 0 ? 0 : 1;
    }
    if (messenger) {
        instance.destroyDebugUtilsMessengerEXT(messenger);
    }
    instance.destroy();
    return exit_code;
}

} // namespace Offscreen

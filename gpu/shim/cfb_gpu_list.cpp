// SPDX-License-Identifier: GPL-2.0-or-later
// The launcher's list of Vulkan devices the renderer can use, best first (the Graphics card row), and the check that
// Vulkan can run the renderer at all.

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "cfb_gpu_probe.h"
#include "cfb_vulkan_probe.h"
#include "common/types.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_platform.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

// Kept for the life of the process: the game's own instance loads the same driver modules afterwards.
std::unique_ptr<vk::detail::DynamicLoader> g_loader;

// The probe loads its commands into the shared dispatcher; it is put back as found so no command of the destroyed probe
// instance stays in it.
class VulkanSource final : public CfbVulkanProbe::Source {
public:
    VulkanSource() : saved_(VULKAN_HPP_DEFAULT_DISPATCHER) {}
    ~VulkanSource() override {
        instance_.reset();
        VULKAN_HPP_DEFAULT_DISPATCHER = saved_;
    }

    bool OpenLoader() override {
        if (!g_loader || !g_loader->success()) {
            g_loader = std::make_unique<vk::detail::DynamicLoader>();
        }
        return g_loader->success();
    }

    bool LoadEntryPoints() override {
        const auto get_proc = g_loader->getProcAddress<PFN_vkGetInstanceProcAddr>("vkGetInstanceProcAddr");
        if (!get_proc) {
            return false;
        }
        VULKAN_HPP_DEFAULT_DISPATCHER.init(get_proc);
        return true;
    }

    bool QueryInstanceVersion(u32& version, int& code) override {
        version = VK_API_VERSION_1_0;
        if (!VULKAN_HPP_DEFAULT_DISPATCHER.vkEnumerateInstanceVersion) {
            return true;
        }
        const auto [result, value] = vk::enumerateInstanceVersion();
        code = static_cast<int>(result);
        if (result != vk::Result::eSuccess) {
            return false;
        }
        version = value;
        return true;
    }

    CfbVulkanProbe::InstanceOutcome CreateInstance(int& code) override {
        auto [result, instance] = Vulkan::CreateProbeInstance();
        code = static_cast<int>(result);
        if (result == vk::Result::eErrorIncompatibleDriver) {
            return CfbVulkanProbe::InstanceOutcome::IncompatibleDriver;
        }
        if (result != vk::Result::eSuccess) {
            return CfbVulkanProbe::InstanceOutcome::Failed;
        }
        instance_ = std::move(instance);
        return CfbVulkanProbe::InstanceOutcome::Created;
    }

    bool EnumerateDevices(std::vector<CfbVulkanProbe::Device>& devices, int& code) override {
        const auto [result, physical_devices] = instance_->enumeratePhysicalDevices();
        code = static_cast<int>(result);
        if (result != vk::Result::eSuccess) {
            return false;
        }
        for (const std::size_t index : Vulkan::RankPhysicalDevices(physical_devices)) {
            const vk::PhysicalDevice physical = physical_devices[index];
            devices.push_back({physical.getProperties().deviceName.data(), Vulkan::IsDeviceUsable(physical)});
        }
        return true;
    }

private:
    vk::detail::DispatchLoaderDynamic saved_;
    vk::UniqueInstance instance_;
};

// A success is remembered; a failure is asked again, as the player may install a driver and press Play again.
CfbVulkanProbe::Report ProbeVulkan() {
    static std::mutex lock;
    static std::optional<CfbVulkanProbe::Report> usable;
    const std::lock_guard guard(lock);
    if (usable) {
        return *usable;
    }
    VulkanSource source;
    CfbVulkanProbe::Report report = CfbVulkanProbe::Run(source, Vulkan::TargetVulkanApiVersion);
    if (report.available()) {
        usable = report;
    }
    return report;
}

} // namespace

extern "C" int cfb_check_vulkan(char* cause, size_t cause_size, char* advice, size_t advice_size) {
    const CfbVulkanProbe::Report report = ProbeVulkan();
    if (report.available()) {
        return 1;
    }
    const CfbVulkanProbe::Problem problem = CfbVulkanProbe::Describe(report, Vulkan::TargetVulkanApiVersion);
    std::printf("Graphics: %s %s\n", problem.cause.c_str(), problem.advice.c_str());
    std::snprintf(cause, cause_size, "%s", problem.cause.c_str());
    std::snprintf(advice, advice_size, "%s", problem.advice.c_str());
    return 0;
}

extern "C" void cfb_gpu_probe(CfbGpuProbe* out) {
    const CfbVulkanProbe::Report report = ProbeVulkan();
    std::printf("%s\n", CfbVulkanProbe::SummaryLine(report).c_str());
    std::memset(out, 0, sizeof(*out));
    out->status = static_cast<int>(report.status);
    out->api_version = report.api_version;
    out->code = report.code;
    for (const std::string& name : CfbVulkanProbe::UsableNames(report, CFB_GPU_PROBE_MAX)) {
        std::snprintf(out->names[out->count++], sizeof(out->names[0]), "%s", name.c_str());
    }
    if (!report.available()) {
        const CfbVulkanProbe::Problem problem = CfbVulkanProbe::Describe(report, Vulkan::TargetVulkanApiVersion);
        std::snprintf(out->cause, sizeof(out->cause), "%s", problem.cause.c_str());
        std::snprintf(out->advice, sizeof(out->advice), "%s", problem.advice.c_str());
    }
}

extern "C" int cfb_gpu_probe_child(const char* result_file) {
#ifdef _WIN32
    // A driver that crashes here ends this process quietly; the launcher reads the exit code.
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
#endif
    const CfbVulkanProbe::Report report = ProbeVulkan();
    CfbVulkanProbe::Answer answer;
    answer.status = report.status;
    answer.api_version = report.api_version;
    answer.code = report.code;
    answer.names = CfbVulkanProbe::UsableNames(report, CfbVulkanProbe::kAnswerNames);
    if (!report.available()) {
        const CfbVulkanProbe::Problem problem = CfbVulkanProbe::Describe(report, Vulkan::TargetVulkanApiVersion);
        answer.cause = problem.cause;
        answer.advice = problem.advice;
    }
    const std::filesystem::path file = std::filesystem::u8path(result_file);
    std::filesystem::path part = file;
    part += ".part";
    {
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        out << CfbVulkanProbe::FormatAnswer(answer);
        if (!out.flush()) {
            return 2;
        }
    }
    std::error_code ec;
    std::filesystem::rename(part, file, ec);
    return ec ? 2 : 0;
}

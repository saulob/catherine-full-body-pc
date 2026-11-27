// SPDX-License-Identifier: GPL-2.0-or-later
// What Vulkan offers, asked one step at a time without assertions. The launcher's graphics card list and its Play check
// both read it; the tests script the steps.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace CfbVulkanProbe {

constexpr uint32_t MakeVersion(uint32_t major, uint32_t minor) {
    return (major << 22) | (minor << 12);
}
constexpr uint32_t Major(uint32_t version) {
    return (version >> 22) & 0x7f;
}
constexpr uint32_t Minor(uint32_t version) {
    return (version >> 12) & 0x3ff;
}

enum class Status {
    Available,
    LoaderMissing,
    EntryPointMissing,
    VersionQueryFailed,
    ApiTooOld,
    NoDriver,
    InstanceFailed,
    EnumerationFailed,
    NoUsableDevice,
};

enum class InstanceOutcome { Created, IncompatibleDriver, Failed };

struct Device {
    std::string name;
    bool usable = false;
};

// The real Vulkan loader in the shim, a scripted one in the tests. Every failure is a return value; `code` is the
// VkResult the system gave.
class Source {
public:
    virtual ~Source() = default;
    virtual bool OpenLoader() = 0;
    virtual bool LoadEntryPoints() = 0;
    virtual bool QueryInstanceVersion(uint32_t& version, int& code) = 0;
    virtual InstanceOutcome CreateInstance(int& code) = 0;
    // Best device first.
    virtual bool EnumerateDevices(std::vector<Device>& devices, int& code) = 0;
};

struct Report {
    Status status = Status::LoaderMissing;
    uint32_t api_version = 0;
    int code = 0;
    std::vector<Device> devices;

    bool available() const { return status == Status::Available; }
    int usable_count() const {
        return int(std::count_if(devices.begin(), devices.end(), [](const Device& device) { return device.usable; }));
    }
};

inline const char* StatusName(Status status) {
    switch (status) {
    case Status::Available: return "available";
    case Status::LoaderMissing: return "loader_missing";
    case Status::EntryPointMissing: return "entry_point_missing";
    case Status::VersionQueryFailed: return "version_query_failed";
    case Status::ApiTooOld: return "api_too_old";
    case Status::NoDriver: return "no_driver";
    case Status::InstanceFailed: return "instance_failed";
    case Status::EnumerationFailed: return "enumeration_failed";
    case Status::NoUsableDevice: return "no_usable_device";
    }
    return "unknown";
}

// Stops at the first step that fails; the Source is not touched after that.
inline Report Run(Source& source, uint32_t required) {
    Report report;
    if (!source.OpenLoader()) {
        report.status = Status::LoaderMissing;
        return report;
    }
    if (!source.LoadEntryPoints()) {
        report.status = Status::EntryPointMissing;
        return report;
    }
    if (!source.QueryInstanceVersion(report.api_version, report.code)) {
        report.status = Status::VersionQueryFailed;
        return report;
    }
    if (report.api_version < required) {
        report.status = Status::ApiTooOld;
        return report;
    }
    switch (source.CreateInstance(report.code)) {
    case InstanceOutcome::IncompatibleDriver:
        report.status = Status::NoDriver;
        return report;
    case InstanceOutcome::Failed:
        report.status = Status::InstanceFailed;
        return report;
    case InstanceOutcome::Created:
        break;
    }
    if (!source.EnumerateDevices(report.devices, report.code)) {
        report.devices.clear();
        report.status = Status::EnumerationFailed;
        return report;
    }
    if (report.devices.empty()) {
        report.status = Status::NoDriver;
        return report;
    }
    report.status = report.usable_count() > 0 ? Status::Available : Status::NoUsableDevice;
    return report;
}

// The distinct names of the usable devices in the Source's order, at most `max`.
inline std::vector<std::string> UsableNames(const Report& report, size_t max) {
    std::vector<std::string> names;
    for (const Device& device : report.devices) {
        if (names.size() == max) {
            break;
        }
        if (device.usable && !device.name.empty() && std::find(names.begin(), names.end(), device.name) == names.end()) {
            names.push_back(device.name);
        }
    }
    return names;
}

struct Problem {
    std::string cause;
    std::string advice;
};

inline std::string VersionText(uint32_t version) {
    return std::to_string(Major(version)) + "." + std::to_string(Minor(version));
}

// What the player is told when Vulkan cannot run the renderer.
inline Problem Describe(const Report& report, uint32_t required) {
    static const char kUpdate[] = "Update your graphics driver and try again.";
    switch (report.status) {
    case Status::Available:
        return {};
    case Status::LoaderMissing:
        return {"Vulkan is not installed on this system.", "Install your graphics driver's Vulkan support and try again."};
    case Status::EntryPointMissing:
        return {"This system's Vulkan loader is damaged.", "Reinstall your graphics driver and try again."};
    case Status::ApiTooOld:
        return {"This system's Vulkan runtime supports only " + VersionText(report.api_version) + ", but Vulkan " +
                    VersionText(required) + " or newer is required.",
                "Update your graphics driver and Vulkan runtime, and try again."};
    case Status::NoDriver:
        return {"No Vulkan graphics driver was found.", "Install or update your graphics driver and try again."};
    case Status::NoUsableDevice:
        return {"No graphics card here supports Vulkan " + VersionText(required) + " with the features the game needs.",
                kUpdate};
    case Status::VersionQueryFailed:
    case Status::InstanceFailed:
    case Status::EnumerationFailed:
        break;
    }
    return {"Vulkan could not be started (error " + std::to_string(report.code) + ").", kUpdate};
}

// One log line: the outcome of the probe, never a device name.
inline std::string SummaryLine(const Report& report) {
    char line[160];
    std::snprintf(line, sizeof(line), "Launcher: vulkan probe status=%s api=%u.%u code=%d devices=%zu usable=%d",
                  StatusName(report.status), Major(report.api_version), Minor(report.api_version), report.code,
                  report.devices.size(), report.usable_count());
    return line;
}

// What the probe process hands back: one value per line, ended by "end" so a cut file is never read as an answer.
struct Answer {
    Status status = Status::LoaderMissing;
    uint32_t api_version = 0;
    int code = 0;
    std::vector<std::string> names;
    std::string cause;
    std::string advice;
};

inline constexpr char kAnswerHeader[] = "cfb-gpu-probe 1";
inline constexpr size_t kAnswerNames = 16;

inline std::string AnswerValue(std::string_view text) {
    std::string value;
    for (const char c : text.substr(0, 512)) {
        value += c == '\n' || c == '\r' ? ' ' : c;
    }
    return value;
}

inline std::string FormatAnswer(const Answer& answer) {
    std::string text = std::string(kAnswerHeader) + "\n";
    text += "status=" + std::to_string(int(answer.status)) + "\n";
    text += "api=" + std::to_string(answer.api_version) + "\n";
    text += "code=" + std::to_string(answer.code) + "\n";
    for (size_t i = 0; i < answer.names.size() && i < kAnswerNames; ++i) {
        text += "name=" + AnswerValue(answer.names[i]) + "\n";
    }
    text += "cause=" + AnswerValue(answer.cause) + "\n";
    text += "advice=" + AnswerValue(answer.advice) + "\n";
    return text + "end\n";
}

inline std::optional<long long> AnswerNumber(std::string_view text) {
    if (text.empty() || text.size() > 18) {
        return std::nullopt;
    }
    long long value = 0;
    size_t i = text[0] == '-' ? 1 : 0;
    if (i == text.size()) {
        return std::nullopt;
    }
    for (; i < text.size(); ++i) {
        if (text[i] < '0' || text[i] > '9') {
            return std::nullopt;
        }
        value = value * 10 + (text[i] - '0');
    }
    return text[0] == '-' ? -value : value;
}

inline std::optional<Answer> ParseAnswer(std::string_view text) {
    Answer answer;
    bool header = false, status = false, ended = false;
    while (!text.empty() && !ended) {
        const size_t eol = text.find('\n');
        if (eol == std::string_view::npos) {
            return std::nullopt;
        }
        const std::string_view line = text.substr(0, eol);
        text.remove_prefix(eol + 1);
        if (!header) {
            if (line != kAnswerHeader) {
                return std::nullopt;
            }
            header = true;
            continue;
        }
        if (line == "end") {
            ended = true;
            continue;
        }
        const size_t equals = line.find('=');
        if (equals == std::string_view::npos) {
            return std::nullopt;
        }
        const std::string_view key = line.substr(0, equals), value = line.substr(equals + 1);
        if (key == "name") {
            if (answer.names.size() < kAnswerNames && !value.empty()) {
                answer.names.emplace_back(value);
            }
        } else if (key == "cause") {
            answer.cause = value;
        } else if (key == "advice") {
            answer.advice = value;
        } else {
            const std::optional<long long> number = AnswerNumber(value);
            if (!number) {
                return std::nullopt;
            }
            if (key == "status") {
                if (*number < int(Status::Available) || *number > int(Status::NoUsableDevice)) {
                    return std::nullopt;
                }
                answer.status = static_cast<Status>(*number);
                status = true;
            } else if (key == "api") {
                answer.api_version = static_cast<uint32_t>(*number);
            } else if (key == "code") {
                answer.code = static_cast<int>(*number);
            }
        }
    }
    if (!ended || !status) {
        return std::nullopt;
    }
    // An available system lists at least one card; anything else carries its reason.
    if ((answer.status == Status::Available) == answer.names.empty()) {
        return std::nullopt;
    }
    return answer;
}

} // namespace CfbVulkanProbe

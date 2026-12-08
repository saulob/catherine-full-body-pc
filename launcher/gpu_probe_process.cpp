#include "gpu_probe_process.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <csignal>
#include <spawn.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
extern char** environ;
#endif

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <thread>

#include "cfb_gpu_probe.h"

namespace cfb {
namespace {

std::filesystem::path ResultFile(uint64_t run) {
    std::error_code ec;
    const std::filesystem::path temp = std::filesystem::temp_directory_path(ec);
    if (ec || temp.empty()) {
        return {};
    }
#ifdef _WIN32
    const unsigned long pid = GetCurrentProcessId();
#else
    const unsigned long pid = static_cast<unsigned long>(getpid());
#endif
    return temp / ("cfb-gpu-probe-" + std::to_string(pid) + "-" + std::to_string(run) + ".txt");
}

std::optional<CfbVulkanProbe::Answer> ReadAnswer(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        return std::nullopt;
    }
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return CfbVulkanProbe::ParseAnswer(text);
}

#ifdef _WIN32
std::wstring Executable() {
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    path.resize(length > 0 && length < path.size() ? length : 0);
    return path;
}

// The process is in a job that ends it with the job's handle, so it never outlives the launcher.
class ChildProbe final : public ProbeProcess {
public:
    explicit ChildProbe(std::filesystem::path result) : result_(std::move(result)) {}
    ~ChildProbe() override {
        if (job_) {
            CloseHandle(job_);
        }
        if (process_) {
            CloseHandle(process_);
        }
        std::error_code ec;
        std::filesystem::remove(result_, ec);
    }
    ChildProbe(const ChildProbe&) = delete;
    ChildProbe& operator=(const ChildProbe&) = delete;

    bool Start() override {
        const std::wstring executable = Executable();
        if (executable.empty() || result_.empty()) {
            return false;
        }
        std::error_code ec;
        std::filesystem::remove(result_, ec);
        job_ = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!job_ || !SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
            return false;
        }
        std::wstring command = L"\"" + executable + L"\" " + std::wstring(L"" CFB_GPU_PROBE_OPTION) + L" \"" +
                               result_.wstring() + L"\"";
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION info{};
        if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE,
                            CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info)) {
            return false;
        }
        process_ = info.hProcess;
        if (!AssignProcessToJobObject(job_, process_)) {
            TerminateProcess(process_, 1);
            CloseHandle(info.hThread);
            return false;
        }
        ResumeThread(info.hThread);
        CloseHandle(info.hThread);
        return true;
    }

    std::optional<int> WaitExit(int64_t ns) override {
        if (WaitForSingleObject(process_, static_cast<DWORD>(ns / 1'000'000)) != WAIT_OBJECT_0) {
            return std::nullopt;
        }
        DWORD code = 1;
        GetExitCodeProcess(process_, &code);
        return static_cast<int>(code);
    }

    void Kill() override { TerminateJobObject(job_, 1); }
    std::optional<CfbVulkanProbe::Answer> Result() override { return ReadAnswer(result_); }
    int64_t NowNs() override {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }

private:
    std::filesystem::path result_;
    HANDLE job_ = nullptr;
    HANDLE process_ = nullptr;
};
#else
std::string Executable() {
    std::error_code ec;
    const std::filesystem::path self = std::filesystem::read_symlink("/proc/self/exe", ec);
    return ec ? std::string() : self.string();
}

class ChildProbe final : public ProbeProcess {
public:
    explicit ChildProbe(std::filesystem::path result) : result_(std::move(result)) {}
    ~ChildProbe() override {
        if (pid_ > 0 && !reaped_) {
            kill(pid_, SIGKILL);
            // Bounded: a probe stuck inside the GPU driver may not die at once, and the launcher must not wait on it.
            int status = 0;
            for (int attempt = 0; attempt < 100 && waitpid(pid_, &status, WNOHANG) == 0; ++attempt) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }
        std::error_code ec;
        std::filesystem::remove(result_, ec);
    }
    ChildProbe(const ChildProbe&) = delete;
    ChildProbe& operator=(const ChildProbe&) = delete;

    bool Start() override {
        const std::string executable = Executable();
        if (executable.empty() || result_.empty()) {
            return false;
        }
        std::error_code ec;
        std::filesystem::remove(result_, ec);
        std::string option = CFB_GPU_PROBE_OPTION;
        std::string file = result_.string();
        std::string program = executable;
        char* argv[] = {program.data(), option.data(), file.data(), nullptr};
        return posix_spawn(&pid_, executable.c_str(), nullptr, nullptr, argv, environ) == 0;
    }

    std::optional<int> WaitExit(int64_t ns) override {
        const int64_t until = NowNs() + ns;
        for (;;) {
            int status = 0;
            const pid_t done = waitpid(pid_, &status, WNOHANG);
            if (done == pid_) {
                reaped_ = true;
                return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
            }
            if (done < 0 || NowNs() >= until) {
                return std::nullopt;
            }
            const timespec slice{0, 5'000'000};
            nanosleep(&slice, nullptr);
        }
    }

    void Kill() override { kill(pid_, SIGKILL); }
    std::optional<CfbVulkanProbe::Answer> Result() override { return ReadAnswer(result_); }
    int64_t NowNs() override {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }

private:
    std::filesystem::path result_;
    pid_t pid_ = -1;
    bool reaped_ = false;
};
#endif

} // namespace

GpuProbeOutcome ProbeInChildProcess(uint64_t run, const CancelFlag& cancel) {
    ChildProbe process(ResultFile(run));
    return RunProbeProcess(process, cancel);
}

} // namespace cfb

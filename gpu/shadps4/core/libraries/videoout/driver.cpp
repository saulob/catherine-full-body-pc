// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cmath>
#include <vector>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif
#ifndef _WIN32
#include <sys/resource.h>
#endif
#include <string>
#include <thread>
#include "common/assert.h"
#include "cfb_engine_timeline.h"
#include "cfb_frame_pacing.h"
#include "cfb_frame_rate.h"
#include "cfb_frame_report.h"
#include "cfb_native_context.h"
#include "cfb_settings.h"
#include "cfb_toggles.h"
#include "cfb_overlay.h"
#include "video_core/renderer_vulkan/vk_frame_capture.h"
#include "common/debug.h"
#include "common/thread.h"
#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "core/libraries/kernel/time.h"
#include "core/libraries/videoout/driver.h"
#include "core/libraries/videoout/videoout_error.h"
#include "imgui/renderer/imgui_core.h"
#include "startup_stage.h"
#include "video_core/amdgpu/liverpool.h"
#include "video_core/renderer_vulkan/vk_presenter.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_wait_diagnostics.h"

extern std::unique_ptr<Vulkan::Presenter> presenter;
extern std::unique_ptr<AmdGpu::Liverpool> liverpool;

namespace Vulkan {
extern std::atomic<u64> g_cfb_compile_ns;
extern std::atomic<u32> g_cfb_compiles;
extern std::atomic<u64> g_cfb_capture_ns, g_cfb_async_ns, g_cfb_compile_wait_ns;
extern std::atomic<u64> g_cfb_snapshot_ns, g_cfb_guest_wait_ns;
extern std::atomic<u32> g_cfb_pending_draws;
} // namespace Vulkan

// cfb: the hang watchdog's heartbeat, read without the port lock.
static std::atomic<u64> g_cfb_presented_frames;
extern "C" uint64_t cfbgpu_presented_frames(void) {
    return g_cfb_presented_frames.load(std::memory_order_relaxed);
}
static std::atomic<u64> g_cfb_vblanks;
extern "C" uint64_t cfbgpu_vblank_count(void) {
    return g_cfb_vblanks.load(std::memory_order_relaxed);
}
extern "C" uint64_t cfbgpu_rendered_frames(void) {
    return CfbFrameReport::Session().Rendered();
}
extern "C" void cfbgpu_timing_summary(char* out, size_t size, int engine_target) {
    const auto targets = CfbNativeContext::Targets().Snapshot();
    const auto report = CfbFrameReport::Session().Report(engine_target,
        CfbStats::submissions.load(std::memory_order_relaxed), targets.submitted, targets.retired);
    std::snprintf(out, size, "%s", report.c_str());
}

namespace Libraries::VideoOut {

constexpr static bool Is32BppPixelFormat(PixelFormat format) {
    switch (format) {
    case PixelFormat::A8R8G8B8Srgb:
    case PixelFormat::A8B8G8R8Srgb:
    case PixelFormat::A2R10G10B10:
    case PixelFormat::A2R10G10B10Srgb:
    case PixelFormat::A2R10G10B10Bt2020Pq:
        return true;
    default:
        return false;
    }
}

constexpr u32 PixelFormatBpp(PixelFormat pixel_format) {
    switch (pixel_format) {
    case PixelFormat::A16R16G16B16Float:
        return 8;
    default:
        return 4;
    }
}

VideoOutDriver::VideoOutDriver(u32 width, u32 height) {
    main_port.resolution.full_width = width;
    main_port.resolution.full_height = height;
    main_port.resolution.pane_width = width;
    main_port.resolution.pane_height = height;
    // A 120 Hz+ vblank is reported as a 119.88 Hz display: engines that pace to the display's
    // refresh (Unreal Engine 4 on PS4) then run up to 120 FPS.
    if (EmulatorSettings.GetVblankFrequency() >= 120) {
        main_port.resolution.refresh_rate = SCE_VIDEO_OUT_REFRESH_RATE_119_88HZ;
    }
    swap_thread = std::jthread([&](std::stop_token token) { SwapThread(token); });
    present_thread = std::jthread([&](std::stop_token token) { PresentThread(token); });
}

void VideoOutDriver::RunPresenter(std::function<void()> work, bool if_idle) {
    {
        std::scoped_lock lock{swap_mutex};
        if (if_idle && (swap_busy || !swap_queue.empty())) {
            return; // a redraw of the last frame is pointless while frames are queued
        }
        swap_queue.push_back(std::move(work));
    }
    swap_cv.notify_one();
}

void VideoOutDriver::SwapThread(std::stop_token token) {
    Common::SetCurrentThreadName("cfb:present");
    while (true) {
        std::function<void()> work;
        {
            std::unique_lock lock{swap_mutex};
            swap_busy = false;
            if (!swap_cv.wait(lock, token, [this] { return !swap_queue.empty(); })) {
                return;
            }
            work = std::move(swap_queue.front());
            swap_queue.pop_front();
            swap_busy = true;
        }
        work();
    }
}

VideoOutDriver::~VideoOutDriver() = default;

int VideoOutDriver::Open(const ServiceThreadParams* params) {
    if (main_port.is_open) {
        return ORBIS_VIDEO_OUT_ERROR_RESOURCE_BUSY;
    }
    main_port.is_open = true;
    liverpool->SetVoPort(&main_port);
    return 1;
}

void VideoOutDriver::Close(s32 handle) {
    std::scoped_lock lock{mutex};

    // Mark as closed
    main_port.is_open = false;
    main_port.flip_rate = 0;
    main_port.prev_index = -1;

    // Clear port information
    std::memset(main_port.buffer_labels.data(), 0, sizeof(main_port.buffer_labels));
    std::memset(main_port.groups.data(), 0, sizeof(main_port.groups));
    std::memset(&main_port.vblank_status, 0, sizeof(main_port.vblank_status));
    main_port.flip_status = FlipStatus{};

    // Re-initialize buffers
    std::memset(main_port.buffer_slots.data(), 0, sizeof(main_port.buffer_slots));
    for (auto& buffer : main_port.buffer_slots) {
        buffer.group_index = -1;
    }

    // Clear events
    for (auto event : main_port.flip_events) {
        auto equeue = Kernel::GetEqueue(event);
        if (equeue != nullptr) {
            equeue->RemoveEvent(static_cast<u64>(OrbisVideoOutInternalEventId::Flip),
                                Kernel::OrbisKernelEvent::Filter::VideoOut);
        }
    }
    main_port.flip_events.clear();
    for (auto event : main_port.vblank_events) {
        auto equeue = Kernel::GetEqueue(event);
        if (equeue != nullptr) {
            equeue->RemoveEvent(static_cast<u64>(OrbisVideoOutInternalEventId::Vblank),
                                Kernel::OrbisKernelEvent::Filter::VideoOut);
        }
    }
    main_port.vblank_events.clear();
}

VideoOutPort* VideoOutDriver::GetPort(int handle) {
    if (handle != 1) [[unlikely]] {
        return nullptr;
    }
    return &main_port;
}

int VideoOutDriver::RegisterBuffers(VideoOutPort* port, s32 startIndex, void* const* addresses,
                                    s32 bufferNum, const BufferAttribute* attribute) {
    const s32 group_index = port->FindFreeGroup();
    if (group_index >= MaxDisplayBufferGroups) {
        return ORBIS_VIDEO_OUT_ERROR_NO_EMPTY_SLOT;
    }

    if (startIndex + bufferNum > MaxDisplayBuffers || startIndex > MaxDisplayBuffers ||
        bufferNum > MaxDisplayBuffers) {
        LOG_ERROR(Lib_VideoOut,
                  "Attempted to register too many buffers startIndex = {}, bufferNum = {}",
                  startIndex, bufferNum);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }

    const s32 end_index = startIndex + bufferNum;
    if (bufferNum > 0 &&
        std::any_of(port->buffer_slots.begin() + startIndex, port->buffer_slots.begin() + end_index,
                    [](auto& buffer) { return buffer.group_index != -1; })) {
        return ORBIS_VIDEO_OUT_ERROR_SLOT_OCCUPIED;
    }

    if (attribute->reserved0 != 0 || attribute->reserved1 != 0) {
        LOG_ERROR(Lib_VideoOut, "Invalid reserved members");
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }
    if (attribute->aspect_ratio != 0) {
        LOG_ERROR(Lib_VideoOut, "Invalid aspect ratio = {}", attribute->aspect_ratio);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_ASPECT_RATIO;
    }
    if (attribute->width > attribute->pitch_in_pixel) {
        LOG_ERROR(Lib_VideoOut, "Buffer width {} is larger than pitch {}", attribute->width,
                  attribute->pitch_in_pixel);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_PITCH;
    }
    if (attribute->tiling_mode < TilingMode::Tile || attribute->tiling_mode > TilingMode::Linear) {
        LOG_ERROR(Lib_VideoOut, "Invalid tilingMode = {}",
                  static_cast<u32>(attribute->tiling_mode));
        return ORBIS_VIDEO_OUT_ERROR_INVALID_TILING_MODE;
    }

    LOG_INFO(Lib_VideoOut,
             "startIndex = {}, bufferNum = {}, pixelFormat = {}, aspectRatio = {}, "
             "tilingMode = {}, width = {}, height = {}, pitchInPixel = {}, option = {:#x}",
             startIndex, bufferNum, GetPixelFormatString(attribute->pixel_format),
             attribute->aspect_ratio, static_cast<u32>(attribute->tiling_mode), attribute->width,
             attribute->height, attribute->pitch_in_pixel, attribute->option);

    auto& group = port->groups[group_index];
    std::memcpy(&group.attrib, attribute, sizeof(BufferAttribute));
    group.is_occupied = true;
    std::printf("CFB: VideoOut source %ux%u pitch %u\n", attribute->width, attribute->height,
                attribute->pitch_in_pixel);

    for (u32 i = 0; i < bufferNum; i++) {
        const uintptr_t address = reinterpret_cast<uintptr_t>(addresses[i]);
        port->buffer_slots[startIndex + i] = VideoOutBuffer{
            .group_index = group_index,
            .address_left = address,
            .address_right = 0,
        };
        Vulkan::FrameCapture::AddDisplayBuffer(address);

        // Reset flip label also when registering buffer
        port->buffer_labels[startIndex + i] = 0;
        port->SignalVoLabel();

        presenter->RegisterVideoOutSurface(group, address);
        LOG_INFO(Lib_VideoOut, "buffers[{}] = {:#x}", i + startIndex, address);
    }

    return group_index;
}

int VideoOutDriver::UnregisterBuffers(VideoOutPort* port, s32 attributeIndex) {
    if (attributeIndex >= MaxDisplayBufferGroups || !port->groups[attributeIndex].is_occupied) {
        LOG_ERROR(Lib_VideoOut, "Invalid attribute index {}", attributeIndex);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }

    auto& group = port->groups[attributeIndex];
    group.is_occupied = false;

    for (auto& buffer : port->buffer_slots) {
        if (buffer.group_index != attributeIndex) {
            continue;
        }
        buffer.group_index = -1;
    }

    return ORBIS_OK;
}

int VideoOutDriver::ChangeBufferAttribute(VideoOutPort* port, s32 attributeIndex,
                                          const BufferAttribute* attribute) {
    if (attributeIndex >= MaxDisplayBufferGroups || !port->groups[attributeIndex].is_occupied) {
        LOG_ERROR(Lib_VideoOut, "Invalid attribute index {}", attributeIndex);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }

    if (attribute->reserved0 != 0 || attribute->reserved1 != 0) {
        LOG_ERROR(Lib_VideoOut, "Invalid reserved members");
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }
    if (attribute->aspect_ratio != 0) {
        LOG_ERROR(Lib_VideoOut, "Invalid aspect ratio = {}", attribute->aspect_ratio);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_ASPECT_RATIO;
    }
    if (attribute->width > attribute->pitch_in_pixel) {
        LOG_ERROR(Lib_VideoOut, "Buffer width {} is larger than pitch {}", attribute->width,
                  attribute->pitch_in_pixel);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_PITCH;
    }
    if (attribute->tiling_mode < TilingMode::Tile || attribute->tiling_mode > TilingMode::Linear) {
        LOG_ERROR(Lib_VideoOut, "Invalid tilingMode = {}",
                  static_cast<u32>(attribute->tiling_mode));
        return ORBIS_VIDEO_OUT_ERROR_INVALID_TILING_MODE;
    }

    LOG_INFO(Lib_VideoOut,
             "attributeIndex = {}, pixelFormat = {}, aspectRatio = {}, "
             "tilingMode = {}, width = {}, height = {}, pitchInPixel = {}, option = {:#x}",
             attributeIndex, GetPixelFormatString(attribute->pixel_format), attribute->aspect_ratio,
             static_cast<u32>(attribute->tiling_mode), attribute->width, attribute->height,
             attribute->pitch_in_pixel, attribute->option);

    std::unique_lock lock{port->port_mutex};
    std::memcpy(&port->groups[attributeIndex].attrib, attribute, sizeof(BufferAttribute));
    return 0;
}

namespace {
// DEBUG_SAULO: what the completed guest flips of a 10 s window showed. Present thread only, but the request count.
struct DebugFlips {
    u64 flips = 0, blank = 0, no_draw = 0, draws_min = ~0ull, draws_max = 0, draws_sum = 0, draws_at_flip = 0;
    u64 last_address = 0;
    u32 index_mask = 0;
    s32 last_index = -1;

    void Note(s32 index, u64 address, u64 draws) {
        const u64 between = draws - draws_at_flip;
        draws_at_flip = draws;
        ++flips;
        draws_min = std::min(draws_min, between);
        draws_max = std::max(draws_max, between);
        draws_sum += between;
        no_draw += between == 0;
        last_index = index;
        last_address = address;
        if (index < 0) {
            ++blank;
        } else if (index < 32) {
            index_mask |= 1u << index;
        }
    }

    void Restart() { *this = DebugFlips{.draws_at_flip = draws_at_flip}; }
};

DebugFlips& DebugFlipWindow() {
    static DebugFlips flips;
    return flips;
}

std::atomic<u64> g_debug_flip_requests{0};
} // namespace

void VideoOutDriver::Flip(const Request& req) {
    CfbOverlay::LogGuestFlip();
    if (req.index >= 0) CfbFrameReport::Session().Flip(std::chrono::steady_clock::now());
    DebugFlipWindow().Note(req.index, req.index >= 0 ? req.port->buffer_slots[req.index].address_left : 0,
                           CfbStats::draws.load(std::memory_order_relaxed));
    // Update HDR status before presenting, then present the frame on the swap thread.
    RunPresenter([this, frame = req.frame, hdr = req.port->is_hdr] {
        presenter->SetHDR(hdr);
        presenter->Present(frame);
    });
    Vulkan::FrameCapture::OnFlip(req.index >= 0 ? req.port->buffer_slots[req.index].address_left
                                                : 0);

    // CFB_FRAME_STATS=1: flip rate, frame time spread and stall causes, every 5 seconds.
    static const bool frame_stats = CfbStats::enabled;
    if (frame_stats) {
        using Clock = std::chrono::steady_clock;
        static Clock::time_point window_start = Clock::now(), last = window_start;
        static u32 frames;
        static double worst_ms;
        const auto now = Clock::now();
        const double frame_ms = std::chrono::duration<double, std::milli>(now - last).count();
        worst_ms = std::max(worst_ms, frame_ms);
        static std::vector<double> intervals;
        intervals.push_back(frame_ms);
        last = now;
        // Stall diagnostics: what happened during a long frame.
        static u64 last_gpu_ns, last_images, last_image_bytes, last_buffer_bytes;
        static u64 last_t[6], last_minflt, last_sigf, last_pc, last_pp, last_rc, last_rp;
        const u64 pc = CfbStats::protect_calls.load(), pp = CfbStats::protect_pages.load(),
                  rc = CfbStats::protect_revoke_calls.load(), rp = CfbStats::protect_revoke_pages.load();
        const u64 minflt = CfbStats::gpu_minor_faults.load(), sigf = CfbStats::gpu_signal_faults.load();
        static u64 last_copy_cpu, last_copy_sys, last_copy_flt;
        const u64 copy_cpu = CfbStats::t_copy_cpu.load(), copy_sys = CfbStats::copy_sys_us.load(),
                  copy_flt = CfbStats::copy_minflt.load();
        static u64 last_proc_flt, last_copy_ns, last_copy_bytes, last_rf, last_trf, last_twf;
        const u64 rf = CfbStats::read_faults.load(), trf = CfbStats::t_read_faults.load(),
                  twf = CfbStats::t_write_faults.load();
        // Every frame over 40 ms after the first, at most 10 per 5 s window.
        static bool primed = false;
        static u32 stalls_shown = 0;
        const bool stall = primed && frame_ms > 40.0 && stalls_shown < 10;
        stalls_shown += stall;
        primed = true;
        // Waits and work inside the long frame (window counters are reset every 5 s, so the
        // previous values are reset with them).
        static u64 last_wait[7];
        const u64 wait_now[7] = {CfbStats::t_readback_wait.load(), CfbStats::tick_wait_ns.load(),
                                 CfbStats::sync_recording_ns.load(), CfbStats::host_copies_wait_ns.load(),
                                 u64(Vulkan::g_cfb_compile_ns.load()), u64(Vulkan::g_cfb_compiles.load()),
                                 CfbStats::t_gc.load()};
        if (stall) {
            std::printf("Stall: %.1f ms frame; waits: readback %.1f ms, GPU ticks %.1f ms, "
                        "recorder %.1f ms, host copies %.1f ms; %llu compiles %.1f ms; GC %.1f ms\n",
                        frame_ms, (wait_now[0] - last_wait[0]) / 1e6, (wait_now[1] - last_wait[1]) / 1e6,
                        (wait_now[2] - last_wait[2]) / 1e6, (wait_now[3] - last_wait[3]) / 1e6,
                        static_cast<unsigned long long>(wait_now[5] - last_wait[5]),
                        (wait_now[4] - last_wait[4]) / 1e6, (wait_now[6] - last_wait[6]) / 1e6);
        }
        std::copy(std::begin(wait_now), std::end(wait_now), std::begin(last_wait));
        if (stall) {
            std::printf("       fault handlers: %llu read faults %.1f ms, write faults %.1f ms\n",
                        static_cast<unsigned long long>(rf - last_rf), (trf - last_trf) / 1e6,
                        (twf - last_twf) / 1e6);
        }
        last_rf = rf;
        last_trf = trf;
        last_twf = twf;
        const u64 copy_ns = CfbStats::t_copy.load(), copy_bytes = CfbStats::copy_bytes.load();
        u64 proc_flt = 0;
#ifndef _WIN32
        if (rusage usage{}; getrusage(RUSAGE_SELF, &usage) == 0) {
            proc_flt = usage.ru_minflt;
        }
#endif
        const u64 t_now[6] = {CfbStats::t_resident.load(), CfbStats::t_protect.load(),
                              CfbStats::t_image_create.load(), CfbStats::t_refresh.load(),
                              CfbStats::t_staging.load(), CfbStats::t_host_wait.load()};
        static u64 last_draws, last_dispatches, last_subs, last_sys, last_user, last_invol, last_vol;
        const u64 draws = CfbStats::draws.load(), dispatches = CfbStats::dispatches.load(),
                  subs = CfbStats::submissions.load(), sys_us = CfbStats::gpu_sys_us.load(),
                  user_us = CfbStats::gpu_user_us.load(), invol = CfbStats::gpu_invol_switches.load(),
                  vol = CfbStats::gpu_vol_switches.load();
        u64 gpu_ns = 0;
#ifdef _WIN32
        // Windows has no per-thread clock id; the thread's user + kernel time instead.
        static HANDLE gpu_thread = nullptr;
        if (!gpu_thread) {
            if (const unsigned long id = CfbStats::gpu_thread_id.load()) {
                gpu_thread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, id);
            }
        }
        if (FILETIME created, exited, kernel, user;
            gpu_thread && GetThreadTimes(gpu_thread, &created, &exited, &kernel, &user)) {
            const auto ns = [](const FILETIME& t) {
                return ((u64(t.dwHighDateTime) << 32) | t.dwLowDateTime) * 100;
            };
            gpu_ns = ns(kernel) + ns(user);
        }
#else
        if (const int clock = CfbStats::gpu_thread_clock.load(); clock != -1) {
            timespec ts{};
            clock_gettime(static_cast<clockid_t>(clock), &ts);
            gpu_ns = u64(ts.tv_sec) * 1000000000ull + u64(ts.tv_nsec);
        }
#endif
        const u64 images = CfbStats::images_registered.load();
        const u64 image_bytes = CfbStats::image_upload_bytes.load();
        const u64 buffer_bytes = CfbStats::buffer_upload_bytes.load();
        if (stall) {
            std::printf("       GPU thread on CPU %.1f ms; %llu images registered, "
                        "%.1f MB image uploads, %.1f MB buffer uploads\n",
                        (gpu_ns - last_gpu_ns) / 1e6,
                        static_cast<unsigned long long>(images - last_images),
                        (image_bytes - last_image_bytes) / 1e6,
                        (buffer_bytes - last_buffer_bytes) / 1e6);
            std::printf("       %llu draws, %llu dispatches, %llu submissions; GPU thread user %.1f ms, "
                        "kernel %.1f ms, %llu preempted, %llu waits\n",
                        static_cast<unsigned long long>(draws - last_draws),
                        static_cast<unsigned long long>(dispatches - last_dispatches),
                        static_cast<unsigned long long>(subs - last_subs), (user_us - last_user) / 1e3,
                        (sys_us - last_sys) / 1e3, static_cast<unsigned long long>(invol - last_invol),
                        static_cast<unsigned long long>(vol - last_vol));
        }
        if (stall) {
            std::printf("       ms in: resident %.1f, protect %.1f, image create %.1f, "
                        "image refresh %.1f, staging %.1f, waiting for host copies %.1f\n",
                        (t_now[0] - last_t[0]) / 1e6, (t_now[1] - last_t[1]) / 1e6,
                        (t_now[2] - last_t[2]) / 1e6, (t_now[3] - last_t[3]) / 1e6,
                        (t_now[4] - last_t[4]) / 1e6, (t_now[5] - last_t[5]) / 1e6);
            std::printf("       GPU thread page faults %llu (process %llu), protection faults %llu; "
                        "protect calls %llu (%llu pages), of which write-revoking %llu (%llu pages)\n",
                        static_cast<unsigned long long>(minflt - last_minflt),
                        static_cast<unsigned long long>(proc_flt - last_proc_flt),
                        static_cast<unsigned long long>(sigf - last_sigf),
                        static_cast<unsigned long long>(pc - last_pc),
                        static_cast<unsigned long long>(pp - last_pp),
                        static_cast<unsigned long long>(rc - last_rc),
                        static_cast<unsigned long long>(rp - last_rp));
        }
        last_pc = pc;
        last_pp = pp;
        last_rc = rc;
        last_rp = rp;
        last_minflt = minflt;
        if (stall && copy_ns > last_copy_ns) {
            std::printf("       guest copies %.1f MB in %.1f thread-ms, %.1f ms on CPU (kernel %.1f ms, "
                        "%llu page faults in large copies) (%.2f GB/s per thread)\n",
                        (copy_bytes - last_copy_bytes) / 1e6, (copy_ns - last_copy_ns) / 1e6,
                        (copy_cpu - last_copy_cpu) / 1e6, (copy_sys - last_copy_sys) / 1e3,
                        static_cast<unsigned long long>(copy_flt - last_copy_flt),
                        double(copy_bytes - last_copy_bytes) / double(copy_ns - last_copy_ns));
        }
        last_copy_ns = copy_ns;
        last_copy_cpu = copy_cpu;
        last_copy_sys = copy_sys;
        last_copy_flt = copy_flt;
        last_copy_bytes = copy_bytes;
        last_proc_flt = proc_flt;
        last_sigf = sigf;
        std::copy(std::begin(t_now), std::end(t_now), std::begin(last_t));
        last_draws = draws;
        last_dispatches = dispatches;
        last_subs = subs;
        last_sys = sys_us;
        last_user = user_us;
        last_invol = invol;
        last_vol = vol;
        last_gpu_ns = gpu_ns;
        last_images = images;
        last_image_bytes = image_bytes;
        last_buffer_bytes = buffer_bytes;
        ++frames;
        const double window = std::chrono::duration<double>(now - window_start).count();
        if (window >= 5.0) {
            const u32 compiles = Vulkan::g_cfb_compiles.exchange(0);
            const u64 compile_ns = Vulkan::g_cfb_compile_ns.exchange(0);
            const double capture_ms = Vulkan::g_cfb_capture_ns.exchange(0) / 1e6;
            const double async_ms = Vulkan::g_cfb_async_ns.exchange(0) / 1e6;
            const double wait_ms = Vulkan::g_cfb_compile_wait_ns.exchange(0) / 1e6;
            const double snapshot_ms = Vulkan::g_cfb_snapshot_ns.exchange(0) / 1e6;
            const double guest_wait_ms = Vulkan::g_cfb_guest_wait_ns.exchange(0) / 1e6;
            const u32 pending_draws = Vulkan::g_cfb_pending_draws.exchange(0);
            const u64 direct = Vulkan::Scheduler::direct_recordings.exchange(0);
            const u64 faults = CfbStats::tracker_faults.exchange(0);
            // GPU command thread CPU time per draw: comparable between builds even when the scene
            // (and so the frame rate) differs a little.
            static u64 window_draws = 0, window_gpu_us = 0;
            const u64 all_draws = CfbStats::draws.load();
            const u64 gpu_us = CfbStats::gpu_user_us.load() + CfbStats::gpu_sys_us.load();
            const double us_per_draw = all_draws > window_draws
                                           ? double(gpu_us - window_gpu_us) / (all_draws - window_draws)
                                           : 0.0;
            const double draws_per_frame = frames ? double(all_draws - window_draws) / frames : 0.0;
            window_draws = all_draws;
            window_gpu_us = gpu_us;
            std::printf("Frame stats: %.1f FPS, worst frame %.1f ms (vblank %u Hz); "
                        "%u shader/pipeline compiles, %.1f ms; async: capture %.1f ms, workers "
                        "%.1f ms, sync wait %.1f ms, snapshots %.1f ms, GPU capture wait %.1f ms, "
                        "%u pending draws; %llu recorder syncs; "
                        "%.0f write faults/s; GPU thread %.2f us/draw, "
                        "%.0f draws/frame, idle %.1f%%; blocked: recorder %.1f%%, host copies "
                        "%.1f%% (%.0f/frame), copy threads %.1f%%, GPU ticks %.1f%%; "
                        "reduced-size draws %.0f/frame of %.0f in the scene\n",
                        frames / window, worst_ms, EmulatorSettings.GetVblankFrequency(), compiles,
                        compile_ns / 1e6, capture_ms, async_ms, wait_ms, snapshot_ms, guest_wait_ms,
                        pending_draws,
                        static_cast<unsigned long long>(direct),
                        faults / window, us_per_draw, draws_per_frame,
                        CfbStats::gpu_idle_ns.exchange(0) / (window * 1e7),
                        CfbStats::sync_recording_ns.exchange(0) / (window * 1e7),
                        CfbStats::host_copies_wait_ns.exchange(0) / (window * 1e7),
                        frames ? double(CfbStats::host_copy_waits.exchange(0)) / frames : 0.0,
                        CfbStats::copy_threads_wait_ns.exchange(0) / (window * 1e7),
                        CfbStats::tick_wait_ns.exchange(0) / (window * 1e7),
                        frames ? double(CfbStats::reduced_draws.exchange(0)) / frames : 0.0,
                        frames ? double(CfbStats::scene_draws.exchange(0)) / frames : 0.0);
            presenter->GetRasterizer().GetPipelineCache().ReportCompilerStats();
            Vulkan::WaitDiagnostics::Report();
            // Frame pacing: spread of the guest flip intervals (judder that the mean hides).
            if (intervals.size() > 2) {
                std::vector<double> sorted = intervals;
                std::sort(sorted.begin(), sorted.end());
                const double median = sorted[sorted.size() / 2];
                double sum = 0, sq = 0;
                u32 spikes = 0;
                for (const double ms : intervals) {
                    sum += ms;
                    sq += ms * ms;
                    spikes += ms > 1.5 * median;
                }
                const double mean = sum / intervals.size();
                std::printf("Frame pacing: median %.2f ms, stddev %.2f ms, p99 %.2f ms, "
                            "%u frames over 1.5x median\n",
                            median, std::sqrt(std::max(0.0, sq / intervals.size() - mean * mean)),
                            sorted[std::min(sorted.size() - 1, sorted.size() * 99 / 100)], spikes);
            }
            intervals.clear();
            window_start = now;
            frames = 0;
            worst_ms = 0;
            stalls_shown = 0;
            std::fill(std::begin(last_wait) + 1, std::begin(last_wait) + 6, 0);
        }
    }

    // Update flip status.
    auto* port = req.port;
    {
        std::unique_lock lock{port->port_mutex};
        auto& flip_status = port->flip_status;
        flip_status.count++;
        flip_status.process_time = Libraries::Kernel::sceKernelGetProcessTime();
        flip_status.tsc = Libraries::Kernel::sceKernelReadTsc();
        flip_status.flip_arg = req.flip_arg;
        flip_status.current_buffer = req.index;
        if (req.eop) {
            --flip_status.gc_queue_num;
        }
        --flip_status.flip_pending_num;
    }
    if (g_cfb_presented_frames.fetch_add(1, std::memory_order_relaxed) == 0) {
        cfb_startup_stage(CFB_STARTUP_FIRST_FRAME, nullptr);
    }

    // Trigger flip events for the port.
    for (auto event : port->flip_events) {
        auto equeue = Kernel::GetEqueue(event);
        if (equeue != nullptr) {
            equeue->TriggerEvent(
                static_cast<u64>(OrbisVideoOutInternalEventId::Flip),
                Kernel::OrbisKernelEvent::Filter::VideoOut,
                reinterpret_cast<void*>(static_cast<u64>(OrbisVideoOutInternalEventId::Flip) |
                                        (req.flip_arg << 16)));
        }
    }

    // Reset prev flip label
    if (port->prev_index != -1) {
        port->buffer_labels[port->prev_index] = 0;
        port->SignalVoLabel();
    }
    // save to prev buf index
    port->prev_index = req.index;
}

void VideoOutDriver::DrawBlankFrame() {
    RunPresenter([this] {
        const auto empty_frame = presenter->PrepareBlankFrame(true);
        presenter->Present(empty_frame, false, false);
    }, true);
}

void VideoOutDriver::DrawLastFrame() {
    RunPresenter([this] {
        const auto frame = presenter->PrepareLastFrame();
        if (frame != nullptr) {
            presenter->Present(frame, true);
        }
    }, true);
}

// The finished frame shown again: no guest work, flip or vblank. Skipped while the swap thread is busy, so a new frame
// never waits behind repeats.
void VideoOutDriver::RepeatLastFrame() {
    DrawLastFrame();
}

namespace {
// Sleeps only: a repeat that wakes a little late is still shown, and the plan drops slots a late wake passed.
void WaitUntilSlot(std::chrono::steady_clock::time_point slot) {
    const auto wait = slot - std::chrono::steady_clock::now();
    if (wait <= std::chrono::steady_clock::duration::zero()) {
        return;
    }
#ifdef _WIN32
    thread_local const HANDLE timer =
        CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    LARGE_INTEGER due;
    due.QuadPart = -std::max<long long>(std::chrono::duration_cast<std::chrono::nanoseconds>(wait).count() / 100, 1);
    if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
        WaitForSingleObject(timer, INFINITE);
        return;
    }
#endif
    std::this_thread::sleep_for(wait);
}

// Present thread: the game and presented frame rates and the vblank stalls, a line each minute and when the window
// closes.
class FrameRateSummary {
public:
    explicit FrameRateSummary(std::chrono::steady_clock::time_point now)
        : clock_{now}, counters_{CfbOverlay::FrameCounters()}, debug_start_{now}, debug_counters_{counters_} {}

    void Tick(std::chrono::steady_clock::time_point now, std::chrono::nanoseconds period, int flip_rate) {
        DebugSimulation(now, flip_rate);
        if (stalls_.Tick(now, period)) {
            std::printf("VideoOut: a vblank started %.0f ms after the previous one (first stall this minute)\n",
                        stalls_.LongestMs());
        }
        auto& final_summary = CfbFrameReport::WindowCloseSummary();
        const auto report = CfbFrameReport::ReportDue(clock_, now, final_summary.Pending());
        if (report == CfbFrameReport::Report::None) {
            return;
        }
        if (report != CfbFrameReport::Report::FinalTooShort) {
            const double seconds = clock_.Seconds(now);
            const CfbFrameReport::Counters counters = CfbOverlay::FrameCounters();
            const CfbFrameReport::Rates rates = CfbFrameReport::RatesBetween(counters_, counters, seconds);
            if (rates.game_fps > 0.0 || rates.presented_fps > 0.0) {
                if (report == CfbFrameReport::Report::Final) {
                    std::printf("%s\n", CfbFrameReport::FinalHeader(seconds).c_str());
                }
                std::printf("%s\n", CfbFrameReport::SummaryLine(rates, stalls_.Count(), stalls_.LongestMs()).c_str());
            }
            counters_ = counters;
            stalls_.Take();
            clock_.Restart(now);
        }
        if (report != CfbFrameReport::Report::Minute) {
            final_summary.Done();
        }
    }

private:
    // DEBUG_SAULO: every 10 s, the engine's own progress sampled each vblank and what the guest and the window saw in
    // the same window. Runs only with the engine probe.
    void DebugSimulation(std::chrono::steady_clock::time_point now, int flip_rate) {
        CfbGpuEngineSample engine{};
        if (!CfbFrameReport::Engine().sample.load(std::memory_order_relaxed)) {
            return;
        }
        CfbEngineTimeline::Sample sample;
        if (CfbFrameReport::Engine().Sample(engine)) {
            CfbFrameReport::Session().EngineFrame(now, engine.frame_count);
            sample.valid = true;
            sample.frame_count = engine.frame_count;
            sample.flags = engine.flags;
            sample.buffer = engine.buffer;
            sample.labels_valid = engine.labels_valid != 0;
            sample.labels[0] = engine.labels[0];
            sample.labels[1] = engine.labels[1];
        }
        ++debug_vblanks_;
        const CfbFrameReport::Counters now_counters = CfbOverlay::FrameCounters();
        timeline_.Vblank(now, sample, now_counters.guest_flips, now_counters.presents,
                         CfbStats::draws.load(std::memory_order_relaxed));
        const double seconds = std::chrono::duration<double>(now - debug_start_).count();
        if (seconds < 10.0) {
            return;
        }
        std::printf("%s\n", timeline_.Report(now, seconds).c_str());
        if (const auto timing = CfbFrameReport::Engine().timing_report.load(std::memory_order_acquire)) {
            char line[4096];
            if (timing(seconds, line, sizeof(line))) {
                std::printf("%s\n", line);
            }
        }
        const CfbFrameReport::Rates rates = CfbFrameReport::RatesBetween(debug_counters_, now_counters, seconds);
        DebugFlips& flips = DebugFlipWindow();
        const u64 requests = g_debug_flip_requests.exchange(0, std::memory_order_relaxed);
        const u64 submissions = CfbStats::submissions.load(std::memory_order_relaxed);
        std::printf("DEBUG_SAULO VideoOut (%.1f s): vblank %.1f/s, guest flips (rendered frames) %.1f/s, presents "
                    "%.1f/s (repeats %.1f/s), engine %.1f frames/s, guest flip rate %d; flip requests %.1f/s, "
                    "buffers shown 0x%x, last buffer %d at 0x%llx, blank flips %llu; draws between flips %llu/%.0f/%llu "
                    "(min/mean/max), flips with no draw %llu; guest graphics submissions processed %llu\n",
                    seconds, debug_vblanks_ / seconds, rates.game_fps, rates.presented_fps, rates.repeat_fps,
                    std::max(rates.simulation_fps, 0.0), flip_rate, requests / seconds, flips.index_mask,
                    flips.last_index, static_cast<unsigned long long>(flips.last_address),
                    static_cast<unsigned long long>(flips.blank),
                    static_cast<unsigned long long>(flips.flips ? flips.draws_min : 0),
                    flips.flips ? double(flips.draws_sum) / double(flips.flips) : 0.0,
                    static_cast<unsigned long long>(flips.draws_max),
                    static_cast<unsigned long long>(flips.no_draw),
                    static_cast<unsigned long long>(submissions - debug_submissions_));
        const auto targets = CfbNativeContext::Targets().Snapshot();
        const auto copy_submissions = targets.submitted - target_submitted_;
        const auto copy_retirements = targets.retired - target_retired_;
        const auto copy_rejections = targets.rejected - target_rejected_;
        if (copy_submissions || copy_retirements || copy_rejections) {
            std::printf("DEBUG_SAULO VideoOut source targets (%.1f s): %llu copies tracked, %llu retired, "
                        "%llu pending, %llu unmatched labels\n",
                        seconds, static_cast<unsigned long long>(copy_submissions),
                        static_cast<unsigned long long>(copy_retirements),
                        static_cast<unsigned long long>(targets.submitted - targets.retired),
                        static_cast<unsigned long long>(copy_rejections));
        }
        target_submitted_ = targets.submitted;
        target_retired_ = targets.retired;
        target_rejected_ = targets.rejected;
        flips.Restart();
        debug_submissions_ = submissions;
        debug_start_ = now;
        debug_counters_ = now_counters;
        debug_vblanks_ = 0;
    }

    CfbFrameReport::SummaryClock clock_;
    CfbFrameReport::Counters counters_;
    CfbFrameReport::StallMonitor stalls_;
    std::chrono::steady_clock::time_point debug_start_;
    CfbFrameReport::Counters debug_counters_;
    u64 debug_submissions_ = CfbStats::submissions.load(std::memory_order_relaxed);
    u64 debug_vblanks_ = 0;
    u64 target_submitted_{}, target_retired_{}, target_rejected_{};
    CfbEngineTimeline::Timeline timeline_;
};
} // namespace

bool VideoOutDriver::SubmitFlip(VideoOutPort* port, s32 index, s64 flip_arg,
                                bool is_eop, u64 completion_label) {
    {
        std::unique_lock lock{port->port_mutex};
        if (index != -1 && port->flip_status.flip_pending_num > 16) {
            LOG_ERROR(Lib_VideoOut, "Flip queue is full");
            return false;
        }

        if (is_eop) {
            ++port->flip_status.gc_queue_num;
        }
        ++port->flip_status.flip_pending_num; // integral GPU and CPU pending flips counter
        g_debug_flip_requests.fetch_add(1, std::memory_order_relaxed);
        port->flip_status.submit_tsc = Libraries::Kernel::sceKernelReadTsc();
    }

    if (!is_eop) {
        // Non EOP flips can arrive from any thread so ask GPU thread to perform them. The fences
        // deferred to the recording threads are written before the guest can see the flip.
        liverpool->SendCommand([=, this]() {
            presenter->GetRasterizer().WaitHostCopies();
            presenter->GetRasterizer().WaitDeferredSignals();
            SubmitFlipInternal(port, index, flip_arg, is_eop);
        });
    } else {
        SubmitFlipInternal(port, index, flip_arg, is_eop, completion_label);
    }

    return true;
}

void VideoOutDriver::SubmitFlipInternal(VideoOutPort* port, s32 index, s64 flip_arg, bool is_eop,
                                        u64 completion_label) {
    Vulkan::Frame* frame;
    if (index == -1) {
        frame = presenter->PrepareBlankFrame(false);
    } else {
        const auto& buffer = port->buffer_slots[index];
        ASSERT_MSG(buffer.group_index >= 0, "Trying to flip an unregistered buffer!");
        const auto& group = port->groups[buffer.group_index];
        frame = presenter->PrepareFrame(group, buffer.address_left, flip_arg, completion_label);
    }

    {
        std::scoped_lock lock{mutex};
        requests.push({
            .frame = frame,
            .port = port,
            .flip_arg = flip_arg,
            .index = index,
            .eop = is_eop,
        });
    }
}

void VideoOutDriver::PresentThread(std::stop_token token) {
    const std::chrono::nanoseconds vblank_period(1000000000 /
                                                 EmulatorSettings.GetVblankFrequency());

    Common::SetCurrentThreadName("shadPS4:PresentThread");
    Common::SetCurrentThreadRealtime(vblank_period);

    // A stall is not repaid with vblanks back to back: the game would run those frames faster than real time.
    const u32 vblank_hz = EmulatorSettings.GetVblankFrequency();
    Common::AccurateTimer timer{vblank_hz, 2};
    auto& settings = CfbSettings::Get();
    int frame_rate = settings.frame_rate.load();
    bool vsync = settings.vsync.load();
    double display_hz = settings.display_refresh_hz.load();
    CfbFramePacing::RepeatPlan repeats;
    const auto start_pacing = [&] {
        const unsigned cadence = CfbFramePacing::RepeatCadenceHz(frame_rate, display_hz);
        repeats = CfbFramePacing::RepeatPlan{cadence, vblank_hz};
        CfbFrameReport::Session().Configure(frame_rate, display_hz, cadence, vsync);
        std::printf("VideoOut: vblank %u Hz, frame rate %s (game %d FPS), repeat cadence %s, VSync %s, display "
                    "%.2f Hz\n",
                    vblank_hz, CfbFramePacing::ModeName(frame_rate).c_str(),
                    cfb::frame_rate::Parse(std::to_string(frame_rate)).gameplay,
                    cadence ? (std::to_string(cadence) + " a second").c_str() : "none", vsync ? "on" : "off",
                    display_hz);
    };
    start_pacing();
    FrameRateSummary summary{std::chrono::steady_clock::now()};
    int logged_flip_rate = -1;

    const auto receive_request = [this] -> Request {
        std::scoped_lock lk{mutex};
        if (!requests.empty()) {
            const auto request = requests.front();
            requests.pop();
            return request;
        }
        return {};
    };

    while (!token.stop_requested()) {
        timer.Start();
        const auto tick_start = std::chrono::steady_clock::now();
        if (settings.frame_rate.load() != frame_rate || settings.vsync.load() != vsync ||
            settings.display_refresh_hz.load() != display_hz) {
            frame_rate = settings.frame_rate.load();
            vsync = settings.vsync.load();
            display_hz = settings.display_refresh_hz.load();
            start_pacing();
        }

        if (DebugState.IsGuestThreadsPaused()) {
            DrawLastFrame();
            timer.End();
            continue;
        }

        // Check if it's time to take a request.
        bool new_frame = false;
        auto& vblank_status = main_port.vblank_status;
        const int flip_rate = main_port.flip_rate;
        if (flip_rate != logged_flip_rate) {
            logged_flip_rate = flip_rate;
            std::printf("VideoOut: guest flip rate %d (a flip every %d vblanks, at most %d FPS)\n", flip_rate,
                        std::max(flip_rate, 0) + 1, int(vblank_hz) / (std::max(flip_rate, 0) + 1));
        }
        if (CfbFramePacing::GuestFlipDue(flip_rate, vblank_status.count)) {
            const auto request = receive_request();
            if (!request) {
                // The save list and the text entry stay live while the game draws nothing.
                const auto now = std::chrono::steady_clock::now();
                static auto last_redraw = now;
                if (main_port.is_open && CfbOverlay::CapturesInput() &&
                    now - last_redraw >= std::chrono::milliseconds(16)) {
                    last_redraw = now;
                    DrawLastFrame();
                } else if (timer.GetTotalWait().count() < 0) { // Dont draw too fast
                    if (!main_port.is_open) {
                        DrawBlankFrame();
                    } else if (ImGui::Core::MustKeepDrawing()) {
                        DrawLastFrame();
                    }
                }
            } else {
                new_frame = true;
                Flip(request);
                FRAME_END;
            }
        }

        {
            // Needs lock here as can be concurrently read by `sceVideoOutGetVblankStatus`
            std::scoped_lock lock{main_port.vo_mutex};

            // Trigger flip events for the port
            for (auto event : main_port.vblank_events) {
                auto equeue = Kernel::GetEqueue(event);
                if (equeue != nullptr) {
                    equeue->TriggerEvent(
                        static_cast<u64>(OrbisVideoOutInternalEventId::Vblank),
                        Kernel::OrbisKernelEvent::Filter::VideoOut,
                        reinterpret_cast<void*>(
                            static_cast<u64>(OrbisVideoOutInternalEventId::Vblank) |
                            (vblank_status.count << 16)));
                }
            }

            // Update vblank status
            vblank_status.count++;
            g_cfb_vblanks.fetch_add(1, std::memory_order_relaxed);
            vblank_status.process_time = Libraries::Kernel::sceKernelGetProcessTime();
            vblank_status.tsc = Libraries::Kernel::sceKernelReadTsc();
            main_port.vblank_cv.notify_all();
        }
        summary.Tick(tick_start, vblank_period, flip_rate);
        CfbFrameReport::Session().Vblank(tick_start, vblank_period);

        // The guest already has its vblank and flip; the slots left before the next vblank show the last frame again.
        repeats.BeginInterval(tick_start, vblank_period, new_frame);
        while (main_port.is_open && !token.stop_requested()) {
            const auto slot = repeats.NextRepeat();
            if (!slot) {
                break;
            }
            if (std::chrono::steady_clock::now() < *slot) {
                WaitUntilSlot(*slot);
            }
            RepeatLastFrame();
            repeats.Repeated(std::chrono::steady_clock::now());
        }

        timer.End();
    }
}

} // namespace Libraries::VideoOut

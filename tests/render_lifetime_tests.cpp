// Renderer memory under low video memory and sampler lifetime: the buffer arena's backing memory types, the image
// allocation fallback, and the sampler collection against in-flight draws. Production code with stand-in
// allocations and samplers: no Vulkan device.
#include <algorithm>
#include <cstdio>
#include <deque>
#include <memory>
#include <random>
#include <set>
#include <vector>

#include "common/device_lost.h"
#include "common/lru_cache.h"
#include "video_core/buffer_cache/backing_memory.h"
#include "video_core/renderer_vulkan/vk_semaphore.h"
#include "video_core/texture_cache/image.h"
#include "video_core/texture_cache/sampler_gc.h"

#include <vk_mem_alloc.h>

// Defined by the loader executable; the renderer objects this test links read it.
extern "C" {
std::uint64_t runtime_disabled_optimizations = 0;
}

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                                           \
    do {                                                                                           \
        ++g_checks;                                                                                \
        if (!(condition)) {                                                                        \
            ++g_failures;                                                                          \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                       \
        }                                                                                          \
    } while (0)

using VideoCore::AllocateBacking;
using VideoCore::BackingMemoryTypes;

// A 6 GB NVIDIA laptop: the driver does not page device memory out, so a new resident range of a buffer arena
// fails with VK_ERROR_OUT_OF_DEVICE_MEMORY. The arena takes another memory type it accepts before failing.
vk::PhysicalDeviceMemoryProperties NvidiaLikeMemory() {
    using Flag = vk::MemoryPropertyFlagBits;
    vk::PhysicalDeviceMemoryProperties props{};
    props.memoryTypeCount = 5;
    props.memoryTypes[0] = vk::MemoryType{{}, 1};
    props.memoryTypes[1] = vk::MemoryType{Flag::eDeviceLocal, 0};
    props.memoryTypes[2] = vk::MemoryType{Flag::eHostVisible | Flag::eHostCoherent, 1};
    props.memoryTypes[3] = vk::MemoryType{Flag::eHostVisible | Flag::eHostCoherent | Flag::eHostCached, 1};
    props.memoryTypes[4] = vk::MemoryType{Flag::eDeviceLocal | Flag::eHostVisible | Flag::eHostCoherent, 0};
    return props;
}

bool IsLocal(const vk::PhysicalDeviceMemoryProperties& props, u32 type) {
    return static_cast<bool>(props.memoryTypes[type].propertyFlags & vk::MemoryPropertyFlagBits::eDeviceLocal);
}

void BackingTypesFollowTheArenaRequirements() {
    const auto props = NvidiaLikeMemory();
    const std::vector<u32> types = BackingMemoryTypes(props, 0b10111, 1);
    CHECK((types == std::vector<u32>{1, 4, 0, 2}));
    // Only types in memoryTypeBits, each once, the preferred one first and device-local ones before system memory.
    CHECK(std::set<u32>(types.begin(), types.end()).size() == types.size());
    for (const u32 type : types) {
        CHECK(((0b10111u >> type) & 1) != 0);
    }
    CHECK(std::find(types.begin(), types.end(), 3u) == types.end());
    CHECK(IsLocal(props, types[0]) && IsLocal(props, types[1]) && !IsLocal(props, types[2]) &&
          !IsLocal(props, types[3]));
    CHECK((BackingMemoryTypes(props, 0b00010, 1) == std::vector<u32>{1}));
    CHECK((BackingMemoryTypes(props, 0b11111, 4) == std::vector<u32>{4, 1, 0, 2, 3}));
}

void BackingFallsBackOnlyWhenDeviceMemoryIsFull() {
    const auto props = NvidiaLikeMemory();
    const std::vector<u32> types = BackingMemoryTypes(props, 0b10111, 1);

    std::vector<u32> tried;
    const auto preferred = AllocateBacking(types, [&](u32 type) {
        tried.push_back(type);
        return vk::Result::eSuccess;
    });
    CHECK(preferred.result == vk::Result::eSuccess && preferred.type == 1 && preferred.attempts == 1);
    CHECK((tried == std::vector<u32>{1}));

    tried.clear();
    const auto fallback = AllocateBacking(types, [&](u32 type) {
        tried.push_back(type);
        return IsLocal(props, type) ? vk::Result::eErrorOutOfDeviceMemory : vk::Result::eSuccess;
    });
    CHECK(fallback.result == vk::Result::eSuccess && fallback.type == 0 && fallback.attempts == 3);
    CHECK((tried == std::vector<u32>{1, 4, 0}));

    tried.clear();
    const auto second_local = AllocateBacking(types, [&](u32 type) {
        tried.push_back(type);
        return type == 1 ? vk::Result::eErrorOutOfDeviceMemory : vk::Result::eSuccess;
    });
    CHECK(second_local.result == vk::Result::eSuccess && second_local.type == 4);
    CHECK((tried == std::vector<u32>{1, 4}));

    tried.clear();
    const auto nothing_fits = AllocateBacking(types, [&](u32 type) {
        tried.push_back(type);
        return vk::Result::eErrorOutOfDeviceMemory;
    });
    CHECK(nothing_fits.result == vk::Result::eErrorOutOfDeviceMemory);
    CHECK(nothing_fits.attempts == types.size() && tried == types);

    for (const vk::Result other : {vk::Result::eErrorOutOfHostMemory, vk::Result::eErrorDeviceLost,
                                   vk::Result::eErrorInitializationFailed,
                                   vk::Result::eErrorInvalidExternalHandle}) {
        tried.clear();
        const auto failure = AllocateBacking(types, [&](u32 type) {
            tried.push_back(type);
            return other;
        });
        CHECK(failure.result == other && failure.attempts == 1 && failure.type == 1);
        CHECK((tried == std::vector<u32>{1}));
    }

    tried.clear();
    const auto host_after_full = AllocateBacking(types, [&](u32 type) {
        tried.push_back(type);
        return type == 1 ? vk::Result::eErrorOutOfDeviceMemory : vk::Result::eErrorOutOfHostMemory;
    });
    CHECK(host_after_full.result == vk::Result::eErrorOutOfHostMemory && host_after_full.type == 4);
    CHECK((tried == std::vector<u32>{1, 4}));
}

struct ImageAttempt {
    VmaAllocationCreateFlags flags;
    VmaMemoryUsage usage;
    VkMemoryPropertyFlags required;
    VkMemoryPropertyFlags preferred;
};

std::vector<ImageAttempt> AllocateImage(const std::vector<VkResult>& results, VkResult& final_result) {
    vk::ImageCreateInfo image_ci{};
    image_ci.extent = vk::Extent3D{64, 32, 1};
    std::vector<ImageAttempt> attempts;
    final_result = VideoCore::AllocateImageWithFallback(image_ci, [&](const VmaAllocationCreateInfo& ci) {
        attempts.push_back({ci.flags, ci.usage, ci.requiredFlags, ci.preferredFlags});
        CHECK(ci.pool == VK_NULL_HANDLE);
        return attempts.size() <= results.size() ? results[attempts.size() - 1] : VK_ERROR_UNKNOWN;
    });
    return attempts;
}

void ImageFallbackKeepsItsConstraints() {
    VkResult result{};
    auto attempts = AllocateImage({VK_SUCCESS}, result);
    CHECK(result == VK_SUCCESS && attempts.size() == 1);
    CHECK(attempts[0].usage == VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE &&
          (attempts[0].flags & VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT));

    attempts = AllocateImage({VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_SUCCESS}, result);
    CHECK(result == VK_SUCCESS && attempts.size() == 2);
    CHECK(attempts[1].usage == VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE &&
          !(attempts[1].flags & VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT));

    attempts = AllocateImage({VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_SUCCESS}, result);
    CHECK(result == VK_SUCCESS && attempts.size() == 3);
    CHECK(attempts[2].usage == VMA_MEMORY_USAGE_AUTO_PREFER_HOST);

    // Exhausted: the last error comes back after three distinct attempts, never a fourth.
    attempts = AllocateImage(
        {VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY}, result);
    CHECK(result == VK_ERROR_OUT_OF_DEVICE_MEMORY && attempts.size() == 3);
    for (size_t i = 0; i < attempts.size(); ++i) {
        CHECK(attempts[i].required == 0 && attempts[i].preferred == 0);
        for (size_t j = 0; j < i; ++j) {
            CHECK(attempts[i].flags != attempts[j].flags || attempts[i].usage != attempts[j].usage);
        }
    }

    for (const VkResult other : {VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_DEVICE_LOST, VK_ERROR_FEATURE_NOT_PRESENT}) {
        attempts = AllocateImage({other}, result);
        CHECK(result == other && attempts.size() == 1);
    }
    attempts = AllocateImage({VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_OUT_OF_HOST_MEMORY}, result);
    CHECK(result == VK_ERROR_OUT_OF_HOST_MEMORY && attempts.size() == 2);
}

// Samplers as the texture cache keeps them: each draw that binds one stamps it with the tick being recorded; a
// collected sampler is destroyed by a deferred operation once the GPU has passed the tick of its collection.
struct StandInSampler {
    u32 id;
    size_t* destroyed_in_flight;
    size_t* destructions;
    const u64* gpu_done;
    u64 last_use;

    StandInSampler(u32 id_, size_t* in_flight, size_t* count, const u64* done, u64 tick)
        : id{id_}, destroyed_in_flight{in_flight}, destructions{count}, gpu_done{done}, last_use{tick} {}
    StandInSampler(const StandInSampler&) = delete;
    StandInSampler& operator=(const StandInSampler&) = delete;

    ~StandInSampler() {
        ++*destructions;
        *destroyed_in_flight += last_use > *gpu_done;
    }
};

struct SamplerCache {
    Common::LeastRecentlyUsedCache<u64, u64> lru;
    std::vector<std::shared_ptr<StandInSampler>> live;
    std::vector<size_t> lru_ids;
    std::deque<std::pair<u64, std::shared_ptr<StandInSampler>>> deferred;
    u64 gpu_done = 0;
    u64 current_tick = 1;
    size_t destroyed_in_flight = 0;
    size_t destructions = 0;
    size_t created = 0;
    size_t live_count = 0;

    u32 Create(u64 gc_tick) {
        const u32 id = static_cast<u32>(live.size());
        live.push_back(std::make_shared<StandInSampler>(id, &destroyed_in_flight, &destructions, &gpu_done,
                                                        current_tick));
        lru_ids.push_back(lru.Insert(id, gc_tick));
        ++created;
        ++live_count;
        return id;
    }

    void Use(u32 id, u64 gc_tick) {
        live[id]->last_use = current_tick;
        lru.Touch(lru_ids[id], gc_tick);
    }

    size_t Live() const {
        return live_count;
    }

    size_t Collect(u64 below_tick, size_t budget) {
        return VideoCore::CollectSamplers(
            lru, below_tick, budget, [this](u64 id) { return gpu_done < live[id]->last_use; },
            [this](u64 id) {
                lru.Free(lru_ids[id]);
                deferred.emplace_back(current_tick, std::move(live[id]));
                --live_count;
            });
    }

    // The scheduler's pending operations: run once the GPU has reached their tick.
    void Retire() {
        while (!deferred.empty() && gpu_done >= deferred.front().first) {
            deferred.pop_front();
        }
    }
};

void SamplersOutliveTheirDraws() {
    SamplerCache cache;
    cache.current_tick = 50;
    for (int i = 0; i < 9; ++i) {
        cache.Create(0);
    }
    cache.current_tick = 100;
    const u32 in_flight = cache.Create(0);
    cache.gpu_done = 99;
    CHECK(cache.Collect(1000, 100) == 9);
    CHECK(cache.live[in_flight] != nullptr);
    cache.Retire();
    CHECK(cache.destroyed_in_flight == 0);
    cache.gpu_done = 100;
    CHECK(cache.Collect(2000, 100) == 1);
    CHECK(cache.live[in_flight] == nullptr);
    cache.Retire();
    CHECK(cache.destructions == 10 && cache.destroyed_in_flight == 0);
}

// A collected sampler a draw recorded into a later tick still holds is destroyed only after that tick.
void CollectedSamplersWaitForTheGpu() {
    SamplerCache cache;
    const u32 id = cache.Create(0);
    cache.current_tick = 5;
    cache.gpu_done = 1;
    CHECK(cache.Collect(10, 1) == 1);
    CHECK(cache.deferred.size() == 1 && cache.deferred.front().first == 5);
    for (cache.gpu_done = 1; cache.gpu_done < 5; ++cache.gpu_done) {
        cache.Retire();
        CHECK(cache.destructions == 0);
    }
    cache.Retire();
    CHECK(cache.destructions == 1);
    CHECK(cache.live[id] == nullptr && cache.deferred.empty());
}

void CollectionKeepsItsBudgetAndOrder() {
    SamplerCache cache;
    for (u64 tick = 0; tick < 6; ++tick) {
        cache.Create(tick);
    }
    cache.current_tick = 2;
    cache.gpu_done = 10;
    CHECK(cache.Collect(100, 2) == 2);
    CHECK(cache.live[0] == nullptr && cache.live[1] == nullptr && cache.live[2] != nullptr);
    CHECK(cache.Collect(3, 100) == 2);
    CHECK(cache.live[2] == nullptr && cache.live[3] == nullptr && cache.live[4] != nullptr);
    CHECK(cache.Collect(100, 0) == 0);
    CHECK(cache.Live() == 2);
}

// The cache's handle moves into the deferred operation: one owner at a time, one destruction.
void RetiredSamplerHasOneOwner() {
    SamplerCache cache;
    const u32 id = cache.Create(0);
    std::weak_ptr<StandInSampler> watch = cache.live[id];
    cache.gpu_done = 1;
    CHECK(cache.Collect(5, 1) == 1);
    CHECK(cache.live[id] == nullptr && watch.use_count() == 1);
    const u32 again = cache.Create(6);
    CHECK(again != id && cache.live[again] != nullptr && !watch.expired());
    cache.Retire();
    CHECK(watch.expired() && cache.destructions == 1);
    CHECK(cache.Collect(5, 1) == 0);
}

void SamplerStressStaysBoundedAndSafe() {
    SamplerCache cache;
    std::mt19937 random{3};
    std::vector<u32> hot;
    for (int i = 0; i < 64; ++i) {
        hot.push_back(cache.Create(0));
    }
    size_t worst = 0;
    for (u64 gc_tick = 1; gc_tick <= 6000; ++gc_tick) {
        cache.current_tick = gc_tick * 3;
        for (u32 id : hot) {
            cache.Use(id, gc_tick);
        }
        for (int i = 0; i < 8; ++i) {
            cache.current_tick = gc_tick * 3 - random() % 3;
            cache.Create(gc_tick);
        }
        cache.current_tick = gc_tick * 3;
        cache.gpu_done = gc_tick * 3 - 4;
        if (cache.Live() >= 3000) {
            cache.Collect(gc_tick - std::min<u64>(16, gc_tick), 40);
        }
        cache.Retire();
        worst = std::max(worst, cache.Live());
    }
    std::printf("  samplers: %zu created, %zu live at most, %zu destroyed while in use\n", cache.created, worst,
                cache.destroyed_in_flight);
    CHECK(cache.destroyed_in_flight == 0);
    CHECK(worst < 4000);
    for (u32 id : hot) {
        CHECK(cache.live[id] != nullptr);
    }
}

// A lost device completes no tick, so the deferred destruction of a collected sampler never runs while the GPU may
// still read it; the queue still releases it once, at shutdown.
void DeviceLossNeverReleasesInFlightSamplers() {
    using namespace Common::DeviceLost;
    struct Parked {};
    struct Stopped {};
    Monitor monitor{Hooks{[](const char*) {}, nullptr, nullptr,
                          [](const char*, int) { throw Stopped{}; }, [] { throw Parked{}; }}};
    Vulkan::TimelineTicks ticks;
    ticks.gpu_tick = 3;
    ticks.current_tick = 8;
    const auto fail = [](const char*, s32, u64) {};

    SamplerCache cache;
    const u32 id = cache.Create(0);
    cache.current_tick = 7;
    cache.gpu_done = 3;
    CHECK(cache.Collect(10, 1) == 1);
    try {
        Vulkan::RefreshKnownTick(ticks, monitor, [](u64& counter) {
            counter = 0;
            return DeviceLostResult;
        }, fail);
        CHECK(false);
    } catch (const Stopped&) {
    }
    try {
        Vulkan::RefreshKnownTick(ticks, monitor, [](u64& counter) {
            counter = 7;
            return Success;
        }, fail);
        CHECK(false);
    } catch (const Parked&) {
    }
    cache.gpu_done = ticks.gpu_tick;
    cache.Retire();
    CHECK(cache.gpu_done == 3 && cache.destructions == 0 && cache.live[id] == nullptr);
    cache.deferred.clear();
    CHECK(cache.destructions == 1);
}

} // namespace

int main() {
    BackingTypesFollowTheArenaRequirements();
    BackingFallsBackOnlyWhenDeviceMemoryIsFull();
    ImageFallbackKeepsItsConstraints();
    SamplersOutliveTheirDraws();
    CollectedSamplersWaitForTheGpu();
    CollectionKeepsItsBudgetAndOrder();
    RetiredSamplerHasOneOwner();
    SamplerStressStaysBoundedAndSafe();
    DeviceLossNeverReleasesInFlightSamplers();
    std::printf("render lifetime tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}

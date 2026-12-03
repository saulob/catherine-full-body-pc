#include "trophies/trophy_runtime.h"

#include <atomic>

#include "trophies/trophy_service.h"
#include "utf8.h"

namespace {

cfb::trophies::TrophyService& Service() {
    static cfb::trophies::TrophyService service;
    return service;
}

std::atomic<TrophyNoticeSink> notice_sink{nullptr};

int NoticeGrade(cfb::trophies::Grade grade) {
    using cfb::trophies::Grade;
    switch (grade) {
    case Grade::kBronze:
        return TROPHY_NOTICE_BRONZE;
    case Grade::kSilver:
        return TROPHY_NOTICE_SILVER;
    case Grade::kGold:
        return TROPHY_NOTICE_GOLD;
    case Grade::kPlatinum:
        return TROPHY_NOTICE_PLATINUM;
    default:
        return TROPHY_NOTICE_UNKNOWN;
    }
}

// Every notice is taken, so none waits for a later unlock; without a sink they are only dropped.
void DeliverNotices() {
    cfb::trophies::UnlockNotice notice;
    while (Service().TakeNotice(notice)) {
        if (const TrophyNoticeSink sink = notice_sink.load()) {
            sink(notice.id, NoticeGrade(notice.grade), notice.name.c_str(), cfb::Utf8(notice.icon).c_str());
        }
    }
}

} // namespace

extern "C" {

void trophy_runtime_configure(const char *app0, const char *user_dir, int portuguese) {
    Service().Configure(cfb::PathFromUtf8(app0 ? app0 : ""), cfb::PathFromUtf8(user_dir ? user_dir : "user"),
                        portuguese != 0);
}

int32_t trophy_runtime_create_context(int32_t *context, int32_t user, uint32_t label, uint64_t options) {
    return Service().CreateContext(context, user, label, options);
}

int32_t trophy_runtime_create_handle(int32_t *handle) {
    return Service().CreateHandle(handle);
}

int32_t trophy_runtime_register_context(int32_t context, int32_t handle, uint64_t options) {
    return Service().RegisterContext(context, handle, options);
}

int32_t trophy_runtime_destroy_handle(int32_t handle) {
    return Service().DestroyHandle(handle);
}

int32_t trophy_runtime_destroy_context(int32_t context) {
    return Service().DestroyContext(context);
}

void trophy_runtime_set_notice_sink(TrophyNoticeSink sink) {
    notice_sink.store(sink);
}

int32_t trophy_runtime_unlock(int32_t context, int32_t handle, int32_t trophy_id, int32_t *platinum_id) {
    const int32_t status = Service().UnlockTrophy(context, handle, trophy_id, platinum_id);
    DeliverNotices();
    return status;
}

int32_t trophy_runtime_game_info(int32_t context, int32_t handle, void *details, void *data) {
    return Service().GetGameInfo(context, handle, details, data);
}

int32_t trophy_runtime_trophy_info(int32_t context, int32_t handle, int32_t trophy_id, void *details, void *data) {
    return Service().GetTrophyInfo(context, handle, trophy_id, details, data);
}

int32_t trophy_runtime_unlock_state(int32_t context, int32_t handle, uint32_t *flags, uint32_t *count) {
    return Service().GetUnlockState(context, handle, reinterpret_cast<cfb::trophies::FlagArray *>(flags), count);
}

}

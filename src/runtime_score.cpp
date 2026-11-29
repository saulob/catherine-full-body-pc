// libSceNpScore with Online play on. The game records its online match result on boards 600-610 when a match runs to
// its end; that record is the match's completion signal for the lobby. Scores are accepted and not kept: the original
// PSN rankings do not exist here, so ranking reads answer an empty board rather than invented entries.
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <mutex>

#include "runtime_online.h"

#define CFB_SYSV __attribute__((sysv_abi))

// The game build provides the image base through the loader; headless tests link this file without it.
extern "C" __attribute__((weak)) uint64_t cfb_guest_image_base(void) { return 0; }

namespace cfb::online {
namespace {

constexpr int32_t kInvalidArgument = int32_t(0x80550003);
constexpr uint32_t kFirstResultBoard = 600, kLastResultBoard = 610;

std::mutex g_mutex;
std::map<int32_t, int32_t> g_requests; // request id -> result once finished
int32_t g_next_id = 0x200;

int32_t NewId() {
    std::lock_guard<std::mutex> lock(g_mutex);
    const int32_t id = g_next_id++;
    g_requests[id] = 0;
    return id;
}

int32_t Finish(int32_t request, int32_t result) {
    std::lock_guard<std::mutex> lock(g_mutex);
    auto it = g_requests.find(request);
    if (it == g_requests.end()) return kInvalidArgument;
    it->second = result;
    return 0;
}

// DEBUG_SAULO: the steady clock the Matching2 lines use.
unsigned long long NowMs() {
    return (unsigned long long)std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

void Recorded(uint32_t board) {
    if ((board >= kFirstResultBoard && board <= kLastResultBoard) || board == 505) match_result_recorded(board);
}

CFB_SYSV int32_t score_title_ctx(const void* label, uint64_t self) {
    (void)label, (void)self;
    return NewId();
}
CFB_SYSV int32_t score_create_request(int32_t title) {
    (void)title;
    return NewId();
}
CFB_SYSV int32_t score_delete(int32_t id) {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_requests.erase(id) ? 0 : kInvalidArgument;
}
CFB_SYSV int32_t score_abort(int32_t id) { return Finish(id, kInvalidArgument); }
CFB_SYSV int32_t score_poll(int32_t id, int32_t* result) {
    std::lock_guard<std::mutex> lock(g_mutex);
    auto it = g_requests.find(id);
    if (it == g_requests.end()) return kInvalidArgument;
    if (result) *result = it->second;
    return 0;
}
// RecordScore(Async)(request, board u32, score s64, comment*, game info*, provisional rank u32*, compare date*, option*)
CFB_SYSV int32_t score_record(int32_t request, uint32_t board, int64_t score, const void* comment, const void* info,
                              uint32_t* rank) {
    (void)score, (void)comment, (void)info;
    if (rank) *rank = 0;
    const uint64_t caller = (uint64_t)(uintptr_t)__builtin_return_address(0);
    const uint64_t base = cfb_guest_image_base();
    std::printf("DEBUG_SAULO Score [t=%llu ms]: RecordScore board %u score %lld caller image+0x%llx\n", NowMs(), board,
                (long long)score, (unsigned long long)(caller >= base ? caller - base : caller));
    Recorded(board);
    return Finish(request, 0);
}
CFB_SYSV int32_t score_record_game_data(int32_t request) {
    std::printf("DEBUG_SAULO Score [t=%llu ms]: RecordGameData\n", NowMs());
    return Finish(request, 0);
}
// GetRankingByRangeA(Async)(request, board, start rank, rank array*, size, comment array*, size, info array*, size,
// count, last sort date*, total record*): an empty board.
CFB_SYSV int32_t score_ranking_range(int32_t request, uint32_t board, uint32_t start, void* ranks, uint64_t ranks_size,
                                     void* comments, uint64_t comments_size, void* infos, uint64_t infos_size,
                                     uint64_t count, uint64_t* last, uint32_t* total) {
    (void)board, (void)start, (void)count;
    if (ranks && ranks_size) std::memset(ranks, 0, ranks_size);
    if (comments && comments_size) std::memset(comments, 0, comments_size);
    if (infos && infos_size) std::memset(infos, 0, infos_size);
    if (last) *last = 0;
    if (total) *total = 0;
    return Finish(request, 0);
}
// The remaining reads (by account, friends, game data, board info) have layouts not verified here: they fail cleanly.
CFB_SYSV int32_t score_unavailable(int32_t request) {
    std::printf("DEBUG_SAULO Score [t=%llu ms]: a read by account, friends or board info answered signed out\n", NowMs());
    Finish(request, int32_t(0x80550006));
    return int32_t(0x80550006);
}
CFB_SYSV int32_t score_ok() { return 0; }
// SanitizeComment(request, comment, sanitized[64], option): nothing is filtered.
CFB_SYSV int32_t score_sanitize(int32_t request, const char* comment, char* sanitized) {
    (void)request;
    if (!comment || !sanitized) return kInvalidArgument;
    std::snprintf(sanitized, 64, "%s", comment);
    return 0;
}

struct Export {
    const char* name;
    void* function;
};

#define FN(name, fn) {name, reinterpret_cast<void*>(&fn)}
const Export kExports[] = {
    FN("sceNpScoreCreateNpTitleCtxA", score_title_ctx),
    FN("sceNpScoreDeleteNpTitleCtx", score_delete),
    FN("sceNpScoreCreateRequest", score_create_request),
    FN("sceNpScoreDeleteRequest", score_delete),
    FN("sceNpScoreAbortRequest", score_abort),
    FN("sceNpScorePollAsync", score_poll),
    FN("sceNpScoreRecordScore", score_record),
    FN("sceNpScoreRecordScoreAsync", score_record),
    FN("sceNpScoreRecordGameData", score_record_game_data),
    FN("sceNpScoreRecordGameDataAsync", score_record_game_data),
    FN("sceNpScoreGetRankingByRangeA", score_ranking_range),
    FN("sceNpScoreGetRankingByRangeAAsync", score_ranking_range),
    FN("sceNpScoreGetRankingByAccountId", score_unavailable),
    FN("sceNpScoreGetRankingByAccountIdAsync", score_unavailable),
    FN("sceNpScoreGetFriendsRankingA", score_unavailable),
    FN("sceNpScoreGetGameDataByAccountId", score_unavailable),
    FN("sceNpScoreGetGameDataByAccountIdAsync", score_unavailable),
    FN("sceNpScoreGetBoardInfo", score_unavailable),
    FN("sceNpScoreCensorComment", score_ok),
    FN("sceNpScoreSanitizeComment", score_sanitize),
};
#undef FN

} // namespace

uintptr_t score_export(const std::string& symbol) {
    for (const Export& e : kExports)
        if (symbol == e.name) return reinterpret_cast<uintptr_t>(e.function);
    return 0;
}

} // namespace cfb::online

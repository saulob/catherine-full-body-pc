#include <algorithm>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>

#include "game_patch.h"
#include "net/lobby_link.h"
#include "runtime_online.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

extern "C" __attribute__((weak)) uint64_t cfb_guest_image_base(void) { return 0; }
extern "C" __attribute__((weak)) uint64_t cfb_guest_image_size(void);

namespace cfb::online {
namespace {

using Clock = std::chrono::steady_clock;
using net::Json;

constexpr int32_t kInvalidArgument = int32_t(0x80550704);
constexpr int32_t kNoLogin = int32_t(0x80550705);
constexpr int32_t kTooManyObjects = int32_t(0x80550706);
constexpr int32_t kAborted = int32_t(0x80550707);
constexpr int32_t kBadResponse = int32_t(0x80550708);
constexpr int32_t kInsufficientArgument = int32_t(0x8055070c);
constexpr int32_t kInvalidId = int32_t(0x8055070e);
constexpr int32_t kInvalidAlignment = int32_t(0x80550714);
constexpr int32_t kPendingRequest = int32_t(0x80550717);
constexpr int32_t kRankingNotFound = int32_t(0x80550812);
constexpr int32_t kTimedOut = int32_t(0x8055001a);
constexpr uint32_t kFirstRankedBoard = 600, kLastRankedBoard = 610;
constexpr size_t kMaxScoreContexts = 32;
constexpr auto kRequestTimeout = std::chrono::seconds(10);

struct Request {
    int32_t title;
    uint64_t generation = 0;
    Clock::time_point deadline;
    std::optional<int32_t> result;
};

struct ScoreRequests {
    std::mutex mutex;
    std::condition_variable wake;
    std::set<int32_t> titles;
    std::map<int32_t, Request> requests;
    int32_t next_id = 0x200;
};

ScoreRequests& Requests() {
    // The lobby transport can finish a request during static destruction.
    static auto* state = new ScoreRequests;
    return *state;
}

unsigned long long NowMs() {
    return static_cast<unsigned long long>(
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count());
}

bool RankedBoard(uint32_t board) {
    return board >= kFirstRankedBoard && board <= kLastRankedBoard;
}

int32_t StartRequest(int32_t id, uint64_t& generation) {
    auto& state = Requests();
    std::lock_guard lock(state.mutex);
    auto it = state.requests.find(id);
    if (it == state.requests.end()) return kInvalidId;
    Request& request = it->second;
    if (request.result == kAborted) return kAborted;
    if (request.generation && !request.result && Clock::now() < request.deadline) return kPendingRequest;
    request.result.reset();
    request.deadline = Clock::now() + kRequestTimeout;
    generation = ++request.generation;
    return 0;
}

int32_t RequestResult(int32_t id, int32_t* result, bool wait) {
    auto& state = Requests();
    std::unique_lock lock(state.mutex);
    for (;;) {
        auto it = state.requests.find(id);
        if (it == state.requests.end()) return kInvalidId;
        Request& request = it->second;
        if (!request.generation && !request.result) return kPendingRequest;
        if (!request.result && Clock::now() >= request.deadline) request.result = kTimedOut;
        if (request.result) {
            if (result) *result = *request.result;
            return 0;
        }
        if (!wait) return 1;
        const auto deadline = request.deadline;
        state.wake.wait_until(lock, deadline);
    }
}

int32_t ReturnResult(int32_t request, bool asynchronous) {
    if (asynchronous) return 0;
    int32_t result = 0;
    const int32_t status = RequestResult(request, &result, true);
    return status < 0 ? status : result;
}

int32_t OnlineError(const std::string& code) {
    if (code == "ok") return 0;
    if (code == "unauthorized" || code == "no_session" || code == net::kUnreachable) return kNoLogin;
    if (code == "timeout" || code == net::kLinkLost) return kTimedOut;
    if (code == "bad_request") return kInvalidArgument;
    if (code == "unverified_match" || code == "not_found") return kRankingNotFound;
    return kBadResponse;
}

using ScoreOutput = std::function<int32_t(const Json&)>;
ScoreReply CompleteReply(int32_t id, uint64_t generation, ScoreOutput output) {
    return [id, generation, output = std::move(output)](const std::string& code, const Json& body) {
        auto& state = Requests();
        std::lock_guard lock(state.mutex);
        auto it = state.requests.find(id);
        if (it == state.requests.end() || it->second.generation != generation || it->second.result) return;
        Request& request = it->second;
        const int32_t error = Clock::now() >= request.deadline ? kTimedOut : OnlineError(code);
        request.result = error || !output ? error : output(body);
        state.wake.notify_all();
    };
}

int32_t ImmediateResult(int32_t id, int32_t result) {
    uint64_t generation = 0;
    const int32_t error = StartRequest(id, generation);
    if (error) return error;
    CompleteReply(id, generation, [result](const Json&) { return result; })("ok", Json());
    return result;
}

CFB_GUEST_ABI int32_t score_title_ctx(uint32_t label, int32_t self) {
    (void)self;
    if (label == std::numeric_limits<uint32_t>::max()) return kInvalidArgument;
    auto& state = Requests();
    std::lock_guard lock(state.mutex);
    if (state.titles.size() >= kMaxScoreContexts || state.next_id == std::numeric_limits<int32_t>::max())
        return kTooManyObjects;
    const int32_t id = state.next_id++;
    state.titles.insert(id);
    return id;
}

CFB_GUEST_ABI int32_t score_create_request(int32_t title) {
    auto& state = Requests();
    std::lock_guard lock(state.mutex);
    if (!state.titles.contains(title)) return kInvalidId;
    if (state.requests.size() >= kMaxScoreContexts || state.next_id == std::numeric_limits<int32_t>::max())
        return kTooManyObjects;
    const int32_t id = state.next_id++;
    state.requests.emplace(id, Request{title, 0, {}, {}});
    return id;
}

CFB_GUEST_ABI int32_t score_delete_title(int32_t title) {
    auto& state = Requests();
    std::lock_guard lock(state.mutex);
    if (!state.titles.erase(title)) return kInvalidId;
    std::erase_if(state.requests, [title](const auto& entry) { return entry.second.title == title; });
    state.wake.notify_all();
    return 0;
}

CFB_GUEST_ABI int32_t score_delete(int32_t id) {
    auto& state = Requests();
    std::lock_guard lock(state.mutex);
    if (!state.requests.erase(id)) return kInvalidId;
    state.wake.notify_all();
    return 0;
}

CFB_GUEST_ABI int32_t score_abort(int32_t id) {
    auto& state = Requests();
    std::lock_guard lock(state.mutex);
    auto it = state.requests.find(id);
    if (it == state.requests.end()) return kInvalidId;
    it->second.result = kAborted;
    state.wake.notify_all();
    return 0;
}

CFB_GUEST_ABI int32_t score_poll(int32_t id, int32_t* result) { return RequestResult(id, result, false); }
CFB_GUEST_ABI int32_t score_wait(int32_t id, int32_t* result) { return RequestResult(id, result, true); }

struct ScoreRank {
    char online_id[20];
    uint8_t reserved[68];
    int32_t pc_id;
    uint32_t serial;
    uint32_t rank;
    uint32_t highest;
    int32_t has_game_data;
    uint32_t padding;
    int64_t points;
    uint64_t recorded;
    uint64_t account;
    uint64_t reserved_end;
};
struct PlayerRank {
    int32_t has_data;
    int32_t padding;
    ScoreRank data;
};
struct ScoreInfo {
    uint64_t size;
    uint8_t data[189];
    uint8_t padding[3];
};
struct BoardInfo {
    uint32_t rank_limit;
    uint32_t update_mode;
    uint32_t sort_mode;
    uint32_t upload_num_limit;
    uint64_t upload_size_limit;
};
struct FriendOptions {
    uint64_t size;
    const uint32_t* start;
    uint32_t* hits;
};
static_assert(sizeof(ScoreRank) == 0x90 && offsetof(ScoreRank, pc_id) == 0x58 &&
              offsetof(ScoreRank, points) == 0x70 && offsetof(ScoreRank, account) == 0x80);
static_assert(sizeof(PlayerRank) == 0x98 && offsetof(PlayerRank, data) == 8 && sizeof(ScoreInfo) == 0xc8);
static_assert(sizeof(BoardInfo) == 24 && sizeof(FriendOptions) == 24);
constexpr uint32_t kMaxRankingCount = 100, kMaxAccountCount = 101;
constexpr uint64_t kCommentBytes = 64;

uint32_t ReadU32(const Json& field) {
    const auto value = field.as_int(-1);
    return value >= 0 && value <= std::numeric_limits<uint32_t>::max() ? static_cast<uint32_t>(value) : 0;
}

uint64_t ReadDate(const Json& field) {
    constexpr uint64_t kUnixEpoch = 62135596800000000;
    const auto value = field.as_int();
    return value > 0 && value <= 253402300799999LL ? kUnixEpoch + static_cast<uint64_t>(value) * 1000 : 0;
}

bool ReadRank(const Json& value, ScoreRank& rank) {
    const std::string& points = value["score"].as_string();
    const auto parsed = std::from_chars(points.data(), points.data() + points.size(), rank.points);
    if (parsed.ec != std::errc() || parsed.ptr != points.data() + points.size()) return false;
    rank.account = value["account"].as_u64();
    rank.serial = ReadU32(value["serial"]);
    rank.rank = ReadU32(value["rank"]);
    rank.highest = ReadU32(value["highest"]);
    rank.recorded = ReadDate(value["recorded"]);
    const auto& online_id = value["name"].as_string();
    constexpr size_t kOnlineIdLength = 16;
    if (online_id.empty() || online_id.size() > kOnlineIdLength || online_id.find('\0') != std::string::npos)
        return false;
    std::memcpy(rank.online_id, online_id.data(), online_id.size());
    return rank.account && rank.serial && rank.rank;
}

// A short-lived snapshot of a ranking's first page and known total. The native game pages a board in
// batches of 100 and keeps asking past the last entry; serving verified empty pages locally when the offset
// is beyond the total avoids spending the account's ranking budget on pagination.
struct RankingSnapshot {
    uint32_t total = 0;
    Json rows = Json::Array();
    Clock::time_point seen{};
    bool valid = false;
};
std::map<std::string, RankingSnapshot> g_rankings;
struct BoardTotal {
    uint32_t total = 0;
    Clock::time_point seen{};
};
std::map<uint32_t, BoardTotal> g_board_total;
constexpr auto kRankingTtl = std::chrono::seconds(5);
constexpr size_t kRankingCacheEntries = 64;

std::string RankingKey(const Json& query) {
    std::string key = std::to_string(ReadU32(query["board"])) + ":" + query["scope"].as_string();
    if (query["accounts"].is_array()) {
        std::vector<std::string> ids;
        for (const Json& id : query["accounts"].items()) ids.push_back(id.as_string());
        std::sort(ids.begin(), ids.end());
        for (const std::string& id : ids) key += ":" + id;
    }
    return key;
}

void PruneRankings(Clock::time_point now) {
    for (auto it = g_rankings.begin(); it != g_rankings.end();) {
        if (now - it->second.seen > kRankingTtl) it = g_rankings.erase(it);
        else ++it;
    }
    for (auto it = g_board_total.begin(); it != g_board_total.end();) {
        if (now - it->second.seen > kRankingTtl) it = g_board_total.erase(it);
        else ++it;
    }
}

void InvalidateRankings(uint32_t board) {
    const std::string prefix = std::to_string(board) + ":";
    for (auto it = g_rankings.begin(); it != g_rankings.end();) {
        if (it->first.rfind(prefix, 0) == 0) it = g_rankings.erase(it);
        else ++it;
    }
    g_board_total.erase(board);
}

template <bool Async>
CFB_GUEST_ABI int32_t score_record(int32_t request, uint32_t board, int64_t score, const void*, const ScoreInfo* info,
                                   uint32_t* rank, const uint64_t* compare_date, const void* option) {
    if (option || compare_date || (info && info->size > sizeof(info->data))) return kInvalidArgument;
    const uintptr_t caller = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
    const uint64_t base = cfb_guest_image_base();
    const uint64_t size = cfb_guest_image_size ? cfb_guest_image_size() : 0;
    const uint64_t offset = caller >= base && caller - base < size ? caller - base : 0;
    std::printf("DEBUG_SAULO Score [t=%llu ms]: RecordScore board %u score %lld caller image+0x%llx%s\n", NowMs(),
                board, static_cast<long long>(score), static_cast<unsigned long long>(offset),
                RankedBoard(board) ? "" : " outside supported online boards");
    uint64_t generation = 0;
    const int32_t error = StartRequest(request, generation);
    if (error) return error;
    auto done = CompleteReply(request, generation, [rank](const Json& reply) {
        if (rank) *rank = ReadU32(reply["rank"]);
        return 0;
    });
    if (RankedBoard(board)) {
        {
            auto& state = Requests();
            std::lock_guard lock(state.mutex);
            InvalidateRankings(board);
        }
        match_result_recorded(board, score, std::move(done));
    } else {
        done("ok", Json());
    }
    return ReturnResult(request, Async);
}

CFB_GUEST_ABI int32_t score_record_game_data(int32_t request) {
    std::printf("DEBUG_SAULO Score [t=%llu ms]: RecordGameData has no upload service\n", NowMs());
    return ImmediateResult(request, 0);
}

template <bool Async>
CFB_GUEST_ABI int32_t score_get_game_data(int32_t request, uint32_t, uint64_t, uint64_t* total, uint64_t, void*,
                                          const void* option) {
    if (option) return kInvalidArgument;
    uint64_t generation = 0;
    const int32_t error = StartRequest(request, generation);
    if (error) return error;
    CompleteReply(request, generation, [total](const Json&) {
        if (total) *total = 0;
        return kRankingNotFound;
    })("ok", Json());
    return ReturnResult(request, Async);
}

struct RankingBuffers {
    void* ranks;
    uint64_t ranks_size;
    void* comments;
    uint64_t comments_size;
    ScoreInfo* infos;
    uint64_t infos_size;
    uint64_t count;
    uint64_t* last;
    uint32_t* total;
};
using Accounts = std::vector<uint64_t>;

int32_t ReadResults(const Json& reply, const RankingBuffers& out, const Accounts& accounts, uint32_t* hits) {
    const uint32_t total = ReadU32(reply["total"]);
    const Json& rows = reply["rows"];
    if (!rows.is_array() || rows.size() > out.count || rows.size() > total) return kBadResponse;
    std::vector<ScoreRank> results;
    results.reserve(rows.size());
    for (const Json& row : rows.items()) {
        ScoreRank rank = {};
        if (!ReadRank(row, rank)) return kBadResponse;
        results.push_back(rank);
    }

    std::memset(out.ranks, 0, out.ranks_size);
    if (out.comments) std::memset(out.comments, 0, out.comments_size);
    if (out.infos) std::memset(out.infos, 0, out.infos_size);
    if (out.last) *out.last = ReadDate(reply["last"]);
    if (out.total) *out.total = total;
    if (hits) *hits = static_cast<uint32_t>(results.size());

    if (accounts.empty()) {
        std::copy(results.begin(), results.end(), static_cast<ScoreRank*>(out.ranks));
    } else {
        auto* records = static_cast<PlayerRank*>(out.ranks);
        for (size_t n = 0; n < accounts.size(); ++n) {
            const auto found = std::find_if(results.begin(), results.end(), [&](const ScoreRank& result) {
                return result.account == accounts[n];
            });
            if (found != results.end()) records[n] = PlayerRank{1, 0, *found};
        }
    }
    return static_cast<int32_t>(results.size());
}

Json ReadQuery(uint32_t board, const char* scope, uint32_t start, uint32_t count) {
    Json query = Json::Object();
    query.set("board", board);
    query.set("scope", scope);
    query.set("from", start);
    query.set("count", count);
    return query;
}

int32_t DispatchRead(int32_t request, Json query, ScoreOutput output, bool asynchronous, bool cache = true) {
    uint64_t generation = 0;
    const int32_t error = StartRequest(request, generation);
    if (error) return error;
    const uint32_t board = ReadU32(query["board"]);
    std::string scope = query["scope"].as_string();
    const uint32_t start = ReadU32(query["from"]);
    const uint32_t count = ReadU32(query["count"]);
    std::printf("DEBUG_SAULO Score [t=%llu ms]: ranking board %u %s from %u count %u\n", NowMs(), board,
                scope.c_str(), start, count);
    const std::string key = RankingKey(query);
    Json cached_reply;
    if (cache) {
        auto& state = Requests();
        std::lock_guard lock(state.mutex);
        const auto now = Clock::now();
        PruneRankings(now);
        const auto it = g_rankings.find(key);
        const RankingSnapshot* snap = it != g_rankings.end() && it->second.valid && now - it->second.seen <= kRankingTtl
                                         ? &it->second
                                         : nullptr;
        uint32_t known_total = 0;
        bool have_total = false;
        if (snap) {
            known_total = snap->total;
            have_total = true;
        } else {
            const auto board = g_board_total.find(ReadU32(query["board"]));
            if (board != g_board_total.end() && now - board->second.seen <= kRankingTtl) {
                known_total = board->second.total;
                have_total = true;
            }
        }
        if (have_total) {
            if (start > 1 && start > known_total) {
                cached_reply = Json::Object();
                cached_reply.set("rows", Json::Array());
                cached_reply.set("total", int64_t(known_total));
                cached_reply.set("last", int64_t(0));
            } else if (start == 1 && snap) {
                Json rows = Json::Array();
                for (const Json& row : snap->rows.items()) {
                    if (rows.size() >= count) break;
                    rows.push(row);
                }
                cached_reply = Json::Object();
                cached_reply.set("rows", std::move(rows));
                cached_reply.set("total", int64_t(snap->total));
            }
        }
        if (cached_reply.is_null() && start > 1)
            std::printf("DEBUG_SAULO Score [t=%llu ms]: ranking board %u %s from %u cache miss (have_total=%d total=%u)\n",
                        NowMs(), board, scope.c_str(), start, have_total ? 1 : 0, known_total);
    }
    if (!cached_reply.is_null()) {
        std::printf("DEBUG_SAULO Score [t=%llu ms]: ranking board %u %s from %u served from snapshot (total %u)\n",
                    NowMs(), board, scope.c_str(), start, ReadU32(cached_reply["total"]));
        CompleteReply(request, generation, std::move(output))("ok", std::move(cached_reply));
        return ReturnResult(request, asynchronous);
    }
    auto done = CompleteReply(request, generation, std::move(output));
    auto response = [done, board, scope, key, cache](std::string code, Json reply) {
        std::printf("DEBUG_SAULO Score [t=%llu ms]: ranking board %u %s response %s rows %zu total %u\n", NowMs(),
                    board, scope.c_str(), code.c_str(), reply["rows"].size(), ReadU32(reply["total"]));
        if (cache && code == "ok") {
            auto& state = Requests();
            std::lock_guard lock(state.mutex);
            if (g_rankings.size() >= kRankingCacheEntries) PruneRankings(Clock::now());
            RankingSnapshot snap;
            snap.total = ReadU32(reply["total"]);
            snap.rows = reply["rows"];
            snap.seen = Clock::now();
            snap.valid = true;
            g_rankings[key] = std::move(snap);
            g_board_total[board] = BoardTotal{ReadU32(reply["total"]), Clock::now()};
        }
        done(std::move(code), std::move(reply));
    };
    if (!request_online_score("score.read", std::move(query), response)) response(net::kUnreachable, Json());
    return ReturnResult(request, asynchronous);
}

int32_t ReadRanking(int32_t request, uint32_t board, const char* scope, uint32_t start, RankingBuffers out,
                    bool asynchronous, Accounts accounts = {}, bool include_self = false, uint32_t* hits = nullptr) {
    const bool by_account = !accounts.empty();
    const uint32_t max_count = by_account ? kMaxAccountCount : kMaxRankingCount;
    if (!out.count || !out.ranks) return kInsufficientArgument;
    if (out.count > max_count || !start || start > std::numeric_limits<int32_t>::max()) return kInvalidArgument;
    if (out.ranks_size != out.count * (by_account ? sizeof(PlayerRank) : sizeof(ScoreRank)) ||
        out.comments_size != (out.comments ? out.count * kCommentBytes : 0) ||
        out.infos_size != (out.infos ? out.count * sizeof(ScoreInfo) : 0))
        return kInvalidAlignment;
    Json query = ReadQuery(board, scope, start, static_cast<uint32_t>(out.count));
    if (by_account) {
        Json ids = Json::Array();
        for (const auto account : accounts) ids.push(net::u64_text(account));
        query.set("accounts", std::move(ids));
    }
    if (include_self) query.set("include_self", true);
    return DispatchRead(request, std::move(query), [out, accounts = std::move(accounts), hits](const Json& reply) {
        return ReadResults(reply, out, accounts, hits);
    }, asynchronous);
}

template <bool Async>
CFB_GUEST_ABI int32_t score_ranking_range(int32_t request, uint32_t board, uint32_t start, ScoreRank* ranks,
                                          uint64_t ranks_size, void* comments, uint64_t comments_size, ScoreInfo* infos,
                                          uint64_t infos_size, uint64_t count, uint64_t* last, uint32_t* total,
                                          const void* option) {
    if (option) return kInvalidArgument;
    return ReadRanking(request, board, "global", start,
                       {ranks, ranks_size, comments, comments_size, infos, infos_size, count, last, total}, Async);
}

template <bool Async>
CFB_GUEST_ABI int32_t score_ranking_accounts(int32_t request, uint32_t board, const uint64_t* accounts,
                                             uint64_t accounts_size, PlayerRank* ranks, uint64_t ranks_size,
                                             void* comments, uint64_t comments_size, ScoreInfo* infos, uint64_t infos_size,
                                             uint64_t count, uint64_t* last, uint32_t* total, const void* option) {
    if (!accounts || !count) return kInsufficientArgument;
    if (option || count > kMaxAccountCount) return kInvalidArgument;
    if (accounts_size != count * sizeof(*accounts)) return kInvalidAlignment;
    if (std::find(accounts, accounts + count, uint64_t(0)) != accounts + count) return kInvalidArgument;
    return ReadRanking(request, board, "accounts", 1,
                       {ranks, ranks_size, comments, comments_size, infos, infos_size, count, last, total}, Async,
                       Accounts(accounts, accounts + count));
}

template <bool Async>
CFB_GUEST_ABI int32_t score_ranking_friends(int32_t request, uint32_t board, int32_t include_self, ScoreRank* ranks,
                                            uint64_t ranks_size, void* comments, uint64_t comments_size, ScoreInfo* infos,
                                            uint64_t infos_size, uint64_t count, uint64_t* last, uint32_t* total,
                                            const FriendOptions* option) {
    if (option && (!include_self || option->size != sizeof(*option))) return kInvalidArgument;
    const uint32_t start = option && option->start ? *option->start : 1;
    return ReadRanking(request, board, "friends", start,
                       {ranks, ranks_size, comments, comments_size, infos, infos_size, count, last, total}, Async,
                       {}, include_self != 0, option ? option->hits : nullptr);
}

template <bool Async>
CFB_GUEST_ABI int32_t score_board_info(int32_t request, uint32_t board, BoardInfo* info, const void* option) {
    if (!info) return kInsufficientArgument;
    if (option) return kInvalidArgument;
    return DispatchRead(request, ReadQuery(board, "global", 1, 1), [info](const Json& reply) {
        *info = {ReadU32(reply["rank_limit"]), ReadU32(reply["update_mode"]), ReadU32(reply["sort_mode"]),
                 ReadU32(reply["upload_num_limit"]), ReadU32(reply["upload_size_limit"])};
        return 0;
    }, Async, false);
}

CFB_GUEST_ABI int32_t score_ok() { return 0; }
CFB_GUEST_ABI int32_t score_sanitize(int32_t request, const char* comment, char* sanitized) {
    (void)request;
    if (!comment || !sanitized) return kInvalidArgument;
    std::snprintf(sanitized, 64, "%s", comment);
    return 0;
}

constexpr uint64_t kRankedResultsCall = 0x299e47;
constexpr uint64_t kRankedProfileUpdate = 0x2c1b30;
constexpr uint64_t kLocalSlot = 0x97aa60;
constexpr uint64_t kProfilePointer = 0xb3cce8;
constexpr uint64_t kGamePointer = 0xb5dcf0;
constexpr uint8_t kResultOriginal[] = {0xe8, 0xe4, 0x7c, 0x02, 0x00, 0x4c, 0x8d, 0x7d, 0x80,
                                        0x31, 0xf6, 0x4c, 0x89, 0xff};
constexpr uint8_t kProfileOriginal[] = {
    0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x89, 0xfb, 0xe8, 0x43, 0xb6, 0xe1, 0xff,
    0x01, 0x98, 0x78, 0x17, 0x00, 0x00, 0xe8, 0x38, 0xb6, 0xe1, 0xff, 0xff, 0x80, 0x7c,
    0x17, 0x00, 0x00, 0xe8, 0xbd, 0x2d, 0xef, 0xff, 0x48, 0x8d, 0x0d, 0x96, 0xc1, 0x89,
    0x00, 0x48, 0x98, 0x48, 0x8b, 0x09, 0x48, 0x8b, 0x89, 0x68, 0x06, 0x00, 0x00,
    0x83, 0xbc, 0x81, 0x24, 0x06, 0x00, 0x00, 0x02, 0x7c, 0x0b, 0xe8, 0x0b, 0xb6,
    0xe1, 0xff, 0xff, 0x80, 0x80, 0x17, 0x00, 0x00, 0x48, 0x83, 0xc4, 0x08, 0x5b, 0x5d, 0xc3,
};

template <typename T>
T ReadGuest(uint64_t address) {
    T value;
    std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(value));
    return value;
}

CFB_GUEST_ABI void RecordRankedProfile(int32_t delta) {
    const uint64_t base = cfb_guest_image_base();
    using Update = void (CFB_GUEST_ABI *)(int32_t);
    reinterpret_cast<Update>(base + kRankedProfileUpdate)(delta);
    const int32_t slot = ReadGuest<int32_t>(base + kLocalSlot);
    const uint64_t game = ReadGuest<uint64_t>(base + kGamePointer);
    const uint64_t profile = ReadGuest<uint64_t>(base + kProfilePointer);
    if (!game || !profile || slot < 0 || slot > 1) return;
    const uint64_t battle = ReadGuest<uint64_t>(game + 0x668);
    if (!battle) return;
    const int32_t local_wins = ReadGuest<int32_t>(battle + 0x624 + sizeof(int32_t) * slot);
    const int32_t remote_wins = ReadGuest<int32_t>(battle + 0x624 + sizeof(int32_t) * (1 - slot));
    if (local_wins < 0 || local_wins > 2 || remote_wins < 0 || remote_wins > 2 ||
        (local_wins == 2) == (remote_wins == 2)) return;
    const int32_t points = ReadGuest<int32_t>(profile + 0x1778);
    std::printf("DEBUG_SAULO Score [t=%llu ms]: native Ranked result %d-%d delta %d points %d\n",
                NowMs(), local_wins, remote_wins, delta, points);
    runtime_online_native_ranked_completed(local_wins == 2, points);
}

void InstallScoreHook() {
    const uint64_t base = cfb_guest_image_base();
    const uint64_t size = cfb_guest_image_size ? cfb_guest_image_size() : 0;
    auto* image = reinterpret_cast<uint8_t*>(base);
    if (settings().build != "CUSA14836-1.00" || !image || size < kGamePointer + sizeof(uint64_t) ||
        std::memcmp(image + kRankedResultsCall, kResultOriginal, sizeof(kResultOriginal)) != 0 ||
        std::memcmp(image + kRankedProfileUpdate, kProfileOriginal, sizeof(kProfileOriginal)) != 0) {
        std::printf("DEBUG_SAULO Score: native Ranked result hook unavailable for %s\n", settings().build.c_str());
        return;
    }

    // The replaced call site already aligns the guest stack for a SysV call.
    constexpr uint8_t kThunk[] = {
        0xff, 0x15, 0x17, 0x00, 0x00, 0x00,
        0x4c, 0x8d, 0x7d, 0x80, 0x31, 0xf6, 0x4c, 0x89, 0xff,
        0xff, 0x25, 0x00, 0x00, 0x00, 0x00,
    };
    constexpr size_t kThunkSize = sizeof(kThunk) + 2 * sizeof(uint64_t);
#ifdef _WIN32
    auto* thunk = static_cast<uint8_t*>(VirtualAlloc(nullptr, kThunkSize, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
#else
    auto* thunk = static_cast<uint8_t*>(mmap(nullptr, kThunkSize, PROT_READ | PROT_WRITE,
                                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    if (thunk == MAP_FAILED) thunk = nullptr;
#endif
    if (!thunk) {
        std::printf("DEBUG_SAULO Score: no memory for Ranked result hook\n");
        return;
    }
    const uint64_t continuation = base + kRankedResultsCall + sizeof(kResultOriginal);
    const uint64_t wrapper = reinterpret_cast<uintptr_t>(&RecordRankedProfile);
    std::memcpy(thunk, kThunk, sizeof(kThunk));
    std::memcpy(thunk + sizeof(kThunk), &continuation, sizeof(continuation));
    std::memcpy(thunk + sizeof(kThunk) + sizeof(continuation), &wrapper, sizeof(wrapper));
#ifdef _WIN32
    DWORD old_protection;
    const bool executable = VirtualProtect(thunk, kThunkSize, PAGE_EXECUTE_READ, &old_protection) &&
                            FlushInstructionCache(GetCurrentProcess(), thunk, kThunkSize);
#else
    const bool executable = mprotect(thunk, kThunkSize, PROT_READ | PROT_EXEC) == 0;
#endif
    const uint64_t target = reinterpret_cast<uintptr_t>(thunk);
    uint8_t replacement[sizeof(kResultOriginal)] = {0xff, 0x25, 0, 0, 0, 0};
    std::memcpy(replacement + 6, &target, sizeof(target));
    CfbPatchSet patches = {};
    char error[128] = {};
    if (executable &&
        cfb_patch_add(&patches, "Ranked profile result", kRankedResultsCall, kResultOriginal, replacement,
                      sizeof(replacement), error, sizeof(error)) &&
        cfb_patch_apply(image, size, &patches, error, sizeof(error))) {
        std::printf("DEBUG_SAULO Score: native Ranked result hook active\n");
        return;
    }
    std::printf("DEBUG_SAULO Score: native Ranked result hook refused (%s)\n",
                executable ? error : "thunk protection failed");
#ifdef _WIN32
    VirtualFree(thunk, 0, MEM_RELEASE);
#else
    munmap(thunk, kThunkSize);
#endif
}

struct Export {
    const char* name;
    void* function;
};

#define FN(name, fn) {name, reinterpret_cast<void*>(&fn)}
const Export kExports[] = {
    FN("sceNpScoreCreateNpTitleCtxA", score_title_ctx),
    FN("sceNpScoreDeleteNpTitleCtx", score_delete_title),
    FN("sceNpScoreCreateRequest", score_create_request),
    FN("sceNpScoreDeleteRequest", score_delete),
    FN("sceNpScoreAbortRequest", score_abort),
    FN("sceNpScorePollAsync", score_poll),
    FN("sceNpScoreWaitAsync", score_wait),
    FN("sceNpScoreRecordScore", score_record<false>),
    FN("sceNpScoreRecordScoreAsync", score_record<true>),
    FN("sceNpScoreRecordGameData", score_record_game_data),
    FN("sceNpScoreRecordGameDataAsync", score_record_game_data),
    FN("sceNpScoreGetRankingByRangeA", score_ranking_range<false>),
    FN("sceNpScoreGetRankingByRangeAAsync", score_ranking_range<true>),
    FN("sceNpScoreGetRankingByAccountId", score_ranking_accounts<false>),
    FN("sceNpScoreGetRankingByAccountIdAsync", score_ranking_accounts<true>),
    FN("sceNpScoreGetFriendsRankingA", score_ranking_friends<false>),
    FN("sceNpScoreGetGameDataByAccountId", score_get_game_data<false>),
    FN("sceNpScoreGetGameDataByAccountIdAsync", score_get_game_data<true>),
    FN("sceNpScoreGetBoardInfo", score_board_info<false>),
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

extern "C" void runtime_online_install_score_hook(void) { cfb::online::InstallScoreHook(); }

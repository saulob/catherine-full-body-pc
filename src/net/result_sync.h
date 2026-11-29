// The two result frames the runtime exchanges beside the game's stream: a verified round result and its
// acknowledgment. Pure functions so the retry, duplicate and late-message rules are tested without a game.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace cfb::net {

inline constexpr uint8_t kResultFrameVersion = 1;
inline constexpr uint8_t kResultKindResult = 1;
inline constexpr uint8_t kResultKindAck = 2;
inline constexpr size_t kResultFrameSize = 24;
inline constexpr int8_t kResultWinnerUnknown = -1;
inline constexpr uint64_t kResultRetryMinMs = 2000;
inline constexpr int kResultRetryAttempts = 4;

struct ResultFrame {
    uint8_t kind = 0;
    uint8_t round = 0;
    int8_t winner = kResultWinnerUnknown;
    uint32_t bits = 0;
    uint32_t hash = 0;
    uint32_t seq = 0;
    uint32_t echo = 0;
};

inline void Put32(uint8_t* at, uint32_t value) { std::memcpy(at, &value, sizeof(value)); }
inline uint32_t Get32(const uint8_t* at) {
    uint32_t value;
    std::memcpy(&value, at, sizeof(value));
    return value;
}

inline bool EncodeResultFrame(const ResultFrame& frame, uint8_t out[kResultFrameSize]) {
    std::memcpy(out, "CFR1", 4);
    out[4] = kResultFrameVersion;
    out[5] = frame.kind;
    out[6] = frame.round;
    out[7] = frame.winner < 0 ? 0xff : uint8_t(frame.winner);
    Put32(out + 8, frame.bits);
    Put32(out + 12, frame.hash);
    Put32(out + 16, frame.seq);
    Put32(out + 20, frame.echo);
    return true;
}

inline bool DecodeResultFrame(const uint8_t* in, size_t size, ResultFrame* out) {
    if (!in || !out || size != kResultFrameSize || std::memcmp(in, "CFR1", 4) || in[4] != kResultFrameVersion) return false;
    out->kind = in[5];
    out->round = in[6];
    out->winner = in[7] == 0xff ? kResultWinnerUnknown : int8_t(in[7]);
    out->bits = Get32(in + 8);
    out->hash = Get32(in + 12);
    out->seq = Get32(in + 16);
    out->echo = Get32(in + 20);
    return out->kind == kResultKindResult || out->kind == kResultKindAck;
}

// Two seconds, stretched by the link's measured round trip so a slow path is not retried into a second copy.
inline uint64_t ResultRetryDelayMs(int rtt_ms) {
    return rtt_ms > 0 ? uint64_t(kResultRetryMinMs) + uint64_t(rtt_ms) * 6 : kResultRetryMinMs;
}

inline bool ResultRoundInRange(uint8_t round, int completed_rounds) {
    return round + 1 >= completed_rounds && round <= completed_rounds + 1;
}

enum class ResultAccept { kNew, kDuplicate, kLate, kForeign };

// The newest result frame accepted for this match. A frame for a finished or not-yet-started round is late; the same
// round with the same or an older sequence is a duplicate. Late frames are still acknowledged by the caller.
class ResultInbox {
  public:
    void Reset() { *this = ResultInbox{}; }
    ResultAccept Accept(const ResultFrame& frame, uint32_t match_hash, int completed_rounds) {
        if (frame.hash != match_hash) return ResultAccept::kForeign;
        if (!ResultRoundInRange(frame.round, completed_rounds)) return ResultAccept::kLate;
        if (valid_ && frame.round == round_ && frame.seq <= seq_) return ResultAccept::kDuplicate;
        if (valid_ && frame.round < round_) return ResultAccept::kLate;
        valid_ = true;
        round_ = frame.round;
        seq_ = frame.seq;
        return ResultAccept::kNew;
    }
    bool valid() const { return valid_; }
    uint8_t round() const { return round_; }
    uint32_t seq() const { return seq_; }

  private:
    bool valid_ = false;
    uint8_t round_ = 0;
    uint32_t seq_ = 0;
};

} // namespace cfb::net

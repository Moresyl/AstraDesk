#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string_view>

namespace astra::daemon {

// UI-thread policy for reconnecting the viewer to a *verified, live* seat.
// Native RDP keeps ownership of a connected or connecting control. A failed
// COM state read (-1) must never be interpreted as permission to reconnect.
class ViewerRetry {
public:
    void Reset(uint64_t now = 0) {
        due_ = now;
        delay_ = kMinDelay;
        deadline_ = 0;
    }
    void Detached(uint64_t now) {
        if (deadline_) delay_ = std::min(delay_ * 2, kMaxDelay);
        deadline_ = 0;
        due_ = now + delay_;
    }
    bool CanTry(uint64_t now, bool verified, bool stopping, int connection, bool manual = false) const {
        return verified && !stopping && connection == 0 && !deadline_ && (manual || now >= due_);
    }
    void Started(uint64_t now) { deadline_ = now + 20000; }
    bool TimedOut(uint64_t now) const { return deadline_ && now >= deadline_; }
    bool Active() const { return deadline_ != 0; }

private:
    static constexpr uint64_t kMinDelay = 1000, kMaxDelay = 15000;
    uint64_t due_ = 0;
    uint64_t delay_ = kMinDelay;
    uint64_t deadline_ = 0;
};

inline bool CanResumeViewer(bool verified, bool sampled, int connection, bool loggedIn) {
    return verified && sampled && connection == 1 && loggedIn;
}

inline bool MayRestartHost(bool ready, int connection, bool loggedIn, uint32_t trackedId,
                           std::optional<uint32_t> childId) {
    return ready && connection == 1 && loggedIn && trackedId != 0 && childId == trackedId;
}

struct SeatAccess {
    std::optional<bool> inputActive;
    std::optional<bool> locked;
    uint64_t sampled = 0;

    // The parent lock status intentionally does not participate in this test.
    std::string_view State(bool live, uint64_t now) const {
        if (!live) return "offline";
        if (!sampled) return "pending";
        if (now >= sampled && now - sampled > 12000) return "stale";
        if (locked.value_or(false)) return "locked";
        if (!inputActive) return "unknown";
        return *inputActive ? "interactive" : "inactive";
    }
};

inline bool LocalInputAllowed(bool control, bool visible, bool locked, bool ready) {
    return control && visible && !locked && ready;
}

}  // namespace astra::daemon

#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string_view>

namespace astra::daemon {

enum class StopOutcome { Stopped, Unverified, Refused, StillRunning, Shutdown };

// The session ID can arrive before its host publishes the identity pipe.
// Retry only the read-only handshake, never logoff, and never switch targets.
template <class Probe, class Wait>
uint32_t VerifyStopHost(uint32_t target, uint32_t expectedPid, Probe probe, Wait wait) {
    if (!target) return 0;
    const int attempts = expectedPid ? 2 : 8;
    for (int i = 0; i < attempts; ++i) {
        const auto owner = probe();
        if (!owner.present || owner.sessionId != target) return 0;
        if (owner.ours) return !expectedPid || expectedPid == owner.hostPid ? owner.hostPid : 0;
        if (i + 1 == attempts || !wait(200)) break;
    }
    return 0;
}

// Issue at most one request, after authenticating the tracked host. Once
// accepted, the host normally exits *before* Windows removes the session.
// Keep observing the original ID even when the RDP control and pipe are gone.
template <class Gone, class Verify, class Request, class Now, class Wait>
StopOutcome StopTrackedSession(Gone gone, Verify verify, Request request, Now now, Wait wait) {
    if (gone()) return StopOutcome::Stopped;
    if (!verify()) return gone() ? StopOutcome::Stopped : StopOutcome::Unverified;
    if (!request()) return gone() ? StopOutcome::Stopped : StopOutcome::Refused;
    const auto start = now();
    auto checkOwner = start + 60000;
    while (!gone()) {
        const auto t = now();
        if (t >= checkOwner) {
            // A still-responsive original host can be handed back to the user.
            // Without proof, never reconnect, relaunch a host, or log off again.
            if (verify()) return gone() ? StopOutcome::Stopped : StopOutcome::StillRunning;
            checkOwner = t + 10000;
        }
        if (!wait(t - start < 60000 ? 150 : 1000)) return StopOutcome::Shutdown;
    }
    return StopOutcome::Stopped;
}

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
    void Detached(uint64_t now, bool displayDriverFailure = false) {
        // A failed driver has already closed the connection. Let the next
        // authenticated heartbeat recover it, outside the ActiveX callback.
        // Keep the normal delay on repeated failures, even across brief logins.
        const bool fast = displayDriverFailure && !deadline_ && now >= nextFastRetry_;
        if (fast) nextFastRetry_ = now + kMaxDelay;
        if (deadline_) delay_ = std::min(delay_ * 2, kMaxDelay);
        deadline_ = 0;
        due_ = fast ? now : now + delay_;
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
    uint64_t nextFastRetry_ = 0;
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

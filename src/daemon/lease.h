#pragma once

#include "core/common.h"
#include "core/json.h"

// Single-writer lease over the seat. When an agent (an AI assistant, the CLI, the
// GUI) is driving the seat it holds the lease; other agents' mutating requests are
// rejected with `lease_required` until the lease is released or expires. The lease
// is released automatically when its TTL elapses or the holding client exits, and
// the daemon then restores the startup display and releases held input.
namespace astra::lease {

struct LeaseInfo {
    bool held = false;
    std::string agent;
    std::string token;
    DWORD clientPid = 0;
    uint64_t acquiredAt = 0;
    uint64_t expiresAt = 0;
    int ttlSeconds = 0;
};

class LeaseManager {
public:
    using ReleaseHook = std::function<void(const LeaseInfo&, const std::string& reason)>;

    LeaseManager() = default;
    ~LeaseManager();
    LeaseManager(const LeaseManager&) = delete;
    LeaseManager& operator=(const LeaseManager&) = delete;

    /// Starts the expiry watchdog and serialized release hook.
    void Start(ReleaseHook hook);
    void Stop();

    /// Acquire or extend. waitMs > 0 queues the caller until the lease is free.
    Json Acquire(const std::string& agent, const std::string& token, int ttlSeconds, int waitMs, DWORD clientPid);
    Json Renew(const std::string& agent, const std::string& token, int ttlSeconds);
    Json Release(const std::string& agent, const std::string& token);
    Json Status() const;

    /// Returns the holder's agent name when the caller may not touch the seat,
    /// an empty name if a required lease is absent, or nullopt when allowed.
    std::optional<std::string> BlockedBy(const std::string& agent, const std::string& token,
                                         bool requireLease = false);

    LeaseInfo Current() const;
    void ForceRelease(const std::string& reason);

    static constexpr int kMinTtl = 10;
    static constexpr int kMaxTtl = 600;
    static constexpr int kDefaultTtl = 120;

private:
    void CheckLocked(uint64_t now);
    void ReleaseLocked(const std::string& reason);
    // Only the watchdog runs cleanup. A new writer cannot overlap input or
    // display restoration from a previous lease.
    std::optional<LeaseInfo> releasing_;
    std::string reason_;
    // Hold the original process object. A recycled PID cannot inherit a lease.
    UniqueHandle owner_;
    bool OwnerExited() const;

    mutable std::mutex mu_;
    std::condition_variable cv_;
    LeaseInfo info_;
    ReleaseHook hook_;
    std::jthread thread_;
    std::atomic<bool> stop_{false};
};

}  // namespace astra::lease

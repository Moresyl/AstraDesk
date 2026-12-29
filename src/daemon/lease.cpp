#include "daemon/lease.h"

#include "core/i18n.h"
#include "core/log.h"
#include "core/pipe.h"

namespace astra::lease {

namespace {

int ClampTtl(int ttl) {
    if (ttl <= 0) return LeaseManager::kDefaultTtl;
    return std::clamp(ttl, LeaseManager::kMinTtl, LeaseManager::kMaxTtl);
}

std::string NormalizeAgent(const std::string& agent) {
    std::string a = Trim(agent);
    if (a.empty()) a = "default";
    if (a.size() > 64) {
        size_t end = 64;
        while (end && (static_cast<uint8_t>(a[end]) & 0xc0) == 0x80) --end;
        a.resize(end);
    }
    return a;
}

Json Describe(const LeaseInfo& info, uint64_t now) {
    Json j = Json::object();
    j["held"] = info.held;
    if (info.held) {
        j["agent"] = info.agent;
        j["clientPid"] = static_cast<int64_t>(info.clientPid);
        j["ttlSeconds"] = info.ttlSeconds;
        j["acquiredAt"] = static_cast<int64_t>(info.acquiredAt);
        j["expiresAt"] = static_cast<int64_t>(info.expiresAt);
        uint64_t left = info.expiresAt > now ? info.expiresAt - now : 0;
        j["remainingMs"] = static_cast<int64_t>(left);
        j["remainingSeconds"] = static_cast<int64_t>((left + 999) / 1000);
    }
    return j;
}

}  // namespace

LeaseManager::~LeaseManager() { Stop(); }

void LeaseManager::Start(ReleaseHook hook) {
    Stop();
    {
        std::lock_guard lock(mu_);
        hook_ = std::move(hook);
        stop_ = false;
    }
    thread_ = std::jthread([this] {
        std::unique_lock lock(mu_);
        while (!stop_) {
            CheckLocked(NowMs());
            if (!releasing_) {
                if (!info_.held) {
                    cv_.wait(lock);
                } else {
                    const auto now = NowMs();
                    const auto left = info_.expiresAt > now ? info_.expiresAt - now : 0;
                    cv_.wait_for(lock, std::chrono::milliseconds(owner_ ? std::min<uint64_t>(left, 250) : left));
                }
                continue;
            }
            const auto released = *releasing_;
            const auto reason = reason_;
            const auto hook = hook_;
            lock.unlock();
            try {
                if (hook) hook(released, reason);
            } catch (const std::exception& e) {
                log::Error("lease: release hook threw: {}", e.what());
            } catch (...) {
                log::Error("lease: release hook failed");
            }
            lock.lock();
            releasing_.reset();
            cv_.notify_all();
        }
    });
}

void LeaseManager::Stop() {
    {
        std::lock_guard lock(mu_);
        stop_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
    std::lock_guard lock(mu_);
    hook_ = {};
    info_ = {};
    owner_.Reset();
    releasing_.reset();
}

bool LeaseManager::OwnerExited() const {
    return owner_ && WaitForSingleObject(owner_.get(), 0) != WAIT_TIMEOUT;
}

void LeaseManager::ReleaseLocked(const std::string& reason) {
    if (!info_.held) return;
    log::Info("lease: released agent {} (pid {}): {}", info_.agent, info_.clientPid, reason);
    if (hook_ && !stop_) {
        releasing_ = std::move(info_);
        reason_ = reason;
    }
    info_ = {};
    owner_.Reset();
    cv_.notify_all();
}

void LeaseManager::CheckLocked(uint64_t now) {
    if (!info_.held) return;
    if (now >= info_.expiresAt) ReleaseLocked("expired");
    else if (OwnerExited()) ReleaseLocked("client_exited");
}

Json LeaseManager::Acquire(const std::string& rawAgent, const std::string& token, int ttlSeconds, int waitMs,
                           DWORD clientPid) {
    const std::string agent = NormalizeAgent(rawAgent);
    const int ttl = ClampTtl(ttlSeconds);
    const auto start = NowMs();
    // Bind before waiting. If the caller exits during contention, do not
    // grant a lease to a different process that happens to reuse its PID.
    UniqueHandle candidate;
    if (clientPid) candidate.Reset(OpenProcess(SYNCHRONIZE, FALSE, clientPid));
    const auto deadline = start + static_cast<uint64_t>(std::clamp(waitMs, 0, 120000));
    std::unique_lock lock(mu_);
    for (;;) {
        if (stop_) return MakeError(i18n::Tr("lease.notHeld"), "stopping");
        const auto now = NowMs();
        CheckLocked(now);
        if (clientPid && (!candidate || WaitForSingleObject(candidate.get(), 0) != WAIT_TIMEOUT))
            return MakeError("Lease client is no longer available", "client_unavailable");
        const bool renew = info_.held && info_.agent == agent && !token.empty() && token == info_.token;
        if (!releasing_ && (!info_.held || renew)) {
            if (!renew) {
                info_.held = true;
                info_.agent = agent;
                info_.token = RandomHex(16);
                info_.acquiredAt = now;
                log::Info("lease: granted to {} (pid {}) ttl {}s", agent, clientPid, ttl);
            }
            if (!renew || clientPid) {
                info_.clientPid = clientPid;
                owner_ = std::move(candidate);
            }
            info_.ttlSeconds = ttl;
            info_.expiresAt = now + static_cast<uint64_t>(ttl) * 1000;
            cv_.notify_all();
            auto result = Describe(info_, now);
            result["granted"] = true;
            result["renewed"] = renew;
            result["token"] = info_.token;
            result["waitedMs"] = static_cast<int64_t>(now - start);
            return MakeOk(std::move(result));
        }
        if (now >= deadline) {
            auto result = Describe(info_, now);
            result["granted"] = false;
            result["holder"] = releasing_ ? releasing_->agent : info_.agent;
            result["restoring"] = releasing_.has_value();
            result["waitedMs"] = static_cast<int64_t>(now - start);
            return MakeOk(std::move(result));
        }
        cv_.wait_for(lock, std::chrono::milliseconds(std::min<uint64_t>(deadline - now, 500)));
    }
}

Json LeaseManager::Renew(const std::string& rawAgent, const std::string& token, int ttlSeconds) {
    std::lock_guard lock(mu_);
    const auto now = NowMs();
    CheckLocked(now);
    if (!info_.held) return MakeError(i18n::Tr("lease.notHeld"), "lease_not_held");
    if (info_.agent != NormalizeAgent(rawAgent) || token.empty() || token != info_.token)
        return MakeError(i18n::Tr("lease.mismatch"), "lease_mismatch", Json{{"holder", info_.agent}});
    info_.ttlSeconds = ClampTtl(ttlSeconds);
    info_.expiresAt = now + static_cast<uint64_t>(info_.ttlSeconds) * 1000;
    cv_.notify_all();
    auto result = Describe(info_, now);
    result["token"] = info_.token;
    return MakeOk(std::move(result));
}

Json LeaseManager::Release(const std::string& rawAgent, const std::string& token) {
    std::lock_guard lock(mu_);
    CheckLocked(NowMs());
    if (!info_.held) return MakeOk(Json{{"released", false}});
    if (info_.agent != NormalizeAgent(rawAgent) || token.empty() || token != info_.token)
        return MakeError(i18n::Tr("lease.mismatch"), "lease_mismatch", Json{{"holder", info_.agent}});
    ReleaseLocked("released");
    return MakeOk(Json{{"released", true}});
}

void LeaseManager::ForceRelease(const std::string& reason) {
    std::lock_guard lock(mu_);
    ReleaseLocked(reason);
}

std::optional<std::string> LeaseManager::BlockedBy(const std::string& rawAgent, const std::string& token,
                                                    bool requireLease) {
    std::lock_guard lock(mu_);
    CheckLocked(NowMs());
    if (releasing_) return releasing_->agent;
    if (!info_.held) {
        if (requireLease || !token.empty()) return std::string{};
        return std::nullopt;
    }
    if (info_.agent == NormalizeAgent(rawAgent) && !token.empty() && token == info_.token &&
        NowMs() < info_.expiresAt) return std::nullopt;
    return info_.agent;
}

LeaseInfo LeaseManager::Current() const {
    std::lock_guard lock(mu_);
    if (info_.held && (NowMs() >= info_.expiresAt || OwnerExited())) return LeaseInfo{};
    return info_;
}

Json LeaseManager::Status() const {
    std::lock_guard lock(mu_);
    const auto now = NowMs();
    const bool expired = info_.held && (now >= info_.expiresAt || OwnerExited());
    auto status = Describe(expired ? LeaseInfo{} : info_, now);
    status["restoring"] = releasing_.has_value() || (expired && hook_ && !stop_);
    return status;
}

}  // namespace astra::lease

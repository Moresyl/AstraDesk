#pragma once

#include "core/common.h"

namespace astra::update {

enum class State { Idle, Checking, Current, Downloading, Ready, Failed, Available };

struct Release {
    std::string version, sha256;
    DWORD bytes = 0;
    std::wstring installer;
};
struct Result {
    State state = State::Failed;
    Release release;
};

bool IsInstalled();
bool Newer(std::string_view candidate, std::string_view current);
bool VerifyManifest(std::string_view manifest, Release& release);
bool VerifyPackage(const Release& release, const std::vector<uint8_t>& bytes);
Result Check(bool download, const std::atomic<bool>& cancel, const std::function<void()>& downloading,
             std::string_view current = kVersionA);
bool RecentlyAttempted(const Release& release);
bool Launch(const Release& release, bool hidden, bool minimized);
bool OtherClientsRunning();

}  // namespace astra::update

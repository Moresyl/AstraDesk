#pragma once

#include "core/common.h"
#include "core/json.h"

namespace astra {

enum class CheckState { Pass, Warn, Fail };

struct Check {
    std::string id;
    CheckState state = CheckState::Pass;
    std::string name;    // localized
    std::string detail;  // localized
    std::string fix;     // localized, may be empty

    Json ToJson() const;
    std::string Line() const;  // "[ ok ] Name: detail"
};

struct DoctorReport {
    std::vector<Check> checks;
    int failures = 0;
    int warnings = 0;
    std::string childSessionState = "unknown";  // empty | ours | other | unknown
    DWORD childSessionId = 0;
    bool ok() const { return failures == 0; }
    Json ToJson() const;
    std::string Text() const;
};

namespace precond {

int RdpPort();
bool TcpListening(const wchar_t* host, int port, int timeoutMs = 1000);
bool RdpListenerReachable(int* portOut = nullptr);

bool RemoteDesktopAllowed();
std::optional<int> FrameInterval();
bool GpuPreferred();

std::wstring WindowsProductName();
std::wstring WindowsDisplayVersion();
DWORD WindowsBuild();
std::wstring WindowsEditionId();
bool IsHomeEdition();
bool SupportedWindowsBuild();

struct ExistingSeat {
    bool unknown = false;
    bool present = false;
    DWORD sessionId = 0;
    DWORD hostPid = 0;
    bool ours = false;  // verified pipe peer, channel, executable and state directory
};
ExistingSeat ExistingChildSession(const std::string& channel);

DoctorReport Run(const std::string& channel);

}  // namespace precond
}  // namespace astra

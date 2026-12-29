#pragma once

#include "core/common.h"

namespace astra::rendering {

// Per-user setting HKCU\Software\Microsoft\Terminal Server Client\RemoteDesktop_SuppressWhenMinimized = 2
// keeps an RDP client rendering while its window is minimized, so the seat's screen keeps updating
// when the user minimizes or hides the AstraDesk window.
inline constexpr wchar_t kClientKey[] = L"Software\\Microsoft\\Terminal Server Client";
inline constexpr wchar_t kValueName[] = L"RemoteDesktop_SuppressWhenMinimized";
inline constexpr DWORD kKeepRendering = 2;

enum class State {
    Unset,    // value absent
    Ours,     // value == 2 (keeps rendering)
    Foreign,  // value present but not 2
};

struct Info {
    State state = State::Unset;
    DWORD value = 0;
    bool hasBackup = false;
    bool backupHadValue = false;
    DWORD backupValue = 0;
};

Info Inspect();

/// Writes the value to 2 after saving the previous value in <state-dir>/rdp-rendering-backup.json.
bool Configure(std::string* detail = nullptr, std::string* error = nullptr);

/// Restores the previous value if the current value is still the one AstraDesk wrote.
/// Returns false with error when the registry could not be updated.
bool Restore(std::string* detail = nullptr, std::string* error = nullptr);

}  // namespace astra::rendering

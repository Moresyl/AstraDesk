#pragma once

#include "core/common.h"
#include "core/json.h"

namespace astra {

struct SetupOptions {
    bool setFps = false;
    bool useGpu = false;
    bool undo = false;
};

struct SetupResult {
    std::vector<std::string> done;
    std::vector<std::string> skipped;
    std::vector<std::string> failed;
    bool rebootSuggested = false;

    bool ok() const { return failed.empty(); }
    Json ToJson() const;
};

namespace setup {

// A backup is the previous DWORD + 1, or zero for a missing value.
// An absent backup means another installer may have set the current value.
enum class Change { Leave, Set, Restore, Preserve };
constexpr Change DecideChange(bool undo, std::optional<DWORD> current, DWORD desired, bool hasBackup) {
    if (!undo) return current == desired ? Change::Leave : Change::Set;
    if (!hasBackup) return Change::Leave;
    return current == desired ? Change::Restore : Change::Preserve;
}

Json Preview(const SetupOptions& options);

/// The UAC worker is limited to machine settings. HKCU belongs to the caller.
SetupResult ApplyMachine(const SetupOptions& options);
SetupResult Run(const SetupOptions& options);

}  // namespace setup
}  // namespace astra

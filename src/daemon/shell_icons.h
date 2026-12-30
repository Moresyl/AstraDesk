#pragma once

#include <string>

namespace astra::daemon::icons {

bool DarkShell();
void SyncShortcuts();
bool UpdateShortcut(const std::wstring& link, const std::wstring& exe, bool white);

}  // namespace astra::daemon::icons

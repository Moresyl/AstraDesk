#pragma once

#include <windows.h>
#include <msi.h>
#include <shlobj.h>
#include <string>

namespace astra::install {

inline std::wstring DefaultPath() {
    PWSTR dir = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &dir))) return {};
    const auto path = std::wstring(dir) + L"\\Programs\\AstraDesk\\app\\AstraDesk.exe";
    CoTaskMemFree(dir);
    return path;
}

// Resolve the installed file through Windows Installer, independently of the
// preference stored for the next upgrade. Never launch a registry string.
inline std::wstring RegisteredPath() {
    constexpr wchar_t upgrade[] = L"{47457C41-4AE2-4693-A852-2171D5E96F93}";
    constexpr wchar_t binary[] = L"{1AB9EFFF-448D-48EE-A882-D0AB95F68525}";
    wchar_t product[39]{};
    for (DWORD n = 0; MsiEnumRelatedProductsW(upgrade, 0, n, product) == ERROR_SUCCESS; ++n) {
        std::wstring path(32768, L'\0');
        DWORD count = static_cast<DWORD>(path.size());
        if (MsiGetComponentPathW(product, binary, path.data(), &count) != INSTALLSTATE_LOCAL ||
            !count || count >= path.size()) continue;
        path.resize(count);
        const auto slash = path.find_last_of(L'\\');
        if (slash != std::wstring::npos && _wcsicmp(path.c_str() + slash + 1, L"AstraDesk.exe") == 0)
            return path;
    }
    return {};
}

// Through v0.5.1 the MSI had a registry key path and one fixed destination.
inline std::wstring CurrentPath() {
    auto path = RegisteredPath();
    return path.empty() ? DefaultPath() : path;
}

}  // namespace astra::install

#include "daemon/shell_icons.h"

#include "core/common.h"

#include <mutex>
#include <shlobj.h>

namespace astra::daemon::icons {

bool DarkShell() {
    // The taskbar can be dark even when the user prefers light app windows.
    constexpr auto key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
    for (auto value : {L"SystemUsesLightTheme", L"AppsUseLightTheme"}) {
        DWORD light = 1, bytes = sizeof(light);
        if (RegGetValueW(HKEY_CURRENT_USER, key, value, RRF_RT_REG_DWORD, nullptr, &light, &bytes) == ERROR_SUCCESS)
            return !light;
    }
    return false;
}

namespace {
bool InstallerIcon(const wchar_t* path) {
    // Windows Installer stores shortcut icons in a per-product GUID directory.
    const std::filesystem::path icon(path);
    const auto name = icon.filename().wstring();
    if (_wcsicmp(name.c_str(), L"AstraDesk.ico") && _wcsicmp(name.c_str(), L"AstraDeskWhite.ico")) return false;
    const auto folder = icon.parent_path().filename().wstring();
    GUID product{};
    return folder.size() == 38 && folder.front() == L'{' && SUCCEEDED(IIDFromString(folder.c_str(), &product));
}
}  // namespace

bool UpdateShortcut(const std::wstring& link, const std::wstring& exe, bool white) {
    const DWORD attr = GetFileAttributesW(link.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT |
                                                    FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_OFFLINE))) return false;
    ComPtr<IShellLinkW> shortcut;
    ComPtr<IPersistFile> file;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(shortcut.put()))) ||
        FAILED(shortcut.As(file)) || FAILED(file->Load(link.c_str(), STGM_READ))) return false;
    // Never resolve, launch or recreate a link. Keep custom icons and launch arguments intact.
    std::wstring path(32768, L'\0');
    if (shortcut->GetPath(path.data(), static_cast<int>(path.size()), nullptr, SLGP_RAWPATH) != S_OK ||
        _wcsicmp(path.c_str(), exe.c_str())) return false;
    int index = 0;
    path.front() = 0;
    if (FAILED(shortcut->GetIconLocation(path.data(), static_cast<int>(path.size()), &index))) return false;
    // The two RT_GROUP_ICON entries in AstraDesk.rc have distinct shell cache keys.
    const int wanted = white ? 1 : 0;
    if (!path.front() || !_wcsicmp(path.c_str(), exe.c_str())) {
        if (index == wanted || (index != 0 && index != 1)) return false;
    } else if (!InstallerIcon(path.c_str())) {
        return false;
    }
    if (FAILED(shortcut->SetIconLocation(exe.c_str(), wanted)) || FAILED(file->Save(link.c_str(), TRUE))) return false;
    SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW | SHCNF_FLUSHNOWAIT, link.c_str(), nullptr);
    return true;
}

void SyncShortcuts() {
    // Called by an installed daemon's COM worker. Coalesce rapid changes by
    // sampling the shell again after taking the lock, never on a stale snapshot.
    static std::mutex serial;
    std::lock_guard guard(serial);
    const auto exe = Paths::ExePath();
    const bool white = DarkShell();
    for (const auto* id : {&FOLDERID_Desktop, &FOLDERID_Programs, &FOLDERID_UserPinned}) {
        PWSTR folder = nullptr;
        if (FAILED(SHGetKnownFolderPath(*id, KF_FLAG_DONT_VERIFY, nullptr, &folder))) continue;
        ScopeExit free([&] { CoTaskMemFree(folder); });
        auto path = std::filesystem::path(folder);
        if (id == &FOLDERID_UserPinned) path /= L"TaskBar";
        UpdateShortcut((path / L"AstraDesk.lnk").wstring(), exe, white);
    }
}

}  // namespace astra::daemon::icons

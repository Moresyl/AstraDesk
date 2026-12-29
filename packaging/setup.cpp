// One-click per-user installer. The MSI is compiled into this executable.
#include <windows.h>
#include <msi.h>
#include <shellapi.h>
#include <shlobj.h>

#include <array>
#include <string>
#include <string_view>

namespace {
struct TempPackage {
    std::wstring dir, file;
    HANDLE handle = INVALID_HANDLE_VALUE;
    ~TempPackage() {
        if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
        if (!file.empty()) DeleteFileW(file.c_str());
        if (!dir.empty()) RemoveDirectoryW(dir.c_str());
    }

    bool Extract(HINSTANCE instance) {
        const HRSRC resource = FindResourceW(instance, MAKEINTRESOURCEW(200), RT_RCDATA);
        if (!resource) return false;
        const DWORD size = SizeofResource(instance, resource);
        const auto data = static_cast<const BYTE*>(LockResource(LoadResource(instance, resource)));
        if (!size || !data) return false;
        wchar_t base[MAX_PATH], id[40];
        const DWORD n = GetTempPathW(MAX_PATH, base);
        GUID guid{};
        if (!n || n >= MAX_PATH || FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, id, 40)) return false;
        const auto path = std::wstring(base) + L"AstraDesk-" + id;
        if (!CreateDirectoryW(path.c_str(), nullptr)) return false;
        dir = path;
        const auto output = dir + L"\\AstraDesk.msi";
        handle = CreateFileW(output.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE) return false;
        file = output;
        DWORD written = 0;
        if (!WriteFile(handle, data, size, &written, nullptr) || written != size) return false;
        CloseHandle(handle);
        // Hold a read lock through installation and check the exact extracted bytes.
        handle = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                             FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        LARGE_INTEGER length{};
        if (handle == INVALID_HANDLE_VALUE || !GetFileSizeEx(handle, &length) || length.QuadPart != size) return false;
        std::array<BYTE, 32768> buffer{};
        for (DWORD pos = 0; pos < size;) {
            DWORD got = 0;
            if (!ReadFile(handle, buffer.data(), static_cast<DWORD>(buffer.size()), &got, nullptr) ||
                !got || got > size - pos || memcmp(buffer.data(), data + pos, got) != 0) return false;
            pos += got;
        }
        return true;
    }
};

std::wstring AppPath() {
    PWSTR dir = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &dir))) return {};
    const auto path = std::wstring(dir) + L"\\Programs\\AstraDesk\\app\\AstraDesk.exe";
    CoTaskMemFree(dir);
    return path;
}

bool WaitForParent(const wchar_t* pid) {
    wchar_t* end = nullptr;
    const DWORD id = wcstoul(pid, &end, 10);
    if (!id || !end || *end || id == GetCurrentProcessId()) return false;
    HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, id);
    if (!process) return GetLastError() == ERROR_INVALID_PARAMETER; // parent already exited
    const DWORD result = WaitForSingleObject(process, 90000);
    CloseHandle(process);
    return result == WAIT_OBJECT_0;
}

bool Start(const std::wstring& app, std::wstring_view mode) {
    auto args = L"\"" + app + L"\"";
    if (mode == L"hidden") args += L" --hidden";
    if (mode == L"minimized") args += L" --minimized";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    const auto dir = app.substr(0, app.find_last_of(L'\\'));
    if (!CreateProcessW(app.c_str(), args.data(), nullptr, nullptr, FALSE, 0, nullptr, dir.c_str(), &si, &pi))
        return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

UINT Install(HINSTANCE instance, const std::wstring& app, bool silent) {
    // Neither upgrade nor close running clients. A subsequent check can retry.
    HANDLE lock = CreateFileW(app.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (lock == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) return ERROR_SHARING_VIOLATION;
    } else CloseHandle(lock);
    TempPackage package;
    if (!package.Extract(instance)) return ERROR_INSTALL_PACKAGE_INVALID;
    MsiSetInternalUI(silent ? INSTALLUILEVEL_NONE :
                     static_cast<INSTALLUILEVEL>(INSTALLUILEVEL_BASIC | INSTALLUILEVEL_PROGRESSONLY), nullptr);
    return MsiInstallProductW(package.file.c_str(), L"REBOOT=ReallySuppress MSIRESTARTMANAGERCONTROL=Disable");
}
}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    int count = 0;
    auto args = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!args) return ERROR_INVALID_PARAMETER;
    const bool quiet = count == 2 && std::wstring_view(args[1]) == L"--quiet";
    const bool update = count == 4 && std::wstring_view(args[1]) == L"--update";
    const std::wstring mode = update ? args[3] : L"normal";
    const std::wstring pid = update ? args[2] : L"";
    LocalFree(args);
    if ((count != 1 && !quiet && !update) || (mode != L"hidden" && mode != L"minimized" && mode != L"normal"))
        return ERROR_INVALID_PARAMETER;
    const auto app = AppPath();
    if (app.empty()) return ERROR_PATH_NOT_FOUND;
    if (update && !WaitForParent(pid.c_str())) return ERROR_TIMEOUT;

    UINT result = Install(instance, app, quiet || update);
    if (!quiet && (result == ERROR_SUCCESS || update)) {
        // On rollback the previous version can resume with its original visibility.
        if (!Start(app, mode) && result == ERROR_SUCCESS) result = ERROR_OPEN_FAILED;
    }
    if (result && !quiet && !update && result != ERROR_INSTALL_USEREXIT) {
        const bool zh = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE;
        const auto message = result == ERROR_SHARING_VIOLATION
            ? (zh ? L"请先退出 AstraDesk，再安装。" : L"Exit AstraDesk before installing.")
            : (zh ? L"安装未完成。" : L"Installation did not finish.");
        MessageBoxW(nullptr, (std::wstring(message) + L" (" + std::to_wstring(result) + L")").c_str(),
                    L"AstraDesk", MB_OK | MB_ICONWARNING);
    }
    return static_cast<int>(result);
}

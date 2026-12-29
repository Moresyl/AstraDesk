#include "update/update.h"

#include "core/json.h"
#include "update_key.h"

#include <array>
#include <bcrypt.h>
#include <charconv>
#include <shlobj.h>
#include <tlhelp32.h>
#include <winhttp.h>

namespace astra::update {
namespace {
constexpr DWORD kMaxDownload = 64 * 1024 * 1024;
constexpr DWORD kMaxManifest = 4096;
using Digest = std::array<uint8_t, 32>;
using Version = std::array<unsigned, 3>;

bool ParseVersion(std::string_view text, Version& out) {
    // Stable MSI versions only. No paths, suffixes, whitespace or alternate spellings.
    if (text.empty() || text.size() > 13) return false;
    for (size_t i = 0; i < out.size(); ++i) {
        const auto end = text.find('.');
        const auto part = text.substr(0, end);
        if (part.empty() || (part.size() > 1 && part.front() == '0')) return false;
        const auto last = part.data() + part.size();
        const auto parsed = std::from_chars(part.data(), last, out[i]);
        if (parsed.ec != std::errc{} || parsed.ptr != last || out[i] > (i < 2 ? 255u : 65535u)) return false;
        if (i == 2) return end == std::string_view::npos;
        if (end == std::string_view::npos) return false;
        text.remove_prefix(end + 1);
    }
    return false;
}

bool Hash(const void* data, size_t size, Digest& digest) {
    if (size > kMaxDownload) return false;
    BCRYPT_ALG_HANDLE alg{};
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return false;
    ScopeExit close([&] { BCryptCloseAlgorithmProvider(alg, 0); });
    return BCryptHash(alg, nullptr, 0, static_cast<PUCHAR>(const_cast<void*>(data)), static_cast<ULONG>(size),
                      digest.data(), static_cast<ULONG>(digest.size())) >= 0;
}

bool Signed(std::string_view message, std::string_view signature) {
    Digest digest{};
    if (!Hash(message.data(), message.size(), digest)) return false;
    bool valid = false;
    auto sig = Base64Decode(signature, &valid);
    if (!valid || sig.size() != 64 || Base64Encode(sig) != signature) return false;
    auto key = Base64Decode(kReleaseKey, &valid);
    if (!valid || key.size() != 72) return false;
    BCRYPT_ALG_HANDLE alg{};
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0) < 0) return false;
    ScopeExit close([&] { BCryptCloseAlgorithmProvider(alg, 0); });
    BCRYPT_KEY_HANDLE pub{};
    if (BCryptImportKeyPair(alg, nullptr, BCRYPT_ECCPUBLIC_BLOB, &pub,
                            reinterpret_cast<PUCHAR>(key.data()), static_cast<ULONG>(key.size()), 0) < 0) return false;
    ScopeExit destroy([&] { BCryptDestroyKey(pub); });
    return BCryptVerifySignature(pub, nullptr, digest.data(), static_cast<ULONG>(digest.size()),
                                 reinterpret_cast<PUCHAR>(sig.data()), static_cast<ULONG>(sig.size()), 0) >= 0;
}

struct Http {
    HINTERNET handle;
    explicit Http(HINTERNET h) : handle(h) {}
    ~Http() { if (handle) WinHttpCloseHandle(handle); }
    Http(const Http&) = delete;
    Http& operator=(const Http&) = delete;
};

bool Get(const wchar_t* host, const std::wstring& path, DWORD limit, std::vector<uint8_t>& data,
         const std::atomic<bool>& cancel, bool api = false) {
    data.clear();
    if (cancel.load()) return false;
    Http session(WinHttpOpen((std::wstring(L"AstraDesk/") + kVersionW).c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                             WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session.handle || !WinHttpSetTimeouts(session.handle, 4000, 5000, 6000, 10000)) return false;
    Http server(WinHttpConnect(session.handle, host, INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!server.handle) return false;
    Http request(WinHttpOpenRequest(server.handle, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                    WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE | WINHTTP_FLAG_REFRESH));
    if (!request.handle) return false;
    DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    DWORD features = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    if (!WinHttpSetOption(request.handle, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy)) ||
        !WinHttpSetOption(request.handle, WINHTTP_OPTION_DISABLE_FEATURE, &features, sizeof(features))) return false;
    const wchar_t* headers = api ? L"Accept: application/vnd.github.raw+json\r\n" : nullptr;
    if (!WinHttpSendRequest(request.handle, headers, headers ? static_cast<DWORD>(-1) : 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.handle, nullptr)) return false;
    DWORD status = 0, length = sizeof(status);
    if (!WinHttpQueryHeaders(request.handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             nullptr, &status, &length, nullptr) || status != 200) return false;
    const auto deadline = NowMs() + 90000;
    std::array<uint8_t, 32768> buffer{};
    while (!cancel.load() && NowMs() < deadline) {
        DWORD n = 0;
        if (!WinHttpReadData(request.handle, buffer.data(), static_cast<DWORD>(buffer.size()), &n)) return false;
        if (!n) return !data.empty();
        if (data.size() + n > limit) return false;
        data.insert(data.end(), buffer.begin(), buffer.begin() + n);
    }
    return false;
}

std::wstring InstallPath() {
    PWSTR dir = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &dir))) return {};
    ScopeExit free([&] { CoTaskMemFree(dir); });
    return std::wstring(dir) + L"\\Programs\\AstraDesk\\app\\AstraDesk.exe";
}

bool ValidFile(HANDLE file, const Release& release) {
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart != release.bytes || release.bytes > kMaxDownload) return false;
    std::vector<uint8_t> bytes(release.bytes);
    DWORD n = 0;
    return ReadFile(file, bytes.data(), release.bytes, &n, nullptr) &&
           n == release.bytes && VerifyPackage(release, bytes);
}
}  // namespace

bool Newer(std::string_view candidate, std::string_view current) {
    Version a{}, b{};
    return ParseVersion(candidate, a) && ParseVersion(current, b) && a > b;
}

bool VerifyManifest(std::string_view manifest, Release& result) {
    if (manifest.empty() || manifest.size() > kMaxManifest) return false;
    const auto json = Json::parse(manifest);
    if (!json || !json->isObject() || json->size() != 4) return false;
    Release candidate;
    candidate.version = json->str("version");
    candidate.sha256 = json->str("sha256");
    const auto size = json->intVal("size");
    Version v{};
    if (!ParseVersion(candidate.version, v) || size <= 0 || size > kMaxDownload ||
        candidate.sha256.size() != 64 || candidate.sha256.find_first_not_of("0123456789abcdef") != std::string::npos)
        return false;
    const std::string payload = "AstraDesk/windows-x64\n" + candidate.version + "\n" +
                                std::to_string(size) + "\n" + candidate.sha256 + "\n";
    if (!Signed(payload, json->str("signature"))) return false;
    candidate.bytes = static_cast<DWORD>(size);
    result = std::move(candidate);
    return true;
}

bool VerifyPackage(const Release& release, const std::vector<uint8_t>& bytes) {
    Digest digest{};
    return !bytes.empty() && bytes.size() == release.bytes && Hash(bytes.data(), bytes.size(), digest) &&
           HexEncode(digest.data(), digest.size()) == release.sha256;
}

bool IsInstalled() {
    const auto path = InstallPath();
    return !path.empty() && _wcsicmp(Paths::ExePath().c_str(), path.c_str()) == 0;
}

bool OtherClientsRunning() {
    const auto self = Paths::ExePath();
    UniqueHandle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (!snapshot || !Process32FirstW(snapshot.get(), &entry)) return true;
    do {
        if (entry.th32ProcessID == GetCurrentProcessId() || _wcsicmp(entry.szExeFile, L"AstraDesk.exe")) continue;
        UniqueHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID));
        wchar_t path[32768];
        DWORD n = static_cast<DWORD>(std::size(path));
        if (!process || !QueryFullProcessImageNameW(process.get(), 0, path, &n) || !_wcsicmp(path, self.c_str())) return true;
    } while (Process32NextW(snapshot.get(), &entry));
    return GetLastError() != ERROR_NO_MORE_FILES;
}

Result Check(bool download, const std::atomic<bool>& cancel, const std::function<void()>& downloading,
             std::string_view current) {
    std::vector<uint8_t> data;
    Release r;
    auto verified = [&] {
        return VerifyManifest({reinterpret_cast<const char*>(data.data()), data.size()}, r);
    };
    if ((!Get(L"raw.githubusercontent.com", L"/Moresyl/AstraDesk/main/updates/windows-x64.json",
              kMaxManifest, data, cancel) || !verified()) &&
        (!Get(L"api.github.com", L"/repos/Moresyl/AstraDesk/contents/updates/windows-x64.json?ref=main",
              kMaxManifest, data, cancel, true) || !verified())) return {};
    if (!Newer(r.version, current)) return {State::Current, {}};
    if (!download) return {State::Available, std::move(r)};
    if (downloading) downloading();
    const auto file = L"AstraDesk-" + Utf8ToWide(r.version) + L"-windows-x64-setup.exe";
    const auto dir = Paths::StateDir() + L"\\updates";
    if (!EnsureDir(dir)) return {};
    r.installer = dir + L"\\" + file;
    {
        UniqueHandle cached(CreateFileW(r.installer.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                        FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (cached && ValidFile(cached.get(), r)) return {State::Ready, std::move(r)};
    }
    const auto path = L"/Moresyl/AstraDesk/releases/download/v" + Utf8ToWide(r.version) + L"/" + file;
    if (!Get(L"github.com", path, r.bytes, data, cancel) || !VerifyPackage(r, data) || cancel.load()) return {};
    if (!WriteFileAtomic(r.installer, {reinterpret_cast<const char*>(data.data()), data.size()})) return {};
    return {State::Ready, std::move(r)};
}

// An interrupted or rolled-back installation must not cause a restart loop.
bool RecentlyAttempted(const Release& release) {
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (!GetFileAttributesExW((release.installer + L".attempt").c_str(), GetFileExInfoStandard, &info)) return false;
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    auto ticks = [](FILETIME t) { return (uint64_t{t.dwHighDateTime} << 32) | t.dwLowDateTime; };
    return ticks(now) < ticks(info.ftLastWriteTime) + 6ull * 3600 * 10000000;
}

bool Launch(const Release& release, bool hidden, bool minimized) {
    if (!IsInstalled() || !Newer(release.version, kVersionA)) return false;
    // Verify again under a read-only lock. Never run a command supplied by the feed.
    UniqueHandle lock(CreateFileW(release.installer.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                  FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!lock || !ValidFile(lock.get(), release) ||
        !WriteFileAtomic(release.installer + L".attempt", release.version)) return false;
    std::wstring command = L"\"" + release.installer + L"\" --update " + std::to_wstring(GetCurrentProcessId()) +
                           (minimized ? L" minimized" : hidden ? L" hidden" : L" normal");
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(release.installer.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr,
                        Paths::ExeDir().c_str(), &si, &pi)) return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}
}  // namespace astra::update

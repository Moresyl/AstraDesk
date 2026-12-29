#include "core/common.h"

#include <array>

#include <bcrypt.h>
#include <shlobj.h>
#include <shlwapi.h>

#include <cstdio>
#include <random>

namespace astra {

std::string WideToUtf8(std::wstring_view s) {
    if (s.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring Utf8ToWide(std::string_view s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

bool IsAscii(std::string_view s) noexcept {
    // memcpy permits unaligned input and does not read past the end of a view.
    size_t i = 0;
    while (s.size() - i >= sizeof(uint64_t)) {
        uint64_t word;
        std::memcpy(&word, s.data() + i, sizeof(word));
        if (word & 0x8080808080808080ull) return false;
        i += sizeof(word);
    }
    for (; i < s.size(); ++i)
        if (static_cast<unsigned char>(s[i]) >= 128) return false;
    return true;
}

std::string SanitizeUtf8(std::string_view s) {
    if (IsAscii(s)) return std::string(s);
    static constexpr char kRep[] = "\xEF\xBF\xBD";
    std::string out;
    out.reserve(s.size());
    size_t i = 0;
    const auto* p = reinterpret_cast<const unsigned char*>(s.data());
    while (i < s.size()) {
        unsigned char c = p[i];
        if (c < 0x80) {
            out.push_back(static_cast<char>(c));
            ++i;
            continue;
        }
        size_t len = 0;
        uint32_t cp = 0;
        if ((c & 0xE0) == 0xC0) {
            len = 2;
            cp = c & 0x1F;
        } else if ((c & 0xF0) == 0xE0) {
            len = 3;
            cp = c & 0x0F;
        } else if ((c & 0xF8) == 0xF0) {
            len = 4;
            cp = c & 0x07;
        }
        bool ok = len != 0 && i + len <= s.size();
        if (ok) {
            for (size_t k = 1; k < len; ++k) {
                if ((p[i + k] & 0xC0) != 0x80) {
                    ok = false;
                    break;
                }
                cp = (cp << 6) | (p[i + k] & 0x3F);
            }
        }
        if (ok) {
            if (len == 2 && cp < 0x80) ok = false;
            if (len == 3 && cp < 0x800) ok = false;
            if (len == 4 && cp < 0x10000) ok = false;
            if (cp > 0x10FFFF) ok = false;
            if (cp >= 0xD800 && cp <= 0xDFFF) ok = false;
        }
        if (ok) {
            out.append(s.data() + i, len);
            i += len;
        } else {
            out.append(kRep, 3);
            ++i;
        }
    }
    return out;
}

std::string Trim(std::string_view s) {
    size_t a = 0, b = s.size();
    while (a < b && (static_cast<unsigned char>(s[a]) <= ' ')) ++a;
    while (b > a && (static_cast<unsigned char>(s[b - 1]) <= ' ')) --b;
    return std::string(s.substr(a, b - a));
}

std::wstring Trim(std::wstring_view s) {
    size_t a = 0, b = s.size();
    while (a < b && s[a] <= L' ') ++a;
    while (b > a && s[b - 1] <= L' ') --b;
    return std::wstring(s.substr(a, b - a));
}

std::string Lower(std::string_view s) {
    std::string out(s);
    for (auto& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

std::wstring Lower(std::wstring_view s) {
    std::wstring out(s);
    for (auto& c : out) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    }
    return out;
}

std::vector<std::string> Split(std::string_view s, char sep) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start <= s.size()) {
        size_t pos = s.find(sep, start);
        if (pos == std::string_view::npos) {
            out.emplace_back(s.substr(start));
            break;
        }
        out.emplace_back(s.substr(start, pos - start));
        start = pos + 1;
    }
    return out;
}

std::string Join(const std::vector<std::string>& parts, std::string_view sep) {
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) out.append(sep);
        out.append(parts[i]);
    }
    return out;
}

bool IEquals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        unsigned char x = static_cast<unsigned char>(a[i]);
        unsigned char y = static_cast<unsigned char>(b[i]);
        if (x >= 'A' && x <= 'Z') x = static_cast<unsigned char>(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = static_cast<unsigned char>(y - 'A' + 'a');
        if (x != y) return false;
    }
    return true;
}

std::string HexEncode(const void* data, size_t size) {
    static constexpr char kHex[] = "0123456789abcdef";
    const auto* p = static_cast<const uint8_t*>(data);
    std::string out;
    out.resize(size * 2);
    for (size_t i = 0; i < size; ++i) {
        out[i * 2] = kHex[p[i] >> 4];
        out[i * 2 + 1] = kHex[p[i] & 0x0F];
    }
    return out;
}

std::string Base64Encode(const void* data, size_t size) {
    static constexpr char kTab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    // The 8 KiB table handles two digits at a time, without endian or
    // alignment assumptions. Allocate the final size once, including padding.
    struct Pair { char high, low; };
    static constexpr auto pairs = [] {
        std::array<Pair, 4096> table{};
        for (size_t i = 0; i < table.size(); ++i) table[i] = {kTab[i >> 6], kTab[i & 63]};
        return table;
    }();
    const auto* p = static_cast<const uint8_t*>(data);
    if (size > (std::string().max_size() / 4) * 3) throw std::length_error("Base64 input too large");
    std::string out(((size + 2) / 3) * 4, '=');
    char* dest = out.data();
    while (size >= 3) {
        const auto hi = (uint32_t(p[0]) << 4) | (p[1] >> 4);
        const auto lo = (uint32_t(p[1] & 15) << 8) | p[2];
        std::memcpy(dest, &pairs[hi], 2);
        std::memcpy(dest + 2, &pairs[lo], 2);
        dest += 4;
        p += 3;
        size -= 3;
    }
    if (size) {
        const auto hi = (uint32_t(p[0]) << 4) | (size == 2 ? (p[1] >> 4) : 0);
        std::memcpy(dest, &pairs[hi], 2);
        if (size == 2) dest[2] = kTab[(p[1] & 15) << 2];
    }
    return out;
}

std::string Base64Encode(std::string_view s) { return Base64Encode(s.data(), s.size()); }

std::string Base64Decode(std::string_view s, bool* ok) {
    if (ok) *ok = false;
    auto val = [](unsigned char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    std::string out;
    out.reserve(s.size() * 3 / 4);
    uint32_t acc = 0;
    int bits = 0;
    bool pad = false;
    for (unsigned char c : s) {
        if (c == '\r' || c == '\n' || c == ' ' || c == '\t') continue;
        if (c == '=') {
            pad = true;
            continue;
        }
        if (pad) return {};
        int v = val(c);
        if (v < 0) return {};
        acc = (acc << 6) | static_cast<uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((acc >> bits) & 0xFF));
        }
    }
    if (bits == 6) return {};
    if (ok) *ok = true;
    return out;
}

std::string RandomHex(size_t bytes) {
    std::vector<uint8_t> buf(bytes);
    if (BCryptGenRandom(nullptr, buf.data(), static_cast<ULONG>(buf.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        std::random_device rd;
        for (auto& b : buf) b = static_cast<uint8_t>(rd());
    }
    return HexEncode(buf.data(), buf.size());
}

uint64_t NowMs() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count());
}

uint64_t UnixMs() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::system_clock::now().time_since_epoch())
                                     .count());
}

std::string IsoTimeNow() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    return std::format("{:04d}-{:02d}-{:02d} {:02d}:{:02d}:{:02d}.{:03d}", st.wYear, st.wMonth, st.wDay, st.wHour,
                       st.wMinute, st.wSecond, st.wMilliseconds);
}

namespace Paths {

static std::wstring g_stateDir;

void SetStateDir(const std::wstring& dir) {
    g_stateDir = Absolute(dir);
    EnsureDir(g_stateDir);
}

const std::wstring& StateDir() {
    if (g_stateDir.empty()) {
        g_stateDir = DefaultStateDir();
        EnsureDir(g_stateDir);
    }
    return g_stateDir;
}

std::wstring DefaultStateDir() {
    std::wstring base = GetEnvW(L"LOCALAPPDATA");
    if (base.empty()) {
        wchar_t buf[MAX_PATH]{};
        if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, buf))) base = buf;
    }
    if (base.empty()) base = ExeDir();
    if (!base.empty() && base.back() != L'\\') base.push_back(L'\\');
    return base + L"AstraDesk";
}

std::wstring ExePath() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n == 0) return {};
        if (n < buf.size() - 1) {
            buf.resize(n);
            return buf;
        }
        buf.resize(buf.size() * 2);
    }
}

std::wstring ExeDir() {
    std::wstring p = ExePath();
    auto pos = p.find_last_of(L"\\/");
    return pos == std::wstring::npos ? std::wstring() : p.substr(0, pos);
}

std::wstring Absolute(const std::wstring& path) {
    if (path.empty()) return path;
    wchar_t buf[32768]{};
    const DWORD n = GetFullPathNameW(path.c_str(), static_cast<DWORD>(std::size(buf)), buf, nullptr);
    if (n == 0 || n >= std::size(buf)) return path;
    return std::wstring(buf, n);
}

std::string SanitizeChannel(std::string_view channel) {
    std::string out;
    for (char c : channel) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_') {
            out.push_back(c);
        }
    }
    if (out.empty()) out = "main";
    if (out.size() > 40) out.resize(40);
    return out;
}

std::wstring ControlPipe(const std::string& channel) {
    return L"\\\\.\\pipe\\astradesk-control-" + Utf8ToWide(SanitizeChannel(channel));
}

std::wstring SeatPipe(const std::string& channel) {
    return L"\\\\.\\pipe\\astradesk-seat-" + Utf8ToWide(SanitizeChannel(channel));
}

std::wstring DaemonMutex(const std::string& channel) {
    // Windows pipe names ignore case, but named mutexes and events do not.
    // Fold only the lock key so status and generated configs retain the spelling.
    return L"Local\\AstraDesk.Daemon." + Utf8ToWide(Lower(SanitizeChannel(channel)));
}

std::wstring SeatSlotMutex(const std::string& channel) {
    return L"Local\\AstraDesk.SeatSlot." + Utf8ToWide(Lower(SanitizeChannel(channel)));
}

}  // namespace Paths

bool FileExists(const std::wstring& path) {
    DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

bool DirExists(const std::wstring& path) {
    DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

bool EnsureDir(const std::wstring& path) {
    if (path.empty()) return false;
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path), ec);
    return DirExists(path);
}

bool ReadFileBytes(const std::wstring& path, std::vector<uint8_t>& out) {
    UniqueHandle f(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!f) return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(f.get(), &size) || size.QuadPart > 512LL * 1024 * 1024) return false;
    out.resize(static_cast<size_t>(size.QuadPart));
    size_t done = 0;
    while (done < out.size()) {
        DWORD n = 0;
        if (!ReadFile(f.get(), out.data() + done, static_cast<DWORD>(std::min<size_t>(out.size() - done, 1 << 20)), &n,
                      nullptr)) {
            return false;
        }
        if (n == 0) break;
        done += n;
    }
    out.resize(done);
    return true;
}

bool ReadFileText(const std::wstring& path, std::string& out) {
    std::vector<uint8_t> bytes;
    if (!ReadFileBytes(path, bytes)) return false;
    out.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    // Strip a UTF-8 BOM if present.
    if (out.size() >= 3 && static_cast<unsigned char>(out[0]) == 0xEF && static_cast<unsigned char>(out[1]) == 0xBB &&
        static_cast<unsigned char>(out[2]) == 0xBF) {
        out.erase(0, 3);
    }
    return true;
}

bool WriteFileBytes(const std::wstring& path, const void* data, size_t size) {
    UniqueHandle f(CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!f) return false;
    const auto* p = static_cast<const uint8_t*>(data);
    size_t done = 0;
    while (done < size) {
        DWORD n = 0;
        if (!WriteFile(f.get(), p + done, static_cast<DWORD>(std::min<size_t>(size - done, 1 << 20)), &n, nullptr)) {
            return false;
        }
        done += n;
    }
    return true;
}

bool WriteFileText(const std::wstring& path, std::string_view text) {
    return WriteFileBytes(path, text.data(), text.size());
}

bool WriteFileAtomic(const std::wstring& path, std::string_view text) {
    std::wstring tmp = path + L".tmp." + std::to_wstring(GetCurrentProcessId());
    if (!WriteFileText(tmp, text)) return false;
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

std::wstring GetEnvW(const wchar_t* name) {
    DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
    if (n == 0) return {};
    std::wstring out(n - 1, L'\0');
    GetEnvironmentVariableW(name, out.data(), n);
    return out;
}

std::wstring ExpandEnv(const std::wstring& s) {
    if (s.empty()) return s;
    DWORD n = ExpandEnvironmentStringsW(s.c_str(), nullptr, 0);
    if (n == 0) return s;
    std::wstring out(n - 1, L'\0');
    ExpandEnvironmentStringsW(s.c_str(), out.data(), n);
    return out;
}

std::wstring WinErrorText(DWORD error) {
    if (error == 0) return L"Success";
    wchar_t* buf = nullptr;
    DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             nullptr, error, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), reinterpret_cast<wchar_t*>(&buf),
                             0, nullptr);
    std::wstring out;
    if (n && buf) {
        out.assign(buf, n);
        LocalFree(buf);
        out = Trim(out);
    }
    if (out.empty()) out = std::format(L"Win32 error {}", error);
    return out;
}

std::wstring HResultText(HRESULT hr) {
    wchar_t* buf = nullptr;
    DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             nullptr, static_cast<DWORD>(hr), MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                             reinterpret_cast<wchar_t*>(&buf), 0, nullptr);
    std::wstring out;
    if (n && buf) {
        out.assign(buf, n);
        LocalFree(buf);
        out = Trim(out);
    }
    if (out.empty()) out = L"HRESULT failure";
    return std::format(L"{} (0x{:08X})", out, static_cast<uint32_t>(hr));
}

std::string WinErrorUtf8(DWORD error) { return WideToUtf8(WinErrorText(error)); }

// ---------------------------------------------------------------- registry

bool RegKey::Open(HKEY root, const wchar_t* sub, REGSAM access) {
    Close();
    return RegOpenKeyExW(root, sub, 0, access, &h_) == ERROR_SUCCESS;
}

bool RegKey::Create(HKEY root, const wchar_t* sub, REGSAM access) {
    Close();
    return RegCreateKeyExW(root, sub, 0, nullptr, 0, access, nullptr, &h_, nullptr) == ERROR_SUCCESS;
}

void RegKey::Close() {
    if (h_) {
        RegCloseKey(h_);
        h_ = nullptr;
    }
}

bool RegKey::GetDword(const wchar_t* name, DWORD& out) const {
    if (!h_) return false;
    DWORD type = 0, size = sizeof(DWORD), value = 0;
    if (RegQueryValueExW(h_, name, nullptr, &type, reinterpret_cast<BYTE*>(&value), &size) != ERROR_SUCCESS) return false;
    if (type != REG_DWORD) return false;
    out = value;
    return true;
}

bool RegKey::GetString(const wchar_t* name, std::wstring& out) const {
    if (!h_) return false;
    DWORD type = 0, size = 0;
    if (RegQueryValueExW(h_, name, nullptr, &type, nullptr, &size) != ERROR_SUCCESS) return false;
    if (type != REG_SZ && type != REG_EXPAND_SZ) return false;
    std::wstring buf(size / sizeof(wchar_t) + 1, L'\0');
    if (RegQueryValueExW(h_, name, nullptr, &type, reinterpret_cast<BYTE*>(buf.data()), &size) != ERROR_SUCCESS) {
        return false;
    }
    buf.resize(wcsnlen(buf.c_str(), buf.size()));
    out = buf;
    return true;
}

bool RegKey::SetDword(const wchar_t* name, DWORD value) {
    if (!h_) return false;
    return RegSetValueExW(h_, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value)) == ERROR_SUCCESS;
}

bool RegKey::SetString(const wchar_t* name, const wchar_t* value) {
    if (!h_) return false;
    DWORD bytes = static_cast<DWORD>((wcslen(value) + 1) * sizeof(wchar_t));
    return RegSetValueExW(h_, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value), bytes) == ERROR_SUCCESS;
}

bool RegKey::DeleteValue(const wchar_t* name) {
    if (!h_) return false;
    return RegDeleteValueW(h_, name) == ERROR_SUCCESS;
}

bool RegKey::DeleteKey(const wchar_t* sub) {
    if (!h_) return false;
    return RegDeleteKeyExW(h_, sub, KEY_WOW64_64KEY, 0) == ERROR_SUCCESS;
}

bool RegGetDword(HKEY root, const wchar_t* sub, const wchar_t* name, DWORD& out) {
    RegKey k;
    return k.Open(root, sub) && k.GetDword(name, out);
}

bool RegGetString(HKEY root, const wchar_t* sub, const wchar_t* name, std::wstring& out) {
    RegKey k;
    return k.Open(root, sub) && k.GetString(name, out);
}

bool RegSetDword(HKEY root, const wchar_t* sub, const wchar_t* name, DWORD value) {
    RegKey k;
    return k.Create(root, sub) && k.SetDword(name, value);
}

bool RegSetString(HKEY root, const wchar_t* sub, const wchar_t* name, const wchar_t* value) {
    RegKey k;
    return k.Create(root, sub) && k.SetString(name, value);
}

bool RegDeleteValue(HKEY root, const wchar_t* sub, const wchar_t* name) {
    RegKey k;
    if (!k.Open(root, sub, KEY_READ | KEY_WRITE)) return false;
    return k.DeleteValue(name);
}

bool RegDeleteTree(HKEY root, const wchar_t* sub) {
    if (root == HKEY_LOCAL_MACHINE) {
        return SHDeleteKeyW(root, sub) == ERROR_SUCCESS;
    }
    return ::RegDeleteTreeW(root, sub) == ERROR_SUCCESS;
}

bool RegKeyExists(HKEY root, const wchar_t* sub) {
    RegKey k;
    return k.Open(root, sub);
}

}  // namespace astra

#include "core/log.h"

#include <cstdio>

namespace astra::log {

namespace {
std::mutex g_mu;
HANDLE g_file = INVALID_HANDLE_VALUE;
std::wstring g_path;
std::atomic<bool> g_debug{false};
std::string g_tail;
constexpr size_t kTailLimit = 64 * 1024;

const char* LevelName(Level l) {
    switch (l) {
        case Level::Debug: return "DEBUG";
        case Level::Info: return "INFO ";
        case Level::Warn: return "WARN ";
        case Level::Error: return "ERROR";
    }
    return "INFO ";
}
}  // namespace

void Init(const std::wstring& path, bool debug) {
    std::lock_guard lock(g_mu);
    if (g_file != INVALID_HANDLE_VALUE) {
        CloseHandle(g_file);
        g_file = INVALID_HANDLE_VALUE;
    }
    g_path = path;
    g_debug = debug;
    auto slash = path.find_last_of(L"\\/");
    if (slash != std::wstring::npos) EnsureDir(path.substr(0, slash));
    // Keep the previous run's log for one generation, and cap the current one.
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad) && fad.nFileSizeHigh == 0 &&
        fad.nFileSizeLow > 4 * 1024 * 1024) {
        std::wstring old = path + L".old";
        MoveFileExW(path.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
    g_file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                         OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
}

void Shutdown() {
    std::lock_guard lock(g_mu);
    if (g_file != INVALID_HANDLE_VALUE) {
        CloseHandle(g_file);
        g_file = INVALID_HANDLE_VALUE;
    }
}

void SetDebug(bool enabled) { g_debug = enabled; }
bool DebugEnabled() { return g_debug.load(); }
std::wstring Path() {
    std::lock_guard lock(g_mu);
    return g_path;
}

void Write(Level level, std::string_view message) {
    std::string line = std::format("{} [{}] [{}] {}\n", IsoTimeNow(), LevelName(level), GetCurrentThreadId(),
                                   SanitizeUtf8(message));
    if (line.size() > 128 * 1024) line.resize(128 * 1024);
    std::lock_guard lock(g_mu);
    g_tail.append(line);
    if (g_tail.size() > kTailLimit) g_tail.erase(0, g_tail.size() - kTailLimit);
    if (g_file != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(g_file, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
    } else {
        OutputDebugStringA(line.c_str());
    }
}

std::string Tail(size_t maxBytes) {
    std::lock_guard lock(g_mu);
    if (g_tail.size() <= maxBytes) return g_tail;
    return g_tail.substr(g_tail.size() - maxBytes);
}

}  // namespace astra::log

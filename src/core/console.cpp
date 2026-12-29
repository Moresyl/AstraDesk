#include "core/console.h"

namespace astra::con {

namespace {

struct Sink {
    HANDLE h = nullptr;
    bool tried = false;
    bool console = false;
    bool owned = false;
};

Sink g_out;
Sink g_err;
std::mutex g_mu;
bool g_attachTried = false;
bool g_attached = false;

bool AttachParentConsole() {
    if (!g_attachTried) {
        g_attachTried = true;
        g_attached = AttachConsole(ATTACH_PARENT_PROCESS) != 0;
    }
    return g_attached;
}

HANDLE Resolve(DWORD which, Sink& sink) {
    if (sink.tried) return sink.h;
    sink.tried = true;

    HANDLE h = GetStdHandle(which);
    if (h && h != INVALID_HANDLE_VALUE) {
        DWORD mode = 0;
        if (GetConsoleMode(h, &mode)) {
            sink.console = true;
            sink.h = h;
            return h;
        }
        DWORD type = GetFileType(h);
        if (type != FILE_TYPE_UNKNOWN) {
            sink.h = h;
            return h;
        }
    }

    // GUI-subsystem processes start without console handles. Borrow the parent's console.
    if (AttachParentConsole()) {
        h = GetStdHandle(which);
        if (h && h != INVALID_HANDLE_VALUE) {
            DWORD mode = 0;
            if (GetConsoleMode(h, &mode)) {
                sink.console = true;
                sink.h = h;
                return h;
            }
        }
        HANDLE c = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                               OPEN_EXISTING, 0, nullptr);
        if (c != INVALID_HANDLE_VALUE) {
            sink.console = true;
            sink.owned = true;
            sink.h = c;
            return c;
        }
    }
    sink.h = nullptr;
    return nullptr;
}

HANDLE StdinHandle() {
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    if (h && h != INVALID_HANDLE_VALUE) {
        DWORD type = GetFileType(h);
        if (type != FILE_TYPE_UNKNOWN) return h;
    }
    if (AttachParentConsole()) {
        h = GetStdHandle(STD_INPUT_HANDLE);
        if (h && h != INVALID_HANDLE_VALUE && GetFileType(h) != FILE_TYPE_UNKNOWN) return h;
        HANDLE c = CreateFileW(L"CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                               OPEN_EXISTING, 0, nullptr);
        if (c != INVALID_HANDLE_VALUE) return c;
    }
    return nullptr;
}

}  // namespace

void Write(Stream s, std::string_view utf8) {
    if (utf8.empty()) return;
    std::lock_guard<std::mutex> lock(g_mu);
    Sink& sink = s == Stream::Out ? g_out : g_err;
    HANDLE h = Resolve(s == Stream::Out ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE, sink);
    if (!h) return;

    if (sink.console) {
        std::wstring wide = Utf8ToWide(utf8);
        size_t pos = 0;
        while (pos < wide.size()) {
            DWORD chunk = static_cast<DWORD>(std::min<size_t>(wide.size() - pos, 8192));
            DWORD written = 0;
            if (!WriteConsoleW(h, wide.data() + pos, chunk, &written, nullptr) || written == 0) break;
            pos += written;
        }
    } else {
        size_t pos = 0;
        while (pos < utf8.size()) {
            DWORD chunk = static_cast<DWORD>(std::min<size_t>(utf8.size() - pos, 1u << 20));
            DWORD written = 0;
            if (!WriteFile(h, utf8.data() + pos, chunk, &written, nullptr) || written == 0) break;
            pos += written;
        }
    }
}

void Out(std::string_view utf8) { Write(Stream::Out, utf8); }
void Err(std::string_view utf8) { Write(Stream::Err, utf8); }
void OutLine(std::string_view utf8) {
    std::string line(utf8);
    line.push_back('\n');
    Write(Stream::Out, line);
}
void ErrLine(std::string_view utf8) {
    std::string line(utf8);
    line.push_back('\n');
    Write(Stream::Err, line);
}

void Flush() {
    std::lock_guard<std::mutex> lock(g_mu);
    if (g_out.h) FlushFileBuffers(g_out.h);
    if (g_err.h) FlushFileBuffers(g_err.h);
}

bool OutIsConsole() {
    std::lock_guard<std::mutex> lock(g_mu);
    Resolve(STD_OUTPUT_HANDLE, g_out);
    return g_out.console;
}

std::optional<std::string> ReadLine(size_t limit, bool& tooLong) {
    static std::mutex mu;
    static char chunk[8192];
    static size_t pos = 0, end = 0;
    static bool eof = false;
    static HANDLE sh = StdinHandle();

    std::lock_guard<std::mutex> lock(mu);
    tooLong = false;
    std::string line;
    for (;;) {
        if (pos == end) {
            DWORD n = 0;
            if (eof || !sh || !ReadFile(sh, chunk, sizeof(chunk), &n, nullptr) || !n) {
                eof = true;
                if (line.empty() && !tooLong) return std::nullopt;
                break;
            }
            pos = 0;
            end = n;
        }
        const auto* nl = std::find(chunk + pos, chunk + end, '\n');
        size_t len = static_cast<size_t>(nl - (chunk + pos));
        if (len > limit - line.size()) tooLong = true;
        if (!tooLong) line.append(chunk + pos, len);
        pos += len;
        if (pos < end) {
            ++pos;
            break;
        }
    }
    if (!line.empty() && line.back() == '\r') line.pop_back();
    return line;
}

}  // namespace astra::con

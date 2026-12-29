#include "core/pipe.h"

#include "core/log.h"
#include "core/wts.h"

#include <sddl.h>
#include <deque>

namespace astra {

// ---------------------------------------------------------------- envelopes

Json MakeOk(Json result) {
    Json r = Json::object();
    r["ok"] = true;
    r["result"] = std::move(result);
    return r;
}

Json MakeError(const std::string& error, const std::string& errorCode, Json extra) {
    Json r = Json::object();
    r["ok"] = false;
    r["error"] = SanitizeUtf8(error);
    if (!errorCode.empty()) r["errorCode"] = errorCode;
    if (extra.isObject()) {
        for (auto& [k, v] : extra.asObject()) {
            if (k == "ok" || k == "error" || k == "errorCode") continue;
            r[k] = v;
        }
    }
    return r;
}

bool IsOk(const Json& response) {
    return response.isObject() && response.boolVal("ok", false);
}

std::string ErrorOf(const Json& response, const std::string& fallback) {
    if (!response.isObject()) return fallback;
    std::string e = response.str("error");
    return e.empty() ? fallback : e;
}

RequestTimeouts TimeoutsFor(const Json& req) {
    const auto op = req.str("op");
    auto bounded = [&](const char* key, int fallback, int minimum, int maximum) {
        return static_cast<int>(std::clamp<int64_t>(req.intVal(key, fallback), minimum, maximum));
    };
    // Start and stop run on the daemon and may queue up to 10 s for the UI.
    if (op == "seat.start" || op == "seat.stop" || op == "seat.kill") {
        const bool start = op == "seat.start";
        const int work = bounded("timeoutMs", start ? 120000 : 75000, 1000, start ? 600000 : 120000);
        return {work, 0, work + 15000};
    }
    int work = 0;
    if (op == "run") work = bounded("timeoutMs", 60000, 1, 600000);
    else if (op == "exec.read") work = bounded("waitMs", 0, 0, 60000);
    else if (op == "desktop.wait") work = bounded("timeoutMs", 10000, 0, 120000);
    else if (op == "desktop.wait_element") work = bounded("timeoutMs", 0, 0, 30000);
    else if (op == "screenshot" || op == "desktop.inspect") return {0, 60000, 70000};
    else if (op == "display.set") return {0, 0, 200000};
    else return {0, 30000, 40000};
    const int seat = work + (op == "run" || op == "desktop.wait_element" ? 10000 : 5000);
    return {work, seat, seat + 5000};
}

namespace {

constexpr DWORD kPipeBuffer = 64 * 1024;
constexpr size_t kMaxLine = 32 * 1024 * 1024;
constexpr int kMaxInstances = 64;

bool IsValidUtf8(std::string_view s) {
    if (IsAscii(s)) return true;
    size_t i = 0;
    while (i < s.size()) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) {
            ++i;
            continue;
        }
        int extra = 0;
        uint32_t cp = 0;
        if ((c & 0xE0) == 0xC0) {
            extra = 1;
            cp = c & 0x1F;
            if (cp < 2) return false;
        } else if ((c & 0xF0) == 0xE0) {
            extra = 2;
            cp = c & 0x0F;
        } else if ((c & 0xF8) == 0xF0) {
            extra = 3;
            cp = c & 0x07;
            if (cp > 4) return false;
        } else {
            return false;
        }
        if (i + static_cast<size_t>(extra) >= s.size() + 0 && i + static_cast<size_t>(extra) > s.size() - 1) {
            return false;
        }
        for (int k = 1; k <= extra; ++k) {
            unsigned char n = static_cast<unsigned char>(s[i + k]);
            if ((n & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (n & 0x3F);
        }
        if (extra == 2 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) return false;
        if (extra == 3 && (cp < 0x10000 || cp > 0x10FFFF)) return false;
        i += static_cast<size_t>(extra) + 1;
    }
    return true;
}

struct PipeSecurity {
    PSECURITY_DESCRIPTOR sd = nullptr;
    ~PipeSecurity() {
        if (sd) LocalFree(sd);
    }
    bool Build() {
        HANDLE token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
        DWORD len = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &len);
        std::vector<uint8_t> buf(len);
        bool ok = GetTokenInformation(token, TokenUser, buf.data(), len, &len) != 0;
        CloseHandle(token);
        if (!ok || len < sizeof(TOKEN_USER)) return false;
        auto* user = reinterpret_cast<TOKEN_USER*>(buf.data());
        LPWSTR sidStr = nullptr;
        if (!ConvertSidToStringSidW(user->User.Sid, &sidStr)) return false;
        std::wstring sddl = L"D:P(A;;GA;;;SY)(A;;GA;;;" + std::wstring(sidStr) + L")";
        LocalFree(sidStr);
        return ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr) != 0;
    }
};

/// Overlapped one-shot I/O with a deadline.
struct OverlappedIo {
    HANDLE event = nullptr;
    OverlappedIo() { event = CreateEventW(nullptr, TRUE, FALSE, nullptr); }
    ~OverlappedIo() {
        if (event) CloseHandle(event);
    }
    OverlappedIo(const OverlappedIo&) = delete;
    OverlappedIo& operator=(const OverlappedIo&) = delete;

    // Returns bytes transferred, 0 on timeout/error. `timedOut` tells them apart.
    DWORD Run(HANDLE pipe, bool write, void* data, DWORD len, int timeoutMs, bool* timedOut = nullptr) {
        if (timedOut) *timedOut = false;
        OVERLAPPED ov{};
        ov.hEvent = event;
        ResetEvent(event);
        DWORD got = 0;
        BOOL ok = write ? WriteFile(pipe, data, len, &got, &ov) : ReadFile(pipe, data, len, &got, &ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) {
                if (err == ERROR_MORE_DATA) {
                    return GetOverlappedResult(pipe, &ov, &got, FALSE) ? got : 0;
                }
                return 0;
            }
            DWORD wait = WaitForSingleObject(event, timeoutMs < 0 ? INFINITE : static_cast<DWORD>(timeoutMs));
            if (wait != WAIT_OBJECT_0) {
                CancelIoEx(pipe, &ov);
                // Completion can win the race with cancellation. Never report a
                // completed write as unsent (callers may otherwise retry it).
                if (GetOverlappedResult(pipe, &ov, &got, TRUE)) return got;
                if (timedOut) *timedOut = true;
                return 0;
            }
            if (!GetOverlappedResult(pipe, &ov, &got, FALSE)) return 0;
            return got;
        }
        return got;
    }
};

}  // namespace

bool PipePeer::SameExecutable() const {
    if (!pid) return false;
    UniqueHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    DWORD actualSession = 0;
    if (!process || !ProcessIdToSessionId(pid, &actualSession) || actualSession != sessionId) return false;
    wchar_t image[MAX_PATH];
    DWORD length = MAX_PATH;
    if (QueryFullProcessImageNameW(process.get(), 0, image, &length))
        return CompareStringOrdinal(image, -1, Paths::ExePath().c_str(), -1, TRUE) == CSTR_EQUAL;
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) return false;
    length = 32768;
    auto longName = std::make_unique_for_overwrite<wchar_t[]>(length);
    return QueryFullProcessImageNameW(process.get(), 0, longName.get(), &length) &&
           CompareStringOrdinal(longName.get(), -1, Paths::ExePath().c_str(), -1, TRUE) == CSTR_EQUAL;
}

// ---------------------------------------------------------------- server

struct PipeServer::Impl {
    struct Worker {
        std::thread thread;
        std::atomic<bool> done{false};
    };

    std::wstring name;
    Handler handler;
    std::atomic<bool> running{false};
    HANDLE stopEvent = nullptr;
    UniqueHandle connectEvent;
    HANDLE listenPipe = INVALID_HANDLE_VALUE;
    std::thread acceptThread;
    std::mutex mu;
    std::condition_variable workReady;
    std::deque<HANDLE> queued;
    std::vector<std::shared_ptr<Worker>> workers;
    std::vector<HANDLE> livePipes;
    PipeSecurity security;

    ~Impl() { Stop(); }

    HANDLE CreateInstance(bool first) {
        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.lpSecurityDescriptor = security.sd;
        DWORD openMode = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED;
        if (first) openMode |= FILE_FLAG_FIRST_PIPE_INSTANCE;
        return CreateNamedPipeW(name.c_str(), openMode,
                                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                kMaxInstances, kPipeBuffer, kPipeBuffer, 0, &sa);
    }

    // Reuse threads for short RPCs, yet allow a long call on one pipe to run
    // independently of every other client. An idle worker retires after a burst.
    void WorkLoop(Worker& worker) {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ScopeExit uninit([&] { if (SUCCEEDED(com)) CoUninitialize(); });
        OverlappedIo io;
        auto chunk = std::make_unique_for_overwrite<char[]>(kPipeBuffer);
        std::unique_lock lock(mu);
        while (true) {
            workReady.wait_for(lock, std::chrono::seconds(10), [this] { return !running || !queued.empty(); });
            if (queued.empty()) break;
            const HANDLE client = queued.front();
            queued.pop_front();
            lock.unlock();
            if (running && io.event) ServeClient(client, io, chunk.get());
            lock.lock();
            livePipes.erase(std::remove(livePipes.begin(), livePipes.end(), client), livePipes.end());
            CloseHandle(client);
        }
        worker.done.store(true);
    }

    void Dispatch(HANDLE client) {
        std::lock_guard lock(mu);
        for (auto it = workers.begin(); it != workers.end();) {
            if ((*it)->done.load()) {
                if ((*it)->thread.joinable()) (*it)->thread.join();
                it = workers.erase(it);
            } else {
                ++it;
            }
        }
        if (!running) {
            CloseHandle(client);
            return;
        }
        if (workers.size() <= livePipes.size()) {
            try {
                auto worker = std::make_shared<Worker>();
                workers.push_back(worker);
                worker->thread = std::thread([this, worker] { WorkLoop(*worker); });
            } catch (const std::system_error& e) {
                workers.pop_back();
                log::Warn("pipe worker: {}", e.what());
                CloseHandle(client);
                return;
            }
        }
        livePipes.push_back(client);
        queued.push_back(client);
        workReady.notify_one();
    }

    void AcceptLoop() {
        HANDLE pending = listenPipe;
        while (running.load()) {
            if (pending == INVALID_HANDLE_VALUE || pending == nullptr) {
                pending = CreateInstance(false);
                if (pending == INVALID_HANDLE_VALUE) {
                    log::Warn("pipe server {}: CreateNamedPipe failed: {}", WideToUtf8(name),
                              WinErrorUtf8(GetLastError()));
                    if (WaitForSingleObject(stopEvent, 100) != WAIT_TIMEOUT) break;
                    continue;
                }
            }
            OVERLAPPED ov{};
            HANDLE ev = connectEvent.get();
            ResetEvent(ev);
            ov.hEvent = ev;
            BOOL ok = ConnectNamedPipe(pending, &ov);
            DWORD err = ok ? 0 : GetLastError();
            bool connected = false;
            if (ok || err == ERROR_PIPE_CONNECTED) {
                connected = true;
            } else if (err == ERROR_IO_PENDING) {
                HANDLE hs[2] = {ev, stopEvent};
                DWORD w = WaitForMultipleObjects(2, hs, FALSE, INFINITE);
                if (w == WAIT_OBJECT_0) {
                    DWORD dummy = 0;
                    connected = GetOverlappedResult(pending, &ov, &dummy, FALSE) != 0;
                } else {
                    CancelIoEx(pending, &ov);
                    DWORD dummy = 0;
                    GetOverlappedResult(pending, &ov, &dummy, TRUE);
                    connected = false;
                }
            }
            // Creating an instance makes it immediately connectable, even
            // before ConnectNamedPipe. A client may already have disconnected.
            // Never close or hand off the last handle until its successor exists.
            const HANDLE current = pending;
            pending = INVALID_HANDLE_VALUE;
            while (running) {
                pending = CreateInstance(false);
                if (pending != INVALID_HANDLE_VALUE) break;
                // All instances may be in use. Keep the name alive until a
                // worker frees a slot, or until an orderly stop is requested.
                if (WaitForSingleObject(stopEvent, 5) != WAIT_TIMEOUT) break;
            }
            if (!connected || !running) CloseHandle(current);
            else Dispatch(current);
        }
        if (pending != INVALID_HANDLE_VALUE && pending != nullptr) CloseHandle(pending);
    }

    void ServeClient(HANDLE pipe, OverlappedIo& io, char* chunk) {
        PipePeer peer;
        if (!GetNamedPipeClientProcessId(pipe, &peer.pid) || !peer.pid ||
            !GetNamedPipeClientSessionId(pipe, &peer.sessionId)) return;
        std::string buffer;
        size_t scanned = 0;
        while (running.load()) {
            // Each byte is scanned once, even for multi-megabyte messages.
            // Erase only after all borrowed views have been processed.
            size_t start = 0;
            for (;;) {
                const size_t nl = buffer.find('\n', scanned);
                if (nl == std::string::npos) break;
                if (!running.load()) return;
                const size_t len = nl - start;
                if (len > kMaxLine) {
                    WriteError(pipe, io, MakeError("request line is too large", "bad_request"));
                    return;
                }
                std::string_view line(buffer.data() + start, len);
                start = scanned = nl + 1;
                if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
                if (line.find_first_not_of(" \t\r\n") == std::string_view::npos) continue;
                std::string response = HandleLine(line, peer);
                if (response.size() > kMaxLine) {
                    WriteError(pipe, io, MakeError("response line is too large", "bad_response"));
                    return;
                }
                response.push_back('\n');
                bool timedOut = false;
                DWORD sent = 0;
                while (sent < response.size()) {
                    DWORD n = io.Run(pipe, true, response.data() + sent, static_cast<DWORD>(response.size() - sent),
                                     30000, &timedOut);
                    if (n == 0) return;
                    sent += n;
                }
            }
            if (start) buffer.erase(0, start);
            scanned = buffer.size();
            if (buffer.size() > kMaxLine) {
                WriteError(pipe, io, MakeError("request line is too large", "bad_request"));
                return;
            }
            DWORD got = io.Run(pipe, false, chunk, kPipeBuffer, 1500);
            if (!got) return;
            buffer.append(chunk, got);
        }
    }

    void WriteError(HANDLE pipe, OverlappedIo& io, const Json& error) {
        std::string line = error.dump();
        line.push_back('\n');
        DWORD sent = 0;
        while (sent < line.size()) {
            DWORD n = io.Run(pipe, true, line.data() + sent, static_cast<DWORD>(line.size() - sent), 5000);
            if (n == 0) return;
            sent += n;
        }
    }

    std::string HandleLine(std::string_view line, PipePeer peer) {
        if (!IsValidUtf8(line)) {
            return MakeError("request is not valid UTF-8", "bad_request").dump();
        }
        std::string parseError;
        auto request = Json::parse(line, &parseError);
        if (!request) {
            return MakeError("invalid JSON: " + parseError, "bad_request").dump();
        }
        if (!request->isObject()) {
            return MakeError("request must be a JSON object", "bad_request").dump();
        }
        const Json* idPtr = request->find("id");
        Json id;
        bool hasId = idPtr && (idPtr->isString() || idPtr->isInt());
        if (hasId) id = *idPtr;
        std::string op = request->str("op");
        if (op.empty()) {
            Json err = MakeError("request is missing an 'op'", "bad_request");
            if (hasId) err["id"] = id;
            return err.dump();
        }
        Json response;
        try {
            response = handler(*request, peer);
            if (!response.isObject()) response = MakeOk(std::move(response));
        } catch (const std::exception& e) {
            log::Error("op '{}' threw: {}", op, e.what());
            response = MakeError(std::string("internal error: ") + e.what(), "internal_error");
        } catch (...) {
            log::Error("op '{}' threw an unknown exception", op);
            response = MakeError("internal error", "internal_error");
        }
        if (hasId) response["id"] = id;
        return response.dump();
    }

    void Stop() {
        bool wasRunning = running.exchange(false);
        if (!wasRunning) return;
        if (stopEvent) SetEvent(stopEvent);
        if (acceptThread.joinable()) acceptThread.join();
        {
            std::lock_guard lock(mu);
            for (HANDLE p : livePipes) CancelIoEx(p, nullptr);
            workReady.notify_all();
        }
        // Wait briefly for workers to notice the aborted I/O, then join.
        std::vector<std::shared_ptr<Worker>> list;
        {
            std::lock_guard lock(mu);
            list = workers;
            workers.clear();
        }
        for (auto& w : list) {
            if (w->thread.joinable()) w->thread.join();
        }
        if (stopEvent) {
            CloseHandle(stopEvent);
            stopEvent = nullptr;
        }
    }
};

PipeServer::PipeServer() = default;
PipeServer::~PipeServer() { Stop(); }

bool PipeServer::Start(const std::wstring& pipeName, Handler handler, std::string* error) {
    if (impl_ && impl_->running.load()) {
        if (error) *error = "pipe server is already running";
        return false;
    }
    auto impl = std::make_shared<Impl>();
    impl->name = pipeName;
    impl->handler = std::move(handler);
    if (!impl->security.Build()) {
        if (error) *error = "could not build the pipe security descriptor: " + WinErrorUtf8(GetLastError());
        return false;
    }
    impl->connectEvent.Reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!impl->connectEvent) {
        if (error) *error = "CreateEvent failed: " + WinErrorUtf8(GetLastError());
        return false;
    }
    impl->stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!impl->stopEvent) {
        if (error) *error = "CreateEvent failed: " + WinErrorUtf8(GetLastError());
        return false;
    }
    impl->listenPipe = impl->CreateInstance(true);
    if (impl->listenPipe == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        if (error) {
            *error = err == ERROR_ACCESS_DENIED
                         ? "a pipe with this name already exists"
                         : "CreateNamedPipe failed: " + WinErrorUtf8(err);
        }
        CloseHandle(impl->stopEvent);
        impl->stopEvent = nullptr;
        return false;
    }
    impl->running.store(true);
    impl_ = impl;
    impl->acceptThread = std::thread([impl]() { impl->AcceptLoop(); });
    log::Info("pipe server listening on {}", WideToUtf8(pipeName));
    return true;
}

void PipeServer::Stop() {
    if (!impl_) return;
    impl_->Stop();
    if (impl_->acceptThread.joinable()) impl_->acceptThread.join();
    impl_.reset();
}

bool PipeServer::Running() const {
    return impl_ && impl_->running.load();
}

const std::wstring& PipeServer::Name() const {
    static const std::wstring kEmpty;
    return impl_ ? impl_->name : kEmpty;
}

// ---------------------------------------------------------------- client

namespace {

Json ClientFail(const std::string& message, const std::string& code, Json extra = Json::object()) {
    return MakeError(message, code, std::move(extra));
}

struct ClientHandle {
    HANDLE h = INVALID_HANDLE_VALUE;
    ~ClientHandle() {
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
};

// Connects within the deadline; returns INVALID_HANDLE_VALUE and sets errorCode.
HANDLE ConnectPipe(const std::wstring& pipeName, uint64_t deadline, std::string& error, std::string& errorCode) {
    for (;;) {
        HANDLE h = CreateFileW(pipeName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                               FILE_FLAG_OVERLAPPED, nullptr);
        if (h != INVALID_HANDLE_VALUE) return h;
        DWORD err = GetLastError();
        if (err == ERROR_PIPE_BUSY) {
            int64_t left = static_cast<int64_t>(deadline) - static_cast<int64_t>(NowMs());
            if (left <= 0) {
                error = "timed out waiting for the pipe to become available";
                errorCode = "timed_out";
                return INVALID_HANDLE_VALUE;
            }
            DWORD wait = static_cast<DWORD>(std::min<int64_t>(left, 100));
            if (!WaitNamedPipeW(pipeName.c_str(), wait)) {
                DWORD werr = GetLastError();
                if (werr == ERROR_SEM_TIMEOUT) continue;
                if (werr == ERROR_FILE_NOT_FOUND) {
                    error = "AstraDesk is not running (" + WideToUtf8(pipeName) + " not found)";
                    errorCode = "not_running";
                    return INVALID_HANDLE_VALUE;
                }
            }
            continue;
        }
        if (err == ERROR_FILE_NOT_FOUND) {
            error = "AstraDesk is not running (" + WideToUtf8(pipeName) + " not found)";
            errorCode = "not_running";
            return INVALID_HANDLE_VALUE;
        }
        error = "could not open " + WideToUtf8(pipeName) + ": " + WinErrorUtf8(err);
        errorCode = "connect_failed";
        return INVALID_HANDLE_VALUE;
    }
}

}  // namespace

Json PipeClient::Call(const std::wstring& pipeName, const Json& request, int timeoutMs,
                      PipePeer expected, PipePeer* actual) {
    if (!request.isObject()) return MakeError("request must be a JSON object", "bad_request");
    if (timeoutMs <= 0) timeoutMs = 1;
    uint64_t start = NowMs();
    uint64_t deadline = start + static_cast<uint64_t>(timeoutMs);

    const auto* providedId = request.find("id");
    Json generatedId;
    std::string line;
    if (providedId) {
        line = request.dump();
    } else {
        Json req = request;
        generatedId = RandomHex(8);
        req["id"] = generatedId;
        line = req.dump();
    }
    const Json& id = providedId ? *providedId : generatedId;
    if (line.size() > kMaxLine)
        return ClientFail("request is too large", "bad_request", Json{{"started", false}});
    line.push_back('\n');

    std::string error, errorCode;
    // Connection time counts against the timeout, but never eats the whole budget
    // needed to actually exchange the request.
    uint64_t connectDeadline = start + static_cast<uint64_t>(timeoutMs);
    HANDLE pipe = ConnectPipe(pipeName, connectDeadline, error, errorCode);
    if (pipe == INVALID_HANDLE_VALUE) {
        Json extra = Json::object();
        extra["elapsedMs"] = static_cast<int64_t>(NowMs() - start);
        return ClientFail(error, errorCode, std::move(extra));
    }
    ClientHandle guard{pipe};
    if (expected.pid || expected.sessionId || actual) {
        PipePeer peer;
        if (!GetNamedPipeServerProcessId(pipe, &peer.pid) || !peer.pid ||
            !ProcessIdToSessionId(peer.pid, &peer.sessionId) ||
            (expected.pid && expected.pid != peer.pid) ||
            (expected.sessionId && expected.sessionId != peer.sessionId)) {
            return MakeError("Unexpected named pipe server", "wrong_peer");
        }
        if (actual) *actual = peer;
    }
    OverlappedIo io;
    if (!io.event)
        return ClientFail("could not create the pipe event", "io_error", Json{{"started", false}});
    bool started = false;
    {
        bool timedOut = false;
        size_t sent = 0;
        while (sent < line.size()) {
            int64_t left = static_cast<int64_t>(deadline) - static_cast<int64_t>(NowMs());
            if (left <= 0) {
                timedOut = true;
                break;
            }
            DWORD n = io.Run(pipe, true, line.data() + sent, static_cast<DWORD>(line.size() - sent),
                             static_cast<int>(left), &timedOut);
            if (n == 0) break;
            sent += n;
        }
        if (sent == line.size()) started = true;
        if (!started) {
            Json extra = Json::object();
            extra["started"] = false;
            extra["elapsedMs"] = static_cast<int64_t>(NowMs() - start);
            return ClientFail(timedOut ? std::format("timed out after {} ms while sending the request", timeoutMs)
                                       : "the pipe closed while sending the request",
                              timedOut ? "timed_out" : "pipe_closed", std::move(extra));
        }
    }

    // Read directly into the parse buffer. Common replies fit on the stack.
    // For a large pending write use the available byte count only as a bounded
    // sizing hint. Fragmented messages must work even when the hint is zero.
    char first[4096];
    std::unique_ptr<char[]> large;
    char* data = first;
    size_t capacity = sizeof(first), used = 0, scanned = 0;
    for (;;) {
        const size_t nl = std::string_view(data, used).find('\n', scanned);
        if (nl != std::string::npos && nl <= kMaxLine) {
            std::string_view text(data, nl);
            if (!text.empty() && text.back() == '\r') text.remove_suffix(1);
            std::string parseError;
            auto response = Json::parse(text, &parseError);
            if (!response) {
                return ClientFail("invalid response from AstraDesk: " + parseError, "bad_response",
                                  Json{{"started", true}});
            }
            if (!response->isObject()) {
                return ClientFail("invalid response from AstraDesk: not an object", "bad_response",
                                  Json{{"started", true}});
            }
            const Json* rid = response->find("id");
            if (!rid || *rid != id) {
                return ClientFail("response id does not match the request", "bad_response",
                                  Json{{"started", true}});
            }
            return std::move(*response);
        }
        scanned = used;
        if (used > kMaxLine) {
            return ClientFail("response is too large", "bad_response", Json{{"started", true}});
        }
        if (used == capacity) {
            DWORD available = 0;
            if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr)) available = 0;
            capacity = std::min(kMaxLine + 1, std::max(capacity * 2, used + available));
            auto next = std::make_unique_for_overwrite<char[]>(capacity);
            memcpy(next.get(), data, used);
            large = std::move(next);
            data = large.get();
        }
        int64_t left = static_cast<int64_t>(deadline) - static_cast<int64_t>(NowMs());
        if (left <= 0) {
            Json extra = Json::object();
            extra["started"] = true;
            extra["elapsedMs"] = static_cast<int64_t>(NowMs() - start);
            return ClientFail(std::format("timed out after {} ms waiting for AstraDesk", timeoutMs), "timed_out",
                              std::move(extra));
        }
        bool timedOut = false;
        DWORD got = io.Run(pipe, false, data + used, static_cast<DWORD>(capacity - used), static_cast<int>(left),
                           &timedOut);
        if (got == 0) {
            if (timedOut) {
                Json extra = Json::object();
                extra["started"] = true;
                extra["elapsedMs"] = static_cast<int64_t>(NowMs() - start);
                return ClientFail(std::format("timed out after {} ms waiting for AstraDesk", timeoutMs), "timed_out",
                                  std::move(extra));
            }
            return ClientFail("AstraDesk closed the connection without answering", "pipe_closed",
                              Json{{"started", true}});
        }
        used += got;
    }
}

Json PipeClient::ProbeControl(const std::string& channel, PipePeer& peer, UniqueHandle& lifetime, int timeoutMs) {
    peer = {};
    lifetime.Reset();
    const PipePeer parent{0, wts::CurrentSessionId()};
    PipePeer actual{};
    auto response = Call(Paths::ControlPipe(channel), Json{{"op", "status"}}, timeoutMs, parent, &actual);
    if (!IsOk(response)) return response;
    const Json* status = response.find("result");
    UniqueHandle process(OpenProcess(SYNCHRONIZE, FALSE, actual.pid));
    if (!status || !process || WaitForSingleObject(process.get(), 0) != WAIT_TIMEOUT ||
        actual.sessionId != parent.sessionId || !actual.SameExecutable() ||
        status->intVal("daemonPid") != actual.pid || status->str("channel") != channel ||
        CompareStringOrdinal(Utf8ToWide(status->str("stateDir")).c_str(), -1,
                             Paths::StateDir().c_str(), -1, TRUE) != CSTR_EQUAL)
        return MakeError("This channel belongs to another installation or state directory", "wrong_peer");
    peer = actual;
    lifetime = std::move(process);
    return response;
}

Json PipeClient::CallControl(const std::string& channel, const Json& request, int timeoutMs) {
    PipePeer peer;
    UniqueHandle lifetime;
    auto status = ProbeControl(channel, peer, lifetime, std::min(timeoutMs, 2500));
    if (!IsOk(status) || (request.str("op") == "status" && !request.boolVal("probeCapture"))) return status;
    return Call(Paths::ControlPipe(channel), request, timeoutMs, peer);
}

Json PipeClient::CallOp(const std::wstring& pipeName, const std::string& op, Json args, int timeoutMs) {
    Json req = args.isObject() ? std::move(args) : Json::object();
    req["op"] = op;
    return Call(pipeName, req, timeoutMs);
}

std::optional<Json> PipeClient::TryCall(const std::wstring& pipeName, const Json& request, int timeoutMs) {
    Json r = Call(pipeName, request, timeoutMs);
    if (!IsOk(r)) return std::nullopt;
    return r;
}

bool PipeClient::IsAlive(const std::wstring& pipeName, int timeoutMs) {
    Json r = CallOp(pipeName, "ping", Json::object(), timeoutMs);
    return IsOk(r);
}

bool PipeClient::WaitForPipe(const std::wstring& pipeName, int timeoutMs) {
    uint64_t deadline = NowMs() + static_cast<uint64_t>(std::max(timeoutMs, 0));
    for (;;) {
        HANDLE h = CreateFileW(pipeName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                               FILE_FLAG_OVERLAPPED, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            CloseHandle(h);
            return true;
        }
        if (NowMs() >= deadline) return false;
        Sleep(50);
    }
}

}  // namespace astra

#include "daemon/daemon.h"

#include "core/background.h"
#include "core/i18n.h"
#include "core/log.h"
#include "core/preconditions.h"
#include "core/process.h"
#include "core/setup.h"
#include "core/wts.h"
#include "daemon/shell_icons.h"
#include "daemon/ui.h"
#include "mcp/clients.h"
#include "rdp/pointer_guard.h"
#include "seat/display.h"
#include "seat/input.h"
#include "seat/launcher.h"

#include <future>
#include <shellapi.h>
#include <type_traits>

namespace astra::daemon {

namespace {

Json SpecJson(const DisplaySpec& s) {
    Json j = Json::object();
    j["width"] = s.width;
    j["height"] = s.height;
    j["scale"] = s.scale;
    return j;
}

bool ParseDisplay(const Json& req, DisplaySpec& spec) {
    auto take = [&](const char* key, int& dest, int min, int max) {
        auto value = req.find(key);
        if (!value) return true;
        const int64_t n = req.intVal(key);
        if (!value->isInt() || n < min || n > max) return false;
        dest = static_cast<int>(n);
        return true;
    };
    return take("width", spec.width, 640, 8192) && take("height", spec.height, 480, 8192) &&
           take("scale", spec.scale, 100, 500);
}

Json BadDisplay(const Json& req, const DisplaySpec& spec) {
    return MakeError(i18n::Fmt("err.badDisplay", req.intVal("width", spec.width),
                               req.intVal("height", spec.height), req.intVal("scale", spec.scale)), "bad_display");
}

std::string StateLabel(const std::string& state) {
    const std::string key = "state." + state;
    return i18n::Tr(key.c_str());
}

bool ViewerVisibleInState(const std::string& s) {
    return s == "connecting" || s == "signing-in" || s == "starting-host" || s == "ready";
}

Json OpJson(const char* op) {
    Json j = Json::object();
    j["op"] = op;
    return j;
}

// A junction, short name or trailing slash can point to the same settings.
// Use the target directory's identity, without putting its path in a kernel name.
std::wstring ProfileSignalName() {
    std::filesystem::path path(Paths::StateDir());
    if (path.has_relative_path() && !path.has_filename()) path = path.parent_path();
    UniqueHandle dir(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!dir) return {};
    FILE_ID_INFO id{};
    if (!GetFileInformationByHandleEx(dir.get(), FileIdInfo, &id, sizeof(id))) return {};
    uint64_t halves[2]{};
    static_assert(sizeof(halves) == sizeof(id.FileId.Identifier));
    std::memcpy(halves, id.FileId.Identifier, sizeof(halves));
    return std::format(L"Local\\AstraDesk.Profile.{:016x}.{:016x}{:016x}",
                       id.VolumeSerialNumber, halves[0], halves[1]);
}

// Dispatches queued messages briefly; used only while the viewer finishes an
// intentional Disconnect() so the control can process its own state change.
void PumpBriefly(int ms) {
    const uint64_t end = NowMs() + static_cast<uint64_t>(std::max(0, ms));
    for (;;) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                PostQuitMessage(static_cast<int>(msg.wParam));
                return;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (NowMs() >= end) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

bool IsMutatingSeatOp(const std::string& op) {
    if (op == "screenshot" || op == "pixels" || op == "seat.status" || op == "seat.identity" || op == "apps.status") return false;
    if (op == "desktop.windows" || op == "desktop.observe" || op == "desktop.elements" ||
        op == "desktop.inspect" || op == "desktop.wait" || op == "desktop.wait_element") return false;
    if (op == "ps.list" || op == "exec.list" || op == "rendering.status") return false;
    if (op == "seat.recheck" || op == "doctor.refresh" || op == "lease") return false;
    if (op == "display.get" || op == "seat.display") return false;
    return true;
}

}  // namespace

// ====================================================================== lifecycle

Daemon::Daemon(DaemonOptions options) : options_(std::move(options)) {
    settings_ = Settings::Load();
    const std::string ch = !options_.channel.empty() ? options_.channel : settings_.channel;
    channel_ = Paths::SanitizeChannel(ch.empty() ? "main" : ch);
    if (options_.width) settings_.width = *options_.width;
    if (options_.height) settings_.height = *options_.height;
    if (options_.scale) settings_.scale = *options_.scale;
    if (options_.signIn) settings_.signIn = *options_.signIn;
    if (options_.windowsKeys) settings_.viewer.windowsKeys = *options_.windowsKeys;
    if (options_.clipboard) settings_.viewer.clipboard = *options_.clipboard;
    if (options_.audio) settings_.viewer.audio = *options_.audio;
    if (options_.language) {
        if (auto l = i18n::Parse(*options_.language)) i18n::Set(*l);
        else i18n::Set(i18n::System());
    } else {
        settings_.ApplyLanguage();
    }
    startupDisplay_.width = std::clamp(settings_.width, 640, 8192);
    startupDisplay_.height = std::clamp(settings_.height, 480, 8192);
    startupDisplay_.scale = display::NearestScale(std::clamp(settings_.scale, 100, 500));
    logPath_ = log::Path();
    // Status polling and UI ticks share the daemon's identity and paths.
    userName_ = WideToUtf8(proc::CurrentUserName());
    logPathUtf8_ = WideToUtf8(logPath_);
    stateDirUtf8_ = WideToUtf8(Paths::StateDir());
}

Daemon::~Daemon() {
    shuttingDown_ = true;
    stopRequested_ = true;
    stateCv_.notify_all();
    leases_.Stop();
    controlServer_.Stop();
    if (startThread_.joinable()) startThread_.join();
    if (hostThread_.joinable()) hostThread_.join();
    {
        std::unique_lock lock(tasksMu_);
        tasksCv_.wait(lock, [this] { return activeTasks_ == 0; });
    }
    viewer_.Destroy();
    viewerCreated_ = false;
    if (ui_) {
        ui_->Destroy();
        ui_.reset();
    }
}

int Daemon::Run(HINSTANCE instance) {
    instance_ = instance;
    uiThreadId_ = std::this_thread::get_id();
    elevated_ = proc::IsElevated();

    // All ordinary launches share one window, even from another install path
    // or with an overridden channel. A separate profile requires BOTH an
    // independent state directory and a non-default channel.
    const bool isolated = Lower(channel_) != "main" &&
        _wcsicmp(Paths::StateDir().c_str(), Paths::DefaultStateDir().c_str()) != 0;
    const auto name = Paths::DaemonMutex(isolated ? channel_ : "main");
    const auto activation = name + L".Activate";
    UniqueHandle mutex(CreateMutexW(nullptr, TRUE, name.c_str()));
    const DWORD mutexErr = GetLastError();
    if (!mutex && mutexErr != ERROR_ACCESS_DENIED) {
        log::Error("daemon: could not create the single-instance mutex: {}", WinErrorUtf8(mutexErr));
        return 1;
    }
    if (!mutex || mutexErr == ERROR_ALREADY_EXISTS) {
        if (options_.hidden || options_.minimized) return 0;
        // A signal can only reveal the existing UI. It carries no commands or
        // arguments, and survives startup before the pipe or window is ready.
        // Never weaken peer checks for RPCs from a different installation.
        for (int attempt = 0; attempt < 20; ++attempt) {
            UniqueHandle event(OpenEventW(EVENT_MODIFY_STATE, FALSE, activation.c_str()));
            if (event) {
                PipePeer peer;
                UniqueHandle lifetime;
                if (IsOk(PipeClient::ProbeControl(channel_, peer, lifetime, 100)))
                    AllowSetForegroundWindow(peer.pid);
                if (SetEvent(event.get())) return 0;
                break;
            }
            if (GetLastError() != ERROR_FILE_NOT_FOUND) break;
            Sleep(10);
        }
        // Older builds have no activation event.
        Json r = PipeClient::CallControl(channel_, Json{{"op", "seat.show"}}, 2000);
        if (IsOk(r) && r.find("result") && r.find("result")->boolVal("shown")) {
            log::Info("daemon: already running on channel {}; asked it to show the window", channel_);
            return 0;
        }
        log::Warn("daemon: channel {} is held by another AstraDesk process (pipe unreachable)", channel_);
        return 2;
    }
    ScopeExit releaseMutex([&] {
        activateProfile_.Reset();
        activateWindow_.Reset();
        ReleaseMutex(mutex.get());
    });
    // The channel protects the pipe. The named auto-reset event also claims
    // the directory, so two distinct channels cannot write the same profile.
    const auto profileName = ProfileSignalName();
    if (!profileName.empty()) {
        UniqueHandle profile(CreateEventExW(nullptr, profileName.c_str(), 0, EVENT_MODIFY_STATE | SYNCHRONIZE));
        const auto error = GetLastError();
        if (!profile) {
            log::Error("daemon: cannot claim the settings directory: {}", WinErrorUtf8(error));
            return 1;
        }
        if (error == ERROR_ALREADY_EXISTS) {
            if (options_.hidden || options_.minimized) return 0;
            return SetEvent(profile.get()) ? 0 : 2;
        }
        activateProfile_ = std::move(profile);
    } else if (isolated) {
        log::Error("daemon: cannot verify an independent settings directory");
        return 1;
    }
    activateWindow_.Reset(CreateEventW(nullptr, FALSE, FALSE, activation.c_str()));
    if (!activateWindow_) log::Warn("daemon: window activation event unavailable, using control pipe");

    const HRESULT hrCom = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    ui_ = std::make_unique<Ui>();
    UiCallbacks cb;
    cb.onStart = [this] { RequestStart(); };
    cb.onStop = [this] { RequestStop(false); };
    cb.onToggleControl = [this] { RequestToggleControl(); };
    cb.onReconnect = [this] { RequestReconnect(); };
    cb.onSignIn = [this] { RequestSignIn(); };
    cb.onSetup = [this] { RequestSetup(); };
    cb.onRecheck = [this] { RequestRecheck(); };
    cb.onDisplay = [this](Json request) {
        request["op"] = "display.set";
        RunBackground([this, request = std::move(request)] {
            const Json reply = HandleRequest(request, {});
            const std::string message = IsOk(reply) ? reply.find("result")->str("summary")
                                                    : i18n::Fmt("toast.failed", ErrorOf(reply));
            PostToUi([this, message] {
                if (ui_) ui_->Toast(message);
            });
        });
    };
    cb.onCopyLog = [this] { RequestCopyLog(); };
    cb.onCopyConfig = [this](const std::string& target, bool readOnly) {
        if (const auto config = mcp::ClientConfig(target, channel_, {}, false, readOnly,
                                                  readOnly ? "" : mcp::kDesktopTools))
            CopyTextOnUi(Utf8ToWide(*config), "toast.configCopied");
        else
            ui_->Toast(i18n::Tr("toast.configInvalid"));
    };
    cb.onOpenLog = [this] { RequestOpenLog(); };
    cb.onLanguage = [this](bool zh) { RequestSetLanguage(zh); };
    cb.onShellTheme = [this] {
        if (installed_) RunBackground(icons::SyncShortcuts);
    };
    cb.onTheme = [this](const std::string& theme) {
        settings_.theme = theme;
        std::string err;
        if (!settings_.Save(&err)) log::Warn("daemon: could not save theme: {}", err);
        UpdateUi();
    };
    cb.onPreferences = [this](const ViewerPreferences& prefs) {
        if (hostLocked_ || shuttingDown_) return false;
        auto next = settings_;
        next.viewer = prefs;
        std::string err;
        if (!next.Save(&err)) {
            log::Warn("daemon: could not save preferences: {}", err);
            return false;
        }
        // Leave the running ActiveX control alone. Its redirection settings are
        // negotiated when creating the next connection.
        if (prefs.autoUpdate != settings_.viewer.autoUpdate) {
            nextCheck_ = NowMs() + 1500;
            restartRequested_ = false;
        }
        if (prefs.graphicsCompatibility != settings_.viewer.graphicsCompatibility)
            graphicsFallback_ = GraphicsFallback::Off;
        settings_.viewer = prefs;
        UpdateUi();
        return true;
    };
    cb.onCheckUpdate = [this] {
        if (update_.state == update::State::Ready) {
            if (StateSnapshot() == "stopped") {
                restartRequested_ = true;
                applyAt_ = NowMs();
            } else {
                ui_->Toast(i18n::Tr("update.notice"));
            }
        } else CheckUpdates(true);
    };
    cb.onQuit = [this] { RequestQuit(); };
    cb.onLayout = [this] { OnLayout(); };
    cb.onTick = [this] { OnTick(); };
    cb.onLock = [this](bool locked) { OnHostLock(locked); };
    cb.onResume = [this] { OnResume(); };
    cb.onTask = [this] { DrainUiTask(); };

    const int initialShow = options_.hidden ? SW_HIDE : options_.minimized ? SW_SHOWMINNOACTIVE :
                            settings_.viewer.showWindow ? SW_SHOWNORMAL : SW_HIDE;
    std::string err;
    // An explicitly isolated, hidden test daemon should not claim the user's
    // shortcuts or display a second tray icon. Attach them on first reveal.
    if (!ui_->Create(instance, std::move(cb), initialShow, &err, !(isolated && options_.hidden))) {
        log::Error("daemon: could not create the main window: {}", err);
        ui_->Destroy();
        ui_.reset();
        if (SUCCEEDED(hrCom)) CoUninitialize();
        return 1;
    }
    hwnd_ = ui_->Hwnd();
    windowVisible_ = ui_->IsVisible();

    if (auto locked = wts::SessionLocked(wts::CurrentSessionId())) OnHostLock(*locked);

    // A daemon restart must not discard a running host or its pending jobs.
    const auto existing = precond::ExistingChildSession(channel_);
    if (existing.ours) {
        sessionId_ = existing.sessionId;
        hostPid_ = existing.hostPid;
        SetState("detached", i18n::Tr("home.detached"));
    }

    viewer_.SetCallbacks(MakeViewerCallbacks());

    if (!controlServer_.Start(Paths::ControlPipe(channel_), [this](const Json& req, PipePeer peer) {
            return HandleRequest(req, peer);
        }, &err)) {
        log::Error("daemon: could not start the control pipe: {}", err);
        ui_->Destroy();
        ui_.reset();
        if (SUCCEEDED(hrCom)) CoUninitialize();
        return 1;
    }
    leases_.Start([this](const lease::LeaseInfo& info, const std::string& reason) { OnLeaseReleased(info, reason); });

    log::Info("daemon: AstraDesk {} on channel {} (pid {}, elevated={}, stateDir={})", kVersionA, channel_,
              GetCurrentProcessId(), elevated_, WideToUtf8(Paths::StateDir()));
    UpdateUi();
    BroadcastState();
    RefreshDoctorAsync();

    installed_ = channel_ == "main" && _wcsicmp(Paths::StateDir().c_str(), Paths::DefaultStateDir().c_str()) == 0 &&
                 update::IsInstalled();
    if (installed_) RunBackground(icons::SyncShortcuts);
    nextCheck_ = NowMs() + 10000;
    ui_->RunMessageLoop();

    // The message loop ended: tear everything down in order.
    shuttingDown_ = true;
    stopRequested_ = true;
    stateCv_.notify_all();
    if (sleepInhibited_.exchange(false)) SetThreadExecutionState(ES_CONTINUOUS);
    {
        std::lock_guard lock(queueMu_);
        uiTasks_.clear();
    }
    leases_.Stop();
    controlServer_.Stop();
    if (startThread_.joinable()) startThread_.join();
    if (hostThread_.joinable()) hostThread_.join();
    {
        std::unique_lock lock(tasksMu_);
        tasksCv_.wait(lock, [this] { return activeTasks_ == 0; });
    }
    DisconnectViewerOnUi();
    viewer_.Destroy();
    viewerCreated_ = false;
    if (ui_) {
        ui_->Destroy();
        ui_.reset();
    }
    if (SUCCEEDED(hrCom)) CoUninitialize();
    log::Info("daemon: exit");
    return 0;
}

rdp::ViewerCallbacks Daemon::MakeViewerCallbacks() {
    rdp::ViewerCallbacks c;
    auto bounce = [this](std::function<void()> fn) {
        if (IsUiThread()) fn();
        else PostToUi(std::move(fn));
    };
    c.onConnecting = [this, bounce] { bounce([this] { OnViewerConnecting(); }); };
    c.onConnected = [this, bounce] { bounce([this] { OnViewerConnected(); }); };
    c.onLoginComplete = [this, bounce] { bounce([this] { OnViewerLoginComplete(); }); };
    c.onDisconnected = [this, bounce](int reason) { bounce([this, reason] { OnViewerDisconnected(reason); }); };
    c.onLogonError = [this, bounce](int code) { bounce([this, code] { OnViewerLogonError(code); }); };
    c.onFatalError = [this, bounce](int code) { bounce([this, code] { OnViewerFatalError(code); }); };
    c.onRemoteSizeChanged = [this, bounce](int w, int h) { bounce([this, w, h] { OnViewerRemoteSizeChanged(w, h); }); };
    c.onAuthPrompt = [this, bounce] { bounce([this] { OnViewerAuthPrompt(); }); };
    c.onAutoReconnecting = [this, bounce] { bounce([this] { OnViewerAutoReconnecting(); }); };
    c.onAutoReconnected = [this, bounce] { bounce([this] { OnViewerAutoReconnected(); }); };
    return c;
}

// ====================================================================== threading helpers

bool Daemon::IsUiThread() const { return std::this_thread::get_id() == uiThreadId_; }

bool Daemon::PostToUi(std::function<void()> fn) const {
    std::lock_guard lock(queueMu_);
    HWND hwnd = hwnd_.load();
    if (shuttingDown_.load() || !hwnd) return false;
    uiTasks_.push_back(std::move(fn));
    if (PostMessageW(hwnd, kMsgUiTask, 0, 0)) return true;
    uiTasks_.pop_back();
    return false;
}

void Daemon::DrainUiTask() {
    std::function<void()> fn;
    {
        std::lock_guard lock(queueMu_);
        if (uiTasks_.empty()) return;
        fn = std::move(uiTasks_.front());
        uiTasks_.pop_front();
    }
    if (!shuttingDown_.load()) fn();
}

void Daemon::RunOnUiSync(std::function<void()> fn, int timeoutMs) const {
    OnUi(std::move(fn), timeoutMs);
}

template <class F>
auto Daemon::OnUi(F&& fn, int timeoutMs) const -> std::invoke_result_t<F> {
    using R = std::invoke_result_t<F>;
    if (shuttingDown_.load()) return R();
    if (IsUiThread()) return fn();

    // A timeout cancels work still in the queue. A running COM call owns its
    // captures until completion, and publishes its result via the future.
    auto task = std::make_shared<std::packaged_task<R()>>(std::forward<F>(fn));
    auto result = task->get_future();
    auto cancelled = std::make_shared<std::atomic<bool>>(false);
    if (!PostToUi([task, cancelled] {
            if (!cancelled->exchange(true)) (*task)();
        })) return R();
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (!shuttingDown_.load()) {
        if (result.wait_for(std::chrono::milliseconds(20)) == std::future_status::ready) return result.get();
        if (std::chrono::steady_clock::now() >= end) break;
    }
    cancelled->store(true);
    return R();
}

bool Daemon::RunBackground(std::function<void()> fn) {
    {
        std::lock_guard lock(tasksMu_);
        ++activeTasks_;
    }
    try {
        std::thread([this, fn = std::move(fn)]() mutable {
            struct Done {
                Daemon* d;
                ~Done() {
                    std::lock_guard lock(d->tasksMu_);
                    --d->activeTasks_;
                    d->tasksCv_.notify_all();
                }
            } done{this};
            const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            ScopeExit uninit([hr] { if (SUCCEEDED(hr)) CoUninitialize(); });
            try {
                fn();
            } catch (const std::exception& e) {
                log::Error("background task threw: {}", e.what());
            } catch (...) {
            }
        }).detach();
    } catch (const std::exception& e) {
        log::Error("could not start a background task: {}", e.what());
        {
            std::lock_guard lock(tasksMu_);
            --activeTasks_;
        }
        tasksCv_.notify_all();
        return false;
    }
    return true;
}

void Daemon::SleepInterruptible(int ms) const {
    const uint64_t end = NowMs() + static_cast<uint64_t>(std::max(0, ms));
    while (NowMs() < end) {
        if (stopRequested_.load() || shuttingDown_.load() || quit_.load()) break;
        const auto now = NowMs();
        if (now >= end) break;
        const uint64_t left = end - now;
        std::this_thread::sleep_for(std::chrono::milliseconds(std::min<uint64_t>(left, 50)));
    }
}

bool Daemon::WaitForState(const std::function<bool()>& pred, int timeoutMs) const {
    // Both predicates read atomic worker flags. The UI can no longer consume
    // completions after its message loop exits, and teardown joins RPC workers.
    const uint64_t end = NowMs() + static_cast<uint64_t>(std::max(0, timeoutMs));
    std::unique_lock lock(mu_);
    while (!shuttingDown_) {
        if (pred()) return true;
        const auto now = NowMs();
        if (now >= end) break;
        stateCv_.wait_for(lock, std::chrono::milliseconds(std::min<uint64_t>(100, end - now)),
                          [&] { return shuttingDown_ || pred(); });
    }
    return false;
}

void Daemon::NotifyStateChange() { stateCv_.notify_all(); }

// ====================================================================== state helpers

std::string Daemon::StateSnapshot(std::string* message) const {
    std::lock_guard lock(mu_);
    if (message) *message = message_;
    return state_;
}

bool Daemon::IsStartingState() const {
    const std::string s = StateSnapshot();
    return s == "starting" || s == "connecting" || s == "signing-in" || s == "starting-host";
}

DisplaySpec Daemon::StartupSpecLocked() const {
    // Caller holds mu_.
    return startupDisplay_;
}

DisplaySpec Daemon::CurrentSpec() const {
    std::lock_guard lock(mu_);
    return liveDisplayValid_ ? liveDisplay_ : startupDisplay_;
}

void Daemon::SetViewerState(int state) { viewerState_.store(state); }

void Daemon::SetState(const std::string& state, const std::string& message) {
    {
        std::lock_guard lock(mu_);
        if (state_ == state && message_ == message) return;
        if ((state_ == "ready" || state_ == "detached") != (state == "ready" || state == "detached")) {
            apps_ = Json::object();
            lastAppProbeMs_ = 0;
        }
        if (state_ == "detached" && state == "ready" && detachedSinceMs_)
            lastRecoveryMs_ = NowMs() - detachedSinceMs_.load();
        if (state != "detached") detachedSinceMs_ = 0;
        else if (!detachedSinceMs_) detachedSinceMs_ = NowMs();
        state_ = state;
        message_ = message;
        if (state != "ready") seatAccess_ = {};
    }
    log::Info("state: {} {}", state, message);
    stateCv_.notify_all();
    auto refresh = [this] {
        if (StateSnapshot() == "ready") {
            retry_.Reset();
            lastHostCheckMs_ = 0;
            missingSinceMs_ = 0;
        } else if (!SeatReadyNow()) {
            retry_.Reset();
            lastHeartbeatMs_ = 0;
            missingSinceMs_ = 0;
        }
        UpdateSleepRequest();
        UpdateUi();
        BroadcastState();
        UpdateTrayAndTitle();
    };
    if (IsUiThread()) refresh();
    else PostToUi(refresh);
}

bool Daemon::SeatReadyNow() const {
    const std::string s = StateSnapshot();
    return s == "ready" || s == "detached";
}

// ==== PART2 ====

// ====================================================================== UI-thread helpers

void Daemon::UpdateUi() {
    if (!ui_ || shuttingDown_.load()) return;
    UiModel m;
    DisplaySpec cur;
    {
        std::lock_guard lock(mu_);
        m.state = state_;
        m.seatDesktop = seatAccess_.State(state_ == "ready" || state_ == "detached", NowMs());
        m.message = message_;
        m.sessionId = sessionId_;
        m.hostPid = hostPid_;
        m.control = control_;
        cur = liveDisplayValid_ ? liveDisplay_ : startupDisplay_;
    }
    DisplaySpec st;
    {
        std::lock_guard lock(mu_);
        st = startupDisplay_;
    }
    m.theme = settings_.theme;
    m.preferences = settings_.viewer;
    if (m.state == "stopping") {
        m.stopSeconds = (NowMs() - stopStartedMs_) / 1000;
        m.logoffAccepted = logoffAccepted_;
    }
    m.disconnects = disconnectCount_;
    m.stateLabel = StateLabel(m.state);
    m.hostStatus = i18n::Tr(!lockKnown_ ? "v.lockUnknown" : hostLocked_ ? "v.locked" : "v.unlocked");
    if (sleepInhibited_) m.hostStatus += std::string(" · ") + i18n::Tr("v.keepAwake");
    m.connected = viewerState_.load() == 1;
    m.viewerUnknown = viewerState_.load() < 0;
    m.elevated = elevated_;
    m.english = i18n::Current() == i18n::Lang::En;
    m.width = cur.width;
    m.height = cur.height;
    m.scale = cur.scale;
    m.locked = hostLocked_;
    m.displayText = i18n::Fmt("display.summary", cur.width, cur.height, cur.scale);
    m.startupText = i18n::Fmt("display.summary", st.width, st.height, st.scale);

    {
        Json ls = leases_.Status();
        if (ls.boolVal("held")) {
            m.leaseText = i18n::Fmt("v.leaseHeld", ls.str("agent"), static_cast<int64_t>(ls.intVal("remainingSeconds", 0)));
        } else {
            m.leaseText = i18n::Tr("v.leaseFree");
        }
    }
    {
        Json gs = guard::Status();
        const bool installed = gs.boolVal("installed");
        guardInstalled_ = installed ? "1" : "";
        m.guardInstalled = installed;
        if (installed) {
            m.guardText = i18n::Fmt("v.guard", static_cast<int64_t>(gs.intVal("patchedImports", 0)),
                                    static_cast<int64_t>(gs.intVal("suppressed", 0)),
                                    static_cast<int64_t>(gs.intVal("forwarded", 0)));
        } else {
            m.guardText = i18n::Tr("v.guardOff");
        }
    }
    {
        std::lock_guard lock(doctorMu_);
        m.doctorReady = doctorReady_;
        m.slot = doctorJson_.str("childSessionState", "unknown");
        m.childId = static_cast<DWORD>(doctorJson_.intVal("childSessionId"));
        m.doctorOk = doctorJson_.boolVal("ok", true);
        m.doctorFailures = static_cast<int>(doctorJson_.intVal("failures", 0));
        m.doctorWarnings = static_cast<int>(doctorJson_.intVal("warnings", 0));
        if (const Json* checks = doctorJson_.arrayAt("checks")) {
            for (const Json& c : checks->asArray()) {
                UiCheck u;
                u.level = c.str("state", "pass");
                u.name = c.str("name");
                u.detail = c.str("detail");
                u.fix = c.str("fix");
                m.doctorChecks.push_back(std::move(u));
            }
        }
    }
    m.channel = channel_;
    m.user = userName_;
    m.logPath = logPathUtf8_;
    m.stateDir = stateDirUtf8_;
    m.daemonPid = GetCurrentProcessId();
    m.version = kVersionA;
    m.updateState = update_.state;
    m.updateVersion = update_.release.version;
    ui_->SetModel(m);
}

void Daemon::RefreshDoctorAsync() {
    doctorPending_ = true;
    lastDoctorCheckMs_ = NowMs();
    const uint64_t gen = ++doctorGen_;
    RunBackground([this, gen] {
        DoctorReport report = precond::Run(channel_);
        Json j = report.ToJson();
        PostToUi([this, j = std::move(j), gen] { OnDoctorDone(j, gen); });
    });
}

void Daemon::OnDoctorDone(const Json& report, uint64_t generation) {
    if (generation != doctorGen_.load()) return;
    doctorPending_ = false;
    const auto slot = report.str("childSessionState");
    lastSlotId_ = static_cast<DWORD>(report.intVal("childSessionId"));
    lastSlotUnknown_ = slot == "unknown";
    {
        std::lock_guard lock(doctorMu_);
        doctorJson_ = report;
        doctorReady_ = true;
    }
    if (!lastSlotUnknown_ && slot != "other" && slotBlockedStart_ && StateSnapshot() == "error") SetState("stopped", "");
    UpdateUi();
}

void Daemon::EnsureViewerOnUi() {
    if (viewerCreated_ && viewer_.Valid()) return;
    HWND hwnd = hwnd_.load();
    if (!hwnd || !ui_) return;
    RECT r = ui_->ViewerRectPx();
    const int w = std::max<int>(1, r.right - r.left);
    const int h = std::max<int>(1, r.bottom - r.top);
    std::string err;
    if (!viewer_.Create(hwnd, r.left, r.top, w, h, &err)) {
        viewerError_ = err;
        viewerCreated_ = false;
        log::Error("viewer: could not create the Remote Desktop control: {}", err);
        return;
    }
    viewerCreated_ = true;
    viewerVisible_ = false;
    viewer_.Show(false);
    viewer_.SetCallbacks(MakeViewerCallbacks());
    Json gs = guard::Status();
    guardInstalled_ = gs.boolVal("installed") ? "1" : "";
    log::Info("viewer: control created (guard installed={}, patched={})", gs.boolVal("installed"),
              static_cast<int64_t>(gs.intVal("patchedImports", 0)));
}

bool Daemon::ConnectViewerOnUi(const DisplaySpec& spec, bool prompt, bool reconnect) {
    if (prompt && hostLocked_) {
        viewerError_ = i18n::Tr("err.hostLocked");
        return false;
    }
    EnsureViewerOnUi();
    if (!viewerCreated_ || !viewer_.Valid()) {
        if (viewerError_.empty()) viewerError_ = i18n::Tr("rdp.err.create");
        UpdateUi();
        return false;
    }
    ApplyViewerBoundsOnUi();
    UpdateViewerVisibilityOnUi();

    // A second Connect before the previous one reached ready means the
    // optional fallback failed. Do not get stuck retrying that graphics path.
    if (graphicsFallback_ == GraphicsFallback::Trying) {
        graphicsFallback_ = GraphicsFallback::Off;
        log::Warn("viewer: compatible retry did not restore the desktop, retrying default graphics");
    } else if (graphicsFallback_ == GraphicsFallback::Requested) {
        graphicsFallback_ = GraphicsFallback::Trying;
    }
    rdp::ViewerOptions opt;
    opt.width = std::clamp(spec.width, 640, 8192);
    opt.height = std::clamp(spec.height, 480, 8192);
    opt.smartSizing = true;
    opt.audio = settings_.viewer.audio;
    opt.shareClipboard = settings_.viewer.clipboard;
    opt.captureWindowsKeys = settings_.viewer.windowsKeys;
    opt.graphicsCompatibility = PreferCompatibleGraphics();
    opt.scaleFactor = spec.scale;
    opt.promptForCredentials = prompt;

    viewerError_.clear();
    if (prompt) {
        promptUsed_ = true;
        promptNext_.store(false);
    }
    viewerState_.store(2);
    compatibleGraphicsRequested_ = opt.graphicsCompatibility;
    log::Info("viewer: {} {}x{} @ {}% (prompt={}, graphicsRequest={})", reconnect ? "reconnecting" : "connecting",
              spec.width, spec.height, spec.scale, prompt, opt.graphicsCompatibility ? "compatible" : "default");
    std::string err;
    if (!viewer_.Connect(opt, &err)) {
        viewerError_ = err;
        viewerState_.store(0);
        log::Error("viewer: connect failed: {}", err);
        UpdateUi();
        return false;
    }
    UpdateViewerVisibilityOnUi();
    UpdateUi();
    return true;
}

void Daemon::DisconnectViewerOnUi() {
    if (viewerCreated_ && viewer_.Valid()) {
        if (viewer_.ConnectionState() != 0 || viewer_.IsConnected()) {
            ignoreDisconnect_.store(true);
            viewer_.SetInputEnabled(false);
            viewer_.Disconnect();
            PumpBriefly(250);
            ignoreDisconnect_.store(false);
        }
        viewerVisible_ = false;
        viewer_.Show(false);
    }
    viewerState_.store(0);
    UpdateUi();
}

void Daemon::ApplyViewerBoundsOnUi() {
    if (!viewerCreated_ || !viewer_.Valid() || !ui_ || IsIconic(hwnd_)) return;
    RECT r = ui_->ViewerRectPx();
    viewer_.SetBounds(r.left, r.top, std::max<int>(1, r.right - r.left), std::max<int>(1, r.bottom - r.top));
}

void Daemon::UpdateViewerVisibilityOnUi() {
    if (!viewerCreated_ || !viewer_.Valid()) return;
    const auto state = StateSnapshot();
    // Hiding/minimizing the parent already hides its children. Keep the RDP
    // surface attached at its last size even when the user closes to tray.
    const bool want = ViewerVisibleInState(state);
    if (want != viewerVisible_) {
        viewerVisible_ = want;
        viewer_.Show(want);
    }
    bool ctl = false;
    {
        std::lock_guard lock(mu_);
        ctl = control_;
    }
    const bool visible = want && windowVisible_ && !IsIconic(hwnd_) && lockKnown_;
    const bool prompt = state == "signing-in" && promptUsed_ && !viewer_.LoginCompleted();
    const bool input = LocalInputAllowed(ctl || prompt, visible, hostLocked_, state == "ready" || prompt);
    if (viewer_.InputEnabled() != input) viewer_.SetInputEnabled(input);
}

// ====================================================================== control & viewer events

void Daemon::SetControlOnUi(bool enabled, bool toast) {
    if (enabled && (hostLocked_ || !lockKnown_ || !windowVisible_ || IsIconic(hwnd_) ||
                    StateSnapshot() != "ready")) return;
    {
        std::lock_guard lock(mu_);
        control_ = enabled;
    }
    UpdateViewerVisibilityOnUi();
    if (viewerCreated_ && viewer_.Valid() && viewerVisible_ && windowVisible_) {
        HWND host = viewer_.Hwnd();
        if (enabled) {
            if (host) SetFocus(host);
        } else {
            if (HWND h = hwnd_.load()) SetFocus(h);
        }
    }
    if (toast && ui_) ui_->Toast(i18n::Tr(enabled ? "toast.controlOn" : "toast.controlOff"));
    log::Info("control: local control {}", enabled ? "on" : "off");
    UpdateUi();
    BroadcastState();
}

void Daemon::ToggleControlOnUi() {
    bool cur = false;
    {
        std::lock_guard lock(mu_);
        cur = control_;
    }
    if (StateSnapshot() == "ready" || StateSnapshot() == "detached") {
        SetControlOnUi(!cur, true);
    } else if (ui_) {
        ui_->Toast(i18n::Tr("toast.seatStarting"));
    }
}

void Daemon::OnViewerConnecting() {
    viewerState_.store(2);
    if (stopRequested_.load()) return;
    const std::string s = StateSnapshot();
    if (s == "ready") OnViewerAutoReconnecting();
    if (s == "starting" || s == "connecting") SetState("connecting", i18n::Tr("home.connecting"));
    UpdateViewerVisibilityOnUi();
    UpdateUi();
}

void Daemon::OnViewerConnected() {
    viewerState_.store(1);
    log::Info("viewer: connected to the child session");
    if (stopRequested_.load()) return;
    const std::string s = StateSnapshot();
    if (IsStartingState() && s != "starting-host") SetState("signing-in", i18n::Tr("home.signingIn"));
    UpdateViewerVisibilityOnUi();
    UpdateUi();
}

void Daemon::OnViewerLoginComplete() {
    viewerState_.store(1);
    log::Info("viewer: login complete");
    if (stopRequested_.load()) return;
    const std::string s = StateSnapshot();
    if (s == "detached") {
        // A login event alone does not prove this is our original desktop.
        ++viewerGeneration_;
        lastHostCheckMs_ = 0;
        UpdateUi();
        return;
    }
    if (!IsStartingState() && s != "logon-error") {
        UpdateUi();
        return;
    }
    SetState("starting-host", i18n::Tr("home.startingHost"));
    UpdateViewerVisibilityOnUi();
    StartSeatOnUi();
}

void Daemon::OnViewerDisconnected(int reason) {
    viewerState_.store(0);
    const int extended = viewer_.ExtendedDisconnectReason();
    const std::string desc = viewer_.DescribeDisconnect(reason, extended);
    log::Warn("viewer: disconnected ({}): {}", reason, desc);
    if (ignoreDisconnect_.load()) {
        UpdateViewerVisibilityOnUi();
        return;
    }
    if (stopRequested_.load() || stopInProgress_.load()) return;
    lastExtendedDisconnectReason_ = extended;
    {
        std::lock_guard lock(mu_);
        control_ = false;
    }
    if (SeatReadyNow()) {
        // Do not reconnect from the COM callback. The normal retry path first
        // verifies that the session and host PID still belong to this daemon.
        if (extended == rdp::kDisplayDriverFailure && !PreferCompatibleGraphics()) {
            graphicsFallback_ = GraphicsFallback::Requested;
            log::Warn("viewer: display driver failed, requesting compatible graphics on next connection");
        }
        OnDetached(extended == rdp::kDisplayDriverFailure);
    } else if (IsStartingState() && StateSnapshot() != "starting-host") {
        viewerError_ = desc;
        SetState("error", i18n::Fmt("err.seatFailed", desc));
    }
    UpdateViewerVisibilityOnUi();
}

void Daemon::OnViewerLogonError(int code) {
    log::Warn("viewer: logon error {}", code);
    if (stopRequested_.load()) return;
    if (code == -2 || code == -4 || code == -5 || code == 3) return;  // progress notifications
    if (promptNext_.load() || promptUsed_) {
        if (code == 0 || code == 1 || code == 2 || code == static_cast<int>(0xC000006D) ||
            code == static_cast<int>(0xC0000224)) {
            log::Info("viewer: waiting for the user to finish signing in (code {})", code);
            return;
        }
    }
    if (IsStartingState()) {
        SetState("logon-error", std::format("{} (0x{:08X})", i18n::Tr("state.logon-error"),
                                            static_cast<uint32_t>(code)));
        UpdateViewerVisibilityOnUi();
    }
}

void Daemon::OnViewerFatalError(int code) {
    log::Error("viewer: fatal error {}", code);
    if (stopRequested_.load()) return;
    if (SeatReadyNow()) {
        OnDetached();
        return;
    }
    if (IsStartingState() && StateSnapshot() != "starting-host") {
        viewerError_ = std::format("fatal error 0x{:08X}", static_cast<uint32_t>(code));
        SetState("error", i18n::Fmt("err.seatFailed", viewerError_));
    }
}

void Daemon::OnViewerRemoteSizeChanged(int w, int h) {
    if (w <= 0 || h <= 0) return;
    bool changed = false;
    {
        std::lock_guard lock(mu_);
        if (!liveDisplayValid_) {
            liveDisplay_ = startupDisplay_;
            liveDisplayValid_ = true;
        }
        if (liveDisplay_.width != w || liveDisplay_.height != h) {
            liveDisplay_.width = w;
            liveDisplay_.height = h;
            changed = true;
        }
    }
    if (changed) {
        log::Info("viewer: remote desktop resized to {}x{}", w, h);
        UpdateUi();
        BroadcastState();
    }
}

void Daemon::OnViewerAuthPrompt() {
    promptUsed_ = true;
    log::Info("viewer: showing the Windows sign-in prompt");
    if (stopRequested_ || !IsStartingState() || hostLocked_) return;
    SetState("signing-in", i18n::Tr("home.signingIn"));
    UpdateViewerVisibilityOnUi();
}

void Daemon::OnViewerAutoReconnecting() {
    if (stopRequested_ || shuttingDown_ || ignoreDisconnect_ || !SeatReadyNow()) return;
    if (StateSnapshot() == "ready") OnDetached();
    // ActiveX may report Connected=0 while its own recovery is in progress.
    retry_.Started(NowMs());
    viewerState_ = 2;
    UpdateUi();
}

void Daemon::OnViewerAutoReconnected() {
    log::Info("viewer: auto-reconnected");
    if (stopRequested_ || shuttingDown_ || ignoreDisconnect_) return;
    const std::string s = StateSnapshot();
    if (IsStartingState() && s != "starting-host") {
        OnViewerLoginComplete();
        return;
    }
    // Recovery may be the only event delivered between two successful polls.
    // Record that interruption and invalidate any sample from before recovery.
    if (s == "ready") {
        OnDetached();
    } else if (s == "detached") {
        ++viewerGeneration_;
        lastHostCheckMs_ = 0;
    }
    viewerState_ = 1;
    UpdateViewerVisibilityOnUi();
    UpdateUi();
}

void Daemon::OnLeaseReleased(const lease::LeaseInfo& info, const std::string& reason) {
    log::Info("lease: hook for agent {} (pid {}): {}", info.agent, info.clientPid, reason);
    if (reason == "seat_lost" || reason == "seat_stopped" || shuttingDown_) return;
    if (!SeatReadyNow() || stopInProgress_.load()) return;
    // Give the seat back: release held keys/buttons, then restore the startup display if
    // the lease holder changed it.
    {
        std::lock_guard lock(inputOpMu_);
        const auto release = ForwardToSeat(OpJson("input.release"), 15000);
        if (!IsOk(release)) log::Warn("lease: release of held input failed ({})", release.str("errorCode"));
    }
    std::lock_guard lock(displayOpMu_);
    if (SeatReadyNow() && !stopRequested_ && !shuttingDown_) RestoreStartupDisplay(65000);
    PostToUi([this] {
        UpdateUi();
        BroadcastState();
    });
}

void Daemon::PostQuitOnUi() {
    log::Info("daemon: quit requested");
    PostQuitMessage(0);
}

void Daemon::ShutdownOnUi() {
    quit_.store(true);
    stopRequested_.store(true);
    PostQuitMessage(0);
}

void Daemon::UpdateTrayAndTitle() {
    if (!ui_) return;
    if (HWND h = hwnd_.load(); h && IsWindow(h)) {
        const std::string title = std::string(i18n::Tr("app.full")) + " — " + StateLabel(StateSnapshot());
        SetWindowTextW(h, Utf8ToWide(title).c_str());
    }
    ui_->Refresh();
}

// Keep optional client discovery out of the GUI startup, doctor and timer paths.
// A status read returns immediately with the last sample. Explicit apps requests
// get a fresh result and also populate the compatibility fields in status.
void Daemon::RefreshAppsOnDemand() {
    if (shuttingDown_) return;
    {
        std::lock_guard lock(mu_);
        const auto now = NowMs();
        if (lastAppProbeMs_ && now - lastAppProbeMs_ < 8000) return;
        lastAppProbeMs_ = now;
    }
    RunBackground([this] { QueryApps(); });
}

Json Daemon::QueryApps() {
    bool active;
    DWORD sid, pid;
    {
        std::lock_guard lock(mu_);
        active = state_ == "ready" || state_ == "detached";
        sid = sessionId_;
        pid = hostPid_;
    }
    auto response = active ? ForwardToSeat(OpJson("apps.status"), 4000) : MakeOk(launcher::Status(false));
    const auto* result = response.find("result");
    if (!IsOk(response) || !result) return response;
    Json flags = Json::object();
    for (const char* id : {"codex", "claude", "cua"}) {
        if (const auto* app = result->find(id))
            flags[id] = Json{{"present", app->boolVal("present")}, {"running", app->boolVal("running")}};
    }
    {
        std::lock_guard lock(mu_);
        if (active == (state_ == "ready" || state_ == "detached") && sid == sessionId_ && pid == hostPid_ &&
            (!active || result->intVal("sessionId") == sid)) {
            apps_ = std::move(flags);
            lastAppProbeMs_ = NowMs();
        }
    }
    return response;
}

// ====================================================================== seat bring-up

bool Daemon::BeginStartOnUi(const DisplaySpec& spec, bool prompt, bool reuseExisting) {
    if (shuttingDown_ || stopInProgress_ || hostStarting_ || SeatReadyNow() || (prompt && hostLocked_)) return false;
    bool expected = false;
    if (!startActive_.compare_exchange_strong(expected, true)) {
        if (ui_) ui_->Toast(i18n::Tr("err.busyStarting"));
        return false;
    }
    stopRequested_.store(false);
    slotBlockedStart_ = false;
    graphicsFallback_ = GraphicsFallback::Off;
    compatibleGraphicsRequested_ = false;
    lastExtendedDisconnectReason_ = 0;
    promptNext_.store(prompt);
    promptUsed_ = false;
    viewerError_.clear();
    {
        std::lock_guard lock(mu_);
        startupDisplay_ = spec;
        liveDisplay_ = spec;
        liveDisplayValid_ = false;
        hostPid_ = 0;
        sessionId_ = 0;
        control_ = false;
    }
    settings_.width = spec.width;
    settings_.height = spec.height;
    settings_.scale = spec.scale;
    std::string serr;
    if (!settings_.Save(&serr)) log::Warn("daemon: could not save settings: {}", serr);
    const auto generation = ++startGen_;
    SetState("starting", i18n::Tr("home.connecting"));
    UpdateViewerVisibilityOnUi();
    UpdateUi();
    if (!RunBackground([this, spec, prompt, reuseExisting, generation] {
        StartWorker(spec, prompt, reuseExisting, generation);
    })) {
        startActive_ = false;
        stateCv_.notify_all();
        SetState("error", i18n::Tr("err.workerUnavailable"));
        return false;
    }
    return true;
}

void Daemon::StartWorker(const DisplaySpec& spec, bool prompt, bool reuseExisting, uint64_t generation) {
    ScopeExit finish([this] {
        startActive_.store(false);
        stateCv_.notify_all();
        PostToUi([this] { UpdateUi(); });
    });
    auto cancelled = [this, generation] {
        return stopRequested_ || shuttingDown_ || startGen_ != generation;
    };
    auto fail = [&](const std::string& msg, bool blocked = false) {
        if (cancelled()) return;
        OnUi([this, generation, msg, blocked] {
            if (generation != startGen_ || stopRequested_ || !IsStartingState()) return;
            slotBlockedStart_ = blocked;
            SetState("error", msg);
            RefreshDoctorAsync();
        }, 5000);
    };

    // Windows exposes one child slot. Serialize bring-up across our channels.
    UniqueHandle slot(CreateMutexW(nullptr, FALSE, L"Local\\AstraDesk.ChildStartup"));
    auto wait = slot ? WaitForSingleObject(slot.get(), 0) : WAIT_FAILED;
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) {
        fail(i18n::Tr("err.busyStarting"));
        return;
    }
    ScopeExit releaseSlot([&] { ReleaseMutex(slot.get()); });

    // 1. Check desktop prerequisites only.
    DoctorReport report = precond::Run(channel_);
    if (!report.ok()) {
        std::string detail;
        for (const Check& c : report.checks) {
            if (c.state == CheckState::Fail) {
                detail = c.detail;
                break;
            }
        }
        fail(i18n::Fmt("err.seatFailed", detail.empty() ? i18n::Tr("doctor.issues") : detail));
        return;
    }
    if (cancelled()) return;

    // 2. Deal with an existing child session before asking Windows for a new one.
    precond::ExistingSeat existing = precond::ExistingChildSession(channel_);
    if (existing.unknown) {
        fail(i18n::Tr("doctor.existing.unknown"), true);
        return;
    }
    if (existing.present) {
        if (existing.ours && reuseExisting) {
            log::Info("start: reusing the seat host in child session {}", existing.sessionId);
            std::lock_guard lock(mu_);
            if (cancelled()) return;
            sessionId_ = existing.sessionId;
            hostPid_ = existing.hostPid;
        } else if (existing.ours) {
            // Starting a new desktop must never implicitly log off a live one.
            fail(i18n::Tr("err.activeSeat"));
            return;
        } else {
            // A file name or an unresponsive pipe never proves ownership.
            fail(i18n::Fmt("err.seatFailed", i18n::Fmt("doctor.existing.otherWarn", existing.sessionId)), true);
            return;
        }
    }
    if (cancelled()) return;

    // 3. Connect the viewer. The login-complete callback continues the bring-up.
    const auto [connected, error] = OnUi(
        [this, generation, spec, prompt]() -> std::pair<bool, std::string> {
            if (stopRequested_ || shuttingDown_ || startGen_ != generation) return {};
            const bool ok = ConnectViewerOnUi(spec, prompt, false);
            return {ok, viewerError_};
        },
        15000);
    if (!connected) {
        if (!cancelled()) fail(i18n::Fmt("err.seatFailed", error.empty() ? i18n::Tr("rdp.err.create") : error));
        return;
    }

    // 4. Wait until the state machine reaches a terminal state.
    const uint64_t deadline = NowMs() + 180000;
    for (;;) {
        if (cancelled()) return;
        std::string msg;
        const std::string s = StateSnapshot(&msg);
        if (s == "ready") {
            PostToUi([this] {
                UpdateViewerVisibilityOnUi();
                UpdateUi();
                BroadcastState();
            });
            return;
        }
        if (s == "error" || s == "stopped" || s == "detached" || s == "logon-error") return;
        // An interactive sign-in has no deadline: the user finishes it in their own time.
        const bool interactive = (promptUsed_ || promptNext_) && (s == "signing-in" || s == "connecting");
        if (!interactive && NowMs() >= deadline) {
            fail(i18n::Fmt("err.seatFailed", i18n::Fmt("err.timeout", i18n::Tr("misc.seat"))));
            return;
        }
        std::unique_lock lock(mu_);
        stateCv_.wait_for(lock, std::chrono::milliseconds(150));
    }
}

void Daemon::StartSeatOnUi() {
    if (shuttingDown_.load() || stopRequested_.load()) return;

    if (hostStarting_.exchange(true)) return;
    const auto generation = startGen_.load();
    const std::string channel = channel_;
    const DWORD daemonPid = GetCurrentProcessId();
    const bool elevated = elevated_;
    if (!RunBackground([this, channel, daemonPid, elevated, generation] {
        ScopeExit finish([this] { hostStarting_ = false; stateCv_.notify_all(); });
        auto cancelled = [this, generation] {
            return stopRequested_.load() || shuttingDown_.load() || generation != startGen_.load();
        };
        auto fail = [&](const std::string& msg) {
            if (cancelled()) return;
            OnUi([this, generation, msg] {
                if (generation == startGen_ && !stopRequested_ && IsStartingState()) SetState("error", msg);
            }, 5000);
        };

        // 1. Wait for Windows to report the child session.
        std::optional<DWORD> sid;
        const DWORD self = wts::CurrentSessionId();
        const uint64_t deadline = NowMs() + 60000;
        while (NowMs() < deadline) {
            if (cancelled()) return;
            auto candidate = wts::ChildSessionId();
            if (candidate && *candidate != 0 && *candidate != self) {
                sid = candidate;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
        }
        if (!sid) {
            fail(i18n::Fmt("err.seatFailed", i18n::Tr("err.childSessionMissing")));
            return;
        }
        DWORD expectedPid = 0;
        bool changed = false;
        {
            std::lock_guard lock(mu_);
            if (cancelled()) return;
            changed = sessionId_ != 0 && sessionId_ != *sid;
            expectedPid = hostPid_;
            if (!changed) sessionId_ = *sid;
        }
        if (changed || cancelled()) {
            fail(i18n::Fmt("doctor.existing.otherWarn", *sid));
            return;
        }
        log::Info("seat: child session is {}", *sid);

        // 2. Launch the seat host inside the child session (unless one is already alive).
        if (!expectedPid && !PipeClient::IsAlive(Paths::SeatPipe(channel), 400)) {
            if (cancelled() || wts::ChildSessionId() != sid) return;
            std::wstring exe = Paths::ExePath();
            std::wstring args = L"__seat-host --channel " + Utf8ToWide(channel) + L" --daemon-pid " +
                                std::to_wstring(daemonPid) + L" --state-dir " + proc::QuoteArg(Paths::StateDir());
            std::string err;
            if (!proc::LaunchInSession(*sid, exe, args, Paths::ExeDir(), elevated, &err, L"AstraDesk seat host")) {
                fail(i18n::Fmt("err.seatFailed", i18n::Fmt("err.seatHostLaunchDetail", err)));
                return;
            }
            log::Info("seat: launched the seat host in session {}", *sid);
        }

        // 3. Only adopt a host whose identity matches the kernel's pipe peer.
        DWORD hostPid = 0;
        const uint64_t greetEnd = NowMs() + (expectedPid ? 5000 : 90000);
        while (!cancelled() && NowMs() < greetEnd) {
            auto existing = precond::ExistingChildSession(channel);
            if (existing.ours && existing.sessionId == *sid && (!expectedPid || existing.hostPid == expectedPid)) {
                hostPid = existing.hostPid;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
        }
        if (!hostPid) {
            fail(i18n::Fmt("err.seatFailed", i18n::Tr("err.seatHostPipe")));
            return;
        }
        if (cancelled()) return;
        {
            std::lock_guard lock(mu_);
            if (cancelled()) return;
            hostPid_ = hostPid;
            sessionId_ = *sid;
            liveDisplayValid_ = false;
        }

        // 5. Ready.
        RunOnUiSync(
            [this, generation] {
                if (shuttingDown_ || stopRequested_ || generation != startGen_ ||
                    (!IsStartingState() && !SeatReadyNow())) return;
                if (IsStartingState()) {
                    // The host can finish booting after RDP has already gone
                    // away. Retain its identity so recovery can attach to it.
                    const auto connection = viewer_.ConnectionState();
                    if (connection == 1 && viewer_.LoginCompleted()) {
                        viewerState_ = 1;
                        SetState("ready", "");
                    } else {
                        if (connection == 0 || connection == 2 || !viewer_.LoginCompleted()) ++disconnectCount_;
                        viewerState_ = 0;
                        retry_.Detached(NowMs());
                        SetState("detached", i18n::Tr("home.detached"));
                    }
                }
                lastHostCheckMs_ = 0;
                UpdateViewerVisibilityOnUi();
                UpdateUi();
                BroadcastState();
                if (ui_ && StateSnapshot() == "ready") ui_->Toast(i18n::Tr("toast.seatReady"));
            },
            15000);
    })) {
        hostStarting_ = false;
        stateCv_.notify_all();
        if (IsStartingState()) SetState("error", i18n::Tr("err.workerUnavailable"));
    }
}

void Daemon::StopSeatOnUi(bool kill) {
    if (shuttingDown_.load()) return;
    bool expected = false;
    if (!stopInProgress_.compare_exchange_strong(expected, true)) return;
    stopRequested_.store(true);
    {
        std::lock_guard lock(mu_);
        stopStartedMs_ = NowMs();
    }
    logoffAccepted_ = false;
    ++viewerGeneration_;
    ++startGen_;
    stateCv_.notify_all();
    SetState("stopping", i18n::Tr("toast.seatStopping"));
    UpdateViewerVisibilityOnUi();
    if (ui_ && windowVisible_ && !IsIconic(hwnd_)) UpdateWindow(hwnd_);
    auto work = std::make_shared<std::packaged_task<std::string()>>([this, kill] { return StopSeatBlocking(kill); });
    stopResult_ = work->get_future();
    if (!RunBackground([this, work] {
            (*work)();
            PostToUi([this] { PollStopOnUi(); });
        })) {
        stopResult_ = {};
        FinishStopOnUi(i18n::Tr("err.stopFailed"));
    }
}

std::string Daemon::StopSeatBlocking(bool kill) {
    log::Info("seat: stopping (kill={})", kill);
    // The UI has invalidated pending callbacks. Let their workers finish.
    if (!WaitForState([this] { return !startActive_.load() && !hostStarting_.load(); }, 5000))
        return i18n::Tr("err.busyStarting");
    DWORD target = 0, pid = 0;
    {
        std::lock_guard lock(mu_);
        target = sessionId_;
        pid = hostPid_;
    }
    if (!target || shuttingDown_) return {};
    auto wait = [this](int ms) {
        std::unique_lock lock(mu_);
        return !stateCv_.wait_for(lock, std::chrono::milliseconds(ms), [this] { return shuttingDown_.load(); });
    };
    const auto outcome = StopTrackedSession(
        [target] { return wts::SessionGone(target); },
        [&] {
            const DWORD verified = VerifyStopHost(target, pid, [this] {
                return precond::ExistingChildSession(channel_);
            }, wait);
            if (!verified) return false;
            std::lock_guard lock(mu_);
            if (shuttingDown_ || sessionId_ != target || (hostPid_ && hostPid_ != verified)) return false;
            pid = hostPid_ = verified;
            return true;
        },
        [&] {
            if (shuttingDown_) return false;
            if (kill) wts::KillSessionProcesses(target, pid);
            if (!wts::RequestLogoff(target)) return false;
            logoffAccepted_ = true;
            log::Info("seat: Windows accepted logoff of session {}", target);
            return true;
        },
        [] { return NowMs(); }, wait);
    switch (outcome) {
        case StopOutcome::Unverified: return i18n::Tr("err.stopUnverified");
        case StopOutcome::Refused: return i18n::Fmt("err.reclaimFailed", target);
        case StopOutcome::StillRunning: return i18n::Tr("err.stopPending");
        default: return {};
    }
}

void Daemon::PollStopOnUi() {
    if (!stopResult_.valid() || stopResult_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    std::string error;
    try {
        error = stopResult_.get();
    } catch (...) {
        error = i18n::Tr("err.stopFailed");
    }
    FinishStopOnUi(error);
}

void Daemon::FinishStopOnUi(const std::string& error) {
    if (error.empty()) {
        DisconnectViewerOnUi();
        {
            std::lock_guard lock(mu_);
            hostPid_ = sessionId_ = 0;
            control_ = liveDisplayValid_ = false;
        }
        leases_.ForceRelease("seat_stopped");
        SetState("stopped", "");
        log::Info("seat: stopped after {} ms", NowMs() - stopStartedMs_);
    } else {
        log::Warn("seat: stop failed: {}", error);
        quit_ = false;
        bool tracked;
        {
            std::lock_guard lock(mu_);
            control_ = false;
            tracked = sessionId_ != 0;
        }
        const bool connected = viewer_.ConnectionState() == 1 && viewer_.LoginCompleted();
        viewerState_ = connected ? 1 : 0;
        SetState(connected ? "ready" : tracked ? "detached" : "error", error);
        lastHostCheckMs_ = 0;
    }
    stopRequested_.store(false);
    stopInProgress_.store(false);
    stateCv_.notify_all();
    UpdateViewerVisibilityOnUi();
    if (ui_) ui_->Toast(error.empty() ? i18n::Tr("toast.seatStopped") : error);
    if (quit_.load()) PostQuitMessage(0);
    else if (ui_) RefreshDoctorAsync();
}

// ====================================================================== reconnect & sign-in

void Daemon::ReconnectOnUi() {
    if (shuttingDown_ || stopInProgress_ || IsStartingState()) return;
    if (!SeatReadyNow()) {
        BeginStartOnUi(CurrentSpec(), settings_.signIn && !hostLocked_, true);
        return;
    }
    if (StateSnapshot() == "detached" && !checkingHost_) CheckSeatHost(true);
}

void Daemon::SignInOnUi() {
    if (shuttingDown_ || stopInProgress_ || IsStartingState() || hostLocked_) return;
    if (StateSnapshot() == "logon-error" && viewer_.ConnectionState() == 1 && !viewer_.LoginCompleted()) {
        // Windows may still be showing LogonUI in the original control.
        promptUsed_ = true;
        SetState("signing-in", i18n::Tr("home.signingIn"));
        UpdateViewerVisibilityOnUi();
        return;
    }
    if (!SeatReadyNow()) {
        BeginStartOnUi(CurrentSpec(), true, true);
        return;
    }
    if (StateSnapshot() == "detached" && !checkingHost_) CheckSeatHost(true, true);
}

// ====================================================================== host continuity

void Daemon::OnHostLock(bool locked) {
    lastLockCheckMs_ = NowMs();
    if (lockKnown_ && hostLocked_ == locked) return;
    hostLocked_ = locked;
    lockKnown_ = true;
    lastLockChangeMs_ = lastLockCheckMs_;
    log::Info("host: desktop {}", locked ? "locked" : "unlocked");
    if (locked) {
        // Only disable the local viewer. Never release an agent's lease, stop
        // its job, send a key to the host, or disconnect the child session.
        std::lock_guard lock(mu_);
        control_ = false;
    } else if (StateSnapshot() == "detached" && !retry_.Active()) {
        retry_.Reset(NowMs());
    }
    lastHostCheckMs_ = 0;
    UpdateViewerVisibilityOnUi();
    UpdateUi();
    BroadcastState();
}

void Daemon::OnResume() {
    if (auto locked = wts::SessionLocked(wts::CurrentSessionId())) OnHostLock(*locked);
    lastHostCheckMs_ = 0;
    missingSinceMs_ = 0;
    if (!retry_.Active()) retry_.Reset(NowMs());
    if (sleepInhibited_) {
        sleepInhibited_ = SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED) != 0;
    }
}

void Daemon::UpdateSleepRequest() {
    // This request belongs to the UI thread. Allow the screen to turn off and
    // Windows to lock; user-initiated sleep is never blocked.
    const bool required = SeatReadyNow() && !shuttingDown_.load();
    if (required == sleepInhibited_.load()) return;
    if (SetThreadExecutionState(required ? ES_CONTINUOUS | ES_SYSTEM_REQUIRED : ES_CONTINUOUS))
        sleepInhibited_ = required;
    else
        log::Warn("host: could not change the idle sleep request");
}

void Daemon::CheckUpdates(bool manual) {
    using enum update::State;
    if (quit_ || shuttingDown_ || update_.state == Checking || update_.state == Downloading ||
        update_.state == Ready) return;
    update_ = {Checking, {}};
    UpdateUi();
    if (!RunBackground([this, manual] {
        update::Result result;
        try {
            result = update::Check(installed_, shuttingDown_, [this] {
                PostToUi([this] {
                    update_.state = update::State::Downloading;
                    UpdateUi();
                });
            });
            if (!manual && result.state == update::State::Ready && update::RecentlyAttempted(result.release))
                result = {};
        } catch (...) {
            log::Warn("update: check failed");
        }
        PostToUi([this, result = std::move(result)]() mutable {
            update_ = std::move(result);
            log::Info("update: check state={} version={}", static_cast<int>(update_.state), update_.release.version);
            nextCheck_ = NowMs() + (update_.state == update::State::Failed ? 15 : 360) * 60000;
            if (update_.state == update::State::Ready) {
                applyAt_ = NowMs() + 15000;
                if (!hostLocked_ && settings_.viewer.autoUpdate) ui_->Toast(i18n::Tr("update.notice"));
            }
            UpdateUi();
        });
    })) {
        nextCheck_ = NowMs() + 900000;
        update_.state = Failed;
        UpdateUi();
    }
}

void Daemon::TickUpdates(uint64_t now) {
    if (!installed_ || quit_ || applying_) return;
    if (update_.state != update::State::Ready) {
        if (settings_.viewer.autoUpdate && now >= nextCheck_) CheckUpdates();
        return;
    }
    if ((!settings_.viewer.autoUpdate && !restartRequested_) || now < applyAt_ ||
        hostLocked_ || !lockKnown_ || ui_->HasFlyout() || startActive_ || hostStarting_ ||
        stopInProgress_ || viewerState_ || checkingHost_) return;
    // The UI serializes seat starts. Close admission to new pipe requests before
    // taking the final idle snapshot. A busy machine just keeps the staged file.
    applyAt_ = now + 5000;
    {
        std::lock_guard lock(mu_);
        if (state_ != "stopped" || sessionId_ || hostPid_) return;
    }
    {
        std::lock_guard lock(tasksMu_);
        if (activeTasks_) return;
    }
    if (update::OtherClientsRunning()) return;
    applying_ = true;
    ScopeExit reopen([this] { if (!shuttingDown_) applying_ = false; });
    if (requests_) return;
    const auto lease = leases_.Status();
    if (lease.boolVal("held") || lease.boolVal("restoring")) return;
    if (!update::Launch(update_.release, !IsWindowVisible(hwnd_), IsIconic(hwnd_) != FALSE)) {
        restartRequested_ = false;
        nextCheck_ = now + 900000;
        update_ = {};
        UpdateUi();
        return;
    }
    log::Info("update: installing {}", update_.release.version);
    shuttingDown_ = true;
    ShutdownOnUi();
}

void Daemon::OnTick() {
    if (shuttingDown_) return;
    if (ui_ && ((activateWindow_ && WaitForSingleObject(activateWindow_.get(), 0) == WAIT_OBJECT_0) ||
                (activateProfile_ && WaitForSingleObject(activateProfile_.get(), 0) == WAIT_OBJECT_0)))
        ui_->Show();
    const auto now = NowMs();
    if (stopInProgress_) {
        PollStopOnUi();
        if (stopInProgress_ && ui_) ui_->SetStopProgress((now - stopStartedMs_) / 1000, logoffAccepted_);
        return;
    }
    if (now - lastLockCheckMs_ >= 5000) {
        lastLockCheckMs_ = now;
        if (auto locked = wts::SessionLocked(wts::CurrentSessionId())) OnHostLock(*locked);
    }
    TickUpdates(now);
    if (shuttingDown_) return;
    if (SeatReadyNow() && !stopRequested_) {
        // Poll even when minimized, hidden or locked. An event can be lost while
        // Windows suspends the host. A failed COM query is inconclusive.
        if (now - lastViewerCheckMs_ >= 1000) {
            lastViewerCheckMs_ = now;
            CheckViewerConnection(now);
        }
        const auto interval = StateSnapshot() == "detached" && !retry_.Active() ? 1000u : 3000u;
        if (now - lastHostCheckMs_ >= interval && !checkingHost_) CheckSeatHost();
    } else if (!doctorPending_ && !hostLocked_ && windowVisible_ && !IsIconic(hwnd_) &&
               !IsStartingState() && !stopInProgress_ && now - lastDoctorCheckMs_ >= 5000) {
        lastDoctorCheckMs_ = now;
        // A quick read avoids repeatedly running the entire environment check.
        const auto slot = wts::ProbeChild();
        if (slot.id != lastSlotId_ || (slot.state == wts::ChildState::Unknown) != lastSlotUnknown_)
            RefreshDoctorAsync();
    }
    if (now - lastRefreshMs_ >= 1000 && !hostLocked_ && windowVisible_ && !IsIconic(hwnd_)) {
        lastRefreshMs_ = now;
        UpdateUi();
    }
}

void Daemon::CheckViewerConnection(uint64_t now) {
    const int connection = viewer_.ConnectionState();
    if (StateSnapshot() == "ready") {
        if (connection == 0) {
            log::Warn("viewer: control reports a silent disconnect");
            OnDetached();
        } else if (connection == 2) {
            OnViewerAutoReconnecting();
        } else {
            // An unknown state blocks positive health claims without starting
            // a second connection or counting an unconfirmed disconnection.
            viewerState_ = connection;
        }
    } else if (StateSnapshot() == "detached" && retry_.TimedOut(now) && connection == 0) {
        OnDetached();
    }
}

void Daemon::OnDetached(bool displayDriverFailure) {
    if (stopRequested_ || shuttingDown_ || !SeatReadyNow()) return;
    {
        std::lock_guard lock(mu_);
        control_ = false;
    }
    const bool initial = StateSnapshot() != "detached";
    if (initial) {
        ++disconnectCount_;
        if (displayDriverFailure) ++displayDriverFailures_;
    }
    ++viewerGeneration_;
    viewerState_ = 0;
    lastHostCheckMs_ = 0;
    if (initial || retry_.Active()) retry_.Detached(NowMs(), initial && displayDriverFailure);
    SetState("detached", i18n::Tr("home.detached"));
    UpdateViewerVisibilityOnUi();
}

bool Daemon::Reattach(bool prompt) {
    if (StateSnapshot() != "detached" || stopRequested_ || shuttingDown_ ||
        (prompt && hostLocked_) || viewer_.ConnectionState() != 0) return false;
    SetControlOnUi(false, false);
    retry_.Started(NowMs());
    ++reconnectCount_;
    promptUsed_ = false;
    promptNext_ = prompt;
    if (ConnectViewerOnUi(CurrentSpec(), prompt, true)) return true;
    OnDetached();
    return false;
}

void Daemon::RecoverViewer(bool sampled, bool verified, bool manual, bool prompt) {
    if (StateSnapshot() != "detached" || stopRequested_ || shuttingDown_) return;
    const int connection = viewer_.ConnectionState();
    if (CanResumeViewer(verified, sampled, connection, viewer_.LoginCompleted())) {
        if (graphicsFallback_ == GraphicsFallback::Trying) graphicsFallback_ = GraphicsFallback::Requested;
        viewerState_ = 1;
        SetState("ready", "");
        UpdateViewerVisibilityOnUi();
    } else if (retry_.CanTry(NowMs(), verified, stopInProgress_, connection, manual)) {
        Reattach(prompt);
    }
}

void Daemon::CheckSeatHost(bool manual, bool prompt) {
    if (shuttingDown_ || stopRequested_ || !SeatReadyNow()) return;
    lastHostCheckMs_ = NowMs();
    checkingHost_ = true;
    PipePeer peer;
    {
        std::lock_guard lock(mu_);
        peer = {hostPid_, sessionId_};
    }
    const bool checkOwner = manual || StateSnapshot() == "detached";
    const auto generation = viewerGeneration_;
    if (!RunBackground([this, peer, checkOwner, manual, prompt, generation] {
        // Never block the window thread waiting for an RPC, especially during
        // a lock transition or just after the machine wakes up.
        DisplaySpec measured;
        SeatAccess access;
        const bool sampled = ReadSeatDisplay(&measured, &access);
        const bool alive = sampled || IsOk(ForwardToSeat(OpJson("ping"), 1500));
        bool verified = false;
        bool exited = false;
        if (alive && checkOwner) {
            const auto owner = precond::ExistingChildSession(channel_);
            verified = owner.ours && owner.sessionId == peer.sessionId && owner.hostPid == peer.pid;
        } else if (!alive && !peer.pid) {
            exited = true;
        } else if (!alive) {
            UniqueHandle process(OpenProcess(SYNCHRONIZE, FALSE, peer.pid));
            exited = process ? WaitForSingleObject(process.get(), 0) == WAIT_OBJECT_0 :
                               GetLastError() == ERROR_INVALID_PARAMETER;
        }
        PostToUi([this, peer, manual, prompt, generation, alive, verified, exited, sampled, measured, access] {
            checkingHost_ = false;
            if (generation != viewerGeneration_) {
                lastHostCheckMs_ = 0;
                return;
            }
            if (shuttingDown_ || stopRequested_ || !SeatReadyNow() || hostStarting_) return;
            {
                std::lock_guard lock(mu_);
                if (peer.pid != hostPid_ || peer.sessionId != sessionId_) return;
                if (sampled) {
                    seatAccess_ = access;
                    liveDisplay_ = measured;
                    liveDisplayValid_ = true;
                }
            }
            const auto now = NowMs();
            if (alive) {
                lastHeartbeatMs_ = now;
                missingSinceMs_ = 0;
                RecoverViewer(sampled, verified, manual, prompt);
                return;
            }
            if (!missingSinceMs_) missingSinceMs_ = now;
            // Heartbeat loss alone cannot establish that the worker exited.
            if (!exited || now - missingSinceMs_ < 15000) return;
            // A failed automation host does not imply the RDP desktop is gone.
            // Keep applications running. Recreate only our host in the same
            // still-connected, logged-in session. Never take over another child.
            if (MayRestartHost(StateSnapshot() == "ready", viewer_.ConnectionState(), viewer_.LoginCompleted(),
                               peer.sessionId, wts::ChildSessionId())) {
                if (hostStarting_) return;
                log::Warn("seat: host {} exited, restarting it in session {}", peer.pid, peer.sessionId);
                {
                    std::lock_guard lock(mu_);
                    hostPid_ = 0;
                    seatAccess_ = {};
                }
                missingSinceMs_ = 0;
                leases_.ForceRelease("seat_lost");
                StartSeatOnUi();
                return;
            }
            if (viewer_.ConnectionState() != 0 || wts::ProbeChild().state != wts::ChildState::Empty ||
                wts::SessionExists(peer.sessionId)) return;
            log::Warn("seat: host {} exited and session {} is gone", peer.pid, peer.sessionId);
            {
                std::lock_guard lock(mu_);
                hostPid_ = sessionId_ = 0;
                control_ = liveDisplayValid_ = false;
            }
            leases_.ForceRelease("seat_lost");
            SetState("stopped", "");
            UpdateViewerVisibilityOnUi();
            if (ui_) ui_->Toast(i18n::Tr("toast.seatStopped"));
            RefreshDoctorAsync();
        });
    })) checkingHost_ = false;
}

// ====================================================================== status snapshots

Json Daemon::StatusJson() const {
    std::string state, message;
    DWORD sid = 0, hostPid = 0;
    bool control = false;
    uint64_t stopElapsed = 0;
    bool accepted = false;
    DisplaySpec cur, startup;
    bool liveValid = false;
    SeatAccess access;
    Json apps;
    {
        std::lock_guard lock(mu_);
        access = seatAccess_;
        state = state_;
        if (state == "stopping") {
            stopElapsed = NowMs() - stopStartedMs_;
            accepted = logoffAccepted_.load();
        }
        message = message_;
        sid = sessionId_;
        hostPid = hostPid_;
        control = control_;
        cur = liveDisplayValid_ ? liveDisplay_ : startupDisplay_;
        startup = startupDisplay_;
        liveValid = liveDisplayValid_;
        apps = apps_;
    }
    Json j = Json::object();
    j.asObject().reserve(40);
    j["state"] = state;
    j["stateLabel"] = StateLabel(state);
    j["message"] = message;
    if (state == "stopping") {
        j["stop"] = Json{{"elapsedMs", static_cast<int64_t>(stopElapsed)}, {"logoffAccepted", accepted}};
    }
    j["channel"] = channel_;
    j["daemonRunning"] = true;
    j["daemonPid"] = static_cast<int64_t>(GetCurrentProcessId());
    j["elevated"] = elevated_;
    j["sessionId"] = static_cast<int64_t>(sid);
    j["hostPid"] = static_cast<int64_t>(hostPid);
    j["control"] = control;
    j["hostLocked"] = hostLocked_.load();
    j["lockStateKnown"] = lockKnown_.load();
    j["sleepInhibited"] = sleepInhibited_.load();
    j["reconnectCount"] = static_cast<int64_t>(reconnectCount_.load());
    j["disconnectCount"] = static_cast<int64_t>(disconnectCount_.load());
    const auto since = detachedSinceMs_.load();
    j["disconnectedMs"] = since && state == "detached" ? static_cast<int64_t>(NowMs() - since) : int64_t{0};
    const auto heartbeat = lastHeartbeatMs_.load();
    j["heartbeatAgeMs"] = heartbeat ? static_cast<int64_t>(NowMs() - heartbeat) : int64_t{-1};
    const auto changed = lastLockChangeMs_.load();
    j["lockStateAgeMs"] = changed ? static_cast<int64_t>(NowMs() - changed) : int64_t{-1};
    const int vstate = viewerState_.load();
    j["connected"] = vstate == 1;
    j["viewer"] = Json::object();
    j["viewer"]["state"] = vstate;
    j["viewer"]["connected"] = vstate == 1;
    j["viewer"]["graphicsRequest"] = compatibleGraphicsRequested_.load() ? "compatible" : "default";
    j["viewer"]["lastExtendedDisconnectReason"] = lastExtendedDisconnectReason_.load();
    j["viewer"]["displayDriverFailures"] = displayDriverFailures_.load();
    j["viewer"]["lastRecoveryMs"] = lastRecoveryMs_.load();
    j["display"] = SpecJson(cur);
    j["display"]["summary"] = i18n::Fmt("display.summary", cur.width, cur.height, cur.scale);
    j["display"]["live"] = liveValid;
    j["startupDisplay"] = SpecJson(startup);
    j["lease"] = leases_.Status();
    j["guard"] = guard::Status();
    j["appsSampled"] = apps.contains("codex");
    for (const char* id : {"codex", "claude", "cua"}) {
        auto* app = apps.find(id);
        j[id] = app ? std::move(*app) : Json{{"present", false}, {"running", false}};
    }
    j["user"] = userName_;
    j["logPath"] = logPathUtf8_;
    j["stateDir"] = stateDirUtf8_;
    j["version"] = kVersionA;
    j["language"] = i18n::Code(i18n::Current());
    const bool live = state == "ready" || state == "detached";
    j["seatReady"] = live && hostPid != 0;
    const bool windowVisible = windowVisible_.load();
    j["windowVisible"] = windowVisible;
    j["viewer"]["visible"] = windowVisible && ViewerVisibleInState(state);
    j["seatDesktop"] = std::string(access.State(live, NowMs()));
    j["desktopAvailable"] = state == "ready" && hostPid && vstate == 1 && j.str("seatDesktop") == "interactive";
    if (access.locked) j["seatLocked"] = *access.locked;
    if (access.inputActive) j["inputDesktopActive"] = *access.inputActive;
    return j;
}

Json Daemon::DoctorJson() const {
    {
        std::lock_guard lock(doctorMu_);
        if (doctorReady_) return doctorJson_;
    }
    return precond::Run(channel_).ToJson();
}

Json Daemon::LeaseStatusJson() const { return leases_.Status(); }

void Daemon::BroadcastState() { stateCv_.notify_all(); }

// ====================================================================== display helpers

Json Daemon::DisplayJson() const {
    DisplaySpec cur, startup;
    bool liveValid = false;
    {
        std::lock_guard lock(mu_);
        cur = liveDisplayValid_ ? liveDisplay_ : startupDisplay_;
        startup = startupDisplay_;
        liveValid = liveDisplayValid_;
    }
    Json j = SpecJson(cur);
    j["summary"] = i18n::Fmt("display.summary", cur.width, cur.height, cur.scale);
    j["startup"] = SpecJson(startup);
    j["live"] = liveValid;
    return j;
}

Json Daemon::ForwardToSeat(const Json& req, int timeoutMs) const {
    PipePeer peer;
    {
        std::lock_guard lock(mu_);
        peer = {hostPid_, sessionId_};
    }
    if (!peer.pid || !peer.sessionId || peer.sessionId == wts::CurrentSessionId())
        return MakeError(i18n::Tr("err.seatNotReady"), "seat_not_ready");
    Json seatRequest = req;
    seatRequest.erase("token");
    return PipeClient::Call(Paths::SeatPipe(channel_), seatRequest, timeoutMs, peer);
}

bool Daemon::ReadSeatDisplay(DisplaySpec* out, SeatAccess* access) {
    auto req = OpJson("display.get");
    if (access) req["includeAccess"] = true;
    Json r = ForwardToSeat(req, 3000);
    if (!IsOk(r)) return false;
    const Json* res = r.find("result");
    if (!res || !res->isObject()) return false;
    DisplaySpec d;
    d.width = static_cast<int>(res->intVal("width", 0));
    d.height = static_cast<int>(res->intVal("height", 0));
    d.scale = static_cast<int>(res->intVal("scale", 100));
    if (d.width <= 0 || d.height <= 0) return false;
    if (d.scale <= 0) d.scale = 100;
    if (access) {
        access->sampled = NowMs();
        if (res->contains("inputDesktopActive")) access->inputActive = res->boolVal("inputDesktopActive");
        if (res->contains("seatLocked")) access->locked = res->boolVal("seatLocked");
    }
    if (out) *out = d;
    return true;
}

bool Daemon::WaitSeatDisplayMatch(const DisplaySpec& target, int timeoutMs, int pollMs, bool requireScale,
                                  DisplaySpec* measured) {
    const uint64_t deadline = NowMs() + static_cast<uint64_t>(std::max(0, timeoutMs));
    DisplaySpec last;
    bool have = false;
    for (;;) {
        if (stopRequested_.load() || shuttingDown_.load()) break;
        if (ReadSeatDisplay(&last)) {
            have = true;
            if (measured) *measured = last;
            const bool sizeOk = last.width == target.width && last.height == target.height;
            const bool scaleOk = !requireScale || last.scale == target.scale;
            if (sizeOk && scaleOk) return true;
        }
        if (NowMs() >= deadline) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(std::clamp(pollMs, 50, 2000)));
    }
    if (!have && measured) *measured = CurrentSpec();
    return false;
}

bool Daemon::ApplyDisplayChange(const DisplaySpec& target, int liveWaitMs,
                                std::string* method, DisplaySpec* measured, std::string* error) {
    auto fail = [&](const std::string& msg) {
        if (error) *error = msg;
        return false;
    };
    if (method) *method = "none";
    DisplaySpec before;
    if (stopRequested_ || shuttingDown_ || !SeatReadyNow() || !ReadSeatDisplay(&before))
        return fail(i18n::Tr("err.displayNotReady"));
    if (measured) *measured = before;
    if (before == target) return true;

    // 1. Ask the viewer to resize the remote session live (UpdateSessionDisplaySettings).
    bool liveRequested = false;
    if (viewerState_.load() == 1) {
        liveRequested = OnUi(
            [this, target] {
                if (!viewerCreated_ || !viewer_.Valid()) return false;
                std::string e;
                const bool ok = viewer_.UpdateDisplay(target.width, target.height, target.scale, &e);
                if (!ok) log::Warn("display: live update failed: {}", e);
                return ok;
            },
            15000);
    }
    if (liveRequested) {
        DisplaySpec now;
        if (WaitSeatDisplayMatch(target, liveWaitMs, 200, true, &now)) {
            if (method) *method = "live";
            if (measured) *measured = now;
            std::lock_guard lock(mu_);
            liveDisplay_ = now;
            liveDisplayValid_ = true;
            return true;
        }
        if (measured) *measured = now;
        log::Warn("display: live update did not apply {}x{} @ {}%; preserving connection",
                  target.width, target.height, target.scale);
    }

    // A resize, lease release or MCP client exit must never tear down the desktop.
    return fail(i18n::Tr("err.liveDisplayOnly"));
}

bool Daemon::SaveDisplayOnUi(const DisplaySpec& spec) {
    Settings next = settings_;
    next.width = spec.width;
    next.height = spec.height;
    next.scale = spec.scale;
    std::string error;
    if (!next.Save(&error)) {
        log::Warn("display: could not save settings: {}", error);
        return false;
    }
    settings_.width = spec.width;
    settings_.height = spec.height;
    settings_.scale = spec.scale;
    {
        std::lock_guard lock(mu_);
        startupDisplay_ = spec;
    }
    return true;
}

void Daemon::DisplayWorker(const DisplaySpec& spec, bool persist, Json* result) {
    const DisplaySpec before = CurrentSpec();
    std::string method = "none";
    std::string failure;
    DisplaySpec measured = before;
    bool ok = ApplyDisplayChange(spec, 10000, &method, &measured, &failure);
    if (ok && (stopRequested_ || shuttingDown_ || !SeatReadyNow())) {
        ok = false;
        failure = i18n::Tr("err.displayNotReady");
    }
    const bool saved = ok && persist && OnUi([this, spec] {
        return !stopRequested_ && SeatReadyNow() && SaveDisplayOnUi(spec);
    }, 5000);
    if (ok) {
        std::lock_guard guard(mu_);
        liveDisplay_ = measured;
        liveDisplayValid_ = true;
    }
    DisplaySpec startupNow;
    {
        std::lock_guard guard(mu_);
        startupNow = startupDisplay_;
    }
    Json r = SpecJson(measured);
    r["previous"] = SpecJson(before);
    r["startup"] = SpecJson(startupNow);
    r["changed"] = measured != before;
    r["applied"] = ok;
    r["persisted"] = saved;
    r["method"] = method;
    r["summary"] = i18n::Fmt("display.summary", measured.width, measured.height, measured.scale);
    if (result) {
        if (ok && persist && !saved) {
            *result = MakeError(i18n::Tr("err.displaySave"), "display_save_failed", std::move(r));
        } else if (ok) {
            *result = MakeOk(std::move(r));
        } else {
            const std::string msg = failure.empty()
                                        ? i18n::Fmt("err.displayMismatch", measured.width, measured.height, measured.scale)
                                        : failure;
            *result = MakeError(i18n::Fmt("err.displayNotApplied", msg), "display_not_applied", std::move(r));
        }
    }
    PostToUi([this] {
        UpdateUi();
        BroadcastState();
    });
}

bool Daemon::RestoreStartupDisplay(int timeoutMs) {
    if (!SeatReadyNow()) return false;
    DisplaySpec startup;
    {
        std::lock_guard lock(mu_);
        startup = startupDisplay_;
    }
    DisplaySpec cur;
    if (!ReadSeatDisplay(&cur)) return false;
    if (cur == startup) {
        std::lock_guard lock(mu_);
        liveDisplay_ = cur;
        liveDisplayValid_ = true;
        return true;
    }
    std::string method, err;
    DisplaySpec measured;
    const int cap = std::max(1000, timeoutMs);
    if (ApplyDisplayChange(startup, std::min(cap, 10000), &method,
                           &measured, &err)) {
        std::lock_guard lock(mu_);
        liveDisplay_ = startup;
        liveDisplayValid_ = true;
        return true;
    }
    log::Warn("display: could not restore the startup display: {}", err);
    return false;
}

Json Daemon::HandleDisplaySet(const Json& req) {
    std::unique_lock lock(displayOpMu_, std::try_to_lock);
    if (!lock || stopInProgress_ || IsStartingState() || shuttingDown_)
        return MakeError(i18n::Tr("err.busyStarting"), "busy");
    const bool reset = req.boolVal("reset", false);
    const bool persist = req.boolVal("persist", true) && !reset;
    const bool live = SeatReadyNow();
    DisplaySpec target = CurrentSpec();
    if (live && !ReadSeatDisplay(&target)) return MakeError(i18n::Tr("err.displayNotReady"), "seat_not_ready");
    if (reset) {
        std::lock_guard guard(mu_);
        target = startupDisplay_;
    } else {
        if (!ParseDisplay(req, target)) return BadDisplay(req, target);
        target.scale = display::NearestScale(target.scale);
    }

    if (!live) {
        // A temporary change has no target offline. Never silently persist it.
        if (!persist && !reset) return MakeError(i18n::Tr("err.displayNotReady"), "seat_not_ready");
        if (!reset && !OnUi([this, target] {
                if (stopRequested_ || IsStartingState() || SeatReadyNow()) return false;
                if (!SaveDisplayOnUi(target)) return false;
                {
                    std::lock_guard guard(mu_);
                    liveDisplayValid_ = false;
                }
                UpdateUi();
                return true;
            }, 5000)) return MakeError(i18n::Tr("err.displaySave"), "display_save_failed");
        Json r = SpecJson(target);
        r["applied"] = false;
        r["persisted"] = persist;
        r["startup"] = SpecJson(target);
        r["summary"] = i18n::Fmt("display.summary", target.width, target.height, target.scale);
        return MakeOk(std::move(r));
    }
    Json result;
    DisplayWorker(target, persist, &result);
    return result;
}

// ====================================================================== user actions

void Daemon::RequestStart() {
    auto fn = [this] {
        if (shuttingDown_.load() || stopInProgress_.load()) return;
        const std::string s = StateSnapshot();
        if (IsStartingState() || s == "ready" || s == "stopping") return;
        if (s == "detached") {
            ReconnectOnUi();
            return;
        }
        BeginStartOnUi(CurrentSpec(), settings_.signIn, true);
    };
    if (IsUiThread()) fn();
    else PostToUi(fn);
}

void Daemon::RequestStop(bool kill) {
    auto fn = [this, kill] { StopSeatOnUi(kill); };
    if (IsUiThread()) fn();
    else PostToUi(fn);
}

void Daemon::RequestReconnect() {
    auto fn = [this] { ReconnectOnUi(); };
    if (IsUiThread()) fn();
    else PostToUi(fn);
}

void Daemon::RequestSignIn() {
    auto fn = [this] { SignInOnUi(); };
    if (IsUiThread()) fn();
    else PostToUi(fn);
}

void Daemon::RequestToggleControl() {
    auto fn = [this] { ToggleControlOnUi(); };
    if (IsUiThread()) fn();
    else PostToUi(fn);
}

void Daemon::RequestToggleFullscreen() {
    auto fn = [this] {
        if (!ui_) return;
        ui_->ToggleFullscreen();
        OnLayout();
    };
    if (IsUiThread()) fn();
    else PostToUi(fn);
}

void Daemon::RequestSetup() {
    if (shuttingDown_.load()) return;
    RunBackground([this] {
        SetupOptions options;
        options.setFps = true;
        options.useGpu = true;
        const auto result = setup::Run(options);
        const auto toast = result.ok() ? i18n::Tr("toast.setupDone")
                                       : i18n::Fmt("toast.setupFailed", result.failed.front());
        PostToUi([this, toast] {
            if (ui_) ui_->Toast(toast);
            RefreshDoctorAsync();
        });
    });
}

void Daemon::RequestRecheck() {
    auto fn = [this] {
        if (ui_) ui_->Toast(i18n::Tr("toast.rechecking"));
        RefreshDoctorAsync();
    };
    if (IsUiThread()) fn();
    else PostToUi(fn);
}

void Daemon::CopyTextOnUi(const std::wstring& text, const char* successKey) {
    if (!ui_ || hostLocked_ || text.empty()) return;
    auto copy = [&] {
        const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
        HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (!h) return false;
        ScopeExit cleanup([&] { if (h) GlobalFree(h); });
        void* ptr = GlobalLock(h);
        if (!ptr) return false;
        std::memcpy(ptr, text.c_str(), bytes);
        GlobalUnlock(h);
        if (!OpenClipboard(hwnd_.load())) return false;
        ScopeExit close([] { CloseClipboard(); });
        if (!EmptyClipboard() || !SetClipboardData(CF_UNICODETEXT, h)) return false;
        h = nullptr;  // clipboard owns the allocation
        return true;
    };
    const auto message = i18n::Tr(copy() ? successKey : "toast.copyFailed");
    if (ui_->IsVisible()) ui_->Toast(message);
    else ui_->Balloon(i18n::Tr("app.name"), message);
}

void Daemon::RequestCopyLog() {
    auto fn = [this] { CopyTextOnUi(logPath_.empty() ? log::Path() : logPath_, "toast.copied"); };
    if (IsUiThread()) fn();
    else PostToUi(fn);
}

void Daemon::RequestOpenLog() {
    auto fn = [this] {
        std::wstring path = logPath_.empty() ? log::Path() : logPath_;
        if (!FileExists(path)) path = Paths::StateDir();
        ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    };
    if (IsUiThread()) fn();
    else PostToUi(fn);
}

void Daemon::RequestQuit() {
    auto fn = [this] {
        quit_.store(true);
        stopRequested_.store(true);
        stateCv_.notify_all();
        if (stopInProgress_.load()) return;  // StopSeatBlocking posts the quit once it finishes.
        const std::string s = StateSnapshot();
        const bool seatAlive = SeatReadyNow() || IsStartingState() || s == "stopping" ||
                               PipeClient::IsAlive(Paths::SeatPipe(channel_), 200);
        if (seatAlive) {
            StopSeatOnUi(false);
            return;
        }
        ShutdownOnUi();
    };
    if (IsUiThread()) fn();
    else PostToUi(fn);
}

void Daemon::RequestSetLanguage(bool zh) {
    auto fn = [this, zh] {
        i18n::Set(zh ? i18n::Lang::Zh : i18n::Lang::En);
        settings_.language = zh ? "zh" : "en";
        std::string err;
        if (!settings_.Save(&err)) log::Warn("daemon: could not save settings: {}", err);
        UpdateUi();
        UpdateTrayAndTitle();
        RefreshDoctorAsync();
    };
    if (IsUiThread()) fn();
    else PostToUi(fn);
}

void Daemon::OnLayout() {
    if (ui_) windowVisible_ = ui_->IsVisible();
    if (!windowVisible_) {
        bool dropControl = false;
        {
            std::lock_guard lock(mu_);
            dropControl = control_;
        }
        if (dropControl) SetControlOnUi(false, false);
    }
    ApplyViewerBoundsOnUi();
    UpdateViewerVisibilityOnUi();
}

// ====================================================================== control protocol

Json Daemon::HandleRequest(const Json& req, PipePeer caller) {
    ++requests_;
    ScopeExit complete([this] { --requests_; });
    if (applying_) return MakeError("AstraDesk is updating", "updating");
    const std::string op = req.str("op");
    const std::string agent = req.str("agent");
    const std::string token = req.str("token");

    // Returns an error envelope when another agent holds the lease, or a null Json when allowed.
    auto leaseBlocked = [&]() -> Json {
        auto holder = leases_.BlockedBy(agent, token, req.boolVal("requireLease"));
        if (!holder) return Json();
        if (holder->empty()) return MakeError(i18n::Tr("lease.notHeld"), "lease_not_held");
        Json extra = Json::object();
        extra["holder"] = *holder;
        return MakeError(i18n::Fmt("err.leaseRequired", *holder), "lease_required", std::move(extra));
    };

    if (op == "seat.bootstrap" || op == "seat.attach") {
        const auto sid = wts::ChildSessionId();
        if (!sid || caller.sessionId != *sid || !caller.SameExecutable())
            return MakeError(i18n::Tr("err.seatNotReady"), "wrong_peer");
        std::lock_guard lock(mu_);
        const bool expected = op == "seat.bootstrap" ? hostStarting_.load() : caller.pid == hostPid_;
        if (*sid != sessionId_ || *sid == wts::CurrentSessionId() || !expected ||
            req.intVal("sessionId") != *sid || req.str("stateDir") != WideToUtf8(Paths::StateDir()) ||
            stopRequested_.load() || shuttingDown_.load()) {
            return MakeError(i18n::Tr("err.seatNotReady"), "seat_not_ready");
        }
        return MakeOk(Json{{"channel", channel_}});
    }
    if (op == "ping") {
        Json r = Json::object();
        r["pong"] = true;
        r["pid"] = static_cast<int64_t>(GetCurrentProcessId());
        r["channel"] = channel_;
        return MakeOk(std::move(r));
    }
    if (op == "status" || op == "seat.status.daemon") {
        auto status = StatusJson();
        RefreshAppsOnDemand();
        if (req.boolVal("probeCapture")) {
            auto& probe = status["captureProbe"];
            if (!status.boolVal("seatReady")) {
                probe = Json{{"ok", false}, {"errorCode", "seat_not_ready"}};
            } else {
                auto reply = ForwardToSeat(OpJson("seat.probe"), 5000);
                auto* result = reply.find("result");
                if (!IsOk(reply) || !result) {
                    probe = Json{{"ok", false}, {"errorCode", reply.str("errorCode", "capture_failed")}};
                } else if (result->intVal("hostPid") != status.intVal("hostPid") ||
                           result->intVal("sessionId") != status.intVal("sessionId") || !SeatReadyNow()) {
                    probe = Json{{"ok", false}, {"errorCode", "seat_changed"}};
                } else {
                    probe = std::move(*result);
                }
            }
        }
        return MakeOk(std::move(status));
    }
    if (op == "doctor") return MakeOk(DoctorJson());
    if (op == "lease.status") return MakeOk(LeaseStatusJson());
    if (op == "apps.status") {
        Json response = QueryApps();
        const auto* result = response.find("result");
        if (!IsOk(response) || !result || !result->intVal("sessionId")) return response;
        Json j = *result;
        j["seat"] = *result; // Keep the nested seat view for existing clients.
        return MakeOk(std::move(j));
    }
    if (op == "seat.identity") {
        if (!SeatReadyNow()) return MakeError(i18n::Tr("err.seatNotReady"), "seat_not_ready");
        return ForwardToSeat(req, 5000);
    }

    if (op == "shutdown") return MakeError(i18n::Fmt("err.unknownOp", op), "unknown_op");
    std::unique_lock gesture(inputOpMu_, std::defer_lock);
    if ((op.starts_with("input.") || op == "desktop.focus" || op == "desktop.window" || op == "desktop.act") && !gesture.try_lock())
        return MakeError(i18n::Tr("err.inputBusy"), "busy");
    // File output includes the default screenshot directory when inline is false.
    const bool writesImage = op == "screenshot" && (!req.str("path").empty() || !req.boolVal("inline", false));
    if (writesImage || IsMutatingSeatOp(op)) {
        if (Json blocked = leaseBlocked(); !blocked.isNull()) return blocked;
    }

    // ---------------------------------------------------------------- seat lifecycle

    if (op == "seat.start") {
        DisplaySpec spec = CurrentSpec();
        if (!ParseDisplay(req, spec)) return BadDisplay(req, spec);
        spec.scale = display::NearestScale(spec.scale);
        const std::string s0 = StateSnapshot();
        if ((s0 == "ready" || s0 == "detached") && !req.boolVal("reuseExisting", true))
            return MakeError(i18n::Tr("err.activeSeat"), "seat_active");
        if (s0 == "ready") return MakeOk(StatusJson());
        if (s0 == "detached") {
            OnUi([this] { ReconnectOnUi(); }, 10000);
        } else if (!IsStartingState()) {
            if (stopInProgress_.load()) return MakeError(i18n::Tr("err.busyStarting"), "busy");
            const bool prompt = req.boolVal("prompt", settings_.signIn && !hostLocked_);
            if (prompt && hostLocked_) return MakeError(i18n::Tr("err.hostLocked"), "host_locked");
            const bool reuse = req.boolVal("reuseExisting", true);
            const bool began = OnUi([this, spec, prompt, reuse] { return BeginStartOnUi(spec, prompt, reuse); }, 10000);
            if (!began) return MakeError(i18n::Tr("err.busyStarting"), "busy");
        }
        const int timeoutMs = TimeoutsFor(req).workMs;
        const uint64_t deadline = NowMs() + static_cast<uint64_t>(timeoutMs);
        for (;;) {
            std::string msg;
            const std::string s = StateSnapshot(&msg);
            if (shuttingDown_ || stopRequested_ || s == "stopping")
                return MakeError(i18n::Tr("err.startCancelled"), "start_cancelled", StatusJson());
            if (s == "ready") return MakeOk(StatusJson());
            if (s == "error" || s == "stopped" || s == "logon-error") {
                const std::string text = msg.empty() ? i18n::Fmt("err.seatFailed", StateLabel(s)) : msg;
                return MakeError(text, s == "logon-error" ? "logon_error" : "start_failed", StatusJson());
            }
            if (NowMs() >= deadline) {
                return MakeError(i18n::Fmt("err.timeout", i18n::Tr("misc.seat")), "timeout", StatusJson());
            }
            std::unique_lock lock(mu_);
            stateCv_.wait_for(lock, std::chrono::milliseconds(100));
        }
    }
    if (op == "seat.stop" || op == "seat.kill") {
        const bool kill = op == "seat.kill" || req.boolVal("kill", false);
        if (StateSnapshot() != "stopped" || stopInProgress_.load() ||
            PipeClient::IsAlive(Paths::SeatPipe(channel_), 200)) {
            if (!OnUi([this, kill] { StopSeatOnUi(kill); return true; }, 10000))
                return MakeError(i18n::Fmt("err.timeout", i18n::Tr("misc.seat")), "timeout", StatusJson());
            const int timeoutMs = TimeoutsFor(req).workMs;
            if (!WaitForState([this] { return !stopInProgress_.load(); }, timeoutMs)) {
                if (shuttingDown_) return MakeError(i18n::Tr("err.exiting"), "shutting_down");
                return MakeError(i18n::Fmt("err.timeout", i18n::Tr("misc.seat")), "timeout", StatusJson());
            }
            std::string error;
            if (StateSnapshot(&error) != "stopped") return MakeError(error, "stop_failed", StatusJson());
        }
        return MakeOk(StatusJson());
    }
    if (op == "seat.reconnect" || op == "reconnect") {
        OnUi([this] { ReconnectOnUi(); }, 10000);
        return MakeOk(StatusJson());
    }
    if (op == "seat.signin" || op == "signin") {
        if (hostLocked_) return MakeError(i18n::Tr("err.hostLocked"), "host_locked");
        OnUi([this] { SignInOnUi(); }, 10000);
        return MakeOk(StatusJson());
    }
    if (op == "seat.show") {
        const bool ok = OnUi(
            [this] {
                if (!ui_) return false;
                ui_->Show();
                windowVisible_.store(true);
                UpdateViewerVisibilityOnUi();
                OnLayout();
                return true;
            },
            5000);
        Json r = Json::object();
        r["shown"] = ok;
        r["visible"] = ok;
        return MakeOk(std::move(r));
    }
    if (op == "seat.hide") {
        OnUi(
            [this] {
                if (!ui_) return;
                ui_->Hide();
                windowVisible_.store(false);
                UpdateViewerVisibilityOnUi();
            },
            5000);
        Json r = Json::object();
        r["shown"] = false;
        r["visible"] = false;
        return MakeOk(std::move(r));
    }
    if (op == "seat.control") {
        bool viewOnly = true;
        if (req.contains("control")) viewOnly = !req.boolVal("control", true);
        else if (req.contains("viewOnly")) viewOnly = req.boolVal("viewOnly", true);
        const bool enabled = !viewOnly;
        if (enabled && hostLocked_) return MakeError(i18n::Tr("err.hostLocked"), "host_locked");
        if (!OnUi([this, enabled] {
                SetControlOnUi(enabled, false);
                std::lock_guard lock(mu_);
                return control_ == enabled;
            }, 5000)) return MakeError(i18n::Tr("err.seatNotReady"), "seat_not_ready");
        Json r = Json::object();
        r["control"] = enabled;
        r["viewOnly"] = viewOnly;
        return MakeOk(std::move(r));
    }
    if (op == "seat.language" || op == "language") {
        const std::string code = req.str("language", req.str("lang"));
        bool zh = false;
        if (auto l = i18n::Parse(code)) zh = *l == i18n::Lang::Zh;
        else return MakeError(i18n::Fmt("err.badArg", code), "bad_arg");
        OnUi([this, zh] { RequestSetLanguage(zh); }, 5000);
        Json r = Json::object();
        r["language"] = i18n::Code(i18n::Current());
        return MakeOk(std::move(r));
    }
    if (op == "seat.recheck" || op == "doctor.refresh") {
        OnUi([this] { RefreshDoctorAsync(); }, 5000);
        return MakeOk(DoctorJson());
    }
    if (op == "quit") {
        OnUi([this] { RequestQuit(); }, 5000);
        Json r = Json::object();
        r["quitting"] = true;
        return MakeOk(std::move(r));
    }

    // ---------------------------------------------------------------- display

    if (op == "display.get" || op == "seat.display") return MakeOk(DisplayJson());
    if (op == "display.set") return HandleDisplaySet(req);

    // ---------------------------------------------------------------- lease

    if (op == "lease") {
        const std::string action = req.str("action", "status");
        if (action == "status") return MakeOk(leases_.Status());
        if (action == "acquire") {
            const int ttl = static_cast<int>(req.intVal("ttlSeconds", lease::LeaseManager::kDefaultTtl));
            const int waitMs = static_cast<int>(req.intVal("waitMs", 0));
            const DWORD clientPid = req.intVal("clientPid", 0) ? caller.pid : 0;
            auto granted = leases_.Acquire(agent, token, ttl, waitMs, clientPid);
            const auto* result = granted.find("result");
            if (result && result->boolVal("granted") && req.boolVal("startSeat", true) &&
                !SeatReadyNow() && !IsStartingState()) {
                const DisplaySpec spec = CurrentSpec();
                const bool prompt = !hostLocked_ && req.boolVal("prompt", settings_.signIn);
                OnUi([this, spec, prompt] { BeginStartOnUi(spec, prompt, true); }, 10000);
            }
            return granted;
        }
        if (action == "renew") {
            const int ttl = static_cast<int>(req.intVal("ttlSeconds", lease::LeaseManager::kDefaultTtl));
            return leases_.Renew(agent, token, ttl);
        }
        if (action == "release") return leases_.Release(agent, token);
        return MakeError(i18n::Fmt("err.badArg", action), "bad_arg");
    }

    // ---------------------------------------------------------------- rendering

    if (op == "rendering.status") {
        Json r = Json::object();
        auto info = rendering::Inspect();
        r["state"] = info.state == rendering::State::Ours      ? "ours"
                     : info.state == rendering::State::Unset ? "unset"
                                                             : "foreign";
        r["value"] = static_cast<int64_t>(info.value);
        r["hasBackup"] = info.hasBackup;
        return MakeOk(std::move(r));
    }
    if (op == "rendering.restore") {
        std::string detail, err;
        if (!rendering::Restore(&detail, &err)) return MakeError(err, "restore_failed");
        Json r = Json::object();
        r["detail"] = detail;
        return MakeOk(std::move(r));
    }

    // ---------------------------------------------------------------- everything else goes to the seat host

    if (!SeatReadyNow()) {
        const std::string s = StateSnapshot();
        if (s == "starting" || s == "connecting" || s == "signing-in" || s == "starting-host" ||
            s == "stopping") {
            return MakeError(i18n::Tr("err.busyStarting"), "seat_not_ready");
        }
        return MakeError(i18n::Tr("err.seatNotReady"), "seat_not_ready");
    }
    return ForwardToSeat(req, TimeoutsFor(req).seatMs);
}

}  // namespace astra::daemon

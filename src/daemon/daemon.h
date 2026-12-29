#pragma once

#include "core/common.h"
#include "core/json.h"
#include "core/pipe.h"
#include "core/settings.h"
#include "update/update.h"
#include "daemon/lease.h"
#include "daemon/continuity.h"

#include <deque>
#include <future>
#include "rdp/viewer.h"

#include <type_traits>

namespace astra::daemon {

/// Command-line overrides for a GUI daemon invocation.
struct DaemonOptions {
    std::string channel;
    bool hidden = false;
    bool minimized = false;
    std::optional<std::string> language;
    std::optional<int> width;
    std::optional<int> height;
    std::optional<int> scale;
    std::optional<bool> signIn;
    std::optional<bool> windowsKeys;
    std::optional<bool> clipboard;
    std::optional<bool> audio;
};

/// One display configuration: pixel size and DPI percentage.
struct DisplaySpec {
    int width = 1920;
    int height = 1080;
    int scale = 100;
    bool operator==(const DisplaySpec& o) const { return width == o.width && height == o.height && scale == o.scale; }
    bool operator!=(const DisplaySpec& o) const { return !(*this == o); }
};

/// The daemon: owns the main window (Direct2D UI + RDP ActiveX viewer), the control
/// pipe, the lease manager and the seat lifecycle state machine. Everything that
/// touches the viewer runs on the UI thread; pipe handlers run on worker threads and
/// marshal through RunOnUi / PostToUi.
class Daemon {
public:
    explicit Daemon(DaemonOptions options);
    ~Daemon();
    Daemon(const Daemon&) = delete;
    Daemon& operator=(const Daemon&) = delete;

    /// Creates the window, starts the control pipe and runs the message loop.
    int Run(HINSTANCE instance);

    // ---- operations callable from the UI thread (and from pipe handlers via RunOnUi) ----
    void RequestStart();
    void RequestStop(bool kill = false);
    void RequestReconnect();
    void RequestSignIn();
    void RequestToggleControl();
    void RequestToggleFullscreen();
    void RequestSetup();
    void RequestRecheck();
    void RequestCopyLog();
    void CopyTextOnUi(const std::wstring& text, const char* successKey);
    void RequestOpenLog();
    void RequestQuit();
    void RequestSetLanguage(bool zh);
    void OnLayout();

    Json HandleRequest(const Json& req, PipePeer caller);

private:
    friend struct astra::selftest::ViewerReplay;
    // ---- UI-thread helpers ----
    void UpdateUi();
    void RefreshDoctorAsync();
    void OnDoctorDone(const Json& report, uint64_t generation);
    void SetState(const std::string& state, const std::string& message);
    void EnsureViewerOnUi();
    bool ConnectViewerOnUi(const DisplaySpec& spec, bool prompt, bool reconnect);
    enum class GraphicsFallback { Off, Requested, Trying };
    bool PreferCompatibleGraphics() const {
        return graphicsFallback_ != GraphicsFallback::Off || settings_.viewer.graphicsCompatibility;
    }
    void DisconnectViewerOnUi();
    void ApplyViewerBoundsOnUi();
    void UpdateViewerVisibilityOnUi();
    void StartSeatOnUi();
    void StopSeatOnUi(bool kill);
    void ReconnectOnUi();
    void ToggleControlOnUi();
    void SetControlOnUi(bool enabled, bool toast);
    void OnViewerConnecting();
    void OnViewerConnected();
    void OnViewerLoginComplete();
    void OnViewerDisconnected(int reason);
    void OnViewerLogonError(int code);
    void OnViewerFatalError(int code);
    void OnViewerRemoteSizeChanged(int w, int h);
    void OnViewerAuthPrompt();
    void OnViewerAutoReconnecting();
    void OnViewerAutoReconnected();
    void CheckViewerConnection(uint64_t now);
    void RecoverViewer(bool sampled, bool verified, bool manual, bool prompt);
    void OnLeaseReleased(const lease::LeaseInfo& info, const std::string& reason);
    void PostQuitOnUi();
    void ShutdownOnUi();
    void UpdateTrayAndTitle();
    void SignInOnUi();
    void CheckSeatHost(bool manual = false, bool prompt = false);
    void OnHostLock(bool locked);
    void OnResume();
    void UpdateSleepRequest();
    void OnTick();
    void CheckUpdates(bool manual = false);
    void TickUpdates(uint64_t now);
    bool installed_ = false;
    bool restartRequested_ = false;
    update::Result update_{update::State::Idle, {}};
    uint64_t nextCheck_ = 0;
    uint64_t applyAt_ = 0;
    std::atomic<bool> applying_{false};
    std::atomic<int> requests_{0};
    void OnDetached(bool displayDriverFailure = false);
    bool Reattach(bool prompt);
    void DrainUiTask();
    bool BeginStartOnUi(const DisplaySpec& spec, bool prompt, bool reuseExisting);
    std::string StopSeatBlocking(bool kill);
    void PollStopOnUi();
    void FinishStopOnUi(const std::string& error);
    rdp::ViewerCallbacks MakeViewerCallbacks();
    bool RunBackground(std::function<void()> fn);
    void RefreshAppsOnDemand();
    Json QueryApps();

    // ---- state helpers ----
    bool IsStartingState() const;
    std::string StateSnapshot(std::string* message = nullptr) const;
    DisplaySpec StartupSpecLocked() const;
    DisplaySpec CurrentSpec() const;
    void SetViewerState(int state);
    Json StatusJson() const;
    Json DoctorJson() const;
    Json LeaseStatusJson() const;
    void BroadcastState();
    bool WaitForState(const std::function<bool()>& pred, int timeoutMs) const;
    void SleepInterruptible(int ms) const;
    void NotifyStateChange();

    // ---- worker-thread helpers ----
    bool IsUiThread() const;
    bool PostToUi(std::function<void()> fn) const;
    mutable std::mutex queueMu_;
    mutable std::deque<std::function<void()>> uiTasks_;
    void RunOnUiSync(std::function<void()> fn, int timeoutMs = 30000) const;
    template <class F>
    auto OnUi(F&& fn, int timeoutMs = 30000) const -> std::invoke_result_t<F>;
    void StartWorker(const DisplaySpec& spec, bool prompt, bool reuseExisting, uint64_t generation);
    bool SaveDisplayOnUi(const DisplaySpec& spec);
    void DisplayWorker(const DisplaySpec& spec, bool persist, Json* result);
    Json ForwardToSeat(const Json& req, int timeoutMs) const;
    Json HandleDisplaySet(const Json& req);
    bool RestoreStartupDisplay(int timeoutMs);
    bool SeatReadyNow() const;
    bool ReadSeatDisplay(DisplaySpec* out, SeatAccess* access = nullptr);
    bool WaitSeatDisplayMatch(const DisplaySpec& target, int timeoutMs, int pollMs, bool requireScale,
                              DisplaySpec* measured);
    bool ApplyDisplayChange(const DisplaySpec& target, int liveWaitMs,
                            std::string* method, DisplaySpec* measured, std::string* error);
    Json DisplayJson() const;

    // ---- state ----
    DaemonOptions options_;
    UniqueHandle activateWindow_;
    UniqueHandle activateProfile_;
    Settings settings_;
    std::string channel_;
    std::wstring logPath_;
    std::string userName_, logPathUtf8_, stateDirUtf8_;

    mutable std::mutex mu_;
    mutable std::condition_variable stateCv_;
    std::string state_ = "stopped";
    std::string message_;
    DWORD sessionId_ = 0;
    DWORD hostPid_ = 0;
    bool control_ = false;
    SeatAccess seatAccess_;  // protected by mu_, updated by the verified heartbeat
    std::atomic<bool> quit_{false};
    std::atomic<bool> stopRequested_{false};
    std::atomic<bool> promptNext_{false};
    std::atomic<bool> promptUsed_{false};
    std::string viewerError_;
    DisplaySpec startupDisplay_;
    DisplaySpec liveDisplay_;
    bool liveDisplayValid_ = false;
    std::atomic<bool> fullscreen_{false};
    std::atomic<bool> windowVisible_{true};
    bool elevated_ = false;
    std::string guardInstalled_;
    std::string trayHintShown_;
    std::atomic<int> viewerState_{0};
    GraphicsFallback graphicsFallback_ = GraphicsFallback::Off;  // UI thread, scoped to this seat
    std::atomic<bool> compatibleGraphicsRequested_{false};
    std::atomic<int> lastExtendedDisconnectReason_{0};
    std::atomic<bool> ignoreDisconnect_{false};
    uint64_t lastAppProbeMs_ = 0;  // guarded by mu_
    Json apps_ = Json::object();  // id -> presence and running flags, guarded by mu_

    // doctor cache (under doctorMu_)
    mutable std::mutex doctorMu_;
    Json doctorJson_ = Json::object();
    bool doctorReady_ = false;
    std::atomic<uint64_t> doctorGen_{0};

    std::atomic<bool> startActive_{false};
    std::atomic<uint64_t> startGen_{0};
    std::atomic<bool> hostStarting_{false};
    std::atomic<bool> stopInProgress_{false};
    std::future<std::string> stopResult_;  // UI thread, also polled if a completion message is lost
    uint64_t stopStartedMs_ = 0;
    std::atomic<bool> logoffAccepted_{false};
    uint64_t lastDoctorCheckMs_ = 0;
    uint64_t lastViewerCheckMs_ = 0;
    uint64_t viewerGeneration_ = 0;  // UI thread only. Reject a heartbeat spanning a connection change.
    DWORD lastSlotId_ = 0;
    bool lastSlotUnknown_ = true;
    bool slotBlockedStart_ = false;
    bool doctorPending_ = false;
    std::atomic<uint32_t> disconnectCount_{0};
    std::atomic<uint32_t> displayDriverFailures_{0};
    std::atomic<uint64_t> lastRecoveryMs_{0};
    std::atomic<uint64_t> detachedSinceMs_{0};
    std::atomic<bool> shuttingDown_{false};
    uint64_t lastHostCheckMs_ = 0;
    uint64_t lastLockCheckMs_ = 0;
    uint64_t lastRefreshMs_ = 0;
    uint64_t missingSinceMs_ = 0;
    bool checkingHost_ = false;
    ViewerRetry retry_;
    std::atomic<bool> hostLocked_{false};
    std::atomic<bool> lockKnown_{false};
    std::atomic<bool> sleepInhibited_{false};
    std::atomic<uint64_t> lastHeartbeatMs_{0};
    std::atomic<uint64_t> lastLockChangeMs_{0};
    std::atomic<uint32_t> reconnectCount_{0};

    // tasks
    mutable std::mutex tasksMu_;
    mutable std::condition_variable tasksCv_;
    int activeTasks_ = 0;

    std::unique_ptr<class Ui> ui_;
    rdp::RdpViewer viewer_;
    lease::LeaseManager leases_;
    PipeServer controlServer_;
    std::jthread startThread_;
    std::jthread hostThread_;
    std::mutex displayMu_;
    std::mutex inputOpMu_;  // do not let a previous writer's gesture outlive lease cleanup
    std::mutex displayOpMu_;  // serializes display-changing operations (display.set, restore)

    std::thread::id uiThreadId_{};
    std::atomic<HWND> hwnd_{nullptr};
    bool viewerCreated_ = false;
    bool viewerVisible_ = false;
    bool closeHintShown_ = false;

    HINSTANCE instance_ = nullptr;
};

}  // namespace astra::daemon

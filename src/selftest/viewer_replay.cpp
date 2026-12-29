#include "selftest/selftest.h"

#include "core/i18n.h"
#include "daemon/daemon.h"

namespace astra::selftest {
namespace {

// A stack-owned, in-memory IDispatch. No ActiveX creation, WTS calls, pipes,
// credential prompts, window messages or desktop sessions during this replay.
class ViewerDouble final : public IDispatch {
public:
    int connection = 1;
    int mutations = 0;
    int extended = 0;
    int extendedReads = 0;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (id != IID_IUnknown && id != IID_IDispatch) return E_NOINTERFACE;
        *out = static_cast<IDispatch*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override { return --refs_; }
    HRESULT STDMETHODCALLTYPE GetTypeInfoCount(UINT*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetTypeInfo(UINT, LCID, ITypeInfo**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetIDsOfNames(REFIID, LPOLESTR* names, UINT count, LCID, DISPID* id) override {
        if (count != 1 || !names || !id || !names[0]) return E_INVALIDARG;
        const std::wstring_view name(names[0]);
        if (name == L"Connected") *id = 1;
        else if (name == L"ExtendedDisconnectReason") *id = 3;
        else if (name == L"Connect" || name == L"Disconnect" || name == L"Server") *id = 2;
        else return DISP_E_UNKNOWNNAME;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Invoke(DISPID id, REFIID, LCID, WORD flags, DISPPARAMS*, VARIANT* out,
                                     EXCEPINFO*, UINT*) override {
        if (id == 2) { ++mutations; return E_UNEXPECTED; }
        if (id == 3 && flags == DISPATCH_PROPERTYGET && out) {
            ++extendedReads;
            if (extended == -1) return E_FAIL;
            if (extended == -2) {
                out->vt = VT_R8;
                out->dblVal = 17.0;
            } else {
                out->vt = VT_I4;
                out->lVal = extended;
            }
            return S_OK;
        }
        if (id != 1 || flags != DISPATCH_PROPERTYGET || !out) return E_INVALIDARG;
        if (connection == -1) return E_FAIL;
        if (connection == -2) return S_OK;  // VT_EMPTY
        out->vt = VT_I2;
        out->iVal = static_cast<SHORT>(connection);
        return S_OK;
    }
private:
    ULONG refs_ = 1;
};

}  // namespace

std::vector<std::string> ViewerReplay::Run() {
    std::vector<std::string> failures;
    auto check = [&](bool passed, const char* name) { if (!passed) failures.emplace_back(name); };
    const auto language = i18n::Current();
    ScopeExit restore([language] { i18n::Set(language); });
    ViewerDouble control;
    daemon::Daemon d({});
    d.uiThreadId_ = std::this_thread::get_id();
    d.state_ = "ready";
    d.sessionId_ = 42;
    d.hostPid_ = 101;
    d.lockKnown_ = d.windowVisible_ = true;
    d.sleepInhibited_ = true;  // No need for the replay to change the thread's power request.
    d.viewerCreated_ = d.viewerVisible_ = true;
    d.viewerState_ = 1;
    d.viewer_.control_.Attach(&control);
    d.viewer_.SetCallbacks(d.MakeViewerCallbacks());
    auto emit = [&](DISPID id) { d.viewer_.HandleEvent(id, nullptr, nullptr); };
    auto sample = [&] { d.seatAccess_ = {true, false, NowMs()}; };
    auto available = [&] { return d.StatusJson().boolVal("desktopAvailable"); };
    emit(3);
    sample();
    check(available(), "replay starts on a healthy child");

    for (const char* op : {"seat.reconnect", "seat.signin", "seat.start"})
        check(d.HandleRequest(Json{{"op", op}}, {}).boolVal("ok"), "existing viewer accepts an idempotent request");
    const auto fresh = d.HandleRequest(Json{{"op", "seat.start"}, {"reuseExisting", false}}, {});
    check(fresh.str("errorCode") == "seat_active", "fresh start refused while seat is active");
    d.control_ = true;
    d.OnHostLock(true);
    d.windowVisible_ = false;
    d.OnLayout();
    check(!d.control_ && !d.viewer_.InputEnabled() && d.viewerVisible_ && available(),
          "lock and hide release control without detaching the viewer");
    for (int invalid : {-2, -1, 9}) {
        control.connection = invalid;
        d.CheckViewerConnection(NowMs());
        check(!available() && d.state_ == "ready" && !d.disconnectCount_, "ambiguous COM state cannot start recovery");
    }
    control.connection = 1;
    d.CheckViewerConnection(NowMs());
    check(available(), "successful COM query restores health");

    LONG decision = -1;
    VARIANT args[3]{}, result{};
    args[0].vt = VT_I4 | VT_BYREF;
    args[0].plVal = &decision;
    DISPPARAMS params{args, nullptr, 3, 0};
    control.connection = 2;
    d.viewer_.HandleEvent(17, &params, &result);
    emit(34);
    check(decision == 0 && result.vt == VT_I4 && result.lVal == 0, "native RDP recovery must continue");
    check(d.state_ == "detached" && d.disconnectCount_ == 1 && !available(), "one loss for paired RDP events");
    d.CheckViewerConnection(NowMs() + 60000);
    d.RecoverViewer(true, true, true, false);
    check(d.retry_.Active() && d.reconnectCount_ == 0, "no second attempt over native recovery");
    control.connection = 1;
    emit(33);
    d.RecoverViewer(true, false, false, false);
    d.RecoverViewer(false, true, false, false);
    check(!available() && d.state_ == "detached", "wait for both matching identity and fresh sample");
    sample();
    d.RecoverViewer(true, true, false, false);
    check(available() && d.hostLocked_ && !d.control_, "resume original child while parent is locked");

    emit(33);  // The lost connection and native recovery both happened between two polls.
    emit(33);
    check(!available() && d.disconnectCount_ == 2 && d.state_ == "detached",
          "an unpaired recovery counts once and invalidates pre-recovery samples");
    sample();
    d.RecoverViewer(true, true, false, false);
    check(available() && d.disconnectCount_ == 2, "fresh identity and heartbeat restore service, not the counter");

    control.connection = 0;
    d.CheckViewerConnection(NowMs());
    emit(4);
    emit(10);
    check(!available() && d.disconnectCount_ == 3 && d.state_ == "detached", "missed then duplicate loss notifications");
    d.RecoverViewer(true, false, true, false);
    d.OnHostLock(false);
    check(!d.control_ && d.sessionId_ == 42 && d.hostPid_ == 101 && !d.reconnectCount_ && !control.mutations,
          "no COM teardown, reconnection or takeover without proof of identity");

    VARIANT reason{};
    reason.vt = VT_I4;
    reason.lVal = 3;
    DISPPARAMS loss{&reason, nullptr, 1, 0};
    auto drop = [&](int extended) {
        control.extended = extended;
        d.viewer_.HandleEvent(4, &loss, nullptr);
    };
    for (int other : {0, 16, -1, -2}) drop(other);
    d.ignoreDisconnect_ = true;
    drop(17);
    d.ignoreDisconnect_ = false;
    d.stopRequested_ = true;
    drop(17);
    d.stopRequested_ = false;
    check(!d.PreferCompatibleGraphics() && d.lastExtendedDisconnectReason_ == 0,
          "ordinary, malformed and intentional disconnects leave graphics alone");
    d.settings_.viewer.graphicsCompatibility = true;
    check(d.PreferCompatibleGraphics(), "explicit graphics preference applies before a driver failure");
    d.settings_.viewer.graphicsCompatibility = false;
    const int reads = control.extendedReads;
    drop(17);
    d.RecoverViewer(true, false, true, false);
    const auto status = d.StatusJson();
    const auto* viewer = status.find("viewer");
    check(d.PreferCompatibleGraphics() && !d.settings_.viewer.graphicsCompatibility && control.extendedReads == reads + 1 &&
              viewer && viewer->intVal("lastExtendedDisconnectReason") == 17 && viewer->str("graphicsRequest") == "default" &&
              !d.reconnectCount_ && !control.mutations,
          "driver failure arms a seat-local fallback and still waits for verified ownership");
    // The fake fails the first Server write. Inspect the options handed to
    // Connect without creating a real control or starting an RDP connection.
    d.liveDisplay_ = {2560, 1440, 125};
    d.liveDisplayValid_ = true;
    d.RecoverViewer(true, true, true, false);
    const auto& opt = d.viewer_.options_;
    const auto retried = d.StatusJson();
    const auto* request = retried.find("viewer");
    check(control.mutations == 1 && d.reconnectCount_ == 1 && opt.graphicsCompatibility &&
              opt.width == 2560 && opt.height == 1440 && opt.scaleFactor == 125 &&
              request && request->str("graphicsRequest") == "compatible" && !d.control_,
          "verified retry requests compatible graphics and preserves the selected display");
    d.RecoverViewer(true, true, true, false);
    check(control.mutations == 2 && !opt.graphicsCompatibility && !d.PreferCompatibleGraphics(),
          "failed compatibility negotiation can return to default graphics");
    drop(17);
    d.RecoverViewer(true, true, true, false);
    control.connection = 1;
    emit(3);
    sample();
    d.RecoverViewer(true, true, false, false);
    check(available() && d.PreferCompatibleGraphics(), "retain compatible graphics after verified recovery");
    const auto previousFailures = d.displayDriverFailures_.load();
    control.connection = 0;
    drop(17);
    drop(17);
    check(d.retry_.CanTry(NowMs(), true, false, 0) && !d.retry_.CanTry(NowMs(), false, false, 0) &&
              d.displayDriverFailures_ == previousFailures + 1 && d.sessionId_ == 42 && !available(),
          "one driver outage permits the next verified heartbeat and is counted once");
    d.detachedSinceMs_ = NowMs() - 740;
    control.connection = 1;
    emit(3);
    sample();
    d.RecoverViewer(true, true, false, false);
    const auto recovered = d.StatusJson();
    const auto* recoveryInfo = recovered.find("viewer");
    check(available() && recoveryInfo && recoveryInfo->intVal("displayDriverFailures") == previousFailures + 1 &&
              recoveryInfo->intVal("lastRecoveryMs") >= 740 && recovered.intVal("disconnectedMs") == 0,
          "report the verified recovery duration, not an ongoing outage");
    control.connection = 0;
    drop(0);
    d.RecoverViewer(true, true, true, false);
    check(opt.graphicsCompatibility && !d.settings_.viewer.graphicsCompatibility,
          "successful fallback survives another loss without changing saved preferences");

    // Inject the worker's future, so a lost completion notification and late
    // ActiveX events can be replayed without issuing a real logoff.
    auto stopping = [&](std::promise<std::string>& result) {
        d.stopInProgress_ = d.stopRequested_ = true;
        d.stopStartedMs_ = NowMs();
        d.stopResult_ = result.get_future();
        d.SetState("stopping", "");
    };
    std::promise<std::string> refused;
    stopping(refused);
    const auto generation = d.viewerGeneration_;
    d.StopSeatOnUi(false);
    d.StopSeatOnUi(true);
    drop(17);
    d.OnTick();
    check(d.StateSnapshot() == "stopping" && d.stopInProgress_ && d.viewerGeneration_ == generation &&
              d.sessionId_ == 42 && d.hostPid_ == 101,
          "additional stops and disconnects leave a pending stop untouched");
    refused.set_value("refused");
    d.OnTick();
    check(!d.stopInProgress_ && !d.stopRequested_ && !d.stopResult_.valid() &&
              d.StateSnapshot() == "detached" && d.sessionId_ == 42 && d.hostPid_ == 101,
          "a refused logoff retains the tracked seat");
    std::promise<std::string> complete;
    stopping(complete);
    d.stopStartedMs_ -= 16200;
    d.logoffAccepted_ = true;
    const auto stoppingStatus = d.StatusJson();
    const auto* progress = stoppingStatus.find("stop");
    check(progress && progress->boolVal("logoffAccepted") && progress->intVal("elapsedMs") >= 16200 &&
              !stoppingStatus.boolVal("desktopAvailable"), "clients can distinguish an accepted logoff from a stalled UI");
    complete.set_value("");
    d.OnTick();
    d.PollStopOnUi();
    check(d.StateSnapshot() == "stopped" && !d.stopInProgress_ && !d.stopRequested_ &&
              !d.stopResult_.valid() && !d.sessionId_ && !d.hostPid_ && !d.liveDisplayValid_ && !d.control_ &&
              !d.StatusJson().contains("stop"),
          "timer finalizes a stop once even if the worker notification arrives late");

    // Exercise the real worker twice without a target session or HWND. A new
    // attempt must reset the old flags and cannot depend on PostMessage.
    daemon::Daemon empty({});
    empty.uiThreadId_ = std::this_thread::get_id();
    for (int round = 0; round < 2; ++round) {
        empty.logoffAccepted_ = true;
        empty.state_ = "starting";
        empty.RequestStop();
        const auto gen = empty.startGen_.load();
        for (int i = 0; i < 12; ++i) empty.RequestStop();
        if (empty.stopInProgress_) empty.RequestStart();
        const auto pending = empty.StatusJson();
        const auto* stop = pending.find("stop");
        check(stop && !stop->boolVal("logoffAccepted", true) && empty.startGen_ == gen &&
                  empty.stopInProgress_ && !empty.startActive_, "one stop owns the worker across repeated clicks");
        if (!empty.stopResult_.valid() ||
            empty.stopResult_.wait_for(std::chrono::seconds(5)) != std::future_status::ready) {
            check(false, "stop worker must publish a result without a window");
            break;
        }
        empty.PollStopOnUi();
        check(!empty.stopInProgress_ && !empty.stopRequested_ && empty.StateSnapshot() == "stopped" &&
                  !empty.stopResult_.valid(), "the next stop can start after the prior worker completed");
    }
    // Model an RPC that joined an existing start as the UI began cancelling.
    empty.state_ = "starting";
    empty.stopRequested_ = true;
    auto cancelled = empty.HandleRequest(Json{{"op", "seat.start"}, {"timeoutMs", 1000}}, {});
    check(cancelled.str("errorCode") == "start_cancelled", "interrupted starts do not consume the RPC timeout");
    empty.shuttingDown_ = true;
    int polls = 0;
    check(!empty.WaitForState([&] { ++polls; return false; }, 1000) && !polls,
          "RPC workers stop waiting for UI completion at shutdown");
    return failures;
}

}  // namespace astra::selftest

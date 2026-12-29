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
        else if (name == L"Connect" || name == L"Disconnect" || name == L"Server") *id = 2;
        else return DISP_E_UNKNOWNNAME;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Invoke(DISPID id, REFIID, LCID, WORD flags, DISPPARAMS*, VARIANT* out,
                                     EXCEPINFO*, UINT*) override {
        if (id == 2) { ++mutations; return E_UNEXPECTED; }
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
    return failures;
}

}  // namespace astra::selftest

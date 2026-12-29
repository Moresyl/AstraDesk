#include "rdp/viewer.h"

#include "core/i18n.h"
#include "core/log.h"
#include "core/preconditions.h"
#include "rdp/pointer_guard.h"

#include <ocidl.h>
#include <ole2.h>
#include <oleauto.h>

namespace astra::rdp {

namespace {

constexpr wchar_t kControlClsid[] = L"{A0C63C30-F08D-4AB4-907C-34905D770C7D}";

constexpr GUID kIID_IMsRdpExtendedSettings = {0x302D8188, 0x0052, 0x4807,
                                              {0x80, 0x6A, 0x36, 0x2B, 0x62, 0x8F, 0x9A, 0xC5}};
constexpr GUID kIID_IMsRdpCredentialPrompt = {0x4F6996D5, 0xD7B1, 0x412C,
                                              {0xB0, 0xFF, 0x06, 0x37, 0x18, 0x56, 0x69, 0x07}};
constexpr GUID kDIID_IMsTscAxEvents = {0x336D5562, 0xEFA8, 0x482E, {0x8C, 0xB3, 0xC5, 0xC0, 0xFC, 0x7A, 0x7D, 0xB6}};

// IMsRdpExtendedSettings exposes put_Property followed by get_Property after IUnknown.
struct IMsRdpExtendedSettings : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE SetProperty(BSTR propertyName, VARIANT* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetProperty(BSTR propertyName, VARIANT* value) = 0;
};

using AtlAxWinInitFn = BOOL(WINAPI*)();
using AtlAxGetControlFn = HRESULT(WINAPI*)(HWND, IUnknown**);

std::once_flag g_atlOnce;
bool g_atlOk = false;
AtlAxWinInitFn g_atlInit = nullptr;
AtlAxGetControlFn g_atlGetControl = nullptr;

bool EnsureAtl() {
    std::call_once(g_atlOnce, [] {
        HMODULE atl = LoadLibraryW(L"atl.dll");
        if (!atl) {
            log::Error("viewer: atl.dll is not available: {}", WinErrorUtf8(GetLastError()));
            return;
        }
        g_atlInit = reinterpret_cast<AtlAxWinInitFn>(reinterpret_cast<void*>(GetProcAddress(atl, "AtlAxWinInit")));
        g_atlGetControl =
            reinterpret_cast<AtlAxGetControlFn>(reinterpret_cast<void*>(GetProcAddress(atl, "AtlAxGetControl")));
        if (!g_atlInit || !g_atlGetControl) {
            log::Error("viewer: atl.dll does not export the ActiveX hosting entry points");
            return;
        }
        if (!g_atlInit()) {
            log::Error("viewer: AtlAxWinInit failed");
            return;
        }
        g_atlOk = true;
    });
    return g_atlOk;
}

// ---------------------------------------------------------------- IDispatch helpers

std::wstring BstrToWString(BSTR b) {
    if (!b) return {};
    return std::wstring(b, SysStringLen(b));
}

int VariantInt(const VARIANT& v) {
    switch (v.vt) {
        case VT_I4: return static_cast<int>(v.lVal);
        case VT_INT: return v.intVal;
        case VT_UI4: return static_cast<int>(v.ulVal);
        case VT_UINT: return static_cast<int>(v.uintVal);
        case VT_I2: return static_cast<int>(v.iVal);
        case VT_UI2: return static_cast<int>(v.uiVal);
        case VT_BOOL: return v.boolVal == VARIANT_FALSE ? 0 : 1;
        case VT_I8: return static_cast<int>(v.llVal);
        case VT_UI8: return static_cast<int>(v.ullVal);
        case VT_R8: return static_cast<int>(v.dblVal);
        default: return 0;
    }
}

HRESULT DispId(IDispatch* d, const wchar_t* name, DISPID& id) {
    if (!d) return E_POINTER;
    LPOLESTR nm = const_cast<LPOLESTR>(name);
    id = 0;
    return d->GetIDsOfNames(IID_NULL, &nm, 1, LOCALE_USER_DEFAULT, &id);
}

HRESULT PutVariant(IDispatch* d, const wchar_t* name, VARIANT* value) {
    DISPID id = 0;
    HRESULT hr = DispId(d, name, id);
    if (FAILED(hr)) return hr;
    DISPPARAMS dp{};
    dp.rgvarg = value;
    dp.cArgs = 1;
    DISPID putId = DISPID_PROPERTYPUT;
    dp.rgdispidNamedArgs = &putId;
    dp.cNamedArgs = 1;
    return d->Invoke(id, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_PROPERTYPUT, &dp, nullptr, nullptr, nullptr);
}

HRESULT GetProp(IDispatch* d, const wchar_t* name, VARIANT* out) {
    VariantInit(out);
    DISPID id = 0;
    HRESULT hr = DispId(d, name, id);
    if (FAILED(hr)) return hr;
    DISPPARAMS dp{};
    return d->Invoke(id, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_PROPERTYGET, &dp, out, nullptr, nullptr);
}

HRESULT CallMethod(IDispatch* d, const wchar_t* name, VARIANT* argsReversed, UINT count, VARIANT* out) {
    VARIANT local;
    if (!out) {
        VariantInit(&local);
        out = &local;
    }
    VariantInit(out);
    DISPID id = 0;
    HRESULT hr = DispId(d, name, id);
    if (FAILED(hr)) return hr;
    DISPPARAMS dp{};
    dp.rgvarg = argsReversed;
    dp.cArgs = count;
    return d->Invoke(id, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_METHOD | DISPATCH_PROPERTYGET, &dp, out, nullptr,
                     nullptr);
}

HRESULT PutStr(IDispatch* d, const wchar_t* name, const std::wstring& s) {
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_BSTR;
    v.bstrVal = SysAllocStringLen(s.data(), static_cast<UINT>(s.size()));
    if (!v.bstrVal) return E_OUTOFMEMORY;
    HRESULT hr = PutVariant(d, name, &v);
    VariantClear(&v);
    return hr;
}

HRESULT PutBool(IDispatch* d, const wchar_t* name, bool b) {
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_BOOL;
    v.boolVal = b ? VARIANT_TRUE : VARIANT_FALSE;
    return PutVariant(d, name, &v);
}

HRESULT PutI4(IDispatch* d, const wchar_t* name, int i) {
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_I4;
    v.lVal = i;
    return PutVariant(d, name, &v);
}

HRESULT PutUI4(IDispatch* d, const wchar_t* name, unsigned u) {
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_UI4;
    v.ulVal = u;
    return PutVariant(d, name, &v);
}

void TryPutBool(IDispatch* d, const wchar_t* name, bool b) {
    HRESULT hr = PutBool(d, name, b);
    if (FAILED(hr)) log::Debug("viewer: optional property {} not accepted (0x{:08x})", WideToUtf8(name), (unsigned)hr);
}

void TryPutI4(IDispatch* d, const wchar_t* name, int i) {
    HRESULT hr = PutI4(d, name, i);
    if (FAILED(hr)) log::Debug("viewer: optional property {} not accepted (0x{:08x})", WideToUtf8(name), (unsigned)hr);
}

ComPtr<IDispatch> TakeDispatch(VARIANT& v) {
    if (v.vt != VT_DISPATCH || !v.pdispVal) return {};
    IDispatch* p = v.pdispVal;
    VariantInit(&v);  // ownership moved
    ComPtr<IDispatch> out;
    out.Attach(p);
    return out;
}

// RDP prompt setters use fixed COM slots, including the three IUnknown methods.
constexpr int kSlotSetPromptForCredentials = 3 + 16;                 // 19
constexpr int kSlotSetAllowCredentialSaving = 3 + 16 + 2 + 24;       // 45
constexpr int kSlotSetPromptForCredsOnClient = 3 + 16 + 2 + 24 + 2;  // 47
constexpr int kSlotSetAllowPromptingForCredentials = 3 + 16 + 2 + 24 + 2 + 2 + 14;  // 63

using VariantBoolSetterFn = HRESULT(STDMETHODCALLTYPE*)(void*, VARIANT_BOOL);

void CallPromptSetter(void* prompt, int slot, bool enabled) {
    void** vtbl = *reinterpret_cast<void***>(prompt);
    auto fn = reinterpret_cast<VariantBoolSetterFn>(vtbl[slot]);
    if (!fn) return;
    fn(prompt, enabled ? VARIANT_TRUE : VARIANT_FALSE);
}

void ConfigureCredentialPrompt(IUnknown* control, bool enabled) {
    void* prompt = nullptr;
    if (FAILED(control->QueryInterface(kIID_IMsRdpCredentialPrompt, &prompt)) || !prompt) return;
    try {
        // Unattended starts must not open authentication dialogs on the parent desktop.
        // Never retrieve or store the password here.
        CallPromptSetter(prompt, kSlotSetAllowCredentialSaving, false);
        CallPromptSetter(prompt, kSlotSetAllowPromptingForCredentials, enabled);
        CallPromptSetter(prompt, kSlotSetPromptForCredsOnClient, enabled);
        CallPromptSetter(prompt, kSlotSetPromptForCredentials, enabled);
    } catch (...) {
    }
    static_cast<IUnknown*>(prompt)->Release();
}

// ---------------------------------------------------------------- event sink

class EventSink final : public IDispatch {
public:
    using Handler = std::function<void(DISPID, DISPPARAMS*, VARIANT*)>;
    explicit EventSink(Handler handler) : handler_(std::move(handler)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        // The control's connection point queries the sink for the outgoing dispinterface
        // (DIID_IMsTscAxEvents) before it will advise it, so accept that IID as well as
        // plain IDispatch/IUnknown.
        if (riid == IID_IUnknown || riid == IID_IDispatch || riid == kDIID_IMsTscAxEvents) {
            *ppv = static_cast<IDispatch*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return refs_.fetch_add(1) + 1; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG n = refs_.fetch_sub(1) - 1;
        if (n == 0) delete this;
        return n;
    }
    HRESULT STDMETHODCALLTYPE GetTypeInfoCount(UINT* pct) override {
        if (pct) *pct = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetTypeInfo(UINT, LCID, ITypeInfo** info) override {
        if (info) *info = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetIDsOfNames(REFIID, LPOLESTR*, UINT, LCID, DISPID*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Invoke(DISPID dispIdMember, REFIID, LCID, WORD, DISPPARAMS* params, VARIANT* result,
                                     EXCEPINFO*, UINT*) override {
        try {
            if (handler_) handler_(dispIdMember, params, result);
        } catch (...) {
        }
        return S_OK;
    }

private:
    std::atomic<ULONG> refs_{1};
    Handler handler_;
};

const char* ExtendedKey(int extended) {
    switch (extended) {
        case 15: return "rdp.ext.15";
        case 16: return "rdp.ext.16";
        case kDisplayDriverFailure: return "rdp.ext.17";
        case 18: return "rdp.ext.18";
        case 23: return "rdp.ext.23";
        case 24: return "rdp.ext.24";
        default: return nullptr;
    }
}

std::string ExplainReason(int reason) {
    const char* key = nullptr;
    switch (reason) {
        case 0: key = "rdp.reason.0"; break;
        case 1: key = "rdp.reason.1"; break;
        case 2: key = "rdp.reason.2"; break;
        case 3: key = "rdp.reason.3"; break;
        case 260: key = "rdp.reason.260"; break;
        case 264: key = "rdp.reason.264"; break;
        case 516:
        case 520: key = "rdp.reason.516"; break;
        case 1030: key = "rdp.reason.1030"; break;
        case 1032: key = "rdp.reason.1032"; break;
        case 1800: key = "rdp.reason.1800"; break;
        case 2055: key = "rdp.reason.2055"; break;
        case 2056: key = "rdp.reason.2056"; break;
        case 3591: key = "rdp.reason.3591"; break;
        default: return i18n::Fmt("rdp.reason.other", reason);
    }
    return i18n::Tr(key);
}

std::string CleanDescription(std::string s) {
    std::string out;
    bool prevSpace = false;
    for (char c : s) {
        if (c == '\r' || c == '\n' || c == '\t') c = ' ';
        if (c == ' ') {
            if (!out.empty() && !prevSpace) out.push_back(' ');
            prevSpace = true;
        } else {
            out.push_back(c);
            prevSpace = false;
        }
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

BOOL CALLBACK EnableChildProc(HWND child, LPARAM enable) {
    EnableWindow(child, enable ? TRUE : FALSE);
    return TRUE;
}

}  // namespace

// ---------------------------------------------------------------- RdpViewer

RdpViewer::RdpViewer() = default;

RdpViewer::~RdpViewer() { Destroy(); }

bool RdpViewer::Create(HWND parent, int x, int y, int w, int h, std::string* error) {
    if (control_) return true;
    auto fail = [&](const std::string& msg) {
        if (error) *error = msg;
        log::Error("viewer: {}", msg);
        return false;
    };
    if (!parent || !IsWindow(parent)) return fail("viewer: parent window is not valid");
    if (!EnsureAtl()) return fail(i18n::Tr("rdp.err.noAtl"));
    parent_ = parent;
    HINSTANCE inst = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(parent, GWLP_HINSTANCE));
    if (!inst) inst = GetModuleHandleW(nullptr);
    host_ = CreateWindowExW(0, L"AtlAxWin", kControlClsid, WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, x, y, w, h,
                            parent, nullptr, inst, nullptr);
    if (!host_) return fail(std::format("viewer: AtlAxWin creation failed: {}", WinErrorUtf8(GetLastError())));

    ComPtr<IUnknown> unk;
    HRESULT hr = g_atlGetControl(host_, unk.put());
    if (FAILED(hr) || !unk) {
        DestroyWindow(host_);
        host_ = nullptr;
        return fail(i18n::Tr("rdp.err.create"));
    }
    unk.As(control_);
    if (!control_) {
        DestroyWindow(host_);
        host_ = nullptr;
        return fail(i18n::Tr("rdp.err.create"));
    }
    controlHwnd_ = GetWindow(host_, GW_CHILD);
    if (!controlHwnd_) controlHwnd_ = host_;

    // mstscax.dll is loaded now; patch its SetCursorPos import before any connection.
    guard::Track(host_, inputEnabled_);
    guard::Install();

    ComPtr<IConnectionPointContainer> cpc;
    HRESULT hrCpc = unk.As(cpc);
    if (FAILED(hrCpc) || !cpc) {
        log::Warn("viewer: control has no IConnectionPointContainer (0x{:08x})", static_cast<unsigned>(hrCpc));
    } else {
        ComPtr<IConnectionPoint> cp;
        HRESULT hrFind = cpc->FindConnectionPoint(kDIID_IMsTscAxEvents, cp.put());
        if (FAILED(hrFind) || !cp) {
            log::Warn("viewer: event connection point DIID_IMsTscAxEvents not found (0x{:08x})",
                      static_cast<unsigned>(hrFind));
        } else {
            auto* sink = new EventSink([this](DISPID id, DISPPARAMS* params, VARIANT* result) {
                HandleEvent(id, params, result);
            });
            DWORD cookie = 0;
            HRESULT hrAdv = cp->Advise(sink, &cookie);
            if (SUCCEEDED(hrAdv)) {
                connectionPoint_ = cp;
                cookie_ = cookie;
                sink_ = sink;
                log::Debug("viewer: subscribed to Remote Desktop control events (cookie={})", cookie);
            } else {
                sink->Release();
                log::Warn("viewer: could not subscribe to Remote Desktop control events (0x{:08x})",
                          static_cast<unsigned>(hrAdv));
            }
        }
    }

    // New viewers start view-only: the user has not taken control yet.
    EnableWindow(host_, inputEnabled_ ? TRUE : FALSE);
    EnumChildWindows(host_, EnableChildProc, inputEnabled_ ? 1 : 0);
    return true;
}

void RdpViewer::Destroy() {
    if (connectionPoint_ && cookie_ != 0) {
        connectionPoint_->Unadvise(cookie_);
        cookie_ = 0;
    }
    connectionPoint_.Reset();
    if (sink_) {
        sink_->Release();
        sink_ = nullptr;
    }
    if (host_) {
        guard::Untrack(host_);
        DestroyWindow(host_);
        host_ = nullptr;
    }
    control_.Reset();
    controlHwnd_ = nullptr;
    parent_ = nullptr;
    loginCompleted_ = false;
}

void RdpViewer::SetBounds(int x, int y, int w, int h) {
    if (!host_) return;
    SetWindowPos(host_, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    HWND child = GetWindow(host_, GW_CHILD);
    if (!child) child = controlHwnd_;
    if (child && child != host_) MoveWindow(child, 0, 0, w, h, TRUE);
}

void RdpViewer::Show(bool show) {
    if (!host_) return;
    ShowWindow(host_, show ? SW_SHOWNA : SW_HIDE);
}

bool RdpViewer::IsVisible() const { return host_ && IsWindowVisible(host_); }

int RdpViewer::ConnectionState() const {
    if (!control_) return 0;
    try {
        VARIANT v;
        if (FAILED(GetProp(control_.Get(), L"Connected", &v))) return -1;
        // Only the documented integer states are authoritative. In particular
        // VT_EMPTY and invalid values do not prove that RDP has disconnected.
        const int state = (v.vt == VT_I2 || v.vt == VT_I4 || v.vt == VT_INT) ? VariantInt(v) : -1;
        VariantClear(&v);
        return state >= 0 && state <= 2 ? state : -1;
    } catch (...) {
        return -1;
    }
}

bool RdpViewer::Connect(const ViewerOptions& options, std::string* error) {
    auto fail = [&](const std::string& msg) {
        if (error) *error = msg;
        log::Error("viewer: {}", msg);
        return false;
    };
    if (!control_) return fail(i18n::Tr("rdp.err.notCreated"));
    if (ConnectionState() != 0) return fail(i18n::Tr("rdp.err.busy"));
    loginCompleted_ = false;
    options_ = options;
    IDispatch* d = control_.Get();

    HRESULT hr = PutStr(d, L"Server", L"localhost");
    if (FAILED(hr)) return fail(i18n::Fmt("rdp.err.connect", WideToUtf8(HResultText(hr))));
    const int width = std::clamp(options.width, 640, 8192);
    const int height = std::clamp(options.height, 480, 8192);
    PutI4(d, L"DesktopWidth", width);
    PutI4(d, L"DesktopHeight", height);
    TryPutI4(d, L"ColorDepth", 32);
    PutStr(d, L"ConnectingText", i18n::WTr("rdp.connectingText"));
    PutStr(d, L"DisconnectedText", i18n::WTr("rdp.disconnectedText"));

    VARIANT advVar;
    hr = GetProp(d, L"AdvancedSettings9", &advVar);
    ComPtr<IDispatch> adv = SUCCEEDED(hr) ? TakeDispatch(advVar) : ComPtr<IDispatch>();
    VariantClear(&advVar);
    if (!adv) return fail(i18n::Tr("rdp.err.advanced"));

    // Child-session mode supplies the existing interactive identity itself; CredSSP is required.
    hr = PutBool(adv.Get(), L"EnableCredSspSupport", true);
    if (FAILED(hr)) return fail(i18n::Fmt("rdp.err.connect", "EnableCredSspSupport"));
    TryPutI4(adv.Get(), L"AuthenticationLevel", 0);
    TryPutI4(adv.Get(), L"RDPPort", precond::RdpPort());
    TryPutBool(adv.Get(), L"SmartSizing", options.smartSizing);
    TryPutBool(adv.Get(), L"DisplayConnectionBar", false);
    TryPutBool(adv.Get(), L"PinConnectionBar", false);
    TryPutI4(adv.Get(), L"ContainerHandledFullScreen", 1);
    if (FAILED(PutI4(adv.Get(), L"keepAliveInterval", 15000))) {
        log::Warn("viewer: 15s keep-alive unavailable, trying 60s");
        TryPutI4(adv.Get(), L"keepAliveInterval", 60000);
    }
    TryPutBool(adv.Get(), L"EnableAutoReconnect", true);
    TryPutI4(adv.Get(), L"MaxReconnectAttempts", 20);
    TryPutI4(adv.Get(), L"Compress", 0);
    TryPutI4(adv.Get(), L"EnableWindowsKey", 1);
    TryPutBool(adv.Get(), L"GrabFocusOnConnect", false);
    // Isolation defaults: no clipboard, drives, printers, ports or smart cards unless asked.
    TryPutBool(adv.Get(), L"RedirectClipboard", options.shareClipboard);
    TryPutBool(adv.Get(), L"RedirectDrives", false);
    TryPutBool(adv.Get(), L"RedirectPrinters", false);
    TryPutBool(adv.Get(), L"RedirectPorts", false);
    TryPutBool(adv.Get(), L"RedirectSmartCards", false);
    // Audio capture mirrors the seat's output mix, never the user's microphone.
    TryPutBool(adv.Get(), L"AudioCaptureRedirectionMode", false);

    VARIANT secVar;
    hr = GetProp(d, L"SecuredSettings2", &secVar);
    ComPtr<IDispatch> sec = SUCCEEDED(hr) ? TakeDispatch(secVar) : ComPtr<IDispatch>();
    VariantClear(&secVar);
    if (!sec) return fail(i18n::Tr("rdp.err.secured"));
    TryPutI4(sec.Get(), L"KeyboardHookMode", options.captureWindowsKeys ? 1 : 2);
    TryPutI4(sec.Get(), L"AudioRedirectionMode", options.audio ? 0 : 2);

    ComPtr<IMsRdpExtendedSettings> ext;
    if (FAILED(control_->QueryInterface(kIID_IMsRdpExtendedSettings, reinterpret_cast<void**>(ext.put()))) || !ext)
        return fail(i18n::Tr("rdp.err.extSettings"));
    auto setExt = [&](const wchar_t* name, VARIANT* v) -> HRESULT {
        BSTR n = SysAllocString(name);
        if (!n) return E_OUTOFMEMORY;
        HRESULT r = ext->SetProperty(n, v);
        SysFreeString(n);
        return r;
    };
    auto extBool = [&](const wchar_t* name, bool b) {
        VARIANT v;
        VariantInit(&v);
        v.vt = VT_BOOL;
        v.boolVal = b ? VARIANT_TRUE : VARIANT_FALSE;
        return setExt(name, &v);
    };
    auto extUI4 = [&](const wchar_t* name, unsigned u) {
        VARIANT v;
        VariantInit(&v);
        v.vt = VT_UI4;
        v.ulVal = u;
        setExt(name, &v);
    };
    extBool(L"ConnectToChildSession", true);
    {
        BSTR n = SysAllocString(L"ConnectToChildSession");
        VARIANT out;
        VariantInit(&out);
        HRESULT rh = ext->GetProperty(n, &out);
        SysFreeString(n);
        bool enabled = SUCCEEDED(rh) && out.vt == VT_BOOL && out.boolVal != VARIANT_FALSE;
        VariantClear(&out);
        if (!enabled) return fail(i18n::Tr("rdp.err.childMode"));
    }
    // This connection is always local. Ask Windows to share the frame buffer
    // between sessions and avoid GPU decoding in the viewer after a display
    // driver failure. Neither property changes how apps in the seat render.
    // Reset both on reuse. Acceptance does not guarantee negotiation by RDP.
    const bool compatible = options.graphicsCompatibility;
    const HRESULT decode = extBool(L"EnableHardwareMode", !compatible);
    const HRESULT shared = extBool(L"EnableFrameBufferRedirection", compatible);
    if (FAILED(decode) || FAILED(shared)) {
        log::Warn("viewer: optional graphics request rejected (hardware=0x{:08x}, sharedFrames=0x{:08x})",
                  static_cast<unsigned>(decode), static_cast<unsigned>(shared));
    }
    ConfigureCredentialPrompt(control_.Get(), options.promptForCredentials);
    if (options.scaleFactor.has_value()) {
        // Set on every connection that names a scale, 100% included.
        extUI4(L"DesktopScaleFactor", static_cast<unsigned>(std::clamp(*options.scaleFactor, 100, 500)));
        extUI4(L"DeviceScaleFactor", 100u);
    }

    // A hidden or disabled RDP control can still move the real pointer. Never connect
    // unless the isolation gate has been installed successfully.
    if (!guard::Install()) return fail(i18n::Tr("rdp.err.guard"));
    log::Info("viewer: connecting to a child session at {}x{}{}", width, height,
              options.scaleFactor ? std::format(", {}% scaling", *options.scaleFactor) : std::string());
    VARIANT result;
    hr = CallMethod(d, L"Connect", nullptr, 0, &result);
    VariantClear(&result);
    if (FAILED(hr)) return fail(i18n::Fmt("rdp.err.connect", WideToUtf8(HResultText(hr))));
    return true;
}

void RdpViewer::Disconnect() {
    if (!control_ || ConnectionState() == 0) return;
    try {
        VARIANT result;
        HRESULT hr = CallMethod(control_.Get(), L"Disconnect", nullptr, 0, &result);
        VariantClear(&result);
        if (FAILED(hr)) log::Warn("viewer: Disconnect failed: {}", WideToUtf8(HResultText(hr)));
    } catch (...) {
    }
}

void RdpViewer::SetInputEnabled(bool enabled) {
    inputEnabled_ = enabled;
    if (!host_) return;
    EnableWindow(host_, enabled ? TRUE : FALSE);
    EnumChildWindows(host_, EnableChildProc, enabled ? 1 : 0);
    guard::Track(host_, enabled);
}

bool RdpViewer::UpdateDisplay(int width, int height, int scale, std::string* error) {
    auto fail = [&](const std::string& msg) {
        if (error) *error = msg;
        return false;
    };
    if (!control_) return fail(i18n::Tr("rdp.err.notCreated"));
    if (ConnectionState() != 1) return fail(i18n::Tr("rdp.err.notConnected"));
    scale = std::clamp(scale, 100, 500);
    const unsigned mmW = static_cast<unsigned>(std::llround(width * 2540.0 / (96.0 * scale)));
    const unsigned mmH = static_cast<unsigned>(std::llround(height * 2540.0 / (96.0 * scale)));
    // DISPPARAMS takes arguments in reverse order: last argument first.
    VARIANT args[7];
    for (auto& a : args) VariantInit(&a);
    args[0].vt = VT_UI4;
    args[0].ulVal = 100u;  // device scale factor
    args[1].vt = VT_UI4;
    args[1].ulVal = static_cast<ULONG>(scale);
    args[2].vt = VT_UI4;
    args[2].ulVal = 0u;  // orientation
    args[3].vt = VT_UI4;
    args[3].ulVal = mmH;
    args[4].vt = VT_UI4;
    args[4].ulVal = mmW;
    args[5].vt = VT_UI4;
    args[5].ulVal = static_cast<ULONG>(height);
    args[6].vt = VT_UI4;
    args[6].ulVal = static_cast<ULONG>(width);
    VARIANT result;
    HRESULT hr = CallMethod(control_.Get(), L"UpdateSessionDisplaySettings", args, 7, &result);
    VariantClear(&result);
    if (FAILED(hr)) return fail(i18n::Fmt("rdp.err.updateDisplay", WideToUtf8(HResultText(hr))));
    return true;
}

int RdpViewer::ExtendedDisconnectReason() const {
    if (!control_) return 0;
    VARIANT v;
    const HRESULT hr = GetProp(control_.Get(), L"ExtendedDisconnectReason", &v);
    // Accept only integer reason codes from a successful property read.
    const bool numeric = v.vt == VT_I4 || v.vt == VT_INT || v.vt == VT_I2 ||
                         v.vt == VT_UI4 || v.vt == VT_UINT || v.vt == VT_UI2;
    const int extended = hr == S_OK && numeric ? VariantInt(v) : 0;
    VariantClear(&v);
    return extended;
}

std::string RdpViewer::DescribeDisconnect(int reason, int extended) const {
    if (control_) {
        try {
            if (const char* key = ExtendedKey(extended)) return i18n::Fmt("rdp.withExtended", i18n::Tr(key), extended);
            VARIANT args[2];
            VariantInit(&args[0]);
            VariantInit(&args[1]);
            args[0].vt = VT_I4;
            args[0].lVal = extended;  // second parameter
            args[1].vt = VT_I4;
            args[1].lVal = reason;  // first parameter
            VARIANT result;
            if (SUCCEEDED(CallMethod(control_.Get(), L"GetErrorDescription", args, 2, &result))) {
                std::string desc;
                if (result.vt == VT_BSTR && result.bstrVal) desc = CleanDescription(WideToUtf8(BstrToWString(result.bstrVal)));
                VariantClear(&result);
                if (!desc.empty()) return i18n::Fmt("rdp.withExtended", desc, extended);
            }
        } catch (...) {
        }
    }
    std::string base = ExplainReason(reason);
    if (extended != 0) return i18n::Fmt("rdp.withExtended", base, extended);
    return base;
}

void RdpViewer::SetCallbacks(ViewerCallbacks callbacks) { callbacks_ = std::move(callbacks); }

void RdpViewer::HandleEvent(DISPID dispId, DISPPARAMS* params, VARIANT* result) {
    auto argInt = [&](UINT indexFromLast) -> int {
        if (!params || indexFromLast >= params->cArgs || !params->rgvarg) return 0;
        return VariantInt(params->rgvarg[indexFromLast]);
    };
    auto argStr = [&](UINT indexFromLast) -> std::wstring {
        if (!params || indexFromLast >= params->cArgs || !params->rgvarg) return {};
        const VARIANT& v = params->rgvarg[indexFromLast];
        if (v.vt == VT_BSTR && v.bstrVal) return BstrToWString(v.bstrVal);
        return {};
    };
    auto setBoolResult = [&](bool b) {
        if (!result) return;
        VariantInit(result);
        result->vt = VT_BOOL;
        result->boolVal = b ? VARIANT_TRUE : VARIANT_FALSE;
    };
    switch (dispId) {
        case 1:  // OnConnecting
            loginCompleted_ = false;
            if (callbacks_.onConnecting) callbacks_.onConnecting();
            break;
        case 2:  // OnConnected
            if (callbacks_.onConnected) callbacks_.onConnected();
            break;
        case 3:  // OnLoginComplete
            loginCompleted_ = true;
            if (callbacks_.onLoginComplete) callbacks_.onLoginComplete();
            break;
        case 4:  // OnDisconnected(discReason)
            lastReason_ = argInt(0);
            loginCompleted_ = false;
            if (callbacks_.onDisconnected) callbacks_.onDisconnected(lastReason_);
            break;
        case 10:  // OnFatalError(errorCode)
            loginCompleted_ = false;
            if (callbacks_.onFatalError) callbacks_.onFatalError(argInt(0));
            break;
        case 11:  // OnWarning
            log::Warn("viewer: Remote Desktop warning {}", argInt(0));
            break;
        case 12:  // OnRemoteDesktopSizeChange(width, height) - width is pushed first, so it is last in rgvarg
            if (callbacks_.onRemoteSizeChanged) callbacks_.onRemoteSizeChanged(argInt(1), argInt(0));
            break;
        case 15:  // OnConfirmClose -> true
            setBoolResult(true);
            break;
        case 16:  // OnReceivedTSPublicKey -> true
            setBoolResult(true);
            break;
        case 17:  // OnAutoReconnecting. The continue flag is an [out] enum in reverse argument order.
            if (params && params->cArgs == 3 && params->rgvarg) {
                auto& decision = params->rgvarg[0];
                if (decision.vt == (VT_I4 | VT_BYREF) && decision.plVal) *decision.plVal = 0;
            }
            loginCompleted_ = false;
            if (callbacks_.onAutoReconnecting) callbacks_.onAutoReconnecting();
            if (result) {
                VariantInit(result);
                result->vt = VT_I4;
                result->lVal = 0;
            }
            break;
        case 18:  // OnAuthenticationWarningDisplayed
            if (callbacks_.onAuthPrompt) callbacks_.onAuthPrompt();
            break;
        case 22:  // OnLogonError(errorCode)
            if (callbacks_.onLogonError) callbacks_.onLogonError(argInt(0));
            break;
        case 24:  // OnUserNameAcquired
            log::Debug("viewer: user name acquired: {}", WideToUtf8(argStr(0)));
            break;
        case 34:  // OnAutoReconnecting2
            loginCompleted_ = false;
            if (callbacks_.onAutoReconnecting) callbacks_.onAutoReconnecting();
            break;
        case 33:  // OnAutoReconnected
            loginCompleted_ = true;
            if (callbacks_.onAutoReconnected) callbacks_.onAutoReconnected();
            break;
        default:
            break;
    }
}

Json RdpViewer::Status() const {
    Json j = Json::object();
    j["created"] = control_.Get() != nullptr;
    int state = ConnectionState();
    j["connectionState"] = state;
    j["connected"] = state == 1;
    j["connecting"] = state == 2;
    j["loginCompleted"] = loginCompleted_;
    j["inputEnabled"] = inputEnabled_;
    RECT rc{};
    if (host_ && GetWindowRect(host_, &rc)) {
        j["width"] = static_cast<int64_t>(rc.right - rc.left);
        j["height"] = static_cast<int64_t>(rc.bottom - rc.top);
    }
    return j;
}

}  // namespace astra::rdp

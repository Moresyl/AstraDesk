#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <ole2.h>
#include <ocidl.h>
#include <cstdio>

typedef BOOL (WINAPI *PFN_AtlAxWinInit)();
typedef HRESULT (WINAPI *PFN_AtlAxGetControl)(HWND, IUnknown**);

struct IMsRdpExtendedSettings : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE SetProperty(BSTR propertyName, VARIANT* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetProperty(BSTR propertyName, VARIANT* value) = 0;
};
static const GUID IID_IMsRdpExtendedSettings_ = {0x302D8188,0x0052,0x4807,{0x80,0x6A,0x36,0x2B,0x62,0x8F,0x9A,0xC5}};
static const GUID DIID_IMsTscAxEvents_ = {0x336D5562,0xEFA8,0x482E,{0x8C,0xB3,0xC5,0xC0,0xFC,0x7A,0x7D,0xB6}};

static HRESULT putVar(IDispatch* d, const wchar_t* name, VARIANT* v) {
    DISPID id = 0; LPOLESTR nm = const_cast<LPOLESTR>(name);
    HRESULT hr = d->GetIDsOfNames(IID_NULL, &nm, 1, LOCALE_USER_DEFAULT, &id);
    if (FAILED(hr)) { wprintf(L"GetIDsOfNames(%ls) failed 0x%08lx\n", name, (unsigned long)hr); return hr; }
    DISPPARAMS dp{}; dp.rgvarg = v; dp.cArgs = 1; DISPID putid = DISPID_PROPERTYPUT; dp.rgdispidNamedArgs = &putid; dp.cNamedArgs = 1;
    hr = d->Invoke(id, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_PROPERTYPUT, &dp, nullptr, nullptr, nullptr);
    wprintf(L"put %ls vt=%d hr=0x%08lx\n", name, v->vt, (unsigned long)hr);
    return hr;
}
static HRESULT getProp(IDispatch* d, const wchar_t* name, VARIANT* out) {
    DISPID id = 0; LPOLESTR nm = const_cast<LPOLESTR>(name);
    HRESULT hr = d->GetIDsOfNames(IID_NULL, &nm, 1, LOCALE_USER_DEFAULT, &id);
    if (FAILED(hr)) return hr;
    VariantInit(out); DISPPARAMS dp{};
    hr = d->Invoke(id, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_PROPERTYGET, &dp, out, nullptr, nullptr);
    wprintf(L"get %ls hr=0x%08lx vt=%d\n", name, (unsigned long)hr, out->vt);
    return hr;
}
static void putBool(IDispatch* d, const wchar_t* n, VARIANT_BOOL b) { VARIANT v; VariantInit(&v); v.vt = VT_BOOL; v.boolVal = b; putVar(d, n, &v); }
static void putI4(IDispatch* d, const wchar_t* n, LONG i) { VARIANT v; VariantInit(&v); v.vt = VT_I4; v.lVal = i; putVar(d, n, &v); }

int wmain() {
    OleInitialize(nullptr);
    HMODULE atl = LoadLibraryW(L"atl.dll");
    auto init = (PFN_AtlAxWinInit)GetProcAddress(atl, "AtlAxWinInit");
    auto get = (PFN_AtlAxGetControl)GetProcAddress(atl, "AtlAxGetControl");
    init();
    HWND h = CreateWindowExW(0, L"AtlAxWin", L"{A0C63C30-F08D-4AB4-907C-34905D770C7D}", WS_OVERLAPPEDWINDOW, 100,100,800,600, nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    wprintf(L"hwnd=%p\n", (void*)h);
    IUnknown* unk = nullptr; HRESULT hr = get(h, &unk);
    IDispatch* disp = nullptr; unk->QueryInterface(IID_IDispatch, (void**)&disp);

    VARIANT v; VariantInit(&v); v.vt = VT_BSTR; v.bstrVal = SysAllocString(L"localhost"); putVar(disp, L"Server", &v); VariantClear(&v);
    putI4(disp, L"DesktopWidth", 1280);
    putI4(disp, L"DesktopHeight", 720);
    putI4(disp, L"ColorDepth", 32);
    putBool(disp, L"EnableHardwareMode", VARIANT_TRUE);
    putBool(disp, L"EnableWindowsKey", VARIANT_TRUE);

    VARIANT adv; if (SUCCEEDED(getProp(disp, L"AdvancedSettings9", &adv)) && adv.vt == VT_DISPATCH) {
        IDispatch* a = adv.pdispVal;
        putBool(a, L"EnableCredSspSupport", VARIANT_TRUE);
        putI4(a, L"AuthenticationLevel", 0);
        putBool(a, L"SmartSizing", VARIANT_TRUE);
        putBool(a, L"EnableAutoReconnect", VARIANT_TRUE);
        putBool(a, L"GrabFocusOnConnect", VARIANT_FALSE);
        putBool(a, L"RedirectClipboard", VARIANT_FALSE);
        putI4(a, L"RDPPort", 3389);
        a->Release();
    }
    VARIANT sec; if (SUCCEEDED(getProp(disp, L"SecuredSettings2", &sec)) && sec.vt == VT_DISPATCH) {
        IDispatch* s = sec.pdispVal;
        putI4(s, L"KeyboardHookMode", 1);
        putI4(s, L"AudioRedirectionMode", 2);
        s->Release();
    }

    IMsRdpExtendedSettings* ext = nullptr;
    hr = unk->QueryInterface(IID_IMsRdpExtendedSettings_, (void**)&ext);
    wprintf(L"QI IMsRdpExtendedSettings hr=0x%08lx ext=%p\n", (unsigned long)hr, (void*)ext);
    if (ext) {
        VARIANT t; VariantInit(&t); t.vt = VT_BOOL; t.boolVal = VARIANT_TRUE;
        BSTR name = SysAllocString(L"ConnectToChildSession");
        hr = ext->SetProperty(name, &t);
        wprintf(L"SetProperty(ConnectToChildSession, true) hr=0x%08lx\n", (unsigned long)hr);
        VARIANT out; VariantInit(&out);
        hr = ext->GetProperty(name, &out);
        wprintf(L"GetProperty hr=0x%08lx vt=%d bool=%d\n", (unsigned long)hr, out.vt, out.vt==VT_BOOL?out.boolVal:-1);
        VariantClear(&out);
        BSTR name2 = SysAllocString(L"DesktopScaleFactor");
        VARIANT s2; VariantInit(&s2); s2.vt = VT_UI4; s2.ulVal = 125;
        hr = ext->SetProperty(name2, &s2); wprintf(L"SetProperty(DesktopScaleFactor=125) hr=0x%08lx\n", (unsigned long)hr);
        SysFreeString(name); SysFreeString(name2);
        ext->Release();
    }

    IConnectionPointContainer* cpc = nullptr;
    hr = unk->QueryInterface(IID_IConnectionPointContainer, (void**)&cpc);
    wprintf(L"QI IConnectionPointContainer hr=0x%08lx\n", (unsigned long)hr);
    if (cpc) {
        IConnectionPoint* cp = nullptr;
        hr = cpc->FindConnectionPoint(DIID_IMsTscAxEvents_, &cp);
        wprintf(L"FindConnectionPoint(IMsTscAxEvents) hr=0x%08lx cp=%p\n", (unsigned long)hr, (void*)cp);
        if (cp) cp->Release();
        cpc->Release();
    }
    VARIANT conn; getProp(disp, L"Connected", &conn); VariantClear(&conn);
    disp->Release(); unk->Release();
    DestroyWindow(h);
    return 0;
}

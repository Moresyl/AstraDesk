#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <ole2.h>
#include <cstdio>

typedef BOOL (WINAPI *PFN_AtlAxWinInit)();
typedef HRESULT (WINAPI *PFN_AtlAxGetControl)(HWND, IUnknown**);

static void putStr(IDispatch* d, const wchar_t* name, const wchar_t* val) {
    DISPID id = 0; LPOLESTR nm = const_cast<LPOLESTR>(name);
    HRESULT hr = d->GetIDsOfNames(IID_NULL, &nm, 1, LOCALE_USER_DEFAULT, &id);
    wprintf(L"GetIDsOfNames(%ls) hr=0x%08lx id=%ld\n", name, (unsigned long)hr, id);
    if (FAILED(hr)) return;
    VARIANT v; VariantInit(&v); v.vt = VT_BSTR; v.bstrVal = SysAllocString(val);
    DISPPARAMS dp{}; dp.rgvarg = &v; dp.cArgs = 1; DISPID putid = DISPID_PROPERTYPUT; dp.rgdispidNamedArgs = &putid; dp.cNamedArgs = 1;
    hr = d->Invoke(id, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_PROPERTYPUT, &dp, nullptr, nullptr, nullptr);
    wprintf(L"put %ls hr=0x%08lx\n", name, (unsigned long)hr);
    VariantClear(&v);
}

static void getStr(IDispatch* d, const wchar_t* name) {
    DISPID id = 0; LPOLESTR nm = const_cast<LPOLESTR>(name);
    HRESULT hr = d->GetIDsOfNames(IID_NULL, &nm, 1, LOCALE_USER_DEFAULT, &id);
    if (FAILED(hr)) { wprintf(L"getid %ls hr=0x%08lx\n", name, (unsigned long)hr); return; }
    VARIANT out; VariantInit(&out); DISPPARAMS dp{};
    hr = d->Invoke(id, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_PROPERTYGET, &dp, &out, nullptr, nullptr);
    wprintf(L"get %ls hr=0x%08lx vt=%d\n", name, (unsigned long)hr, out.vt);
    VariantClear(&out);
}

static void getDisp(IDispatch* d, const wchar_t* name, IDispatch** out) {
    DISPID id = 0; LPOLESTR nm = const_cast<LPOLESTR>(name);
    HRESULT hr = d->GetIDsOfNames(IID_NULL, &nm, 1, LOCALE_USER_DEFAULT, &id);
    if (FAILED(hr)) { wprintf(L"getid %ls hr=0x%08lx\n", name, (unsigned long)hr); return; }
    VARIANT v; VariantInit(&v); DISPPARAMS dp{};
    hr = d->Invoke(id, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_PROPERTYGET, &dp, &v, nullptr, nullptr);
    wprintf(L"get %ls hr=0x%08lx vt=%d\n", name, (unsigned long)hr, v.vt);
    if (SUCCEEDED(hr) && v.vt == VT_DISPATCH) { *out = v.pdispVal; } else if (SUCCEEDED(hr) && v.vt == VT_UNKNOWN) { v.punkVal->QueryInterface(IID_IDispatch, (void**)out); v.punkVal->Release(); }
    else VariantClear(&v);
}

int wmain() {
    OleInitialize(nullptr);
    HMODULE atl = LoadLibraryW(L"atl.dll");
    if (!atl) { wprintf(L"no atl.dll err=%lu\n", GetLastError()); return 1; }
    auto init = (PFN_AtlAxWinInit)GetProcAddress(atl, "AtlAxWinInit");
    auto get = (PFN_AtlAxGetControl)GetProcAddress(atl, "AtlAxGetControl");
    wprintf(L"init=%p get=%p\n", (void*)init, (void*)get);
    if (!init || !get) return 2;
    wprintf(L"AtlAxWinInit=%d\n", init());
    HWND h = CreateWindowExW(0, L"AtlAxWin", L"{A0C63C30-F08D-4AB4-907C-34905D770C7D}", WS_OVERLAPPEDWINDOW, 100,100,800,600, nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    wprintf(L"hwnd=%p err=%lu\n", (void*)h, GetLastError());
    if (!h) return 3;
    IUnknown* unk = nullptr;
    HRESULT hr = get(h, &unk);
    wprintf(L"get hr=0x%08lx unk=%p\n", (unsigned long)hr, (void*)unk);
    if (unk) {
        IDispatch* disp = nullptr;
        hr = unk->QueryInterface(IID_IDispatch, (void**)&disp);
        wprintf(L"QI IDispatch hr=0x%08lx disp=%p\n", (unsigned long)hr, (void*)disp);
        if (disp) {
            putStr(disp, L"Server", L"localhost");
            getStr(disp, L"Server");
            IDispatch* adv = nullptr; getDisp(disp, L"AdvancedSettings9", &adv);
            if (adv) { putStr(adv, L"EnableCredSspSupport", nullptr); adv->Release(); }
            disp->Release();
        }
        unk->Release();
    }
    DestroyWindow(h);
    return 0;
}

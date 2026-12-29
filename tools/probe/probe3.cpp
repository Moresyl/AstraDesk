#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <ole2.h>
#include <cstdio>
typedef BOOL (WINAPI *PFN_Init)();
typedef HRESULT (WINAPI *PFN_Get)(HWND, IUnknown**);
static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcW(h,m,w,l); }
int wmain() {
    OleInitialize(nullptr);
    HMODULE atl = LoadLibraryW(L"atl.dll");
    auto init = (PFN_Init)GetProcAddress(atl, "AtlAxWinInit");
    auto get = (PFN_Get)GetProcAddress(atl, "AtlAxGetControl");
    init();
    WNDCLASSW wc{}; wc.lpfnWndProc = WndProc; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"ProbeHost";
    RegisterClassW(&wc);
    HWND parent = CreateWindowExW(0, L"ProbeHost", L"host", WS_OVERLAPPEDWINDOW, 100,100,900,700,nullptr,nullptr,wc.hInstance,nullptr);
    HWND h = CreateWindowExW(0, L"AtlAxWin", L"{A0C63C30-F08D-4AB4-907C-34905D770C7D}", WS_CHILD|WS_VISIBLE|WS_CLIPCHILDREN, 10,10,600,500,parent,nullptr,wc.hInstance,nullptr);
    wprintf(L"parent=%p child=%p err=%lu\n", parent, h, GetLastError());
    IUnknown* unk = nullptr; HRESULT hr = get(h, &unk);
    wprintf(L"get hr=0x%08lx unk=%p\n", (unsigned long)hr, unk);
    if (unk) {
        IDispatch* d = nullptr; unk->QueryInterface(IID_IDispatch, (void**)&d);
        LPOLESTR nm = (LPOLESTR)L"Connected"; DISPID id=0; hr = d->GetIDsOfNames(IID_NULL,&nm,1,0,&id);
        wprintf(L"Connected id hr=0x%08lx id=%ld\n", (unsigned long)hr, id);
        d->Release(); unk->Release();
    }
    ShowWindow(parent, SW_SHOW); UpdateWindow(parent);
    MSG msg; int n=0; while (PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); if(++n>200) break; }
    wprintf(L"pumping done\n");
    DestroyWindow(h); DestroyWindow(parent);
    return 0;
}

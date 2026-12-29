#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

// WIN32_LEAN_AND_MEAN leaves out the COM headers; the RDP viewer, UI Automation
// and GuidToString all need them.
#include <objbase.h>
#include <oleauto.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace astra {

inline constexpr wchar_t kAppNameW[] = L"AstraDesk";
inline constexpr char kVersionA[] = "0.5.0";
inline constexpr wchar_t kVersionW[] = L"0.5.0";

// ---------------------------------------------------------------- strings

std::string WideToUtf8(std::wstring_view s);
std::wstring Utf8ToWide(std::string_view s);
bool IsAscii(std::string_view s) noexcept;
std::string SanitizeUtf8(std::string_view s);
std::string Trim(std::string_view s);
std::wstring Trim(std::wstring_view s);
std::string Lower(std::string_view s);
std::wstring Lower(std::wstring_view s);
std::vector<std::string> Split(std::string_view s, char sep);
std::string Join(const std::vector<std::string>& parts, std::string_view sep);
bool IEquals(std::string_view a, std::string_view b);
std::string HexEncode(const void* data, size_t size);
std::string Base64Encode(const void* data, size_t size);
std::string Base64Encode(std::string_view s);
std::string Base64Decode(std::string_view s, bool* ok = nullptr);
std::string RandomHex(size_t bytes);
uint64_t NowMs();
uint64_t UnixMs();
std::string IsoTimeNow();

// ---------------------------------------------------------------- files & paths

namespace Paths {
// Must be called once from main before anything touches the state directory.
void SetStateDir(const std::wstring& dir);
const std::wstring& StateDir();
std::wstring DefaultStateDir();
std::wstring ExeDir();
std::wstring ExePath();
std::wstring Absolute(const std::wstring& path);  ///< Full path against the current directory; unchanged on failure.
std::string SanitizeChannel(std::string_view channel);
std::wstring ControlPipe(const std::string& channel);
std::wstring SeatPipe(const std::string& channel);
std::wstring DaemonMutex(const std::string& channel);
std::wstring SeatSlotMutex(const std::string& channel);
}  // namespace Paths

bool FileExists(const std::wstring& path);
bool DirExists(const std::wstring& path);
bool EnsureDir(const std::wstring& path);
bool ReadFileBytes(const std::wstring& path, std::vector<uint8_t>& out);
bool ReadFileText(const std::wstring& path, std::string& out);
bool WriteFileBytes(const std::wstring& path, const void* data, size_t size);
bool WriteFileText(const std::wstring& path, std::string_view text);
bool WriteFileAtomic(const std::wstring& path, std::string_view text);
std::wstring GetEnvW(const wchar_t* name);
std::wstring ExpandEnv(const std::wstring& s);

// ---------------------------------------------------------------- errors

std::wstring WinErrorText(DWORD error);
std::wstring HResultText(HRESULT hr);
std::string WinErrorUtf8(DWORD error);

// ---------------------------------------------------------------- RAII

struct ScopeExit {
    std::function<void()> fn;
    explicit ScopeExit(std::function<void()> f) : fn(std::move(f)) {}
    ScopeExit(const ScopeExit&) = delete;
    ScopeExit& operator=(const ScopeExit&) = delete;
    ~ScopeExit() {
        if (fn) fn();
    }
    void Dismiss() { fn = nullptr; }
};

class UniqueHandle {
public:
    UniqueHandle() = default;
    explicit UniqueHandle(HANDLE h) : h_(h) {}
    ~UniqueHandle() { Reset(); }
    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;
    UniqueHandle(UniqueHandle&& o) noexcept : h_(std::exchange(o.h_, nullptr)) {}
    UniqueHandle& operator=(UniqueHandle&& o) noexcept {
        if (this != &o) Reset(std::exchange(o.h_, nullptr));
        return *this;
    }
    HANDLE get() const { return h_; }
    explicit operator bool() const { return h_ != nullptr && h_ != INVALID_HANDLE_VALUE; }
    HANDLE release() { return std::exchange(h_, nullptr); }
    void Reset(HANDLE h = nullptr) {
        if (h_ && h_ != INVALID_HANDLE_VALUE) CloseHandle(h_);
        h_ = h;
    }
    HANDLE* put() {
        Reset();
        return &h_;
    }

private:
    HANDLE h_ = nullptr;
};

class RegKey {
public:
    RegKey() = default;
    ~RegKey() { Close(); }
    RegKey(const RegKey&) = delete;
    RegKey& operator=(const RegKey&) = delete;
    bool Open(HKEY root, const wchar_t* sub, REGSAM access = KEY_READ);
    bool Create(HKEY root, const wchar_t* sub, REGSAM access = KEY_READ | KEY_WRITE);
    void Close();
    explicit operator bool() const { return h_ != nullptr; }
    HKEY get() const { return h_; }
    bool GetDword(const wchar_t* name, DWORD& out) const;
    bool GetString(const wchar_t* name, std::wstring& out) const;
    bool SetDword(const wchar_t* name, DWORD value);
    bool SetString(const wchar_t* name, const wchar_t* value);
    bool DeleteValue(const wchar_t* name);
    bool DeleteKey(const wchar_t* sub);

private:
    HKEY h_ = nullptr;
};

bool RegGetDword(HKEY root, const wchar_t* sub, const wchar_t* name, DWORD& out);
bool RegGetString(HKEY root, const wchar_t* sub, const wchar_t* name, std::wstring& out);
bool RegSetDword(HKEY root, const wchar_t* sub, const wchar_t* name, DWORD value);
bool RegSetString(HKEY root, const wchar_t* sub, const wchar_t* name, const wchar_t* value);
bool RegDeleteValue(HKEY root, const wchar_t* sub, const wchar_t* name);
bool RegDeleteTree(HKEY root, const wchar_t* sub);
bool RegKeyExists(HKEY root, const wchar_t* sub);

// ---------------------------------------------------------------- COM

// ATL-style COM smart pointer. We keep our own tiny implementation because the
// ATL headers are optional in the Build Tools workload; atl.dll is still used at
// runtime to host ActiveX controls (see rdp/rdp.cpp).
template <class T>
class ComPtr {
public:
    ComPtr() = default;
    ComPtr(std::nullptr_t) {}
    explicit ComPtr(T* p) : p_(p) {}
    ComPtr(const ComPtr& other) : p_(other.p_) {
        if (p_) p_->AddRef();
    }
    ComPtr(ComPtr&& other) noexcept : p_(std::exchange(other.p_, nullptr)) {}
    template <class U>
    ComPtr(const ComPtr<U>& other) : p_(nullptr) {
        if (other.Get()) other.Get()->QueryInterface(__uuidof(T), reinterpret_cast<void**>(&p_));
    }
    ~ComPtr() { Reset(); }

    ComPtr& operator=(const ComPtr& other) {
        if (this != &other) {
            Reset();
            p_ = other.p_;
            if (p_) p_->AddRef();
        }
        return *this;
    }
    ComPtr& operator=(ComPtr&& other) noexcept {
        if (this != &other) {
            Reset();
            p_ = std::exchange(other.p_, nullptr);
        }
        return *this;
    }
    ComPtr& operator=(std::nullptr_t) {
        Reset();
        return *this;
    }

    void Reset() {
        if (p_) {
            T* p = std::exchange(p_, nullptr);
            p->Release();
        }
    }
    T* Detach() { return std::exchange(p_, nullptr); }
    void Attach(T* p) {
        Reset();
        p_ = p;
    }
    T* Get() const { return p_; }
    T* operator->() const { return p_; }
    T& operator*() const { return *p_; }
    operator T*() const { return p_; }
    explicit operator bool() const { return p_ != nullptr; }
    T** put() {
        Reset();
        return &p_;
    }
    template <class U>
    HRESULT As(ComPtr<U>& out) const {
        out.Reset();
        if (!p_) return E_POINTER;
        return p_->QueryInterface(__uuidof(U), reinterpret_cast<void**>(out.put()));
    }

private:
    T* p_ = nullptr;
};

inline std::wstring GuidToString(REFGUID g) {
    wchar_t buf[64]{};
    StringFromGUID2(g, buf, 64);
    return buf;
}

}  // namespace astra

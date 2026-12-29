#include "rdp/pointer_guard.h"

#include "core/log.h"

#include <atomic>
#include <mutex>
#include <vector>

namespace astra::guard {

namespace {

constexpr wchar_t kClientModule[] = L"mstscax.dll";
constexpr char kGuardedImport[] = "SetCursorPos";
constexpr int kImportDirectory = 1;
constexpr int kDelayImportDirectory = 13;
constexpr int kMaxEntries = 65536;

using SetCursorPosFn = BOOL(WINAPI*)(int, int);

std::mutex g_mu;
std::vector<void**> g_slots;
HMODULE g_module = nullptr;
bool g_installationComplete = false;
std::atomic<SetCursorPosFn> g_real{nullptr};
std::atomic<long long> g_suppressed{0};
std::atomic<long long> g_forwarded{0};

struct ViewerEntry {
    HWND control = nullptr;
    bool inputEnabled = false;
};
std::vector<ViewerEntry> g_viewers;

bool IsGate(void* target);
SetCursorPosFn GateAddress();

// The gate is called by mstscax.dll on its own threads. It must never let an exception
// cross the boundary, so everything is wrapped and failures report success.
int __stdcall Gate(int x, int y) {
    try {
        bool driving = false;
        {
            std::lock_guard lock(g_mu);
            HWND foreground = GetForegroundWindow();
            for (const ViewerEntry& v : g_viewers) {
                HWND root = GetAncestor(v.control, GA_ROOT);
                if (!root) continue;
                bool visible = IsWindowVisible(root) != FALSE && !IsIconic(root);
                if (Allows(v.inputEnabled, visible, root == foreground)) {
                    driving = true;
                    break;
                }
            }
        }
        if (!driving) {
            g_suppressed.fetch_add(1, std::memory_order_relaxed);
            return 1;
        }
        g_forwarded.fetch_add(1, std::memory_order_relaxed);
        SetCursorPosFn real = g_real.load(std::memory_order_acquire);
        return real ? real(x, y) : 1;
    } catch (...) {
        return 1;
    }
}

SetCursorPosFn GateAddress() { return &Gate; }

bool IsGate(void* target) { return target == reinterpret_cast<void*>(GateAddress()); }

bool IsInstalledLocked() {
    if (!g_installationComplete || g_slots.empty()) return false;
    for (void** slot : g_slots) {
        if (*slot != reinterpret_cast<void*>(GateAddress())) return false;
    }
    return true;
}

bool NameEquals(const uint8_t* text, uint32_t available, const char* expected) {
    size_t len = std::strlen(expected);
    if (available <= len) return false;
    if (std::memcmp(text, expected, len) != 0) return false;
    return text[len] == 0;
}

void ScanTable(const uint8_t* image, uint32_t imageSize, uint32_t names, uint32_t addresses, void* real, void* hook,
               std::vector<void**>& found) {
    if (addresses == 0 || addresses >= imageSize || names >= imageSize) return;
    for (int i = 0; i < kMaxEntries; ++i) {
        uint64_t end = static_cast<uint64_t>(i + 1) * sizeof(void*);
        if (addresses + end > imageSize) break;
        if (names != 0 && names + end > imageSize) break;
        void** slot = reinterpret_cast<void**>(const_cast<uint8_t*>(image) + addresses) + i;
        uint64_t name = 0;
        if (names != 0) name = *(reinterpret_cast<const uint64_t*>(image + names) + i);
        if (names != 0 ? name == 0 : *slot == nullptr) break;
        bool match = *slot == real || *slot == hook;
        if (!match && names != 0 && (name & 0x8000000000000000ULL) == 0 && name + 2 < imageSize) {
            uint32_t rva = static_cast<uint32_t>(name);
            match = NameEquals(image + rva + 2, imageSize - rva - 2, kGuardedImport);
        }
        if (match) found.push_back(slot);
    }
}

std::vector<void**> FindSlots(uint8_t* image, void* real, void* hook) {
    std::vector<void**> found;
    if (image == nullptr) return found;
    if (*reinterpret_cast<const uint16_t*>(image) != 0x5A4D) return found;  // MZ
    int32_t lfanew = *reinterpret_cast<const int32_t*>(image + 0x3C);
    if (lfanew <= 0) return found;
    const uint8_t* headers = image + lfanew;
    if (*reinterpret_cast<const uint32_t*>(headers) != 0x00004550) return found;  // PE\0\0
    const uint8_t* optional = headers + 24;
    if (*reinterpret_cast<const uint16_t*>(optional) != 0x20B) return found;  // PE32+ (x64 only)
    uint32_t imageSize = *reinterpret_cast<const uint32_t*>(optional + 56);
    uint32_t directories = *reinterpret_cast<const uint32_t*>(optional + 108);
    auto rva = [&](int index) -> uint32_t {
        if (static_cast<uint32_t>(index) >= directories) return 0;
        return *reinterpret_cast<const uint32_t*>(optional + 112 + index * 8);
    };

    uint32_t imports = rva(kImportDirectory);
    if (imports > 0 && imports < imageSize) {
        // IMAGE_IMPORT_DESCRIPTOR: OriginalFirstThunk, TimeDateStamp, ForwarderChain, Name, FirstThunk.
        for (const uint8_t* entry = image + imports; entry + 20 <= image + imageSize; entry += 20) {
            uint32_t names = *reinterpret_cast<const uint32_t*>(entry);
            uint32_t dll = *reinterpret_cast<const uint32_t*>(entry + 12);
            uint32_t addresses = *reinterpret_cast<const uint32_t*>(entry + 16);
            if (dll == 0 && addresses == 0) break;
            ScanTable(image, imageSize, names, addresses, real, hook, found);
        }
    }

    uint32_t delayed = rva(kDelayImportDirectory);
    if (delayed > 0 && delayed < imageSize) {
        // ImgDelayDescr: grAttrs, rvaDLLName, rvaHmod, rvaIAT, rvaINT, rvaBoundIAT, rvaUnloadIAT, dwTimeStamp.
        for (const uint8_t* entry = image + delayed; entry + 32 <= image + imageSize; entry += 32) {
            uint32_t attributes = *reinterpret_cast<const uint32_t*>(entry);
            uint32_t dll = *reinterpret_cast<const uint32_t*>(entry + 4);
            if (dll == 0) break;
            if ((attributes & 1) == 0) continue;  // pre-RVA format; never produced for x64
            uint32_t names = *reinterpret_cast<const uint32_t*>(entry + 16);
            uint32_t addresses = *reinterpret_cast<const uint32_t*>(entry + 12);
            ScanTable(image, imageSize, names, addresses, real, hook, found);
        }
    }
    return found;
}

bool WriteSlot(void** slot, void* value) {
    DWORD previous = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &previous)) {
        log::Error("pointer guard: VirtualProtect failed: {}", WinErrorUtf8(GetLastError()));
        return false;
    }
    InterlockedExchangePointer(slot, value);
    DWORD ignored = 0;
    VirtualProtect(slot, sizeof(void*), previous, &ignored);
    return true;
}

}  // namespace

bool Allows(bool inputEnabled, bool visible, bool foreground) {
    return inputEnabled && visible && foreground;
}

bool Install() {
    std::lock_guard lock(g_mu);
    g_installationComplete = false;
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN, kClientModule, &module) || module == nullptr) {
        log::Warn("pointer guard: {} is not loaded yet; nothing to patch", WideToUtf8(kClientModule));
        return false;
    }
    void* real = reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"user32.dll"), kGuardedImport));
    if (real == nullptr) {
        log::Error("pointer guard: user32.dll does not export {}", kGuardedImport);
        return false;
    }
    void* hook = reinterpret_cast<void*>(GateAddress());
    if (module != g_module) g_slots.clear();
    g_module = module;
    g_real.store(reinterpret_cast<SetCursorPosFn>(real), std::memory_order_release);

    std::vector<void**> found = FindSlots(reinterpret_cast<uint8_t*>(module), real, hook);
    g_slots.clear();
    int patched = 0;
    for (void** slot : found) {
        if (*slot != hook) {
            if (WriteSlot(slot, hook)) ++patched;
        }
        // A failed write must never count as an installed guard.
        g_slots.push_back(slot);
    }

    if (g_slots.empty()) {
        log::Error("pointer guard: {} has no {} import to patch; the viewer cannot connect safely", WideToUtf8(kClientModule),
                   kGuardedImport);
    } else if (patched > 0) {
        log::Info("pointer guard: patched {} {} import(s) of {}; the viewer moves the local pointer only while focused with control taken",
                  patched, kGuardedImport, WideToUtf8(kClientModule));
    }
    g_installationComplete = true;
    return IsInstalledLocked();
}

bool Installed() {
    std::lock_guard lock(g_mu);
    return IsInstalledLocked();
}

void Track(HWND control, bool inputEnabled) {
    if (!control) return;
    std::lock_guard lock(g_mu);
    for (ViewerEntry& v : g_viewers) {
        if (v.control == control) {
            v.inputEnabled = inputEnabled;
            return;
        }
    }
    g_viewers.push_back(ViewerEntry{control, inputEnabled});
}

void Untrack(HWND control) {
    std::lock_guard lock(g_mu);
    g_viewers.erase(std::remove_if(g_viewers.begin(), g_viewers.end(),
                                   [&](const ViewerEntry& v) { return v.control == control; }),
                    g_viewers.end());
}

long long Suppressed() { return g_suppressed.load(std::memory_order_relaxed); }
long long Forwarded() { return g_forwarded.load(std::memory_order_relaxed); }

Json Status() {
    std::lock_guard lock(g_mu);
    Json j = Json::object();
    j["installed"] = IsInstalledLocked();
    int patched = 0;
    for (void** slot : g_slots) {
        if (IsGate(*slot)) ++patched;
    }
    j["patchedImports"] = patched;
    j["suppressed"] = g_suppressed.load(std::memory_order_relaxed);
    j["forwarded"] = g_forwarded.load(std::memory_order_relaxed);
    if (!g_viewers.empty()) {
        HWND control = g_viewers.front().control;
        RECT client{};
        if (GetClientRect(control, &client)) {
            POINT corner{0, 0};
            if (ClientToScreen(control, &corner)) {
                Json viewer = Json::object();
                viewer["x"] = static_cast<int64_t>(corner.x);
                viewer["y"] = static_cast<int64_t>(corner.y);
                viewer["width"] = static_cast<int64_t>(client.right - client.left);
                viewer["height"] = static_cast<int64_t>(client.bottom - client.top);
                j["viewer"] = std::move(viewer);
            }
        }
    }
    return j;
}

}  // namespace astra::guard

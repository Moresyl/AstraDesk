// Developer check only. This executable never launches a package or starts the desktop.
#include "update/update.h"

#include <cstdio>

int wmain(int argc, wchar_t** argv) {
    using namespace astra;
    if (argc != 3 && argc != 4) return 2;
    if (std::wstring_view(argv[1]) == L"--online") {
        Paths::SetStateDir(argv[2]);
        const std::atomic<bool> cancel{false};
        const auto result = update::Check(true, cancel, {}, "0.0.0");
        if (result.state != update::State::Ready || result.release.version != kVersionA) return 1;
        std::printf("Verified GitHub release %s, SHA-256 %s\n", kVersionA, result.release.sha256.c_str());
        return 0;
    }
    std::string manifest;
    std::vector<uint8_t> package;
    update::Release release;
    if (!ReadFileText(argv[1], manifest) || !update::VerifyManifest(manifest, release) ||
        release.version != kVersionA || !ReadFileBytes(argv[2], package) || !update::VerifyPackage(release, package))
        return 1;
    if (argc == 4) {
        std::vector<uint8_t> msi;
        if (!ReadFileBytes(argv[3], msi) || msi.empty()) return 1;
        HMODULE exe = LoadLibraryExW(argv[2], nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
        if (!exe) return 1;
        ScopeExit close([&] { FreeLibrary(exe); });
        HRSRC resource = FindResourceW(exe, MAKEINTRESOURCEW(200), RT_RCDATA);
        if (!resource || SizeofResource(exe, resource) != msi.size()) return 1;
        const void* embedded = LockResource(LoadResource(exe, resource));
        if (!embedded || memcmp(embedded, msi.data(), msi.size())) return 1;
    }
    std::printf("Verified local release %s, SHA-256 %s\n", kVersionA, release.sha256.c_str());
    return 0;
}

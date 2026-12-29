#include "core/background.h"

#include "core/i18n.h"
#include "core/json.h"
#include "core/log.h"

namespace astra::rendering {

namespace {

std::wstring BackupPath() { return Paths::StateDir() + L"\\rdp-rendering-backup.json"; }

struct Backup {
    bool present = false;
    bool hadValue = false;
    DWORD value = 0;
};

Backup LoadBackup() {
    Backup b;
    std::string text;
    if (!ReadFileText(BackupPath(), text)) return b;
    auto parsed = Json::parse(text);
    if (!parsed || !parsed->isObject()) return b;
    b.present = true;
    b.hadValue = parsed->boolVal("hadValue", false);
    b.value = static_cast<DWORD>(parsed->intVal("value", 0));
    return b;
}

bool SaveBackup(const Backup& b) {
    if (!EnsureDir(Paths::StateDir())) return false;
    Json j = Json::object();
    j["hadValue"] = b.hadValue;
    j["value"] = static_cast<int64_t>(b.value);
    j["written"] = IsoTimeNow();
    return WriteFileAtomic(BackupPath(), j.dump(2) + "\n");
}

bool ReadValue(bool& has, DWORD& value) {
    has = false;
    value = 0;
    DWORD size = sizeof(value);
    const auto status = RegGetValueW(HKEY_CURRENT_USER, kClientKey, kValueName, RRF_RT_REG_DWORD,
                                     nullptr, &value, &size);
    if (status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND) return true;
    if (status != ERROR_SUCCESS || size != sizeof(value)) return false;
    has = true;
    return true;
}

}  // namespace

Info Inspect() {
    Info info;
    bool has = false;
    if (!ReadValue(has, info.value)) info.state = State::Foreign;
    else if (has) info.state = info.value == kKeepRendering ? State::Ours : State::Foreign;
    Backup b = LoadBackup();
    info.hasBackup = b.present;
    info.backupHadValue = b.hadValue;
    info.backupValue = b.value;
    return info;
}

bool Configure(std::string* detail, std::string* error) {
    bool has = false;
    DWORD current = 0;
    if (!ReadValue(has, current)) {
        if (error) *error = "Unreadable or non-DWORD rendering preference, left unchanged";
        return false;
    }
    if (has) {
        if (detail) *detail = current == kKeepRendering ? i18n::Tr("doctor.rendering.ok")
                                                       : i18n::Fmt("doctor.rendering.foreign", current);
        return true;
    }
    Backup b{true, false, 0};
    if (!SaveBackup(b)) {
        if (error) *error = "could not write the rendering backup file";
        return false;
    }
    if (!ReadValue(has, current) || has) {
        DeleteFileW(BackupPath().c_str());
        if (error) *error = i18n::Tr("setup.rendering.changed");
        return false;
    }
    if (!RegSetDword(HKEY_CURRENT_USER, kClientKey, kValueName, kKeepRendering)) {
        DeleteFileW(BackupPath().c_str());
        if (error) *error = "could not write the rendering preference";
        return false;
    }
    log::Info("rendering: RemoteDesktop_SuppressWhenMinimized = {} (previously absent)", kKeepRendering);
    if (detail) *detail = i18n::Fmt("setup.rendering.backup", "(absent)", std::to_string(kKeepRendering));
    return true;
}

bool Restore(std::string* detail, std::string* error) {
    Backup b = LoadBackup();
    if (!b.present) {
        if (detail) *detail = "nothing to restore";
        return true;
    }
    bool has = false;
    DWORD current = 0;
    if (!ReadValue(has, current)) {
        if (error) *error = "Unreadable or non-DWORD rendering preference, left unchanged";
        return false;
    }
    if (!has || current != kKeepRendering) {
        // Someone else changed the value after us; leave it alone and drop our backup.
        DeleteFileW(BackupPath().c_str());
        if (detail) *detail = i18n::Tr("setup.rendering.changed");
        return true;
    }
    bool ok = false;
    if (b.hadValue) {
        ok = RegSetDword(HKEY_CURRENT_USER, kClientKey, kValueName, b.value);
        if (detail) *detail = i18n::Tr("setup.rendering.restored");
    } else {
        ok = RegDeleteValue(HKEY_CURRENT_USER, kClientKey, kValueName);
        if (detail) *detail = i18n::Tr("setup.rendering.restoredAbsent");
    }
    if (!ok) {
        if (error) *error = WinErrorUtf8(GetLastError());
        return false;
    }
    DeleteFileW(BackupPath().c_str());
    log::Info("rendering: restored RemoteDesktop_SuppressWhenMinimized");
    return true;
}

}  // namespace astra::rendering

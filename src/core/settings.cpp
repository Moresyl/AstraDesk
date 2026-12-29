#include "core/settings.h"

#include "core/i18n.h"
#include "core/log.h"

namespace astra {

std::wstring Settings::Path() { return Paths::StateDir() + L"\\config.json"; }

Settings Settings::Load() {
    Settings s;
    std::string text;
    if (!ReadFileText(Path(), text)) return s;
    std::string err;
    auto parsed = Json::parse(text, &err);
    if (!parsed || !parsed->isObject()) {
        log::Warn("settings: {} is not valid JSON ({}); using defaults", WideToUtf8(Path()), err);
        return s;
    }
    return FromJson(*parsed);
}

bool Settings::Save(std::string* error) const {
    if (!EnsureDir(Paths::StateDir())) {
        if (error) *error = "could not create the state directory";
        return false;
    }
    std::string text = ToJson().dump(2);
    text.push_back('\n');
    if (!WriteFileAtomic(Path(), text)) {
        if (error) *error = "could not write " + WideToUtf8(Path());
        return false;
    }
    return true;
}

Json Settings::ToJson() const {
    Json j = Json::object();
    j["language"] = language;
    j["theme"] = theme;
    j["channel"] = channel;
    j["width"] = width;
    j["height"] = height;
    j["scale"] = scale;
    j["signIn"] = signIn;
    j["compactSidebar"] = viewer.compactSidebar;
    j["showWindow"] = viewer.showWindow;
    j["notifyOnHide"] = viewer.notifyOnHide;
    j["animations"] = viewer.animations;
    j["autoUpdate"] = viewer.autoUpdate;
    j["windowsKeys"] = viewer.windowsKeys;
    j["clipboard"] = viewer.clipboard;
    j["audio"] = viewer.audio;
    j["graphicsCompatibility"] = viewer.graphicsCompatibility;
    return j;
}

Settings Settings::FromJson(const Json& j) {
    Settings s;
    if (!j.isObject()) return s;
    s.language = j.str("language", s.language);
    const auto theme = j.str("theme");
    if (theme == "light" || theme == "dark") s.theme = theme;
    s.channel = j.str("channel", s.channel);
    if (j.intVal("width", s.width) > 0) s.width = static_cast<int>(j.intVal("width", s.width));
    if (j.intVal("height", s.height) > 0) s.height = static_cast<int>(j.intVal("height", s.height));
    if (j.intVal("scale", s.scale) > 0) s.scale = static_cast<int>(j.intVal("scale", s.scale));
    s.signIn = j.boolVal("signIn", s.signIn);
    s.viewer.compactSidebar = j.boolVal("compactSidebar", s.viewer.compactSidebar);
    s.viewer.showWindow = j.boolVal("showWindow", s.viewer.showWindow);
    s.viewer.notifyOnHide = j.boolVal("notifyOnHide", s.viewer.notifyOnHide);
    s.viewer.animations = j.boolVal("animations", s.viewer.animations);
    s.viewer.autoUpdate = j.boolVal("autoUpdate", s.viewer.autoUpdate);
    s.viewer.windowsKeys = j.boolVal("windowsKeys", s.viewer.windowsKeys);
    s.viewer.clipboard = j.boolVal("clipboard", s.viewer.clipboard);
    s.viewer.audio = j.boolVal("audio", s.viewer.audio);
    s.viewer.graphicsCompatibility = j.boolVal("graphicsCompatibility", s.viewer.graphicsCompatibility);
    return s;
}

void Settings::ApplyLanguage() const {
    if (auto lang = i18n::Parse(language)) {
        i18n::Set(*lang);
    } else {
        i18n::Set(i18n::System());
    }
}

}  // namespace astra

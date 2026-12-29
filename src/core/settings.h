#pragma once

#include "core/common.h"
#include "core/json.h"

namespace astra {

struct ViewerPreferences {
    bool compactSidebar = false;
    bool showWindow = true;
    bool notifyOnHide = true;
    bool animations = true;
    bool autoUpdate = true;
    bool windowsKeys = true;
    bool clipboard = false;
    bool audio = false;
    bool graphicsCompatibility = false;

    bool operator==(const ViewerPreferences&) const = default;
};

/// User preferences persisted in <state-dir>/config.json.
struct Settings {
    std::string language = "auto";  // auto | zh | en
    std::string theme = "system";  // system | light | dark
    std::string channel = "main";
    int width = 1920;
    int height = 1080;
    int scale = 100;
    bool signIn = false;       // prompt for credentials on connect
    ViewerPreferences viewer;

    static std::wstring Path();
    static Settings Load();
    bool Save(std::string* error = nullptr) const;

    Json ToJson() const;
    static Settings FromJson(const Json& j);
    void ApplyLanguage() const;
};

}  // namespace astra

#pragma once

#include "core/common.h"

namespace astra::i18n {

enum class Lang { Zh, En };

/// Language used for every user-facing string (GUI, doctor, CLI banners).
Lang Current();
void Set(Lang lang);
Lang System();  ///< Chinese when the Windows display language is Chinese, English otherwise.
std::optional<Lang> Parse(std::string_view code);  ///< "zh", "zh-cn", "en", "en-us"; "auto" -> nullopt.
const char* Code(Lang lang);
const char* Tr(const char* key);  ///< UTF-8 text for the current language; the key itself if missing.
std::wstring WTr(const char* key);

/// Introspection for the self test: every key in the table, and the text in a given language.
std::vector<std::string> Keys();
const char* Text(const char* key, Lang lang);

template <class... A>
std::string Fmt(const char* key, A&&... args) {
    const char* fmt = Tr(key);
    try {
        return std::vformat(std::string_view(fmt), std::make_format_args(args...));
    } catch (...) {
        return fmt;
    }
}

}  // namespace astra::i18n

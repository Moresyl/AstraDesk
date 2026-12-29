#pragma once

#include "core/common.h"

namespace astra::log {

enum class Level { Debug, Info, Warn, Error };

void Init(const std::wstring& path, bool debug = false);
void Shutdown();
void SetDebug(bool enabled);
bool DebugEnabled();
void Write(Level level, std::string_view message);
std::wstring Path();
std::string Tail(size_t maxBytes = 8192);

template <class... A>
void Debug(std::format_string<A...> fmt, A&&... args) {
    if (DebugEnabled()) Write(Level::Debug, std::format(fmt, std::forward<A>(args)...));
}
template <class... A>
void Info(std::format_string<A...> fmt, A&&... args) {
    Write(Level::Info, std::format(fmt, std::forward<A>(args)...));
}
template <class... A>
void Warn(std::format_string<A...> fmt, A&&... args) {
    Write(Level::Warn, std::format(fmt, std::forward<A>(args)...));
}
template <class... A>
void Error(std::format_string<A...> fmt, A&&... args) {
    Write(Level::Error, std::format(fmt, std::forward<A>(args)...));
}

}  // namespace astra::log

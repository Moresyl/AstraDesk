#pragma once

#include "core/common.h"
#include "core/json.h"

// Synthetic keyboard and mouse input for the seat's own desktop (the session this
// process runs in). Every key and button pressed through this module is tracked so
// the seat host can release everything when a lease ends or a job is cancelled.
namespace astra::input {

struct KeyName {
    WORD vk = 0;
    bool extended = false;
    bool shift = false;  // single characters that need Shift on a US layout
};

/// Resolves a key name ("a", "enter", "f5", "ctrl", "pageup", "!", ...).
std::optional<KeyName> ResolveKey(const std::string& name);

/// Resolves a chord like "ctrl+shift+t" or "win+r". Returns false for unknown keys.
bool ResolveChord(const std::string& chord, std::vector<KeyName>& keys);

bool MoveTo(int x, int y);
bool MoveBy(int dx, int dy);

/// button: "left" | "right" | "middle"
bool Button(const std::string& button, bool down);
bool Click(const std::string& button, int count);
bool Drag(int fromX, int fromY, int toX, int toY, const std::string& button, int durationMs);

/// dy > 0 scrolls down (wheel), dx > 0 scrolls right.
bool Scroll(int dx, int dy, int amount);

bool IsHeld(const KeyName& key);
bool KeyDown(const KeyName& key);
bool KeyUp(const KeyName& key);
bool Press(const KeyName& key);
bool PressChord(const std::string& chord, const std::function<bool()>& beforeKey = {});
bool TypeText(std::wstring_view text, const std::function<bool()>& beforeChunk = {});

// An empty callback only validates syntax and resource limits. Execution is
// restricted to the authenticated seat host and self-tests with a test sink.
Json RunSequence(const Json& req, const std::function<bool()>& desktopActive);

/// Releases every key and mouse button still held by this process.
void ReleaseAll();

Json HeldState();

// Only the self-test uses this synchronous override. No event on the calling thread reaches SendInput.
void WithTestSink(const std::function<bool(const INPUT&)>& sink, const std::function<void()>& run);

}  // namespace astra::input

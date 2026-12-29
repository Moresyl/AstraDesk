#pragma once

#include "core/common.h"
#include "core/json.h"

namespace astra::guard {

/// Patches mstscax.dll's import table in this process so that SetCursorPos calls from the
/// Remote Desktop control only move the local pointer while the user is actually driving
/// the viewer (input enabled, window visible and in the foreground). Must be called after
/// the control window exists (so mstscax.dll is loaded) and before Connect().
bool Install();

/// True when the patch is complete and every recorded slot still points at the gate.
bool Installed();

/// Records a viewer control and whether the user's input currently reaches it.
void Track(HWND control, bool inputEnabled);
void Untrack(HWND control);

/// The whole policy, exposed for tests.
bool Allows(bool inputEnabled, bool visible, bool foreground);

long long Suppressed();
long long Forwarded();

/// JSON: {installed, patchedImports, suppressed, forwarded, viewer?{x,y,width,height}}.
Json Status();

}  // namespace astra::guard

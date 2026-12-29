#pragma once

#include "core/common.h"
#include "core/json.h"

// Display information for the session this process runs in (the seat host measures
// the seat's desktop; the daemon reads the startup display from settings).
namespace astra::display {

struct Info {
    int width = 0;
    int height = 0;
    int scale = 100;  // DPI percentage
    int dpi = 96;
};

/// Measures the primary display of the current session. Thread-safe.
Info Measure();

/// Millimetres for a pixel size at a scale percentage (what RDP's display-control
/// channel expects for UpdateSessionDisplaySettings).
int MmFromPx(int px, int scale);

/// Allowed DPI percentage steps.
std::vector<int> AllowedScales();

/// Clamps an arbitrary percentage to the nearest allowed scale step.
int NearestScale(int scale);

Json ToJson(const Info& info);

/// Best-effort resolution change inside the current session (ChangeDisplaySettingsExW).
/// The primary way the seat resizes is the viewer's UpdateSessionDisplaySettings.
bool Apply(int width, int height, int scale, std::string* error = nullptr);

/// Registers the calling thread as per-monitor DPI aware so measurements are physical pixels.
void MakeThreadDpiAware();

}  // namespace astra::display

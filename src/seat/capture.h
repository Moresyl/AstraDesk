#pragma once

#include "core/common.h"
#include "core/json.h"

// Screen capture in the seat's session: DXGI Desktop Duplication first, GDI BitBlt
// as the fallback, WIC for PNG/JPEG encoding and optional downscaling.
namespace astra::capture {

struct Region {
    int x = 0, y = 0, width = 0, height = 0;
    bool operator==(const Region&) const = default;
    bool Contains(const Region& other) const {
        return other.x >= x && other.y >= y && other.width > 0 && other.height > 0 &&
               int64_t(other.x) + other.width <= int64_t(x) + width &&
               int64_t(other.y) + other.height <= int64_t(y) + height;
    }
};

struct Options {
    std::string format = "png";  // png | jpeg | jpg | bmp
    int quality = 90;            // JPEG quality 1-100
    int maxWidth = 0;            // 0 = native size
    std::optional<Region> region;  // screen coordinates before scaling
    std::string ifFrame;          // previous result id, suppress identical pixels
    bool cursor = true;          // composite the mouse cursor
    bool allowGdi = true;        // GDI fallback when duplication is unavailable
};

struct Result {
    bool ok = false;
    int width = 0;
    int height = 0;
    int screenWidth = 0, screenHeight = 0;
    Region source;
    std::string frameId;
    bool baselineMatched = false;  // retained frame and capture parameters matched ifFrame
    bool unchanged = false;
    bool interrupted = false;
    int samples = 0;
    int elapsedMs = 0;
    std::string method;  // "dxgi" | "gdi"
    std::string format;
    std::vector<uint8_t> bytes;
    std::string error;
};

/// Compares exact BGRA pixels of one bounded region. This class never reads
/// the desktop, which also permits deterministic tests using generated pixels.
class FrameEncoder {
public:
    Result Encode(std::span<const uint8_t> pixels, int width, int height, const Options& options);
    /// A cropped buffer has its own physical origin on the full display.
    Result EncodeRegion(std::span<const uint8_t> pixels, Region buffer, int screenWidth, int screenHeight,
                        const Options& options);
    void Clear();

private:
    // Only the duplication backend can vouch for an unchanged pixel buffer.
    friend Result CaptureScreen(const Options&, uint32_t);
    Result EncodeImpl(std::span<const uint8_t> pixels, int width, int height, const Options& options,
                      Region buffer, bool retainedPixels);
    std::vector<uint8_t> previous_;
    Result last_;
    int quality_ = 0;
    int maxWidth_ = 0;
    bool cursor_ = false;
};

/// Release cached pixels and the duplication device on lease loss or after inactivity.
void ReleaseCache(bool idleOnly = false);

/// Captures the primary display of the current session and encodes it.
Result CaptureScreen(const Options& options, uint32_t eventWaitMs = 0);

/// Wait for different pixels without holding a capture lock during the entire
/// request. Sample zero is immediate. Later samples can block briefly on DXGI.
Result ReadUntilChange(int waitMs, const std::function<Result(uint32_t)>& next,
                       const std::function<bool()>& active);

/// Captures and writes to a file (PNG/JPEG/BMP chosen by format or file extension).
bool SaveCapture(const std::wstring& path, const Options& options, std::string* error = nullptr);

}  // namespace astra::capture

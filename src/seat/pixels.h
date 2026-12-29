#pragma once

#include "seat/capture.h"

namespace astra::capture {

// Sample up to 64 physical points from one frame. Only the bounding rectangle
// is requested. Matching is per RGB channel and all targets must match at once.
class PixelBatch {
public:
    static std::optional<PixelBatch> Parse(const Json& request);
    const Options& CaptureOptions() const { return options_; }
    int WaitMs() const { return waitMs_; }
    bool Sample(std::span<const uint8_t> bgra, Region buffer);
    bool Matched() const { return matched_; }
    Json Describe() const;

private:
    struct Point {
        int x = 0, y = 0;
        int expected = -1;
        int actual = 0;
        bool matched = false;
    };
    std::vector<Point> points_;
    Options options_;
    int tolerance_ = 0, waitMs_ = 0;
    bool hasTargets_ = false, matched_ = false;
};

Result SampleScreen(PixelBatch& batch, uint32_t eventWaitMs);
// Exercises a 1x1 raw capture but never returns or saves pixel values.
Json ProbeReadback(const std::function<bool()>& active,
                  const std::function<Result(PixelBatch&, uint32_t)>& sample = SampleScreen);
Json ReadPixels(const Json& request, const std::function<bool()>& active,
                const std::function<Result(PixelBatch&, uint32_t)>& sample = SampleScreen);

}  // namespace astra::capture

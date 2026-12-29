#include "seat/pixels.h"

#include "core/i18n.h"
#include "core/pipe.h"

#include <charconv>

namespace astra::capture {

std::optional<PixelBatch> PixelBatch::Parse(const Json& request) {
    const auto* points = request.arrayAt("points");
    if (!points || points->empty() || points->size() > 64) return std::nullopt;
    const auto inRange = [](const Json* v, int max) {
        return v && v->isInt() && v->asInt() >= 0 && v->asInt() <= max;
    };
    PixelBatch batch;
    if (const auto* ms = request.find("waitMs")) {
        if (!inRange(ms, 10000)) return std::nullopt;
        batch.waitMs_ = static_cast<int>(ms->asInt());
    }
    if (const auto* tolerance = request.find("tolerance")) {
        if (!inRange(tolerance, 255)) return std::nullopt;
        batch.tolerance_ = static_cast<int>(tolerance->asInt());
    }
    batch.options_.cursor = false;
    if (const auto* gdi = request.find("allowGdi")) {
        if (!gdi->isBool()) return std::nullopt;
        batch.options_.allowGdi = gdi->asBool();
    }
    int left = 16384, top = 16384, right = 0, bottom = 0;
    for (const auto& item : points->asArray()) {
        if (!inRange(item.find("x"), 16383) || !inRange(item.find("y"), 16383)) return std::nullopt;
        Point pt{static_cast<int>(item.intVal("x")), static_cast<int>(item.intVal("y"))};
        if (const auto* rgb = item.find("rgb")) {
            std::string_view value = rgb->asString();
            if (value.starts_with('#')) value.remove_prefix(1);
            if (value.size() != 6) return std::nullopt;
            const auto end = value.data() + value.size();
            const auto parsed = std::from_chars(value.data(), end, pt.expected, 16);
            if (parsed.ec != std::errc{} || parsed.ptr != end || pt.expected < 0 || value.front() == '-') return std::nullopt;
            batch.hasTargets_ = true;
        }
        if (item.size() != (item.contains("rgb") ? 3u : 2u)) return std::nullopt;
        left = std::min(left, pt.x);
        top = std::min(top, pt.y);
        right = std::max(right, pt.x);
        bottom = std::max(bottom, pt.y);
        batch.points_.push_back(pt);
    }
    if (!batch.hasTargets_ && (batch.waitMs_ || batch.tolerance_)) return std::nullopt;
    const Region area{left, top, right - left + 1, bottom - top + 1};
    if (static_cast<int64_t>(area.width) * area.height > 16 * 1024 * 1024) return std::nullopt;
    batch.options_.region = area;
    return batch;
}

bool PixelBatch::Sample(std::span<const uint8_t> bgra, Region buffer) {
    matched_ = false;
    if (!options_.region || !buffer.Contains(*options_.region) || buffer.x < 0 || buffer.y < 0 ||
        buffer.width > 16384 || buffer.height > 16384 ||
        bgra.size() != static_cast<size_t>(buffer.width) * buffer.height * 4) return false;
    bool all = true;
    for (auto& point : points_) {
        const auto offset = (static_cast<size_t>(point.y - buffer.y) * buffer.width + point.x - buffer.x) * 4;
        const auto* src = bgra.data() + offset;
        point.actual = (src[2] << 16) | (src[1] << 8) | src[0];
        if (point.expected < 0) continue;
        point.matched = true;
        for (int i = 0; i < 3; ++i) {
            if (std::abs(src[i] - ((point.expected >> (i * 8)) & 255)) > tolerance_) point.matched = false;
        }
        all = all && point.matched;
    }
    matched_ = all;
    return true;
}

Json PixelBatch::Describe() const {
    Json points = Json::array();
    for (const auto& pt : points_) {
        Json item{{"x", pt.x}, {"y", pt.y}, {"rgb", std::format("#{:06X}", pt.actual)}};
        if (pt.expected >= 0) item["matched"] = pt.matched;
        points.push(std::move(item));
    }
    Json result{{"timedOut", waitMs_ > 0 && !matched_}};
    result["points"] = std::move(points);
    if (hasTargets_) result["matched"] = matched_;
    return result;
}

Json ProbeReadback(const std::function<bool()>& active,
                   const std::function<Result(PixelBatch&, uint32_t)>& sample) {
    auto query = PixelBatch::Parse(Json{{"points", Json::array({Json{{"x", 0}, {"y", 0}}})}});
    if (!query) return Json{{"ok", false}, {"errorCode", "bad_arg"}};
    const auto r = ReadUntilChange(0, [&](uint32_t wait) { return sample(*query, wait); }, active);
    if (r.interrupted) return Json{{"ok", false}, {"errorCode", "seat_desktop_inactive"}};
    if (!r.ok) return Json{{"ok", false}, {"errorCode", "capture_failed"}};
    return Json{{"ok", true}, {"method", r.method}, {"elapsedMs", r.elapsedMs},
                {"screenWidth", r.screenWidth}, {"screenHeight", r.screenHeight}};
}

Json ReadPixels(const Json& request, const std::function<bool()>& active,
                const std::function<Result(PixelBatch&, uint32_t)>& sample) {
    auto batch = PixelBatch::Parse(request);
    if (!batch) return MakeError(i18n::Fmt("err.badArg", "pixels"), "bad_arg");
    auto r = ReadUntilChange(batch->WaitMs(), [&](uint32_t wait) {
        auto frame = sample(*batch, wait);
        frame.unchanged = !batch->Matched();
        return frame;
    }, active);
    if (r.interrupted) return MakeError(i18n::Tr("err.seatInactive"), "seat_desktop_inactive");
    if (!r.ok) return MakeError(i18n::Fmt("err.screenshot", r.error), "capture_failed");
    auto result = batch->Describe();
    result["screenWidth"] = r.screenWidth;
    result["screenHeight"] = r.screenHeight;
    result["method"] = r.method;
    result["samples"] = r.samples;
    result["elapsedMs"] = r.elapsedMs;
    return MakeOk(std::move(result));
}

}  // namespace astra::capture

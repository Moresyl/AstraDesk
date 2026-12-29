#include "daemon/ui.h"

#include "core/i18n.h"
#include "mcp/clients.h"

#include <algorithm>
#include <cmath>

namespace astra::daemon {
namespace {
using D2D1::RectF;
std::wstring W(const char* key) { return i18n::WTr(key); }
std::wstring W(const std::string& text) { return Utf8ToWide(text); }
constexpr auto center = DWRITE_TEXT_ALIGNMENT_CENTER;
constexpr auto end = DWRITE_TEXT_ALIGNMENT_TRAILING;
}  // namespace

// The same 24-unit drawings are used on both display and WIC targets.
void Ui::Glyph(Icon icon, float cx, float cy, float size, uint32_t color) {
    if (icon == Icon::None) return;
    auto pen = Brush(color);
    if (!pen) return;
    const float unit = size / 24;
    const float weight = std::max(1.25f, unit * 1.8f);
    auto point = [&](float x, float y) { return D2D1::Point2F(cx + (x - 12) * unit, cy + (y - 12) * unit); };
    if (!roundStroke_) {
        ComPtr<ID2D1Factory> f;
        rt_->GetFactory(f.put());
        const auto cap = D2D1_CAP_STYLE_ROUND;
        f->CreateStrokeStyle(D2D1::StrokeStyleProperties(cap, cap, cap, D2D1_LINE_JOIN_ROUND), nullptr, 0,
                             roundStroke_.put());
    }
    auto line = [&](float x, float y, float a, float b, float width = 0) {
        rt_->DrawLine(point(x, y), point(a, b), pen, width > 0 ? width : weight, roundStroke_.Get());
    };
    auto box = [&](float x, float y, float a, float b, float radius = 2) {
        const auto tl = point(x, y), br = point(a, b);
        StrokeRound(RectF(tl.x, tl.y, br.x, br.y), radius * unit, color, 1, weight);
    };
    auto circle = [&](float x, float y, float radius, bool fill = false) {
        const auto shape = D2D1::Ellipse(point(x, y), radius * unit, radius * unit);
        if (fill) rt_->FillEllipse(shape, pen);
        else rt_->DrawEllipse(shape, pen, weight);
    };
    auto polygon = [&](std::initializer_list<D2D1_POINT_2F> pts) {
        ComPtr<ID2D1Factory> f;
        rt_->GetFactory(f.put());
        ComPtr<ID2D1PathGeometry> path;
        ComPtr<ID2D1GeometrySink> sink;
        if (FAILED(f->CreatePathGeometry(path.put())) || FAILED(path->Open(sink.put()))) return;
        sink->BeginFigure(*pts.begin(), D2D1_FIGURE_BEGIN_FILLED);
        sink->AddLines(pts.begin() + 1, static_cast<UINT32>(pts.size() - 1));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        if (SUCCEEDED(sink->Close())) rt_->FillGeometry(path.Get(), pen);
    };
    switch (icon) {
        case Icon::Logo:
            polygon({point(12, 0), point(14, 7), point(17, 10), point(24, 12), point(17, 14),
                     point(14, 17), point(12, 24), point(10, 17), point(7, 14), point(0, 12),
                     point(7, 10), point(10, 7)});
            break;
        case Icon::Sidebar: box(2, 3, 22, 21, 3); line(9, 4, 9, 20); break;
        case Icon::Back: line(15, 5, 8, 12); line(8, 12, 15, 19); break;
        case Icon::Up: line(6, 15, 12, 9); line(12, 9, 18, 15); break;
        case Icon::Monitor:
            box(2, 3, 22, 17); line(12, 17, 12, 21); line(8, 21, 16, 21); break;
        case Icon::Plug:
            line(3, 21, 7, 17); line(4, 13, 11, 20); line(4, 13, 7, 10); line(11, 20, 14, 17);
            line(11, 7, 18, 14); line(11, 7, 14, 4); line(18, 14, 21, 11);
            line(14, 4, 21, 11); line(16, 6, 19, 3); line(19, 9, 22, 6);
            line(9, 11, 11, 9); line(13, 15, 15, 13); break;
        case Icon::Activity:
            line(2, 12, 6, 12); line(6, 12, 10, 3); line(10, 3, 14, 21); line(14, 21, 18, 12);
            line(18, 12, 22, 12); break;
        case Icon::Language:
            line(2, 5, 14, 5); line(8, 2, 8, 5); line(12, 5, 9, 11); line(9, 11, 3, 17);
            line(5, 9, 11, 15); line(12, 21, 17, 10); line(17, 10, 22, 21); line(14, 17, 20, 17); break;
        case Icon::Moon:
            circle(12, 12, 9);
            line(12, 3, 12, 21);
            for (int i = 1; i <= 8; ++i) {
                float x = static_cast<float>(i), h = std::sqrt(81 - x * x);
                line(12 + x, 12 - h, 12 + x, 12 + h);
            }
            break;
        case Icon::Chevron: line(6, 9, 12, 15); line(12, 15, 18, 9); break;
        case Icon::Arrow: line(5, 19, 18, 6); line(7, 6, 18, 6); line(18, 6, 18, 17); break;
        case Icon::Refresh:
            for (int i = 0; i < 24; ++i) {
                const float a = -0.48f - i * 0.22f;
                line(12 + 8.5f * std::cos(a), 12 + 8.5f * std::sin(a),
                     12 + 8.5f * std::cos(a - 0.22f), 12 + 8.5f * std::sin(a - 0.22f));
            }
            line(20, 3, 20, 9); line(14, 9, 20, 9); break;
        case Icon::Play: polygon({point(6, 3), point(21, 12), point(6, 21)}); break;
        case Icon::Close: line(6, 6, 18, 18); line(6, 18, 18, 6); break;
        case Icon::Copy: box(8, 8, 21, 21); line(4, 15, 3, 14); line(3, 14, 3, 4);
            line(3, 4, 4, 3); line(4, 3, 14, 3); line(14, 3, 15, 4); break;
        case Icon::Eye:
            for (float direction : {-1.0f, 1.0f}) {
                for (int i = 0; i < 12; ++i) {
                    const float t = i / 12.0f, next = (i + 1) / 12.0f;
                    line(1.5f + 21 * t, 12 + direction * 6.8f * std::sin(3.14159f * t),
                         1.5f + 21 * next, 12 + direction * 6.8f * std::sin(3.14159f * next));
                }
            }
            circle(12, 12, 3);
            break;
        case Icon::Stop: box(5, 5, 19, 19, 2.5f); break;
        case Icon::Expand:
            for (float x : {3.0f, 21.0f}) for (float y : {3.0f, 21.0f}) {
                line(x, y, x == 3 ? 9.0f : 15.0f, y); line(x, y, x, y == 3 ? 9.0f : 15.0f);
            }
            break;
        case Icon::Settings: {
            circle(12, 12, 3.2f);
            // Rounded teeth around a continuous gear outline.
            auto gear = [&](int i) {
                const float a = (i + 0.5f) * 0.19634954f;
                const float r = i % 4 < 2 ? 9.9f : 7.8f;
                return point(12 + r * std::cos(a), 12 + r * std::sin(a));
            };
            for (int i = 0; i < 32; ++i) rt_->DrawLine(gear(i), gear(i + 1), pen, weight, roundStroke_.Get());
            break;
        }
        case Icon::Check: line(4, 12, 10, 18); line(10, 18, 21, 6); break;
        case Icon::Lock: box(4, 10, 20, 21); box(7, 3, 17, 10, 3); line(12, 14, 12, 17); break;
        default: break;
    }
}

void Ui::PaintMark(float cx, float cy, float size, bool busy) {
    const float s = size / 68;
    auto area = [&](float x, float y, float w, float h) {
        return RectF(cx + x * s, cy + y * s, cx + (x + w) * s, cy + (y + h) * s);
    };
    // Two windows with the same four-point star as the title bar.
    FillRound(area(-31, -23, 51, 36), 7 * s, p_.panel);
    StrokeRound(area(-31, -23, 51, 36), 7 * s, p_.muted, 0.7f, 1.7f * s);
    FillRound(area(-20, -13, 51, 36), 7 * s, p_.bg);
    StrokeRound(area(-20, -13, 51, 36), 7 * s, p_.text, 1, 2.2f * s);
    Glyph(Icon::Logo, cx + 5 * s, cy + 5 * s, 21 * s, p_.text);
    if (busy) {
        FillRound(area(19, 11, 23, 23), 12 * s, p_.bg);
        FillRound(area(22, 14, 17, 17), 9 * s, dark_ ? 0xF4B860 : 0xD88918);
        FillRound(area(27, 21.5f, 8, 2), s, 0xFFFFFF);
    }
}

void Ui::PaintProgress(float cx, float cy) {
    // The clock is independent of frame rate. No invented percentage or wait
    // is added to either transition.
    const float t = animate_ ? static_cast<float>((NowMs() - motionStart_) % 1100) / 1100 : 0;
    constexpr float tau = 6.28318531f;
    const float arc = 0.41f - 0.19f * std::cos(t * tau);
    const float start = tau * (t - 0.25f - 0.5f * arc);
    const auto circle = D2D1::Ellipse(D2D1::Point2F(cx, cy), 21, 21);
    rt_->DrawEllipse(circle, Brush(p_.border, 0.7f), 2);
    if (model_.state == "stopping")
        FillRound(RectF(cx - 5, cy - 5, cx + 5, cy + 5), 2.5f, p_.text);
    else
        Glyph(Icon::Logo, cx, cy, 17, p_.text);
    const auto pen = Brush(p_.text);
    auto point = [&](float a) { return D2D1::Point2F(cx + 21 * std::cos(a), cy + 21 * std::sin(a)); };
    const int steps = 52;
    for (int i = 0; i < steps; ++i) {
        const float a = start + tau * arc * i / steps;
        rt_->DrawLine(point(a), point(a + tau * arc / steps), pen, 2.4f, roundStroke_.Get());
    }
}

void Ui::PaintSidebar(float width, float height) {
    const bool compact = model_.preferences.compactSidebar;
    FillRect(RectF(0, 0, width, height), p_.panel);
    FillRect(RectF(width - 1, 0, width, height), p_.line);
    DrawButton(B_Sidebar, {}, RectF(10, 5, 42, 35), !model_.locked, false, false, false, Icon::Sidebar, true);
    if (!compact) {
        DrawTextRect(L"AstraDesk", tfBrand_, RectF(49, 0, width - 12, kToolbarH), p_.text);
        DrawTextRect(L"v" + W(model_.version), tfSmall_, RectF(18, height - 44, width - 12, height - 6), p_.muted);
    }

    const auto selected = detailsOpen_ ? B_Diagnostics : mcpOpen_ ? B_Mcp : B_Home;
    auto row = [&](ButtonId id, float y, Icon icon, const char* label) {
        const auto r = RectF(8, y, width - 8, y + 34);
        const bool active = selected == id;
        if (active || hover_ == id || pressed_ == id)
            FillRound(r, 8, active || pressed_ == id ? p_.selected : p_.hover);
        const auto ink = active ? p_.text : p_.secondary;
        Glyph(icon, 26, y + 17, 17, ink);
        if (!compact) DrawTextRect(W(label), tfButton_, RectF(45, y, width - 20, y + 34), ink);
        if (!model_.locked) hits_.push_back({id, r});
    };
    row(B_Home, 50, Icon::Monitor, "nav.desktop");
    row(B_Mcp, 87, Icon::Plug, "nav.mcp");
    row(B_Diagnostics, 124, Icon::Activity, "nav.checks");
    if (model_.doctorReady && model_.doctorFailures) {
        const float x = width - (compact ? 14.0f : 22.0f), y = compact ? 132.0f : 141.0f;
        FillRound(RectF(x - 3, y - 3, x + 3, y + 3), 3, p_.fail);
    }

    // Keep the compact icons discoverable with both mouse and keyboard.
    const auto focus = hover_ != B_None ? hover_ : focusIndex_ < hits_.size() ? hits_[focusIndex_].id : B_None;
    const char* tip = nullptr;
    float cy = 20;
    if (focus == B_Sidebar) { tip = compact ? "nav.expand" : "nav.collapse"; cy = compact ? 50.0f : 20.0f; }
    if (compact && focus == B_Home) { tip = "nav.desktop"; cy = 67; }
    if (compact && focus == B_Mcp) { tip = "nav.mcp"; cy = 104; }
    if (compact && focus == B_Diagnostics) { tip = "nav.checks"; cy = 141; }
    if (tip) {
        const auto label = W(tip);
        const float x = width + 5;
        const auto r = RectF(x, cy - 13, x + MeasureWidth(label, tfSmall_) + 18, cy + 13);
        FillRound(r, 6, p_.text);
        DrawTextRect(label, tfSmall_, r, p_.bg, 1, center);
    }
}

void Ui::PaintMcp(const D2D1_RECT_F& area) {
    static_assert(std::size(mcp::kClients) == B_ClientLast - B_ClientFirst + 1);
    const float w = std::min(590.0f, area.right - area.left - 44);
    const bool narrow = w < 540;
    const float left = (area.left + area.right - w) / 2, right = left + w;
    const float h = area.bottom, top = area.top + std::max(12.0f, (h - area.top - 480) * 0.40f);
    DrawTextRect(W("nav.mcp"), tfTitle_, RectF(left, top, right, top + 42), p_.text);
    DrawTextRect(L"stdio", tfButton_, RectF(left, top, right, top + 42), p_.muted, 1, end);
    const auto text = W("mcp.intro");
    const float th = MeasureHeight(text, tfBody_, w);
    DrawTextRect(text, tfBody_, RectF(left, top + 42, right, top + 42 + th), p_.muted);
    const float y = top + 56 + th;
    const float first = MeasureWidth(W("mcp.operate"), tfButton_) + 30;
    const float second = MeasureWidth(W("mcp.read"), tfButton_) + 30;
    FillRound(RectF(left, y, left + first + second + 6, y + 38), 10, p_.panel);
    auto segment = [&](ButtonId id, const wchar_t* label, float x, float width, bool selected) {
        const auto r = RectF(x, y + 3, x + width, y + 35);
        if (selected) {
            FillRound(r, 7, p_.bg);
            StrokeRound(r, 7, p_.border);
        } else if (hover_ == id) FillRound(r, 7, p_.hover);
        DrawTextRect(label, tfButton_, r, selected ? p_.text : p_.muted, 1, center);
        if (!model_.locked) hits_.push_back({id, r});
    };
    segment(B_DesktopTools, W("mcp.operate").c_str(), left + 3, first, !readOnly_);
    segment(B_ReadOnly, W("mcp.read").c_str(), left + 3 + first, second, readOnly_);
    const auto desc = W(readOnly_ ? "mcp.readHint" : "mcp.controlHint");
    const float dh = MeasureHeight(desc, tfWrap_, w);
    DrawTextRect(desc, tfWrap_, RectF(left, y + 45, right, y + 45 + dh), p_.muted);
    const float ty = y + 58 + dh;
    constexpr auto rows = (std::size(mcp::kClients) + 1) / 2;
    const float cell = std::min(78.0f, (h - ty - 12) / static_cast<float>(rows));
    const bool compact = cell < 56;
    const float col = (w - 12) / 2;
    for (size_t i = 0; i < std::size(mcp::kClients); ++i) {
        const auto& client = mcp::kClients[i];
        const auto id = static_cast<ButtonId>(B_ClientFirst + static_cast<int>(i));
        const float x = left + (i % 2 ? col + 12 : 0);
        const float topY = ty + static_cast<float>(i / 2) * cell;
        const auto r = RectF(x + 0.5f, topY + 0.5f, x + col - 0.5f, topY + cell - (compact ? 5.5f : 9.5f));
        const float cy = (r.top + r.bottom) / 2;
        const bool hot = hover_ == id;
        if (hot) FillRound(r, 10, pressed_ == id ? p_.selected : p_.panel);
        StrokeRound(r, 10, hot ? p_.muted : p_.border);
        const std::wstring entry = client.label;
        const auto tab = entry.find(L'\t');
        const auto label = std::string_view(client.id) == "generic" ? W("mcp.generic") : entry.substr(0, tab);
        const auto offset = narrow ? 12.0f : 18.0f;
        if (compact) {
            DrawTextRect(label, tfButton_, RectF(x + offset, r.top, x + col - 36, r.bottom), p_.text);
        } else {
            DrawTextRect(label, tfButton_, RectF(x + offset, cy - 21, x + col - 36, cy + 2), p_.text);
            DrawTextRect(entry.substr(tab + 1), tfSmall_, RectF(x + offset, cy + 1, x + col - 35, cy + 21), p_.muted);
        }
        if (!compact && !narrow)
            DrawTextRect(W("mcp.copy"), tfSmall_, RectF(x + col - 90, cy - 12, x + col - 39, cy + 12),
                         hot ? p_.text : p_.muted, 1, end);
        Glyph(Icon::Copy, x + col - 23, cy, 16, hot ? p_.text : p_.muted);
        if (!model_.locked) hits_.push_back({id, r});
    }
}

void Ui::PaintGuide(const D2D1_RECT_F& area) {
    struct Topic { ButtonId id; Icon icon; const char* title; const char* body; };
    static constexpr Topic topics[] = {
        {B_GuideControl, Icon::Eye, "guide.control", "guide.control.body"},
        {B_GuideAgent, Icon::Plug, "guide.agent", "guide.agent.body"},
        {B_GuideDisplay, Icon::Monitor, "guide.display", "guide.display.body"},
        {B_GuideBackground, Icon::Copy, "guide.background", "guide.background.body"},
    };
    const float left = area.left, right = area.right;
    const float rowH = area.bottom - area.top < 250 ? 36.0f : 44.0f;
    DrawTextRect(W("guide.title"), tfBrand_, RectF(left, area.top, right, area.top + 26), p_.muted);
    float y = area.top + 31;
    for (const auto& topic : topics) {
        const auto id = topic.id;
        const bool open = guide_ == id;
        const auto r = RectF(left - 10, y, right + 10, y + rowH);
        if (hover_ == id || pressed_ == id) FillRound(r, 8, pressed_ == id ? p_.selected : p_.hover);
        const float cy = y + rowH * 0.5f;
        Glyph(topic.icon, left + 9, cy, 17, p_.secondary);
        DrawTextRect(W(topic.title), tfButton_, RectF(left + 31, y, right - 26, y + rowH), p_.text);
        Glyph(open ? Icon::Up : Icon::Chevron, right - 9, cy, 16, p_.muted);
        hits_.push_back({id, r});
        y += rowH;
        if (open) {
            const auto body = W(topic.body);
            const float bodyH = std::ceil(MeasureHeight(body, tfWrap_, right - left - 57));
            DrawTextRect(body, tfWrap_, RectF(left + 31, y, right - 26, y + bodyH), p_.secondary);
            y += bodyH + 12;
        }
        if (id != topics[std::size(topics) - 1].id) FillRect(RectF(left, y, right, y + 1), p_.line);
        y += 1;
    }
}

void Ui::PaintDesktop(const D2D1_RECT_F& area) {
    const float available = area.right - area.left, h = area.bottom;
    const bool narrow = available < 530, shortView = h < 605;
    const float cx = (area.left + area.right) * 0.5f;
    const float content = std::min(650.0f, available - (narrow ? 40 : 72));
    const float left = cx - content / 2, right = cx + content / 2;
    const auto& state = model_.state;
    const bool detached = state == "detached";
    const bool progress = state == "starting" || state == "stopping";
    const bool blocked = !progress && !detached && model_.SlotBlocked();
    const bool auth = state == "logon-error" && !blocked && model_.doctorOk;

    std::wstring title = W("home.title"), hint;
    auto action = B_Start;
    std::wstring label = W("btn.start");
    Icon icon = Icon::Play;
    if (detached) {
        title = W("home.recover");
        action = B_Reconnect; icon = Icon::Refresh; label = W("btn.reconnect");
    } else if (progress) {
        title = W(model_.stateLabel);
        if (state == "stopping") {
            const auto phase = !model_.logoffAccepted ? "stop.preparing" :
                               model_.stopSeconds < 60 ? "stop.logoff" : "stop.delayed";
            hint = W(i18n::Fmt(phase, model_.stopSeconds));
            action = B_StopInBackground; icon = Icon::None; label = W("stop.background");
        } else {
            action = B_Stop; icon = Icon::Stop; label = W("btn.stop");
        }
    } else if (!model_.doctorReady) {
        title = W("home.wait"); hint.clear(); action = B_None;
    } else if (blocked) {
        const bool occupied = model_.slot == "other";
        title = W(occupied ? "home.busy" : "home.unknown");
        hint = occupied ? W(i18n::Fmt("home.busyHint", model_.childId)) : W("home.unknownHint");
        action = B_CheckSlot; icon = Icon::Refresh; label = W("btn.doctor");
    } else if (!model_.doctorOk) {
        title = W("home.blockedTitle"); hint = W("home.setup");
        action = B_Setup; icon = Icon::Activity; label = W("btn.setup");
    } else if (auth) {
        title = W("home.auth"); hint = W(model_.locked ? "home.unlock" : "home.authHint");
        action = model_.locked ? B_None : B_SignIn; icon = Icon::Lock; label = W("btn.signin");
    } else if (state == "error") {
        title = W("home.error"); hint = W(model_.message);
    }
    const float hh = hint.empty() ? 0.0f : std::clamp(MeasureHeight(hint, tfTagline_, content), 22.0f, 52.0f);
    const bool guide = !progress && !detached && !detailsOpen_ && !narrow && state != "logon-error" &&
                       (state == "stopped" || blocked) && model_.doctorReady;
    const float mark = shortView ? 40.0f : 52.0f;
    const float groupH = mark + (shortView ? 51 : 63) + hh + (action == B_None ? 0 : 36);
    const float guideH = !guide ? 0 : shortView ? 278.0f : 324.0f;
    const float top = area.top + std::max(8.0f, (h - area.top - groupH - guideH) * 0.45f);
    if (progress) PaintProgress(cx, top + mark * 0.5f);
    else PaintMark(cx, top + mark * 0.5f, mark, blocked);
    const float titleY = top + mark + (shortView ? 3 : 9);
    DrawTextRect(title, narrow ? tfState_.Get() : tfTitle_.Get(), RectF(left, titleY, right, titleY + 34), p_.text, 1, center);
    const float hintY = titleY + 36;
    if (!hint.empty()) DrawTextRect(hint, tfTagline_, RectF(left, hintY, right, hintY + hh), p_.muted, 1, center);
    const float by = hintY + hh + (shortView ? 12 : 18);
    const float bw = std::max(124.0f, MeasureWidth(label, tfButton_) + 59);
    const float sw = detached ? MeasureWidth(W("btn.stop"), tfButton_) + 38 : 0;
    const float bx = cx - (bw + sw) / 2;
    if (action != B_None)
        DrawButton(action, label, RectF(bx, by, bx + bw, by + 36), action != B_StopInBackground || !model_.locked,
                   !progress, false, action == B_Stop, icon);
    if (detached)
        DrawButton(B_Stop, W("btn.stop"), RectF(bx + bw + 10, by, bx + bw + sw, by + 36), true, false, false, true);
    if (guide) {
        const float half = std::min(content / 2, 280.0f);
        const float y = by + (shortView ? 56 : 71);
        PaintGuide(RectF(cx - half, y, cx + half, y + (shortView ? 240 : 280)));
    }
}

void Ui::PaintCaption(float width) {
    const bool restored = hwnd_ && IsZoomed(hwnd_);
    const auto previous = rt_->GetAntialiasMode();
    const float scale = DpiScale();
    const auto snap = [scale](float v) { return (std::floor(v * scale) + 0.5f) / scale; };
    for (auto id : {B_Minimize, B_Maximize, B_CloseWindow}) {
        const float left = width - kCaptionW + (id - B_Minimize) * kCaptionButtonW;
        const auto r = RectF(left, 0, std::min(width, left + kCaptionButtonW), kToolbarH - 1);
        const bool hot = hover_ == id, down = pressed_ == id;
        if (hot || down)
            FillRect(r, id == B_CloseWindow ? 0xC42B1C : down ? p_.selected : p_.hover, down ? 0.82f : 1);
        const auto ink = Brush((hot || down) && id == B_CloseWindow ? 0xFFFFFF : p_.text);
        const float x = snap(left + kCaptionButtonW / 2), y = snap(kToolbarH / 2);
        auto line = [&](float a, float b, float c, float d) {
            rt_->DrawLine({x + a, y + b}, {x + c, y + d}, ink, 1);
        };
        if (id == B_CloseWindow) {
            line(-5, -5, 5, 5);
            line(-5, 5, 5, -5);
        } else {
            rt_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
            if (id == B_Minimize) line(-5, 0, 5, 0);
            else if (restored) {
                rt_->DrawRectangle(RectF(x - 5, y - 3, x + 3, y + 5), ink);
                line(-3, -3, -3, -5); line(-3, -5, 5, -5); line(5, -5, 5, 3); line(5, 3, 3, 3);
            } else rt_->DrawRectangle(RectF(x - 5, y - 5, x + 5, y + 5), ink);
            rt_->SetAntialiasMode(previous);
        }
        hits_.push_back({id, r});
    }
}

float Ui::PaintControl(float x) {
    const bool locked = model_.locked;
    const bool active = model_.control && !locked;
    const bool hot = hover_ == B_Control, down = pressed_ == B_Control;
    const auto label = W(locked ? "control.locked" : active ? "control.on" : "control.view");
    const auto r = RectF(x, 7, x + (model_.english ? 104.0f : 82.0f), 33);
    const auto background = active ? (down ? 0x1054C7u : hot ? 0x287FF8u : 0x1268EBu)
                                   : down ? p_.border : hot ? (dark_ ? 0x484848u : 0xDCDCDCu)
                                                          : (dark_ ? 0x383838u : 0xEBEBEBu);
    const auto ink = active ? 0xFFFFFFu : locked ? p_.muted : p_.secondary;
    FillRound(r, 13, background);
    Glyph(locked ? Icon::Lock : active ? Icon::Check : Icon::Eye, x + 18, 20, 15, ink);
    DrawTextRect(label, active ? tfBrand_.Get() : tfButton_.Get(), RectF(x + 26, 7, r.right - 8, 33), ink, 1, center);
    if (!locked) hits_.push_back({B_Control, r});
    return r.right;
}

void Ui::PaintToolbar(float w, bool viewer, float sidebar) {
    FillRect(RectF(0, 0, w, kToolbarH), p_.bg);
    FillRect(RectF(0, kToolbarH - 1, w, kToolbarH), p_.line);
    if (sidebar == 0) {
        Glyph(Icon::Logo, 20, 20, 17, p_.text);
        DrawTextRect(L"AstraDesk", tfBrand_, RectF(36, 0, 104, kToolbarH), p_.text);
    } else if (model_.preferences.compactSidebar) {
        DrawTextRect(L"AstraDesk", tfBrand_, RectF(sidebar + 16, 0, sidebar + 104, kToolbarH), p_.text);
    }
    const bool live = model_.state == "ready";
    const bool enabled = !model_.locked;

    if (viewer) {
        float x = 110;
        if (live) x = PaintControl(x) + 7;
        else {
            const auto label = W(model_.stateLabel);
            const float endX = std::min(258.0f, x + MeasureWidth(label, tfButton_) + 8);
            DrawTextRect(label, tfButton_, RectF(x, 0, endX, kToolbarH), p_.muted);
            x = endX + 6;
        }
        const auto stop = W("btn.confirmStop");
        const auto r = RectF(x, 7, x + std::ceil(MeasureWidth(stop, tfButton_)) + 36, 33);
        const bool hot = enabled && hover_ == B_Stop;
        FillRound(r, 13, p_.fail, pressed_ == B_Stop ? 0.22f : hot ? 0.16f : 0.08f);
        const auto ink = enabled ? p_.fail : p_.muted;
        FillRound(RectF(x + 11, 16, x + 19, 24), 2, ink);
        DrawTextRect(stop, tfButton_, RectF(x + 24, 7, r.right - 8, 33), ink, 1, center);
        if (enabled) hits_.push_back({B_Stop, r});
    }
    float right = w - kCaptionW - 10;
    FillRect(RectF(right + 5, 13, right + 6, 27), p_.line);
    if (live) {
        DrawButton(B_Fullscreen, {}, RectF(right - 30, 5, right, 35), true, false, false, false, Icon::Expand, true);
        right -= 34;
    }
    if (live || model_.state == "stopped" || model_.state == "error" || model_.state == "logon-error") {
        auto label = std::format(L"{} × {}", model_.width, model_.height);
        if (!viewer) label += std::format(L"   ·   {}%", model_.scale);
        const float left = right - std::ceil(MeasureWidth(label, tfButton_)) - 54;
        const auto r = RectF(left, 5, right, 35);
        if (enabled && hover_ == B_Display) FillRound(r, 7, p_.hover);
        Glyph(Icon::Monitor, left + 14, 20, 15, p_.secondary);
        DrawTextRect(label, tfButton_, RectF(left + 27, 5, right - 21, 35), p_.secondary);
        Glyph(Icon::Chevron, right - 12, 20, 13, p_.muted);
        if (enabled) hits_.push_back({B_Display, r});
        right = left - 4;
    }
    const auto settings = W("nav.settings");
    const float width = std::ceil(MeasureWidth(settings, tfButton_)) + 42;
    DrawButton(B_Settings, settings, RectF(right - width, 5, right, 35), enabled, false, false, false, Icon::Settings, true);
}

void Ui::PaintStatusBar(float w, float h) {
    const float y = h - kStatusH;
    FillRect(RectF(0, y, w, h), p_.panel);
    FillRect(RectF(0, y, w, y + 1), p_.line);
    if (NowMs() < toastUntil_ && !toastText_.empty()) {
        DrawTextRect(toastText_, tfSmall_, RectF(15, y, w - 15, h), p_.text, 1, center);
        return;
    }
    if (!model_.locked && (hover_ == B_Control ||
        (hover_ == B_None && focusIndex_ < hits_.size() && hits_[focusIndex_].id == B_Control))) {
        DrawTextRect(W(model_.control ? "control.releaseHint" : "control.takeHint"), tfSmall_,
                     RectF(15, y, w - 15, h), p_.text, 1, center);
        return;
    }
    const ButtonId hint = hover_ != B_None ? hover_ : focusIndex_ < hits_.size() ? hits_[focusIndex_].id : B_None;
    const char* key = nullptr;
    switch (hint) {
        case B_Stop: key = "btn.stop"; break;
        case B_Settings: key = "nav.settings"; break;
        case B_Display: key = "btn.display"; break;
        case B_Fullscreen: key = "btn.fullscreen"; break;
        default: break;
    }
    if (key) {
        auto label = W(key);
        if (hint == B_Fullscreen) label += L"  ·  F11";
        if (hint == B_Display) label += L"  ·  " + W(model_.displayText);
        DrawTextRect(label, tfSmall_, RectF(15, y, w - 15, h), p_.text, 1, center);
        return;
    }
    const bool ready = model_.state == "ready";
    const bool interactive = ready && model_.connected && model_.seatDesktop == "interactive";
    FillRound(RectF(15, y + 9, 21, y + 15), 3, interactive ? p_.ok : p_.warn);
    const auto status = model_.viewerUnknown ? W("v.unknown") :
                        ready ? W(("seatDesktop." + model_.seatDesktop).c_str()) : W(model_.stateLabel);
    const auto session = model_.sessionId ? L"  ·  " + W("f.session") + L" " + std::to_wstring(model_.sessionId) : L"";
    DrawTextRect(status + session, tfSmall_, RectF(31, y, w / 3, h), p_.secondary);
    DrawTextRect(W(model_.hostStatus) + L"   ·   " + W(model_.leaseText), tfSmall_,
                 RectF(w / 3, y, 0.72f * w, h), p_.muted, 1, center);
    DrawTextRect(W(model_.displayText), tfSmall_, RectF(0.72f * w, y, w - 15, h), p_.muted, 1, end);
}

}  // namespace astra::daemon

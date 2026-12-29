#include "daemon/ui.h"

#include "core/i18n.h"
#include "mcp/clients.h"
#include "seat/display.h"

#include <algorithm>
#include <cmath>
#include <windowsx.h>

namespace astra::daemon {
namespace {
using D2D1::RectF;
constexpr auto center = DWRITE_TEXT_ALIGNMENT_CENTER;
constexpr auto trailing = DWRITE_TEXT_ALIGNMENT_TRAILING;
constexpr float padding = 16;
constexpr std::pair<int, int> modes[] = {{1280, 720}, {1366, 768}, {1600, 900}, {1920, 1080},
                                         {1920, 1200}, {2560, 1440}, {3840, 2160}};
constexpr const char* themes[] = {"system", "light", "dark"};
std::wstring W(const char* key) { return i18n::WTr(key); }
}  // namespace

// A separate owned surface keeps menus above the ActiveX child. The normal
// message loop continues to process seat events, hotkeys and lock notifications.
struct Ui::Flyout : std::enable_shared_from_this<Ui::Flyout> {
    enum Action {
        None, Cancel, Accept, Dismiss, Show, Start, Stop, Quit, Control, Chinese, English, Clients, Preferences, Checks, Back,
        Operate, Read, Reset, System = 20, Client = 30, Mode = 50, Scale = 70, CheckUpdate = 80, Preference = 100,
    };
    struct Item {
        int action;
        D2D1_RECT_F rect;
    };
    Ui& owner;
    Ui panel;
    FlyoutKind kind;
    ButtonId anchor;
    HWND window = nullptr;
    HWND shade = nullptr;
    HWND previousFocus = nullptr;
    HDC dc = nullptr;
    HBITMAP pixels = nullptr;
    HGDIOBJ oldBitmap = nullptr;
    SIZE size{};
    ComPtr<ID2D1DCRenderTarget> target;
    float width = 0, height = 0;
    std::vector<Item> items;
    int hover = None, down = None, focus = None;
    bool keyboard = false, disabledOwner = false, saveFailed = false, clients = false;
    bool Confirm() const { return kind == FlyoutKind::Stop || kind == FlyoutKind::Quit; }
    bool Modal() const { return Confirm() || kind == FlyoutKind::Settings; }
    struct Toggle { const char* label; bool ViewerPreferences::*field; };
    static constexpr Toggle toggles[] = {
        {"prefs.showWindow", &ViewerPreferences::showWindow}, {"prefs.notify", &ViewerPreferences::notifyOnHide},
        {"prefs.motion", &ViewerPreferences::animations}, {"prefs.keys", &ViewerPreferences::windowsKeys},
        {"prefs.clipboard", &ViewerPreferences::clipboard}, {"prefs.audio", &ViewerPreferences::audio},
        {"prefs.graphics", &ViewerPreferences::graphicsCompatibility},
        {"prefs.update", &ViewerPreferences::autoUpdate}};
    bool Live() const { return panel.model_.state == "ready"; }
    explicit Flyout(Ui& parent, FlyoutKind page, ButtonId button)
        : owner(parent), kind(page), anchor(button) {
        panel.model_ = parent.model_;
        panel.SetTheme();
        panel.readOnly_ = parent.readOnly_;
        switch (kind) {
            case FlyoutKind::Stop:
            case FlyoutKind::Quit: width = 368; height = 150; focus = Cancel; break;
            case FlyoutKind::Display: width = 312; height = Live() ? 392.0f : 350.0f; break;
            case FlyoutKind::Settings: width = 380; height = 426; break;
            case FlyoutKind::Tray: width = 242; height = 196; break;
        }
    }
    ~Flyout() {
        panel.DiscardDeviceResources();
        target.Reset();
        if (oldBitmap) SelectObject(dc, oldBitmap);
        if (pixels) DeleteObject(pixels);
        if (dc) DeleteDC(dc);
    }

    void Add(int id, const D2D1_RECT_F& rect) { items.push_back({id, rect}); }
    int Hit(float x, float y) const {
        for (const auto& i : items) {
            const auto& r = i.rect;
            if (x >= r.left && y >= r.top && x < r.right && y < r.bottom) return i.action;
        }
        return None;
    }
    bool Hot(int id) const { return hover == id || down == id || (keyboard && focus == id); }

    D2D1_RECT_F DrawHeading(const std::wstring& title) {
        const auto& p = panel.p_;
        panel.DrawTextRect(title, panel.tfState_, RectF(clients ? 48.0f : 21.0f, 14, width - 55, 46), p.text);
        const auto close = RectF(width - 45, 14, width - 13, 46);
        if (Hot(Dismiss)) panel.FillRound(close, 8, p.hover);
        panel.Glyph(Icon::Close, width - 29, 30, 20, p.secondary);
        return close;
    }

    void Segment(int id, const std::wstring& label, const D2D1_RECT_F& r, bool selected) {
        const auto& p = panel.p_;
        if (selected) {
            panel.FillRound(r, 6, panel.dark_ ? p.selected : p.bg);
            panel.StrokeRound(r, 6, p.border, 0.7f);
        } else if (Hot(id)) panel.FillRound(r, 6, p.hover);
        panel.DrawTextRect(label, panel.tfButton_, r, selected ? p.text : p.secondary, 1, center);
        Add(id, r);
    }

    void DrawSettings() {
        const auto& p = panel.p_;
        const auto& m = panel.model_;
        const auto close = DrawHeading(W("nav.settings"));
        auto note = saveFailed ? W("prefs.error") : L"v" + Utf8ToWide(m.version);
        if (!saveFailed && !m.updateVersion.empty()) note += L" → v" + Utf8ToWide(m.updateVersion);
        panel.DrawTextRect(note, panel.tfSmall_, RectF(125, 14, width - 55, 46), saveFailed ? p.fail : p.muted, 1, trailing);

        auto options = [&](float y, Icon icon, const char* label, int first, int count, auto text, auto selected) {
            panel.Glyph(icon, 29, y + 15, 16, p.secondary);
            panel.DrawTextRect(W(label), panel.tfButton_, RectF(45, y, 138, y + 30), p.text);
            panel.FillRound(RectF(140, y, width - 20, y + 30), 8, p.panel);
            const float step = (width - 164) / count;
            for (int i = 0; i < count; ++i) {
                const float left = 142 + step * i;
                Segment(first + i, text(i), RectF(left, y + 2, left + step, y + 28), selected(i));
            }
        };
        options(50, Icon::Moon, "nav.theme", System, static_cast<int>(std::size(themes)),
                [](int i) { return W((std::string("theme.") + themes[i]).c_str()); },
                [&](int i) { return m.theme == themes[i]; });
        options(84, Icon::Language, "menu.language", Chinese, 2,
                [](int i) { return W(i ? "btn.lang.toEn" : "btn.lang.toZh"); },
                [&](int i) { return m.english == (i == 1); });

        panel.FillRect(RectF(20, 199, width - 20, 200), p.line);
        panel.DrawTextRect(W("prefs.desktop"), panel.tfBrand_, RectF(20, 202, 145, 226), p.muted);
        panel.DrawTextRect(W("prefs.next"), panel.tfSmall_, RectF(145, 202, width - 20, 226), p.muted, 1, trailing);
        for (int i = 0; i < static_cast<int>(std::size(toggles)); ++i) {
            const auto& item = toggles[i];
            const bool on = m.preferences.*item.field;
            const int id = Preference + i;
            const bool updateRow = item.field == &ViewerPreferences::autoUpdate;
            const float y = updateRow ? 380.0f : i < 3 ? 116 + i * 27.0f : 226 + (i - 3) * 27.0f;
            const auto row = RectF(11, y, updateRow ? 194.0f : width - 11, y + (updateRow ? 30 : 27));
            const float cy = (row.top + row.bottom) / 2;
            if (Hot(id)) panel.FillRound(row, 8, down == id ? p.selected : p.hover);
            panel.DrawTextRect(W(item.label), panel.tfButton_, RectF(20, y, row.right - 45, row.bottom), p.text);
            const float right = row.right - 9;
            panel.FillRound(RectF(right - 32, cy - 9, right, cy + 9), 9,
                            on ? 0x1268EB : panel.dark_ ? 0x626262 : 0xB5B5B5);
            const float knob = right - (on ? 9 : 23);
            panel.FillRound(RectF(knob - 7, cy - 7, knob + 7, cy + 7), 7, 0xFFFFFF);
            Add(id, row);
        }
        auto link = [&](int id, float x, Icon icon, const char* label) {
            const auto r = RectF(x, 338, x + 166, 370);
            if (Hot(id)) panel.FillRound(r, 8, down == id ? p.selected : p.hover);
            panel.StrokeRound(r, 8, p.border);
            panel.Glyph(icon, x + 18, 354, 16, p.secondary);
            panel.DrawTextRect(W(label), panel.tfButton_, RectF(x + 34, 338, r.right - 20, 370), p.text);
            if (id == Checks)
                panel.DrawTextRect(L"F2", panel.tfSmall_, RectF(x + 115, 338, r.right - 12, 370), p.muted, 1, trailing);
            else panel.Glyph(Icon::Arrow, r.right - 16, 354, 14, p.muted);
            Add(id, r);
        };
        link(Checks, 20, Icon::Activity, "nav.checks");
        link(Clients, 194, Icon::Plug, "nav.mcp");
        const char* status = "update.check";
        using enum update::State;
        switch (m.updateState) {
            case Checking: status = "update.checking"; break;
            case Downloading: status = "update.download"; break;
            case Ready: status = m.state == "stopped" ? "update.restart" : "update.ready"; break;
            case Failed: status = "update.failed"; break;
            case Current: status = "update.latest"; break;
            case Available: status = "update.available"; break;
            default: break;
        }
        const auto check = RectF(200, 380, width - 12, 410);
        if (Hot(CheckUpdate)) panel.FillRound(check, 8, down == CheckUpdate ? p.selected : p.hover);
        panel.DrawTextRect(W(status), panel.tfButton_, RectF(202, 380, width - 20, 410),
                           m.updateState == Failed ? p.fail : p.secondary, 1, trailing);
        Add(CheckUpdate, check);
        Add(Dismiss, close);
    }

    void DrawClients() {
        const auto& p = panel.p_;
        const auto close = DrawHeading(W("nav.mcp"));
        const auto back = RectF(12, 14, 44, 46);
        if (Hot(Back)) panel.FillRound(back, 8, p.hover);
        panel.Glyph(Icon::Back, 28, 30, 18, p.text);
        Add(Back, back);
        panel.FillRound(RectF(20, 55, width - 20, 87), 8, p.panel);
        Segment(Operate, W("mcp.operate"), RectF(22, 57, width / 2, 85), !panel.readOnly_);
        Segment(Read, W("mcp.read"), RectF(width / 2, 57, width - 22, 85), panel.readOnly_);
        panel.DrawTextRect(W(panel.readOnly_ ? "mcp.readHint" : "mcp.controlHint"), panel.tfSmall_,
                           RectF(21, 89, width - 20, 115), p.muted);
        panel.FillRect(RectF(20, 117, width - 20, 118), p.line);
        float y = 123;
        const float rowHeight = (height - y - 12) / static_cast<float>(std::size(mcp::kClients));
        for (int i = 0; i < static_cast<int>(std::size(mcp::kClients)); ++i) {
            const int id = Client + i;
            const auto& client = mcp::kClients[i];
            const std::wstring entry = client.label;
            const auto tab = entry.find(L'\t');
            const auto name = std::string_view(client.id) == "generic" ? W("mcp.generic") : entry.substr(0, tab);
            const auto row = RectF(10, y, width - 10, y + rowHeight);
            if (Hot(id)) panel.FillRound(row, 8, down == id ? p.selected : p.hover);
            panel.DrawTextRect(name, panel.tfButton_, RectF(21, y, width - 120, row.bottom), p.text);
            if (tab != std::wstring::npos)
                panel.DrawTextRect(entry.substr(tab + 1), panel.tfSmall_, RectF(width - 120, y, width - 49, row.bottom),
                                   p.muted, 1, trailing);
            panel.Glyph(Icon::Copy, width - 29, y + rowHeight / 2, 16, p.secondary);
            Add(id, row);
            y = row.bottom;
        }
        Add(Dismiss, close);
    }

    void DrawConfirmation() {
        const auto& p = panel.p_;
        const auto close = DrawHeading(W(kind == FlyoutKind::Quit ? "confirm.quit" : "confirm.title"));
        panel.DrawTextRect(W("confirm.stop"), panel.tfBody_, RectF(22, 51, width - 20, 83), p.secondary,
                           1, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        const auto label = W(kind == FlyoutKind::Quit ? "btn.quitStop" : "btn.confirmStop");
        const float x = width - 20 - std::max(76.0f, panel.MeasureWidth(label, panel.tfBrand_) + 34);
        const auto cancel = RectF(x - 84, height - 56, x - 8, height - 20);
        const auto accept = RectF(x, height - 56, width - 20, height - 20);
        panel.FillRound(cancel, 18, Hot(Cancel) ? p.selected : p.bg);
        panel.StrokeRound(cancel, 18, p.border);
        panel.DrawTextRect(W("btn.cancel"), panel.tfButton_, cancel, p.text, 1, center);
        panel.FillRound(accept, 18, down == Accept ? 0xA71E24 : Hot(Accept) ? 0xBF222C : 0xD52D37);
        panel.DrawTextRect(label, panel.tfBrand_, accept, 0xFFFFFF, 1, center);
        // The first keyboard action is always cancel. The close glyph never accepts.
        Add(Cancel, cancel);
        Add(Accept, accept);
        Add(Dismiss, close);
    }

    void DrawMenus() {
        const auto& p = panel.p_;
        const auto& m = panel.model_;
        float y = 7;
        auto row = [&](int id, const std::wstring& label, Icon icon = Icon::None, bool checked = false,
                       bool danger = false, const std::wstring& hint = {}, bool enabled = true) {
            const auto r = RectF(7, y, width - 7, y + 34);
            if (enabled && Hot(id)) panel.FillRound(r, 8, down == id ? p.selected : p.hover);
            const auto color = !enabled ? p.muted : danger ? p.fail : p.text;
            if (icon != Icon::None) panel.Glyph(icon, 25, y + 17, 17, color);
            const float left = icon == Icon::None ? 18.0f : 45.0f;
            panel.DrawTextRect(label, panel.tfButton_, RectF(left, y, width - 30, y + 34), color, enabled ? 1 : 0.72f);
            if (checked) panel.Glyph(Icon::Check, width - 26, y + 17, 16, p.text);
            if (!hint.empty())
                panel.DrawTextRect(hint, panel.tfSmall_, RectF(94, y, width - 19, y + 34), p.muted, 1, trailing);
            if (enabled) Add(id, r);
            y += 34;
        };
        auto divider = [&] {
            panel.FillRect(RectF(13, y + 5, width - 13, y + 6), p.line);
            y += 12;
        };
        auto cell = [&](int id, const std::wstring& label, int col, int cols, bool checked) {
            const auto cw = (width - 24) / cols;
            const auto x = 12 + col * cw;
            const auto r = RectF(x + 2, y, x + cw - 2, y + 30);
            if (checked || Hot(id)) panel.FillRound(r, 8, checked ? p.selected : p.hover);
            panel.DrawTextRect(label, checked ? panel.tfBrand_.Get() : panel.tfButton_.Get(), r,
                               checked ? p.text : p.secondary, 1, center);
            Add(id, r);
        };
        if (kind == FlyoutKind::Tray) {
            const bool active = m.state != "stopped" && m.state != "error" && m.state != "logon-error";
            row(Show, W("tray.show"), Icon::Monitor);
            if (active) row(Control, W("control.label"), Icon::Eye, m.control, false, {}, Live() && !m.locked);
            else row(Start, W("tray.start"), Icon::Play, false, false, {},
                     m.doctorReady && m.doctorOk && !m.SlotBlocked() && !m.locked);
            row(Preferences, W("nav.settings"), Icon::Settings, false, false, {}, !m.locked);
            divider();
            row(Stop, W("btn.stop"), Icon::Stop, false, true, {}, active && !m.locked);
            row(Quit, W("tray.quit"), Icon::Close, false, false, {}, !m.locked);
        } else if (kind == FlyoutKind::Display) {
            panel.DrawTextRect(W("menu.resolution"), panel.tfBrand_, RectF(17, 9, width - 15, 37), p.text);
            panel.DrawTextRect(W(Live() ? "btn.displayTemp" : "btn.displaySave"), panel.tfSmall_,
                               RectF(90, 9, width - 17, 37), p.muted, 1, trailing);
            y = 42;
            for (int i = 0; i < static_cast<int>(std::size(modes)); ++i) {
                const auto [w, h] = modes[i];
                cell(Mode + i, std::format(L"{} × {}", w, h), i % 2, 2, m.width == w && m.height == h);
                if (i % 2) y += 34;
            }
            y += 36;
            divider();
            panel.DrawTextRect(W("f.scale"), panel.tfBrand_, RectF(17, y, width - 15, y + 30), p.text);
            y += 35;
            const auto scales = display::AllowedScales();
            for (int i = 0; i < static_cast<int>(scales.size()); ++i) {
                cell(Scale + i, std::to_wstring(scales[i]) + L"%", i % 4, 4, m.scale == scales[i]);
                if (i % 4 == 3) y += 34;
            }
            if (Live()) { divider(); row(Reset, W("btn.reset"), Icon::Refresh); }
        }
    }

    bool Paint() {
        if (!panel.CreateDeviceResources() || !panel.rt_) return false;
        auto rt = panel.rt_.Get();
        items.clear();
        panel.PrepareText();
        rt->BeginDraw();
        rt->Clear(D2D1::ColorF(0u, 0.0f));
        rt->SetTransform(D2D1::Matrix3x2F::Translation(padding, padding));
        const float radius = Modal() ? 18.0f : 13.0f;
        for (float i = 12; i >= 1; --i)
            panel.FillRound(RectF(-i, 3 - i, width + i, height + 3 + i), radius + i, 0, 0.024f - i * 0.0018f);
        const auto box = RectF(0.5f, 0.5f, width - 0.5f, height - 0.5f);
        panel.FillRound(box, radius, panel.dark_ ? 0x292929 : 0xFFFFFF);
        panel.StrokeRound(box, radius, panel.p_.border, 0.8f);
        if (Confirm()) DrawConfirmation();
        else if (clients) DrawClients();
        else if (kind == FlyoutKind::Settings) DrawSettings();
        else DrawMenus();
        if (keyboard && focus) {
            for (const auto& item : items) if (item.action == focus) {
                const auto& r = item.rect;
                panel.StrokeRound(RectF(r.left - 1, r.top - 1, r.right + 1, r.bottom + 1),
                                  Confirm() ? 19.0f : 9.0f, panel.p_.accent, 1, 1.5f);
                break;
            }
        }
        rt->SetTransform(D2D1::Matrix3x2F::Identity());
        if (FAILED(rt->EndDraw())) return false;
        if (!window) return true;
        POINT origin{};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        return UpdateLayeredWindow(window, nullptr, nullptr, &size, dc, &origin, 0, &blend, ULW_ALPHA) != FALSE;
    }

    void Choose(int id) {
        if (owner.flyout_.get() != this || !owner.alive_ || owner.model_.locked) return;
        if (id == CheckUpdate) {
            if (owner.model_.updateState == update::State::Ready && owner.model_.state == "stopped")
                owner.DismissFlyout();
            if (owner.callbacks_.onCheckUpdate) owner.callbacks_.onCheckUpdate();
            return;
        }
        if (id == Clients || id == Back) {
            clients = id == Clients;
            focus = hover = down = None;
            Paint();
            return;
        }
        if (id == Chinese || id == English) {
            if (owner.callbacks_.onLanguage && owner.model_.english != (id == English))
                owner.callbacks_.onLanguage(id == Chinese);
            return;
        }
        if (id >= System && id < System + static_cast<int>(std::size(themes))) {
            const auto theme = themes[id - System];
            if (owner.callbacks_.onTheme && owner.model_.theme != theme) owner.callbacks_.onTheme(theme);
            return;
        }
        if (kind == FlyoutKind::Settings && id >= Preference && id < Preference + static_cast<int>(std::size(toggles))) {
            if (!owner.callbacks_.onPreferences) return;
            auto next = owner.model_.preferences;
            const auto field = toggles[id - Preference].field;
            next.*field = !(next.*field);
            saveFailed = !owner.callbacks_.onPreferences(next);
            if (!saveFailed) panel.model_.preferences = next;
            if (owner.flyout_.get() == this) Paint();
            return;
        }
        if (id == Read || id == Operate) {
            panel.readOnly_ = owner.readOnly_ = id == Read;
            Paint();
            return;
        }
        const bool valid = panel.model_.sessionId == owner.model_.sessionId &&
                           panel.model_.state == owner.model_.state && panel.model_.hostPid == owner.model_.hostPid;
        owner.DismissFlyout();
        if (!valid || owner.model_.locked || !owner.alive_) return;
        switch (id) {
            case Accept: {
                if (!Confirm() || owner.model_.state == "stopping") return;
                const auto& callback = kind == FlyoutKind::Quit ? owner.callbacks_.onQuit : owner.callbacks_.onStop;
                if (callback) callback();
                return;
            }
            case Show: owner.Show(); return;
            case Start: owner.Invoke(B_Start); return;
            case Stop: owner.RequestStop(false); return;
            case Quit: owner.RequestStop(true); return;
            case Control:
                if (!owner.IsVisible()) owner.Show();
                owner.Invoke(B_Control);
                return;
            case Checks:
                if (!owner.detailsOpen_) owner.ToggleDetails();
                return;
            case Preferences:
                if (!owner.IsVisible()) owner.Show();
                owner.Invoke(B_Settings);
                return;
            default: break;
        }
        if (id >= Client && id < Client + static_cast<int>(std::size(mcp::kClients))) {
            if (owner.callbacks_.onCopyConfig)
                owner.callbacks_.onCopyConfig(mcp::kClients[id - Client].id, panel.readOnly_);
        } else if (kind == FlyoutKind::Display && owner.callbacks_.onDisplay) {
            Json request{{"persist", !Live()}};
            const auto scales = display::AllowedScales();
            if (id == Reset && Live()) request["reset"] = true;
            else if (id >= Scale && id < Scale + static_cast<int>(scales.size())) request["scale"] = scales[id - Scale];
            else if (id >= Mode && id < Mode + static_cast<int>(std::size(modes))) {
                const auto [w, h] = modes[id - Mode];
                request["width"] = w;
                request["height"] = h;
            } else return;
            owner.callbacks_.onDisplay(std::move(request));
        }
    }

    void Key(WPARAM key) {
        if (key == VK_ESCAPE && clients) { Choose(Back); return; }
        if (key == VK_ESCAPE) { owner.DismissFlyout(); return; }
        if (key == VK_F2 && kind == FlyoutKind::Settings) { Choose(Checks); return; }
        if (key == VK_RETURN || key == VK_SPACE) {
            if (focus != None) Choose(focus);
            return;
        }
        if (items.empty()) return;
        const bool back = key == VK_UP || key == VK_LEFT || (key == VK_TAB && GetKeyState(VK_SHIFT) < 0);
        if (!back && key != VK_TAB && key != VK_DOWN && key != VK_RIGHT) return;
        const auto n = Confirm() ? size_t{2} : items.size();
        size_t at = 0;
        while (at < n && items[at].action != focus) ++at;
        at = at == n ? (back ? n - 1 : 0) : (at + (back ? n - 1 : 1)) % n;
        focus = items[at].action;
        hover = None;
        keyboard = true;
        Paint();
    }

    static LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        auto* self = reinterpret_cast<Flyout*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            self = static_cast<Flyout*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
        const auto keepAlive = self->shared_from_this();
        if (msg == WM_NCDESTROY) {
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            self->window = nullptr;
        }
        if (msg == WM_CLOSE || (msg == WM_ACTIVATE && LOWORD(wp) == WA_INACTIVE && !self->Modal())) {
            if (self->owner.flyout_.get() == self) self->owner.DismissFlyout();
            return 0;
        }
        if (msg == WM_KEYDOWN) {
            if (!(lp & (1L << 30)) || (wp != VK_RETURN && wp != VK_SPACE)) self->Key(wp);
            return 0;
        }
        if (msg == WM_MOUSEMOVE || msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP) {
            const float scale = self->panel.DpiScale();
            const int id = self->Hit(GET_X_LPARAM(lp) / scale - padding, GET_Y_LPARAM(lp) / scale - padding);
            if (msg == WM_MOUSEMOVE) {
                TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&track);
                SetCursor(LoadCursorW(nullptr, id != None ? IDC_HAND : IDC_ARROW));
                if (id == self->hover && !self->keyboard) return 0;
                self->keyboard = false;
                self->hover = id;
            } else if (msg == WM_LBUTTONDOWN) {
                if (!id && !self->Modal()) { self->owner.DismissFlyout(); return 0; }
                self->down = id;
                SetCapture(hwnd);
            } else {
                const bool invoke = id && id == self->down;
                self->down = None;
                if (GetCapture() == hwnd) ReleaseCapture();
                if (invoke) { self->Choose(id); return 0; }
            }
            self->Paint();
            return 0;
        }
        if (msg == WM_CAPTURECHANGED || msg == WM_MOUSELEAVE) {
            if (msg == WM_CAPTURECHANGED) self->down = None;
            self->hover = None;
            if (self->window) self->Paint();
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    bool Open(bool show = true) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = Proc;
        wc.hInstance = owner.instance_;
        wc.lpszClassName = L"AstraDeskFlyout";
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
        const bool tray = !Modal() && anchor == B_None;
        POINT pos{};
        RECT bounds{};
        GetWindowRect(owner.hwnd_, &bounds);
        panel.dpi_ = owner.dpi_;
        if (tray) {
            GetCursorPos(&pos);
            if (auto bar = FindWindowW(L"Shell_TrayWnd", nullptr)) {
                const auto dpi = GetDpiForWindow(bar);
                if (dpi) panel.dpi_ = dpi;
            }
        }
        const float scale = panel.DpiScale();
        auto px = [scale](float v) { return static_cast<LONG>(std::lround(v * scale)); };
        size = {px(width + 2 * padding), px(height + 2 * padding)};
        if (Modal()) {
            pos = {(bounds.left + bounds.right - size.cx) / 2, (bounds.top + bounds.bottom - size.cy) / 2};
        } else if (!tray) {
            const auto it = std::find_if(owner.hits_.begin(), owner.hits_.end(), [&](const Ui::Hit& hit) { return hit.id == anchor; });
            if (it == owner.hits_.end()) return false;
            const auto& r = it->rect;
            pos = {px(r.right + padding) - size.cx, px(r.bottom + 5 - padding)};
            ClientToScreen(owner.hwnd_, &pos);
        }
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        const auto monitor = tray ? MonitorFromPoint(pos, MONITOR_DEFAULTTONEAREST)
                                  : MonitorFromWindow(owner.hwnd_, MONITOR_DEFAULTTONEAREST);
        if (tray) { pos.x -= size.cx - px(padding); pos.y -= size.cy - px(padding - 5); }
        if (GetMonitorInfoW(monitor, &mi)) {
            const LONG gap = px(padding - 6);
            pos.x = std::max(mi.rcWork.left - gap, std::min(pos.x, mi.rcWork.right - size.cx + gap));
            pos.y = std::max(mi.rcWork.top - gap, std::min(pos.y, mi.rcWork.bottom - size.cy + gap));
        }
        dc = CreateCompatibleDC(nullptr);
        if (!dc) return false;
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = size.cx;
        info.bmiHeader.biHeight = -size.cy;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        void* data = nullptr;
        pixels = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &data, nullptr, 0);
        if (!pixels || !data || !(oldBitmap = SelectObject(dc, pixels))) return false;
        const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), scale * 96, scale * 96);
        RECT r{0, 0, size.cx, size.cy};
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, panel.d2d_.put())) ||
            FAILED(panel.d2d_->CreateDCRenderTarget(&props, target.put())) ||
            FAILED(target->BindDC(dc, &r)) || FAILED(target.As(panel.rt_))) return false;
        const auto title = W(kind == FlyoutKind::Quit ? "confirm.quit" : Confirm() ? "confirm.title" :
                             kind == FlyoutKind::Display ? "btn.display" :
                             kind == FlyoutKind::Settings ? "nav.settings" : "menu.more");
        window = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | (tray ? WS_EX_TOPMOST : 0), wc.lpszClassName,
                                 title.c_str(), WS_POPUP, pos.x, pos.y, size.cx, size.cy,
                                 owner.hwnd_, nullptr, owner.instance_, this);
        if (!window || !Paint()) return false;
        if (!show) return true;
        if (Modal()) {
            shade = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", nullptr,
                                     WS_POPUP | SS_BLACKRECT | WS_DISABLED, bounds.left, bounds.top,
                                     bounds.right - bounds.left, bounds.bottom - bounds.top,
                                     owner.hwnd_, nullptr, owner.instance_, nullptr);
            if (shade) {
                if (!owner.fullscreen_ && !IsZoomed(owner.hwnd_)) {
                    const auto diameter = px(16);
                    HRGN clip = CreateRoundRectRgn(0, 0, bounds.right - bounds.left + 1,
                                                   bounds.bottom - bounds.top + 1, diameter, diameter);
                    if (clip && !SetWindowRgn(shade, clip, FALSE)) DeleteObject(clip);
                }
                SetLayeredWindowAttributes(shade, 0, 82, LWA_ALPHA);
                ShowWindow(shade, SW_SHOWNOACTIVATE);
            }
            disabledOwner = IsWindowEnabled(owner.hwnd_) != FALSE;
            if (disabledOwner) EnableWindow(owner.hwnd_, FALSE);
        }
        ShowWindow(window, SW_SHOW);
        if (window) SetForegroundWindow(window);
        if (window) SetFocus(window);
        return true;
    }

    void Close() {
        const bool active = window && GetForegroundWindow() == window;
        if (disabledOwner && IsWindow(owner.hwnd_)) EnableWindow(owner.hwnd_, TRUE);
        if (shade) DestroyWindow(shade);
        if (window) DestroyWindow(window);
        if (active && owner.IsVisible() && previousFocus &&
            (previousFocus == owner.hwnd_ || IsChild(owner.hwnd_, previousFocus))) SetFocus(previousFocus);
        owner.Refresh();
    }
};

void Ui::OpenFlyout(FlyoutKind kind, ButtonId anchor) {
    if (!alive_ || !hwnd_ || model_.locked || (flyout_ && flyout_->Modal())) return;
    DismissFlyout();
    auto dialog = std::make_shared<Flyout>(*this, kind, anchor);
    flyout_ = dialog;
    if (!dialog->Open()) {
        DismissFlyout();
        Toast(i18n::Tr("err.openPanel"));
    }
}

void Ui::RefreshSettings(bool settingsOnly) {
    if (!flyout_) return;
    if (flyout_->kind != FlyoutKind::Settings) {
        if (!settingsOnly) DismissFlyout();
        return;
    }
    auto& panel = flyout_->panel;
    panel.model_ = model_;
    panel.SetTheme();
    flyout_->Paint();
}

void Ui::DismissFlyout() {
    auto current = std::move(flyout_);
    if (current) current->Close();
}

bool Ui::CheckNativeFlyouts() {
    // Run on the hidden frame fixture with local callbacks. Exercise the real
    // layered window and keyboard path without foreground activation or RDP.
    bool stopped = false, quit = false;
    callbacks_.onStop = [&] { stopped = true; };
    callbacks_.onQuit = [&] { quit = true; };
    alive_ = true;
    model_.state = "ready";
    model_.sessionId = 90;
    model_.hostPid = 42;
    model_.theme = "dark";
    hits_ = {{B_Display, RectF(642, 5, 772, 35)}};
    auto open = [&](FlyoutKind kind) {
        DismissFlyout();
        const auto anchor = kind == FlyoutKind::Display ? B_Display : B_None;
        flyout_ = std::make_shared<Flyout>(*this, kind, anchor);
        return flyout_->Open(false) && flyout_->window && !IsWindowVisible(flyout_->window);
    };
    ScopeExit cleanup([&] {
        DismissFlyout();
        callbacks_ = {};
        alive_ = false;
    });
    auto key = [&](WPARAM code) {
        if (flyout_) SendMessageW(flyout_->window, WM_KEYDOWN, code, 0);
    };
    for (auto kind : {FlyoutKind::Stop, FlyoutKind::Quit, FlyoutKind::Settings, FlyoutKind::Display,
                      FlyoutKind::Tray}) {
        if (!open(kind)) return false;
        key(VK_ESCAPE);
        if (flyout_ || stopped || quit) return false;
    }
    bool writable = true;
    callbacks_.onPreferences = [&](const ViewerPreferences& next) {
        if (writable) model_.preferences = next;
        return writable;
    };
    callbacks_.onTheme = [&](std::string value) {
        auto next = model_;
        next.theme = std::move(value);
        SetModel(next);
    };
    callbacks_.onLanguage = [&](bool chinese) {
        auto next = model_;
        next.english = !chinese;
        SetModel(next);
    };
    if (!open(FlyoutKind::Settings)) return false;
    key(VK_RIGHT);
    key(VK_SPACE);
    if (!flyout_ || flyout_->panel.model_.theme != "system") return false;
    for (int i = 0; i < 4; ++i) key(VK_RIGHT);
    key(VK_RETURN);
    if (!flyout_ || !flyout_->panel.model_.english) return false;
    key(VK_RIGHT);
    key(VK_SPACE);
    if (!flyout_ || model_.preferences.showWindow || flyout_->panel.model_.preferences.showWindow) return false;
    bool checked = false;
    callbacks_.onCheckUpdate = [&] { checked = true; };
    flyout_->Choose(Flyout::CheckUpdate);
    flyout_->Choose(Flyout::Preference + 6);
    if (!model_.preferences.graphicsCompatibility || !model_.preferences.autoUpdate) return false;
    flyout_->Choose(Flyout::Preference + 7);
    if (!checked || model_.preferences.autoUpdate) return false;
    writable = false;
    key(VK_RETURN);
    if (!flyout_ || !flyout_->saveFailed || flyout_->panel.model_.preferences.showWindow) return false;
    flyout_->Choose(Flyout::Clients);
    if (!flyout_ || !flyout_->clients) return false;
    flyout_->Choose(Flyout::Read);
    if (!readOnly_ || !flyout_->panel.readOnly_) return false;
    key(VK_ESCAPE);
    if (!flyout_ || flyout_->clients) return false;
    key(VK_F2);
    if (flyout_ || !detailsOpen_) return false;
    ToggleDetails();
    bool copied = false;
    callbacks_.onCopyConfig = [&](std::string client, bool readOnly) { copied = client == "codex" && readOnly; };
    if (!open(FlyoutKind::Settings)) return false;
    auto settings = flyout_;
    settings->Choose(Flyout::Clients);
    settings->Choose(Flyout::Client);
    if (flyout_ || !copied || !open(FlyoutKind::Stop)) return false;
    key(VK_RETURN);
    if (flyout_ || stopped || quit || !open(FlyoutKind::Quit)) return false;
    key(VK_TAB);
    auto changed = model_;
    changed.locked = true;
    SetModel(changed);
    if (flyout_ || stopped || quit) return false;
    changed.locked = false;
    SetModel(changed);
    if (!open(FlyoutKind::Stop)) return false;
    key(VK_TAB);
    ++model_.sessionId;
    key(VK_RETURN);
    if (flyout_ || stopped || quit || !open(FlyoutKind::Stop)) return false;
    key(VK_TAB);
    key(VK_RETURN);
    return stopped && !quit && !flyout_;
}

bool Ui::RenderFlyoutPreview(const UiModel& model, ID2D1RenderTarget* target, std::string_view name) {
    if (hwnd_ || !target) return false;
    model_ = model;
    const auto kind = name.starts_with("stop") ? FlyoutKind::Stop : name.starts_with("quit") ? FlyoutKind::Quit :
                      name.starts_with("display") ? FlyoutKind::Display :
                      name.starts_with("tray") ? FlyoutKind::Tray : FlyoutKind::Settings;
    Flyout dialog(*this, kind, B_None);
    dialog.clients = name.starts_with("mcp");
    dialog.panel.readOnly_ = name == "mcp-read";
    target->AddRef();
    dialog.panel.rt_.Attach(target);
    if (!dialog.Paint() || dialog.items.empty()) return false;
    const auto size = target->GetSize();
    if (size.width + 0.5f < dialog.width + 2 * padding || size.height + 0.5f < dialog.height + 2 * padding) return false;
    for (const auto& i : dialog.items) {
        const auto& r = i.rect;
        if (r.left < 0 || r.top < 0 || r.right > dialog.width || r.bottom > dialog.height ||
            dialog.Hit((r.left + r.right) / 2, (r.top + r.bottom) / 2) != i.action) return false;
    }
    if (kind == FlyoutKind::Settings) {
        auto has = [&](int id) {
            return std::any_of(dialog.items.begin(), dialog.items.end(), [&](const Flyout::Item& item) { return item.action == id; });
        };
        if (!has(Flyout::Dismiss)) return false;
        if (dialog.clients) {
            if (!has(Flyout::Operate) || !has(Flyout::Read) || !has(Flyout::Back)) return false;
            for (int i = 0; i < static_cast<int>(std::size(mcp::kClients)); ++i)
                if (!has(Flyout::Client + i)) return false;
        } else {
            for (int id : {Flyout::Checks, Flyout::Clients, Flyout::Chinese, Flyout::English, Flyout::CheckUpdate})
                if (!has(id)) return false;
            for (int i = 0; i < static_cast<int>(std::size(themes)); ++i)
                if (!has(Flyout::System + i)) return false;
            for (int i = 0; i < static_cast<int>(std::size(Flyout::toggles)); ++i)
                if (!has(Flyout::Preference + i)) return false;
        }
    }
    if (kind == FlyoutKind::Tray && std::none_of(dialog.items.begin(), dialog.items.end(),
        [](const Flyout::Item& item) { return item.action == Flyout::Preferences; })) return false;
    if (dialog.Confirm()) {
        if (dialog.focus != Flyout::Cancel || dialog.items.size() != 3 ||
            dialog.items.back().action != Flyout::Dismiss) return false;
        dialog.Key(VK_TAB);
        if (dialog.focus != Flyout::Accept) return false;
        dialog.Key(VK_TAB);
        if (dialog.focus != Flyout::Cancel) return false;
        dialog.keyboard = false;
        return dialog.Paint();
    }
    return true;
}

}  // namespace astra::daemon

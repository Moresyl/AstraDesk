#include "seat/desktop.h"

#include "core/pipe.h"
#include "seat/display.h"
#include "seat/element_actions.h"

#include <dwmapi.h>
#include <uiautomation.h>

namespace astra::desktop {
namespace {

using Element = ComPtr<IUIAutomationElement>;

const char* Kind(CONTROLTYPEID id) {
    switch (id) {
        case UIA_ButtonControlTypeId: return "button";
        case UIA_CheckBoxControlTypeId: return "checkbox";
        case UIA_RadioButtonControlTypeId: return "radio";
        case UIA_ComboBoxControlTypeId: return "combobox";
        case UIA_EditControlTypeId: return "edit";
        case UIA_HyperlinkControlTypeId: return "link";
        case UIA_ImageControlTypeId: return "image";
        case UIA_ListItemControlTypeId: return "listitem";
        case UIA_ListControlTypeId: return "list";
        case UIA_MenuControlTypeId: return "menu";
        case UIA_MenuBarControlTypeId: return "menubar";
        case UIA_MenuItemControlTypeId: return "menuitem";
        case UIA_ProgressBarControlTypeId: return "progressbar";
        case UIA_ScrollBarControlTypeId: return "scrollbar";
        case UIA_SliderControlTypeId: return "slider";
        case UIA_TabControlTypeId: return "tab";
        case UIA_TabItemControlTypeId: return "tabitem";
        case UIA_TextControlTypeId: return "text";
        case UIA_ToolBarControlTypeId: return "toolbar";
        case UIA_TreeControlTypeId: return "tree";
        case UIA_TreeItemControlTypeId: return "treeitem";
        case UIA_GroupControlTypeId: return "group";
        case UIA_WindowControlTypeId: return "window";
        case UIA_PaneControlTypeId: return "pane";
        case UIA_DocumentControlTypeId: return "document";
        case UIA_TableControlTypeId: return "table";
        case UIA_DataGridControlTypeId: return "grid";
        case UIA_DataItemControlTypeId: return "dataitem";
        case UIA_TitleBarControlTypeId: return "titlebar";
        default: return "other";
    }
}

std::string Label(IUIAutomationElement* node, bool name, Json& metadata) {
    BSTR b = nullptr;
    const HRESULT hr = name ? node->get_CachedName(&b) : node->get_CachedAutomationId(&b);
    ScopeExit free([&] { SysFreeString(b); });
    if (FAILED(hr) || !b) return {};
    if (SysStringLen(b) > 256) metadata[name ? "nameTruncated" : "automationIdTruncated"] = true;
    size_t length = std::min<size_t>(SysStringLen(b), 256);
    if (length && IS_HIGH_SURROGATE(b[length - 1])) --length;
    return WideToUtf8(std::wstring_view(b, length));
}

struct Node {
    Element element;
    int parent;
    int depth;
};

Json Describe(const Node& node, size_t index, bool& descend) {
    auto* e = node.element.Get();
    CONTROLTYPEID id = 0;
    e->get_CachedControlType(&id);
    Json j{{"index", index}, {"parent", node.parent}, {"depth", node.depth}, {"kind", Kind(id)}, {"controlType", id}};
    BOOL flag = FALSE;
    if (SUCCEEDED(e->get_CachedIsEnabled(&flag))) j["enabled"] = flag != FALSE;
    if (SUCCEEDED(e->get_CachedIsOffscreen(&flag))) j["offscreen"] = flag != FALSE;
    if (SUCCEEDED(e->get_CachedHasKeyboardFocus(&flag)) && flag) j["focused"] = true;
    RECT rect{};
    if (SUCCEEDED(e->get_CachedBoundingRectangle(&rect)) && rect.right > rect.left && rect.bottom > rect.top) {
        j["rect"] = Json{{"x", rect.left}, {"y", rect.top},
                         {"width", int64_t(rect.right) - rect.left}, {"height", int64_t(rect.bottom) - rect.top}};
    }
    // Treat an indeterminate password flag conservatively on editable controls.
    const auto password = e->get_CachedIsPassword(&flag);
    if ((SUCCEEDED(password) && flag) || (FAILED(password) && id == UIA_EditControlTypeId)) {
        j["password"] = true;
        descend = false;
        return j;
    }
    if (auto label = Label(e, true, j); !label.empty()) j["name"] = std::move(label);
    if (auto key = Label(e, false, j); !key.empty()) j["automationId"] = std::move(key);
    return j;
}

bool Matches(const Json& query, const Json& item) {
    if (item.boolVal("password")) return false;
    for (const char* key : {"kind", "automationId", "name"}) {
        if (!query.contains(key)) continue;
        if (item.str(key) != query.str(key) || item.boolVal(std::string(key) + "Truncated")) return false;
    }
    if (query.contains("enabled") && (!item.contains("enabled") || item.boolVal("enabled") != query.boolVal("enabled")))
        return false;
    return true;
}

Json Inspect(HWND window, int maxNodes, int maxDepth, bool requireForeground, const Json* target = nullptr,
             const std::string& action = {}, const std::function<bool()>& active = {}, bool includeActions = false) {
    display::MakeThreadDpiAware();
    if (maxNodes < 1 || maxNodes > 300 || maxDepth < 0 || maxDepth > 10)
        return MakeError("expected maxNodes 1-300 and maxDepth 0-10", "bad_arg");
    DWORD pid = 0;
    if (!window || !GetWindowThreadProcessId(window, &pid) || !pid)
        return MakeError("no foreground window", "not_found");
    const auto sameWindow = [&] {
        DWORD owner = 0;
        return (!requireForeground || window == GetForegroundWindow()) &&
               GetWindowThreadProcessId(window, &owner) && owner == pid;
    };
    const auto changed = [] { return MakeError("foreground window changed", "target_changed"); };
    if (!sameWindow() || (target && target->contains("pid") && target->intVal("pid") != pid)) return changed();

    const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(co) && co != RPC_E_CHANGED_MODE) return MakeError("COM unavailable", "uia_unavailable");
    ScopeExit uninit([co] { if (SUCCEEDED(co)) CoUninitialize(); });
    ComPtr<IUIAutomation2> automation;
    if (FAILED(CoCreateInstance(CLSID_CUIAutomation8, nullptr, CLSCTX_INPROC_SERVER, __uuidof(IUIAutomation2),
                                reinterpret_cast<void**>(automation.put()))) || !automation)
        return MakeError("UI Automation unavailable", "uia_unavailable");
    automation->put_ConnectionTimeout(1000);
    automation->put_TransactionTimeout(1000);
    ComPtr<IUIAutomationTreeWalker> walker;
    ComPtr<IUIAutomationCacheRequest> cache;
    if (FAILED(automation->get_ControlViewWalker(walker.put())) || !walker ||
        FAILED(automation->CreateCacheRequest(cache.put())) || !cache || FAILED(cache->put_TreeScope(TreeScope_Element)))
        return MakeError("cannot prepare the UI Automation cache", "uia_unavailable");
    for (const auto prop : {UIA_ControlTypePropertyId, UIA_NamePropertyId, UIA_AutomationIdPropertyId,
                            UIA_IsPasswordPropertyId, UIA_IsEnabledPropertyId, UIA_HasKeyboardFocusPropertyId,
                            UIA_IsOffscreenPropertyId, UIA_BoundingRectanglePropertyId}) {
        if (FAILED(cache->AddProperty(prop))) return MakeError("cannot cache control properties", "uia_unavailable");
    }
    if (includeActions && !uia::RequestActions(cache.Get()))
        return MakeError("cannot cache control capabilities", "uia_unavailable");
    const auto start = NowMs();
    Element root;
    if (FAILED(automation->ElementFromHandleBuildCache(window, cache.Get(), root.put())) || !root)
        return MakeError("window is unavailable to UI Automation", "uia_unavailable");
    // Breadth-first. Avoid FindAll(Descendants) on a potentially unbounded
    // document. Each walker operation fetches all properties in one request.
    std::vector<Node> nodes;
    nodes.reserve(static_cast<size_t>(maxNodes));
    nodes.push_back({std::move(root), -1, 0});
    Json items = Json::array();
    bool truncated = false, partial = false, timedOut = false, depthLimitReached = false;
    for (size_t i = 0; i < nodes.size(); ++i) {
        const auto& node = nodes[i];
        const bool atLimit = node.depth == maxDepth;
        depthLimitReached |= atLimit;
        bool descend = true;
        auto item = Describe(node, i, descend);
        if (includeActions && !item.boolVal("password")) uia::DescribeActions(node.element.Get(), item);
        items.push(std::move(item));
        if (!descend || truncated || timedOut) continue;
        // Reads stay within the requested depth. Before a write, distinguish
        // a leaf from a subtree that could conceal another matching control.
        // Never descend into a password control or retain out-of-scope data.
        if (atLimit && action.empty()) continue;
        if (!sameWindow()) return changed();
        Element child;
        for (;;) {
            if (NowMs() - start >= 2500) { timedOut = true; break; }
            Element next;
            const HRESULT hr = atLimit
                ? walker->GetFirstChildElement(node.element.Get(), next.put())
                : !child
                ? walker->GetFirstChildElementBuildCache(node.element.Get(), cache.Get(), next.put())
                : walker->GetNextSiblingElementBuildCache(child.Get(), cache.Get(), next.put());
            if (FAILED(hr)) { partial = true; break; }
            if (!next) break;
            if (atLimit || nodes.size() >= static_cast<size_t>(maxNodes)) { truncated = true; break; }
            child = std::move(next);
            nodes.push_back({child, static_cast<int>(i), node.depth + 1});
        }
    }
    if (!sameWindow()) return changed();
    Json result{{"hwnd", reinterpret_cast<intptr_t>(window)}, {"pid", pid}, {"count", items.size()},
                {"truncated", truncated || timedOut}, {"partial", partial}, {"timedOut", timedOut},
                {"maxDepth", maxDepth}, {"depthLimitReached", depthLimitReached}, {"elapsedMs", NowMs() - start}};
    if (target) {
        size_t count = 0, selected = 0;
        for (size_t i = 0; i < items.size(); ++i) {
            if (Matches(*target, items.asArray()[i])) {
                selected = i;
                ++count;
            }
        }
        result["matches"] = count;
        if (count == 0) return MakeError("control not found in search scope", "not_found", std::move(result));
        if (count != 1) return MakeError("refine the control selector", "ambiguous", std::move(result));
        auto match = std::move(items.asArray()[selected]);
        if (!action.empty()) {
            if (partial || truncated || timedOut)
                return MakeError("incomplete scan, refusing an ambiguous action", "incomplete_tree", std::move(result));
            // Labels and state can change while walking siblings. Refresh the same
            // provider and verify both the selector and input desktop immediately
            // before calling a control pattern. Never fall back to a mouse click.
            Element current;
            if (FAILED(nodes[selected].element->BuildUpdatedCache(cache.Get(), current.put())) || !current)
                return changed();
            bool descend = false;
            auto fresh = Describe(Node{current, nodes[selected].parent, nodes[selected].depth}, selected, descend);
            if (!Matches(*target, fresh) || fresh.str("kind") != match.str("kind") ||
                fresh.str("name") != match.str("name") || fresh.str("automationId") != match.str("automationId"))
                return changed();
            if (!fresh.boolVal("enabled") ||
                (requireForeground && fresh.boolVal("offscreen", true) && action != "scroll_into_view"))
                return MakeError("control is unavailable", "element_unavailable");
            const HRESULT hr = uia::Perform(current.Get(), *target, [&] { return active() && sameWindow(); }, result);
            if (hr == E_ACCESSDENIED) return MakeError("control is not writable", "element_unavailable");
            if (hr == E_INVALIDARG) return MakeError("invalid control value", "bad_arg");
            if (hr == E_ABORT) return changed();
            if (hr == E_NOINTERFACE)
                return MakeError("control does not support this pattern", "unsupported_pattern");
            if (FAILED(hr)) return MakeError("UI Automation action failed", "uia_failed");
            result["action"] = action;
            result["dispatched"] = true;
            if (result.contains("verified") && !result.boolVal("verified"))
                return MakeError("write dispatched but not confirmed, inspect before retrying",
                                 "value_unconfirmed", std::move(result));
            // A provider may expose field contents as its accessible name.
            if (action == "set_value") fresh.erase("name");
            match = std::move(fresh);
        }
        result["element"] = std::move(match);
        return MakeOk(std::move(result));
    }
    result["elements"] = std::move(items);
    return MakeOk(std::move(result));
}

}  // namespace

Json InspectElements(HWND window, int maxNodes, int maxDepth, bool requireForeground, bool includeActions) {
    return Inspect(window, maxNodes, maxDepth, requireForeground, nullptr, {}, {}, includeActions);
}

Json InspectWindow(HWND window, const Json& request, const std::function<bool()>& active,
                   const CaptureImage& capture, bool requireForeground) {
    const auto maxWidth = request.intVal("maxWidth", 960);
    const auto count = request.intVal("maxNodes", 80), depth = request.intVal("maxDepth", 5);
    for (const auto key : {"pid", "hwnd", "maxNodes", "maxDepth", "maxWidth"}) {
        if (const auto* v = request.find(key); v && !v->isInt()) return MakeError("expected integer", "bad_arg");
    }
    if (const auto* actions = request.find("includeActions"); actions && !actions->isBool())
        return MakeError("invalid includeActions", "bad_arg");
    const auto baseline = request.str("ifFrame");
    if (count < 1 || count > 300 || depth < 0 || depth > 10 || maxWidth < 64 || maxWidth > 1920 ||
        (request.contains("ifFrame") && (baseline.empty() || baseline.size() > 128)) ||
        request.contains("path") || request.contains("inline") || request.contains("region"))
        return MakeError("invalid inspection options", "bad_arg");
    const auto changed = [] { return MakeError("foreground window or bounds changed", "target_changed"); };
    const auto inactive = [] { return MakeError("seat desktop unavailable", "seat_desktop_inactive"); };
    display::MakeThreadDpiAware();
    DWORD pid = 0;
    if (!window || !GetWindowThreadProcessId(window, &pid) || !pid) return MakeError("no foreground window", "not_found");
    if ((request.contains("pid") && request.intVal("pid") != pid) ||
        (request.contains("hwnd") && request.intVal("hwnd") != reinterpret_cast<intptr_t>(window))) return changed();

    // The screen crop can include overlays. These checks detect common focus,
    // geometry and desktop races, not arbitrary changes to UI contents.
    const auto bounds = [&](RECT& rect) {
        DWORD owner = 0;
        if ((requireForeground && GetForegroundWindow() != window) ||
            !GetWindowThreadProcessId(window, &owner) || owner != pid || !IsWindowVisible(window) || IsIconic(window))
            return false;
        RECT frame{};
        if (FAILED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame))) ||
            IsRectEmpty(&frame)) {
            if (!GetWindowRect(window, &frame)) return false;
        }
        const RECT screen{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
        return IntersectRect(&rect, &frame, &screen) != FALSE;
    };
    const auto start = NowMs();
    RECT rect{};
    if (!active()) return inactive();
    if (!bounds(rect)) return changed();
    const auto stable = [&] {
        RECT current{};
        return bounds(current) && EqualRect(&rect, &current);
    };
    auto tree = InspectElements(window, static_cast<int>(count), static_cast<int>(depth), requireForeground,
                                request.boolVal("includeActions"));
    if (!IsOk(tree)) return tree;
    if (!active()) return inactive();
    if (!stable() || tree["result"].intVal("pid") != pid) return changed();
    Json shot{{"inline", true}, {"format", "jpeg"}, {"quality", 80}, {"cursor", false}, {"maxWidth", maxWidth},
              {"region", Json{{"x", rect.left}, {"y", rect.top},
                              {"width", rect.right - rect.left}, {"height", rect.bottom - rect.top}}}};
    if (!baseline.empty()) shot["ifFrame"] = baseline;
    auto image = capture(shot, active);
    if (!active()) return inactive();
    if (!stable()) return changed();
    if (!IsOk(image)) return image;
    tree["result"]["image"] = std::move(image["result"]);
    tree["result"]["totalElapsedMs"] = NowMs() - start;
    return tree;
}

Json TargetElement(HWND window, const Json& request, bool mutate, const std::function<bool()>& active,
                   bool requireForeground) {
    for (const auto key : {"name", "automationId", "kind"}) {
        if (!request.contains(key)) continue;
        const auto field = request.str(key);
        if (field.empty() || field.size() > 1024 || field.find('\0') != std::string::npos)
            return MakeError("invalid control selector", "bad_arg");
    }
    if (!request.contains("name") && !request.contains("automationId"))
        return MakeError("provide an exact name or automationId", "bad_arg");
    if (const auto* enabled = request.find("enabled"); enabled && (!enabled->isBool() || mutate))
        return MakeError("enabled is a wait filter", "bad_arg");
    for (const auto key : {"pid", "hwnd", "maxNodes", "maxDepth", "timeoutMs"}) {
        if (const auto* v = request.find(key); v && !v->isInt()) return MakeError("expected integer", "bad_arg");
    }
    const auto limit = request.intVal("maxNodes", 160), depth = request.intVal("maxDepth", 8);
    const auto timeout = request.intVal("timeoutMs", 0);
    if (limit < 1 || limit > 300 || depth < 0 || depth > 10 || timeout < 0 || timeout > 30000)
        return MakeError("invalid control search limits", "bad_arg");
    const auto action = request.str("action");
    if (mutate && (!request.contains("pid") || !request.contains("hwnd") || request.contains("timeoutMs")))
        return MakeError("expected pid, hwnd and action", "bad_arg");
    if (!uia::ValidAction(request, mutate)) return MakeError("invalid control action parameters", "bad_arg");

    DWORD pid = 0;
    if (!window || !GetWindowThreadProcessId(window, &pid) || !pid)
        return MakeError("no foreground window", "not_found");
    if ((request.contains("pid") && request.intVal("pid") != pid) ||
        (request.contains("hwnd") && request.intVal("hwnd") != reinterpret_cast<intptr_t>(window)))
        return MakeError("foreground target changed", "target_changed");
    const auto start = NowMs();
    const auto deadline = start + timeout;
    for (int attempts = 1;; ++attempts) {
        DWORD current = 0;
        if (!active() || !GetWindowThreadProcessId(window, &current) || current != pid)
            return MakeError("foreground target changed", "target_changed");
        auto response = Inspect(window, static_cast<int>(limit), static_cast<int>(depth),
                                requireForeground, &request, action, active);
        const auto now = NowMs();
        if (auto* result = IsOk(response) ? response.find("result") : &response) {
            (*result)["elapsedMs"] = now - start;
            (*result)["attempts"] = attempts;
        }
        if (mutate || response.str("errorCode") != "not_found" || now >= deadline) return response;
        Sleep(static_cast<DWORD>(std::min<uint64_t>(deadline - now, 150)));
    }
}

}  // namespace astra::desktop

#include "seat/element_actions.h"

#include <uiautomation.h>
#include <cmath>

namespace astra::desktop::uia {
namespace {

// Request the actual property value. UIA's normal fallback would silently treat
// missing information about read-only state as a definite "writable".
struct Cached {
    VARIANT value{};
    Cached(IUIAutomationElement* item, PROPERTYID property) {
        if (FAILED(item->GetCachedPropertyValueEx(property, TRUE, &value))) VariantClear(&value);
    }
    Cached(const Cached&) = delete;
    ~Cached() { VariantClear(&value); }
    bool Is(bool expected = true) const {
        return value.vt == VT_BOOL && (value.boolVal != VARIANT_FALSE) == expected;
    }
    bool Number() const { return value.vt == VT_R8 && std::isfinite(value.dblVal); }
    int Integer() const { return value.vt == VT_I4 ? value.lVal : -1; }
};

bool NotPassword(IUIAutomationElement* item) {
    BOOL password = TRUE;
    return SUCCEEDED(item->get_CurrentIsPassword(&password)) && !password;
}

template<class T, class Method>
HRESULT ApplyPattern(IUIAutomationElement* element, PATTERNID pattern,
                     const std::function<bool()>& valid, Method perform) {
    ComPtr<T> provider;
    const HRESULT hr = element->GetCurrentPatternAs(pattern, __uuidof(T), reinterpret_cast<void**>(provider.put()));
    if (FAILED(hr) || !provider) return E_NOINTERFACE;
    return valid() ? perform(provider.Get()) : E_ABORT;
}

// Only a boolean leaves the comparison. Never send the field's prior or new
// value back through the agent, including when verification fails.
template<class Verify>
HRESULT CheckWrite(HRESULT hr, const std::function<bool()>& valid, Json& result, Verify verify) {
    if (FAILED(hr)) return hr;
    result["dispatched"] = true;
    result["verified"] = false;
    const auto deadline = NowMs() + 800;
    while (valid()) {
        if (verify()) {
            result["verified"] = true;
            break;
        }
        if (NowMs() >= deadline) break;
        Sleep(50);
    }
    return S_OK;
}

HRESULT SetText(IUIAutomationElement* item, const Json& req, const std::function<bool()>& valid, Json& result) {
    const auto expected = Utf8ToWide(req.str("value"));
    return ApplyPattern<IUIAutomationValuePattern>(item, UIA_ValuePatternId, valid, [&](auto* p) -> HRESULT {
        BOOL readOnly = TRUE;
        if (FAILED(p->get_CurrentIsReadOnly(&readOnly)) || readOnly || !NotPassword(item)) return E_ACCESSDENIED;
        if (!valid()) return E_ABORT;
        BSTR value = SysAllocStringLen(expected.data(), static_cast<UINT>(expected.size()));
        if (!value) return E_OUTOFMEMORY;
        ScopeExit free([&] { SysFreeString(value); });
        return CheckWrite(p->SetValue(value), valid, result, [&] {
            if (!NotPassword(item)) return false;
            BSTR actual = nullptr;
            ScopeExit release([&] { SysFreeString(actual); });
            return SUCCEEDED(p->get_CurrentValue(&actual)) && actual &&
                   std::wstring_view(actual, SysStringLen(actual)) == expected;
        });
    });
}

HRESULT SetRange(IUIAutomationElement* item, const Json& req, const std::function<bool()>& valid, Json& result) {
    const auto number = req.doubleVal("number");
    return ApplyPattern<IUIAutomationRangeValuePattern>(item, UIA_RangeValuePatternId, valid, [&](auto* p) -> HRESULT {
        BOOL readOnly = TRUE;
        double lo = 0, hi = 0;
        if (FAILED(p->get_CurrentIsReadOnly(&readOnly)) || readOnly || !NotPassword(item)) return E_ACCESSDENIED;
        if (FAILED(p->get_CurrentMinimum(&lo)) || FAILED(p->get_CurrentMaximum(&hi)) || !std::isfinite(lo) ||
            !std::isfinite(hi) || number < lo || number > hi) return E_INVALIDARG;
        if (!valid()) return E_ABORT;
        return CheckWrite(p->SetValue(number), valid, result, [&] {
            double current = 0;
            return SUCCEEDED(p->get_CurrentValue(&current)) && std::isfinite(current) &&
                   std::abs(current - number) <= std::max(1.0, std::abs(number)) * 1e-12;
        });
    });
}

}  // namespace

bool RequestActions(IUIAutomationCacheRequest* cache) {
    for (const auto id : {UIA_IsKeyboardFocusablePropertyId, UIA_IsInvokePatternAvailablePropertyId,
                          UIA_IsSelectionItemPatternAvailablePropertyId, UIA_IsTogglePatternAvailablePropertyId,
                          UIA_IsScrollPatternAvailablePropertyId, UIA_IsScrollItemPatternAvailablePropertyId,
                          UIA_IsExpandCollapsePatternAvailablePropertyId, UIA_ExpandCollapseExpandCollapseStatePropertyId,
                          UIA_IsValuePatternAvailablePropertyId, UIA_ValueIsReadOnlyPropertyId,
                          UIA_IsRangeValuePatternAvailablePropertyId, UIA_RangeValueIsReadOnlyPropertyId,
                          UIA_RangeValueMinimumPropertyId, UIA_RangeValueMaximumPropertyId,
                          UIA_ToggleToggleStatePropertyId, UIA_SelectionItemIsSelectedPropertyId}) {
        if (FAILED(cache->AddProperty(id))) return false;
    }
    return true;
}

void DescribeActions(IUIAutomationElement* item, Json& description) {
    Json actions = Json::array();
    const bool enabled = description.boolVal("enabled");
    const bool visible = !description.boolVal("offscreen", true);
    const auto add = [&](const char* action) {
        if (enabled && visible) actions.push(action);
    };
    if (Cached(item, UIA_IsKeyboardFocusablePropertyId).Is()) add("focus");
    if (Cached(item, UIA_IsInvokePatternAvailablePropertyId).Is()) add("invoke");
    if (Cached(item, UIA_IsTogglePatternAvailablePropertyId).Is()) {
        add("toggle");
        const int state = Cached(item, UIA_ToggleToggleStatePropertyId).Integer();
        if (state >= 0 && state <= 2) description["toggleState"] = state == 2 ? "mixed" : state ? "on" : "off";
    }
    if (Cached(item, UIA_IsSelectionItemPatternAvailablePropertyId).Is()) {
        add("select");
        const Cached selected(item, UIA_SelectionItemIsSelectedPropertyId);
        if (selected.Is() || selected.Is(false)) description["selected"] = selected.Is();
    }
    if (Cached(item, UIA_IsScrollPatternAvailablePropertyId).Is()) add("scroll");
    if (enabled && Cached(item, UIA_IsScrollItemPatternAvailablePropertyId).Is()) actions.push("scroll_into_view");
    if (Cached(item, UIA_IsExpandCollapsePatternAvailablePropertyId).Is()) {
        const int state = Cached(item, UIA_ExpandCollapseExpandCollapseStatePropertyId).Integer();
        if (state == ExpandCollapseState_Collapsed || state == ExpandCollapseState_Expanded)
            description["expanded"] = state == ExpandCollapseState_Expanded;
        if (state != ExpandCollapseState_LeafNode) {
            if (state != ExpandCollapseState_Expanded) add("expand");
            if (state != ExpandCollapseState_Collapsed) add("collapse");
        }
    }
    if (Cached(item, UIA_IsValuePatternAvailablePropertyId).Is() &&
        Cached(item, UIA_ValueIsReadOnlyPropertyId).Is(false)) add("set_value");
    if (Cached(item, UIA_IsRangeValuePatternAvailablePropertyId).Is()) {
        const Cached lo(item, UIA_RangeValueMinimumPropertyId), hi(item, UIA_RangeValueMaximumPropertyId);
        if (lo.Number() && hi.Number() && lo.value.dblVal <= hi.value.dblVal) {
            description["range"] = Json{{"min", lo.value.dblVal}, {"max", hi.value.dblVal}};
            if (Cached(item, UIA_RangeValueIsReadOnlyPropertyId).Is(false)) add("set_range");
        }
    }
    if (!actions.empty()) description["actions"] = std::move(actions);
}

bool ValidAction(const Json& req, bool mutate) {
    const auto action = req.str("action");
    if (!mutate && req.contains("action")) return false;
    if (req.contains("value") != (action == "set_value") || req.contains("number") != (action == "set_range") ||
        req.contains("direction") != (action == "scroll") || (req.contains("amount") && action != "scroll"))
        return false;
    if (!mutate) return true;
    if (action == "set_value") {
        const auto* value = req.find("value");
        if (!value->isString() || value->asString().size() > 16384 || value->asString().find('\0') != std::string::npos)
            return false;
        const auto wide = Utf8ToWide(value->asString());
        return wide.size() <= 4096 && WideToUtf8(wide) == value->asString();
    }
    if (action == "set_range") return req.find("number")->isNumber() && std::isfinite(req.doubleVal("number"));
    if (action == "scroll") {
        const auto d = req.str("direction");
        const auto size = req.str("amount");
        return (d == "left" || d == "right" || d == "up" || d == "down") &&
               (!req.contains("amount") || size == "small" || size == "large");
    }
    return action == "focus" || action == "invoke" || action == "toggle" || action == "select" ||
           action == "expand" || action == "collapse" || action == "scroll_into_view";
}

HRESULT Perform(IUIAutomationElement* item, const Json& req, const std::function<bool()>& valid, Json& result) {
    if (!valid()) return E_ABORT;
    const auto action = req.str("action");
    if (action == "set_value") return SetText(item, req, valid, result);
    if (action == "set_range") return SetRange(item, req, valid, result);
    if (action == "focus") return item->SetFocus();
    if (action == "invoke")
        return ApplyPattern<IUIAutomationInvokePattern>(item, UIA_InvokePatternId, valid, [](auto* p) { return p->Invoke(); });
    if (action == "toggle")
        return ApplyPattern<IUIAutomationTogglePattern>(item, UIA_TogglePatternId, valid, [](auto* p) { return p->Toggle(); });
    if (action == "select")
        return ApplyPattern<IUIAutomationSelectionItemPattern>(item, UIA_SelectionItemPatternId, valid,
                                                               [](auto* p) { return p->Select(); });
    if (action == "expand" || action == "collapse")
        return ApplyPattern<IUIAutomationExpandCollapsePattern>(item, UIA_ExpandCollapsePatternId, valid,
            [&](auto* p) { return action == "expand" ? p->Expand() : p->Collapse(); });
    if (action == "scroll_into_view")
        return ApplyPattern<IUIAutomationScrollItemPattern>(item, UIA_ScrollItemPatternId, valid,
                                                            [](auto* p) { return p->ScrollIntoView(); });
    if (action == "scroll") {
        const auto d = req.str("direction");
        const bool horizontal = d == "left" || d == "right", large = req.str("amount") == "large";
        const auto delta = d == "left" || d == "up"
            ? (large ? ScrollAmount_LargeDecrement : ScrollAmount_SmallDecrement)
            : (large ? ScrollAmount_LargeIncrement : ScrollAmount_SmallIncrement);
        return ApplyPattern<IUIAutomationScrollPattern>(item, UIA_ScrollPatternId, valid, [&](auto* p) {
            return p->Scroll(horizontal ? delta : ScrollAmount_NoAmount, horizontal ? ScrollAmount_NoAmount : delta);
        });
    }
    return E_INVALIDARG;
}

}  // namespace astra::desktop::uia

#pragma once

#include "core/common.h"
#include "core/json.h"

struct IUIAutomationCacheRequest;
struct IUIAutomationElement;

namespace astra::desktop::uia {

// Opt-in details are fetched in the walker request. No field contents are cached.
bool RequestActions(IUIAutomationCacheRequest* cache);
void DescribeActions(IUIAutomationElement* item, Json& description);
bool ValidAction(const Json& request, bool mutate);
HRESULT Perform(IUIAutomationElement* item, const Json& request,
                const std::function<bool()>& valid, Json& result);

}  // namespace astra::desktop::uia

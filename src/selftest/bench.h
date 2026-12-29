#pragma once

#include "core/json.h"

namespace astra::bench {
Json Readback(int count, bool fixture);
int Run(const std::vector<std::wstring>& args);
}  // namespace astra::bench

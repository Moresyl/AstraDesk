#pragma once

#include "core/common.h"

// Built-in self test (`AstraDesk selftest` / `__selftest`): pure logic checks that
// need no interactive session, so CI and users can verify an installation quickly.

namespace astra::selftest {

struct ViewerReplay {
    static std::vector<std::string> Run();
};

int Run(const std::vector<std::wstring>& args);

}  // namespace astra::selftest

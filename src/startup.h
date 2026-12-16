#pragma once

#include <string>

namespace startup {
bool Enabled();
bool SetEnabled(bool enabled, std::wstring& error);
}  // namespace startup

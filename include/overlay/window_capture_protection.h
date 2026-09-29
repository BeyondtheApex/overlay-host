#pragma once

#include <string>

namespace overlay::platform {

bool set_window_capture_protection(void* native_window, bool enabled,
                                   std::string* error = nullptr);

} // namespace overlay::platform

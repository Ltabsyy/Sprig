// SPDX-License-Identifier: MIT
#pragma once

#ifdef SPRIG_ENABLE_LOGGING
#include <string>

namespace sprig::diagnostics {
// One session on the main thread, enclosing the lifetime of all workers.
class Session {
public:
    Session(const std::string& profile, const char* version) noexcept;
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
private:
    bool opened = false;
};

// Use fixed event names and numeric fields. Never log paths, EXIF or UI text.
void event(const char* format, ...) noexcept;
} // namespace sprig::diagnostics

#define SPRIG_LOG(...) ::sprig::diagnostics::event(__VA_ARGS__)
#else
#define SPRIG_LOG(...) ((void)0)
#endif

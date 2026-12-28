// SPDX-License-Identifier: MIT
#include "diagnostics.hpp"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <filesystem>
#include <string_view>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace sprig::diagnostics {
namespace {
namespace fs = std::filesystem;
using Clock = std::chrono::system_clock;
std::terminate_handler previousTerminate = nullptr;
#ifdef _WIN32
HANDLE file = INVALID_HANDLE_VALUE;
PVOID observer = nullptr;
bool active() { return file != INVALID_HANDLE_VALUE; }
#else
int file = -1;
bool active() { return file >= 0; }
#endif

// Each small record goes straight to the OS in one append. In particular the
// fault path must not acquire a logger mutex, use stdio or allocate memory.
void append(const char* data, size_t size) noexcept {
#ifdef _WIN32
    DWORD written;
    WriteFile(file, data, DWORD(size), &written, nullptr);
#else
    const auto written = ::write(file, data, size);
    (void)written;
#endif
}

unsigned long threadId() noexcept {
#ifdef _WIN32
    return GetCurrentThreadId();
#else
    static std::atomic<unsigned long> next{0};
    thread_local const auto id = ++next;
    return id;
#endif
}

std::uint64_t ticks() noexcept {
#ifdef _WIN32
    return GetTickCount64();
#else
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
#endif
}
std::uint64_t started;

// Bounded, allocation-free prefix shared by regular and emergency writes.
char* prefix(char* line) noexcept {
    char* p = line;
    *p++ = '+';
    p = std::to_chars(p, line + 32, ticks() - started).ptr;
    for (char c : std::string_view("ms tid=")) *p++ = c;
    p = std::to_chars(p, line + 64, threadId()).ptr;
    *p++ = ' ';
    return p;
}

void terminated() noexcept {
    char line[128];
    char* p = prefix(line);
    for (char c : std::string_view("fatal std::terminate\n")) *p++ = c;
    append(line, p - line);
    previousTerminate();
    std::abort();
}

#ifdef _WIN32
LONG CALLBACK observe(EXCEPTION_POINTERS* info) noexcept {
    const auto& ex = *info->ExceptionRecord;
    // Thread-detach faults may be handled by the OS before an unhandled
    // exception filter runs. Observe these without changing their disposition.
    if (ex.ExceptionCode == EXCEPTION_ACCESS_VIOLATION || ex.ExceptionCode == EXCEPTION_IN_PAGE_ERROR ||
        ex.ExceptionCode == EXCEPTION_ILLEGAL_INSTRUCTION || ex.ExceptionCode == EXCEPTION_INT_DIVIDE_BY_ZERO) {
        const DWORD saved = GetLastError();
        char line[192];
        char* p = prefix(line);
        for (char c : std::string_view("exception.observed code=0x")) *p++ = c;
        p = std::to_chars(p, line + sizeof line, ex.ExceptionCode, 16).ptr;
        for (char c : std::string_view(" pc=0x")) *p++ = c;
        p = std::to_chars(p, line + sizeof line, reinterpret_cast<std::uintptr_t>(ex.ExceptionAddress), 16).ptr;
        *p++ = '\n';
        append(line, p - line);
        SetLastError(saved);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif

bool sessionName(const std::string& name) {
    constexpr std::string_view pattern = "Sprig-########-######-###-##########.log";
    if (name.size() != pattern.size()) return false;
    for (size_t i = 0; i < name.size(); ++i) {
        if (pattern[i] == '#' ? (name[i] < '0' || name[i] > '9') : name[i] != pattern[i]) return false;
    }
    return true;
}

void prune(const fs::path& dir, const fs::path& current) {
    std::vector<fs::path> previous;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path() != current && sessionName(it->path().filename().u8string()) &&
            fs::is_regular_file(it->symlink_status(ec))) previous.push_back(it->path());
    }
    std::sort(previous.begin(), previous.end());
    for (size_t i = 0; i + 9 < previous.size(); ++i) {
#ifdef _WIN32
        // Live sessions are opened without FILE_SHARE_DELETE.
        fs::remove(previous[i], ec);
#else
        const int fd = ::open(previous[i].c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        if (fd < 0) continue;
        if (flock(fd, LOCK_EX | LOCK_NB) == 0) fs::remove(previous[i], ec);
        ::close(fd);
#endif
    }
}
} // namespace

void event(const char* format, ...) noexcept {
    if (!active()) return;
    char line[384];
    char* p = prefix(line);
    va_list args;
    va_start(args, format);
    int n = std::vsnprintf(p, sizeof line - (p - line), format, args);
    va_end(args);
    if (n < 0) return;
    p += std::min(size_t(n), sizeof line - (p - line) - 1);
    *p++ = '\n';
    append(line, p - line);
}

Session::Session(const std::string& profile, const char* version) noexcept {
    if (active() || profile.empty()) return;
    try {
        const auto dir = fs::u8path(profile) / "logs";
        fs::create_directories(dir);
        const auto now = Clock::now();
        const auto sec = Clock::to_time_t(std::chrono::time_point_cast<std::chrono::seconds>(now));
        std::tm tm{};
#ifdef _WIN32
        if (localtime_s(&tm, &sec)) return;
        const auto pid = GetCurrentProcessId();
#else
        if (!localtime_r(&sec, &tm)) return;
        const auto pid = static_cast<unsigned long>(getpid());
#endif
        char date[32], name[64];
        if (!std::strftime(date, sizeof date, "%Y%m%d-%H%M%S", &tm)) return;
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
        std::snprintf(name, sizeof name, "Sprig-%s-%03d-%010lu.log", date, int(ms), pid);
        const auto path = dir / name;
#ifdef _WIN32
        file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                           CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
#else
        file = ::open(path.c_str(), O_CREAT | O_EXCL | O_APPEND | O_WRONLY | O_CLOEXEC, 0600);
        if (active()) flock(file, LOCK_SH | LOCK_NB);
#endif
        if (!active()) return;
        opened = true;
        started = ticks();
        event("session.start Sprig=%s local=%s.%03d pid=%lu", version, date, int(ms), pid);
        previousTerminate = std::set_terminate(terminated);
#ifdef _WIN32
        observer = AddVectoredExceptionHandler(0, observe);
        event("windows image_base=%p exception_observer=%d", static_cast<void*>(GetModuleHandleW(nullptr)), int(observer != nullptr));
#endif
        prune(dir, path);
    } catch (...) {
        // A read-only, full or otherwise unavailable log directory must not
        // prevent the album from starting.
    }
}

Session::~Session() {
    if (!opened) return;
    std::set_terminate(previousTerminate);
#ifdef _WIN32
    if (observer) RemoveVectoredExceptionHandler(observer);
    CloseHandle(file);
    file = INVALID_HANDLE_VALUE;
#else
    ::close(file);
    file = -1;
#endif
}
} // namespace sprig::diagnostics

// SPDX-License-Identifier: MIT
#include "diagnostics.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <stdexcept>
#include <thread>
#include <vector>
#if defined(_WIN32) && defined(_MSC_VER)
#include <windows.h>
#endif

namespace fs = std::filesystem;
using sprig::diagnostics::Session;

static void check(bool result, const char* reason) {
    if (!result) throw std::runtime_error(reason);
}

struct Fixture {
    fs::path root = fs::current_path() / ("sprig-log-test-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Fixture() { check(fs::create_directory(root), "create test directory"); }
    ~Fixture() { std::error_code ec; fs::remove_all(root, ec); }
};

#if defined(_WIN32) && defined(_MSC_VER)
// A handled synthetic SEH event exercises the observer without crashing.
static bool handled() {
    __try {
        RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return true;
    }
    return false;
}
#endif

int main() try {
    Fixture fixture;
    const auto profile = fixture.root / fs::u8path("日志测试");
    const auto dir = profile / "logs";
    fs::create_directories(dir);
    for (int i = 10; i < 22; ++i)
        std::ofstream(dir / ("Sprig-20000101-0000" + std::to_string(i) + "-000-0000000001.log")) << "old\n";
    std::ofstream(dir / "Sprig-keep.log") << "unrelated\n";
    fs::path path;
    {
        Session session(profile.u8string(), "test");
        int count = 0;
        for (const auto& entry : fs::directory_iterator(dir)) {
            ++count;
            auto name = entry.path().filename().string();
            if (name != "Sprig-keep.log" && name.find("Sprig-2000") != 0) path = entry.path();
        }
        check(count == 11 && fs::exists(dir / "Sprig-keep.log"), "retention");
        check(!path.empty() && !fs::exists(dir / "Sprig-20000101-000012-000-0000000001.log"), "oldest first");
        std::vector<std::thread> writers;
        for (int n = 0; n < 4; ++n) writers.emplace_back([n] {
            for (int i = 0; i < 50; ++i) SPRIG_LOG("sample=%d", n * 50 + i);
        });
        for (auto& writer : writers) writer.join();
#if defined(_WIN32) && defined(_MSC_VER)
        check(handled(), "observer changed exception handling");
#endif
        // No explicit flush or shutdown before reading.
        std::ifstream stream(path);
        std::string line;
        std::set<std::string> expected;
        for (int i = 0; i < 200; ++i) expected.insert("sample=" + std::to_string(i));
        bool started = false, observed = false;
        while (std::getline(stream, line)) {
            check(line.find("ms tid=") != std::string::npos, "record prefix");
            started |= line.find("session.start Sprig=test") != std::string::npos;
            observed |= line.find("exception.observed code=0xc0000005") != std::string::npos;
            auto pos = line.find("sample=");
            if (pos != std::string::npos) check(expected.erase(line.substr(pos)) == 1, "interleaved record");
        }
        check(started && expected.empty(), "records missing during live read");
#if defined(_WIN32) && defined(_MSC_VER)
        check(observed, "first-chance event missing");
#endif
    }
    // A file in place of the log directory must not abort application startup.
    const auto blocked = fixture.root / "blocked";
    fs::create_directory(blocked);
    std::ofstream(blocked / "logs") << "keep\n";
    Session disabled(blocked.u8string(), "test");
    SPRIG_LOG("unavailable");
    std::string content;
    std::ifstream(blocked / "logs") >> content;
    check(content == "keep", "unavailable log directory");
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}

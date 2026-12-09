#pragma once

#include "win/system.hpp"

#include <functional>
#include <memory>
#include <mutex>
#include <string>

namespace facelogon::win {

struct HelperLaunch {
    std::wstring exe;
    // "{cancel}" is replaced with the name of a manual-reset event the helper
    // should watch. The parent signals that event from Cancel().
    std::wstring arguments;
    DWORD timeoutMs = 20000;
    std::function<void(const std::string& line)> onLine;
};

struct HelperLaunchResult {
    DWORD exitCode = 1;
    std::string output;
    bool timedOut = false;
    bool cancelled = false;
    bool started = false;
    std::wstring error;
};

class HelperSession {
public:
    HelperSession();
    ~HelperSession();
    HelperSession(const HelperSession&) = delete;
    HelperSession& operator=(const HelperSession&) = delete;

    bool Start(const HelperLaunch& launch);
    void Cancel();
    HelperLaunchResult Wait();

private:
    struct State;
    std::unique_ptr<State> state_;
};

}  // namespace facelogon::win

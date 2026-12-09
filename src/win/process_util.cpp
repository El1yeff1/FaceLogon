#include "win/process_util.hpp"

#include "win/nt_status.h"

#include <thread>
#include <vector>

namespace facelogon::win {

struct HelperSession::State {
    HelperLaunch launch;
    HelperLaunchResult result;
    HANDLE process = nullptr;
    HANDLE thread = nullptr;
    HANDLE cancel = nullptr;
    HANDLE readPipe = nullptr;
    HANDLE job = nullptr;
    std::mutex cancelMu;
    std::wstring cancelName;
    std::thread reader;
    bool waitDone = false;
};

HelperSession::HelperSession() : state_(std::make_unique<State>()) {}

HelperSession::~HelperSession() {
    Cancel();
    Wait();
}

bool HelperSession::Start(const HelperLaunch& launch) {
    state_->launch = launch;
    state_->result = HelperLaunchResult{};
    if (launch.exe.empty() || GetFileAttributesW(launch.exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        state_->result.error = L"FaceLogonHelper.exe was not found.";
        return false;
    }
    if (launch.exe.find(L'"') != std::wstring::npos) {
        state_->result.error = L"The helper path is not usable.";
        return false;
    }

    state_->cancelName = L"Local\\FaceLogonCancel." + std::to_wstring(GetCurrentProcessId()) + L"." +
                         std::to_wstring(GetTickCount64());
    state_->cancel = CreateEventW(nullptr, TRUE, FALSE, state_->cancelName.c_str());

    SECURITY_ATTRIBUTES security{};
    security.nLength = sizeof(security);
    security.bInheritHandle = TRUE;
    HANDLE writePipe = nullptr;
    if (!CreatePipe(&state_->readPipe, &writePipe, &security, 0)) {
        state_->result.error = L"Could not create the helper pipe. " + FormatWin32(GetLastError());
        return false;
    }
    SetHandleInformation(state_->readPipe, HANDLE_FLAG_INHERIT, 0);

    std::wstring arguments = launch.arguments;
    const std::wstring token = L"{cancel}";
    const auto at = arguments.find(token);
    if (at != std::wstring::npos) {
        arguments.replace(at, token.size(), state_->cancel ? state_->cancelName : L"none");
    }
    std::wstring command = L"\"" + launch.exe + L"\" " + arguments;
    std::vector<wchar_t> mutableCommand(command.begin(), command.end());
    mutableCommand.push_back(L'\0');

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = writePipe;
    startup.hStdError = writePipe;

    PROCESS_INFORMATION info{};
    const BOOL created = CreateProcessW(launch.exe.c_str(), mutableCommand.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info);
    CloseHandle(writePipe);
    writePipe = nullptr;
    if (!created) {
        state_->result.error = L"Could not start face recognition. " + FormatWin32(GetLastError());
        CloseHandle(state_->readPipe);
        state_->readPipe = nullptr;
        if (state_->cancel) {
            CloseHandle(state_->cancel);
            state_->cancel = nullptr;
        }
        return false;
    }
    state_->process = info.hProcess;
    state_->thread = info.hThread;
    state_->result.started = true;

    state_->job = CreateJobObjectW(nullptr, nullptr);
    if (state_->job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (SetInformationJobObject(state_->job, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
            AssignProcessToJobObject(state_->job, state_->process);
        }
    }

    state_->reader = std::thread([this] {
        std::string pending;
        char buffer[512];
        DWORD got = 0;
        while (ReadFile(state_->readPipe, buffer, sizeof(buffer), &got, nullptr) && got > 0) {
            pending.append(buffer, buffer + got);
            std::size_t lineEnd = std::string::npos;
            while ((lineEnd = pending.find('\n')) != std::string::npos) {
                std::string line = pending.substr(0, lineEnd);
                pending.erase(0, lineEnd + 1);
                if (!line.empty() && line.back() == '\r') {
                    line.pop_back();
                }
                state_->result.output.append(line);
                state_->result.output.push_back('\n');
                if (state_->launch.onLine) {
                    try {
                        state_->launch.onLine(line);
                    } catch (...) {
                    }
                }
            }
        }
        if (!pending.empty()) {
            state_->result.output.append(pending);
            state_->result.output.push_back('\n');
            if (state_->launch.onLine) {
                try {
                    state_->launch.onLine(pending);
                } catch (...) {
                }
            }
        }
    });
    return true;
}

void HelperSession::Cancel() {
    std::lock_guard<std::mutex> lock(state_->cancelMu);
    state_->result.cancelled = true;
    if (state_->cancel != nullptr) {
        SetEvent(state_->cancel);
    }
}

HelperLaunchResult HelperSession::Wait() {
    if (state_->waitDone) {
        return state_->result;
    }
    state_->waitDone = true;
    if (!state_->process) {
        if (state_->reader.joinable()) {
            state_->reader.join();
        }
        return state_->result;
    }

    const DWORD timeout = state_->launch.timeoutMs == 0 ? 20000 : state_->launch.timeoutMs;
    DWORD waited = 0;
    bool exited = false;
    while (waited < timeout) {
        const DWORD slice = 200;
        const DWORD left = timeout - waited;
        HANDLE handles[2] = {state_->process, state_->cancel};
        const DWORD count = state_->cancel ? 2u : 1u;
        const DWORD wake = WaitForMultipleObjects(count, handles, FALSE, left < slice ? left : slice);
        if (wake == WAIT_OBJECT_0) {
            exited = true;
            break;
        }
        if (state_->cancel && wake == WAIT_OBJECT_0 + 1) {
            state_->result.cancelled = true;
            break;
        }
        waited += slice;
    }
    if (!exited) {
        if (!state_->result.cancelled) {
            state_->result.timedOut = true;
        }
        // Give the helper a moment to notice the cancel event and release the camera.
        if (WaitForSingleObject(state_->process, 2000) != WAIT_OBJECT_0) {
            TerminateProcess(state_->process, 1);
            WaitForSingleObject(state_->process, 2000);
        }
    }
    DWORD code = 1;
    if (!GetExitCodeProcess(state_->process, &code) || code == STILL_ACTIVE) {
        code = 1;
    }
    state_->result.exitCode = code;
    CloseHandle(state_->process);
    CloseHandle(state_->thread);
    state_->process = nullptr;
    state_->thread = nullptr;
    if (state_->readPipe) {
        CloseHandle(state_->readPipe);
        state_->readPipe = nullptr;
    }
    if (state_->reader.joinable()) {
        state_->reader.join();
    }
    {
        std::lock_guard<std::mutex> lock(state_->cancelMu);
        if (state_->cancel != nullptr) {
            CloseHandle(state_->cancel);
            state_->cancel = nullptr;
        }
    }
    if (state_->job) {
        CloseHandle(state_->job);
        state_->job = nullptr;
    }
    return state_->result;
}

}  // namespace facelogon::win

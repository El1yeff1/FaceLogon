#include "helper/engine.hpp"

#include "facelogon_version.h"
#include "win/system.hpp"

#include <shellapi.h>
#include <stdlib.h>

#include <iostream>
#include <string>
#include <vector>

namespace {

void PrintUsage() {
    std::cout << "FaceLogonHelper " << FACELOGON_VERSION_STR << "\n"
              << "  --probe --timeout <sec> --min-samples <n> --camera <index> --cancel-event <name>\n"
              << "  --enroll --out <file> --samples <n> --timeout <sec> --camera <index> --cancel-event <name>\n"
              << "  --require-liveness --challenge left|right|up\n"
              << "  --camera-bench --camera <index>\n";
}

bool ArgEquals(const std::wstring& arg, const wchar_t* name) {
    return _wcsicmp(arg.c_str(), name) == 0;
}

std::wstring ArgValue(const std::vector<std::wstring>& args, const wchar_t* name) {
    for (std::size_t i = 0; i + 1 < args.size(); ++i) {
        if (ArgEquals(args[i], name)) {
            return args[i + 1];
        }
    }
    return std::wstring();
}

bool HasFlag(const std::vector<std::wstring>& args, const wchar_t* name) {
    for (const auto& arg : args) {
        if (ArgEquals(arg, name)) {
            return true;
        }
    }
    return false;
}

int ToInt(const std::wstring& text, int fallback) {
    if (text.empty()) {
        return fallback;
    }
    return _wtoi(text.c_str());
}

}  // namespace

int main() {
    _putenv_s("OPENCV_OPENCL_RUNTIME", "disabled");
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::wstring> args;
    if (argv != nullptr) {
        for (int i = 1; i < argc; ++i) {
            args.emplace_back(argv[i]);
        }
        LocalFree(argv);
    }
    if (HasFlag(args, L"--help") || HasFlag(args, L"-h") || args.empty()) {
        PrintUsage();
        return args.empty() ? 15 : 0;
    }
    if (HasFlag(args, L"--version")) {
        std::cout << FACELOGON_VERSION_STR << "\n";
        return 0;
    }

    const auto settings = facelogon::win::LoadSettings();
    HelperOptions options;
    options.probe = HasFlag(args, L"--probe");
    options.enroll = HasFlag(args, L"--enroll");
    options.requireLiveness = HasFlag(args, L"--require-liveness") || settings.requireLiveness;
    options.liveness = settings.liveness;
    options.livenessDebug = settings.livenessDebug;
    options.challenge = ArgValue(args, L"--challenge");
    options.identityEvents = ArgValue(args, L"--identity-events");
    options.timeoutSec = ToInt(ArgValue(args, L"--timeout"), settings.timeoutSec);
    options.minSamples = ToInt(ArgValue(args, L"--min-samples"), 2);
    options.samples = ToInt(ArgValue(args, L"--samples"), 5);
    options.cameraIndex = ToInt(ArgValue(args, L"--camera"), settings.cameraIndex);
    options.cameraBackend = settings.cameraBackend;
    if (HasFlag(args, L"--camera-bench")) {
        return RunCameraBench(options.cameraIndex);
    }
    options.cancelEvent = ArgValue(args, L"--cancel-event");
    options.modelDir = ArgValue(args, L"--models");
    if (options.modelDir.empty()) {
        options.modelDir = facelogon::win::ModelsDir();
    }
    if (HasFlag(args, L"--live-stream")) {
        return RunLiveStream(options);
    }
    options.cancelEvent = ArgValue(args, L"--cancel-event");
    options.outputPath = ArgValue(args, L"--out");
    options.modelDir = ArgValue(args, L"--models");
    if (options.modelDir.empty()) {
        options.modelDir = facelogon::win::ModelsDir();
    }
    if (options.timeoutSec < 3) {
        options.timeoutSec = 3;
    }
    if (options.timeoutSec > 60) {
        options.timeoutSec = 60;
    }
    if (options.probe == options.enroll) {
        PrintUsage();
        return 15;
    }
    if (options.enroll && options.outputPath.empty()) {
        std::cout << "FACELOGON_RESULT 1\nstatus=error\nmessage=output_path_missing\n";
        return 15;
    }
    return RunHelper(options);
}

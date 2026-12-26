#pragma once

#include "win/win_pre.h"

#include <windows.h>

#include "facelogon/core.hpp"

#include <string>
#include <vector>

struct HelperOptions {
    bool probe = false;
    bool enroll = false;
    int timeoutSec = 12;
    int minSamples = 2;
    int samples = 5;
    int cameraIndex = 0;
    int cameraBackend = 0;
    bool requireLiveness = false;
    facelogon::LivenessConfig liveness;
    bool livenessDebug = false;
    std::wstring challenge;
    std::wstring identityEvents;
    std::wstring cancelEvent;
    std::wstring outputPath;
    std::wstring modelDir;
};

int RunHelper(const HelperOptions& options);
// Opens the camera with each backend and prints how long it takes.
int RunCameraBench(int cameraIndex);
int RunLiveStream(const HelperOptions& options);

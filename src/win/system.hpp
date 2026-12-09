#pragma once

#include "win_pre.h"

#include <windows.h>

#include <string>
#include <vector>

#include "facelogon/core.hpp"

namespace facelogon::win {

struct Settings {
    bool enabled = true;
    float threshold = kDefaultThreshold;
    int timeoutSec = kDefaultTimeoutSec;
    // Time limit of one face scan on the sign-in screen.
    int scanTimeoutSec = kDefaultScanTimeoutSec;
    // Scan indicator at the top of the screen.
    bool showScanAnimation = true;
    bool requireLiveness = true;
    LivenessConfig liveness;
    bool livenessDebug = false;
    int cameraIndex = 0;
    // 0 tries DirectShow first, then Media Foundation. 1 is DirectShow only,
    // 2 is Media Foundation only.
    int cameraBackend = 0;
    std::wstring installDir;
};

std::wstring ProgramDataRoot();
std::wstring UsersDir();
std::wstring PublicDir();
std::wstring LogsDir();
std::wstring UserDir(const std::wstring& sid);
std::wstring EmbeddingPath(const std::wstring& sid);
std::wstring SamplePath(const std::wstring& sid, int slot);
std::wstring ProfilePath(const std::wstring& sid);
std::wstring PublicMarkerPath(const std::wstring& sid);
std::wstring ThisExePath();
std::wstring InstallDir();
std::wstring HelperPath();
std::wstring ModelsDir();

Settings LoadSettings();
bool SaveEnabled(bool enabled, std::wstring* error);
bool IsDisabledByFile();

void LogLine(const wchar_t* component, const std::wstring& message);

bool ReadBinaryFile(const std::wstring& path, std::vector<std::uint8_t>* out, std::wstring* error);
bool WriteBinaryFile(const std::wstring& path, const std::vector<std::uint8_t>& bytes, std::wstring* error);

std::wstring Utf8ToWide(const std::string& text);
std::string WideToUtf8(const std::wstring& text);
std::u16string WideToUtf16(const std::wstring& text);
std::wstring Utf16ToWide(const std::u16string& text);

std::wstring FormatWin32(DWORD code);

}  // namespace facelogon::win

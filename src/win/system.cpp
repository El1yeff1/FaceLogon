#include "win/system.hpp"

#include "facelogon_version.h"

#include <knownfolders.h>
#include <shlobj.h>

#include <cstdint>
#include <mutex>
#include <vector>

namespace facelogon::win {
namespace {

std::mutex g_logMu;

std::wstring KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR raw = nullptr;
    std::wstring path;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &raw)) && raw != nullptr) {
        path = raw;
    }
    if (raw != nullptr) {
        CoTaskMemFree(raw);
    }
    return path;
}

bool ReadDword(HKEY key, const wchar_t* name, DWORD* value) {
    DWORD size = sizeof(DWORD);
    DWORD type = 0;
    return RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(value), &size) == ERROR_SUCCESS &&
           type == REG_DWORD && size == sizeof(DWORD);
}

bool ReadString(HKEY key, const wchar_t* name, std::wstring* value) {
    DWORD size = 0;
    DWORD type = 0;
    if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &size) != ERROR_SUCCESS || type != REG_SZ || size < sizeof(wchar_t)) {
        return false;
    }
    std::wstring buffer(size / sizeof(wchar_t), L'\0');
    if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(buffer.data()), &size) != ERROR_SUCCESS) {
        return false;
    }
    if (!buffer.empty() && buffer.back() == L'\0') {
        buffer.pop_back();
    }
    *value = buffer;
    return true;
}

}  // namespace

std::wstring Utf8ToWide(const std::string& text) {
    std::u16string utf16;
    std::string error;
    if (!utf16FromUtf8(text, &utf16, &error)) {
        return std::wstring();
    }
    return Utf16ToWide(utf16);
}

std::string WideToUtf8(const std::wstring& text) {
    std::string out;
    std::string error;
    if (!utf8FromUtf16(WideToUtf16(text), &out, &error)) {
        return std::string();
    }
    return out;
}

std::u16string WideToUtf16(const std::wstring& text) {
    static_assert(sizeof(wchar_t) == sizeof(char16_t), "Windows wchar_t must be UTF-16");
    return std::u16string(reinterpret_cast<const char16_t*>(text.data()), text.size());
}

std::wstring Utf16ToWide(const std::u16string& text) {
    static_assert(sizeof(wchar_t) == sizeof(char16_t), "Windows wchar_t must be UTF-16");
    return std::wstring(reinterpret_cast<const wchar_t*>(text.data()), text.size());
}

std::wstring FormatWin32(DWORD code) {
    wchar_t* raw = nullptr;
    const DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
    const DWORD length = FormatMessageW(flags, nullptr, code, 0, reinterpret_cast<wchar_t*>(&raw), 0, nullptr);
    std::wstring text = length && raw ? raw : L"Windows error " + std::to_wstring(code);
    if (raw) {
        LocalFree(raw);
    }
    while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n' || text.back() == L' ')) {
        text.pop_back();
    }
    return text;
}

std::wstring ProgramDataRoot() {
    std::wstring base = KnownFolder(FOLDERID_ProgramData);
    if (base.empty()) {
        base = L"C:\\ProgramData";
    }
    return base + L"\\FaceLogon";
}

std::wstring UsersDir() {
    return ProgramDataRoot() + L"\\users";
}

std::wstring PublicDir() {
    return ProgramDataRoot() + L"\\public";
}

std::wstring LogsDir() {
    return ProgramDataRoot() + L"\\logs";
}

std::wstring UserDir(const std::wstring& sid) {
    return UsersDir() + L"\\" + sid;
}

std::wstring EmbeddingPath(const std::wstring& sid) {
    return SamplePath(sid, 0);
}

std::wstring SamplePath(const std::wstring& sid, int slot) {
    const std::string name = faceSampleFileName(slot);
    if (name.empty()) {
        return std::wstring();
    }
    return UserDir(sid) + L"\\" + Utf8ToWide(name);
}

std::wstring ProfilePath(const std::wstring& sid) {
    return UserDir(sid) + L"\\profile.txt";
}

std::wstring PublicMarkerPath(const std::wstring& sid) {
    return PublicDir() + L"\\" + sid + L".txt";
}

std::wstring ThisExePath() {
    // The address is inside this module, so a credential-provider DLL resolves
    // to the DLL itself rather than to LogonUI.exe.
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&ThisExePath), &module)) {
        module = nullptr;
    }
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) {
        return std::wstring();
    }
    path.resize(length);
    return path;
}

std::wstring InstallDir() {
    const std::wstring module = ThisExePath();
    const auto slash = module.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        return module.substr(0, slash);
    }
    const Settings settings = LoadSettings();
    return settings.installDir;
}

std::wstring HelperPath() {
    return InstallDir() + L"\\FaceLogonHelper.exe";
}

std::wstring ModelsDir() {
    return InstallDir() + L"\\models";
}

Settings LoadSettings() {
    Settings settings;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, FACELOGON_REG_KEY, 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &key) == ERROR_SUCCESS) {
        DWORD enabled = 1;
        if (ReadDword(key, L"Enabled", &enabled)) {
            settings.enabled = enabled != 0;
        }
        DWORD threshold = 363;
        if (ReadDword(key, L"ThresholdMilli", &threshold)) {
            if (threshold > 1000) {
                threshold = 1000;
            }
            settings.threshold = static_cast<float>(threshold) / 1000.f;
        }
        DWORD timeout = static_cast<DWORD>(kDefaultTimeoutSec);
        if (ReadDword(key, L"TimeoutSec", &timeout)) {
            if (timeout < 3) {
                timeout = 3;
            }
            if (timeout > 60) {
                timeout = 60;
            }
            settings.timeoutSec = static_cast<int>(timeout);
        }
        DWORD animation = 1;
        if (ReadDword(key, L"ShowScanAnimation", &animation)) {
            settings.showScanAnimation = animation != 0;
        }
        DWORD scanTimeout = 0;
        if (ReadDword(key, L"ScanTimeoutSeconds", &scanTimeout)) {
            settings.scanTimeoutSec = sanitizeScanTimeoutSec(static_cast<long long>(scanTimeout));
        }
        DWORD liveness = 1;
        if (ReadDword(key, L"RequireLiveness", &liveness)) {
            settings.requireLiveness = liveness != 0;
        }
        DWORD value = 0;
        if (ReadDword(key, L"LivenessMinModelMilli", &value)) {
            settings.liveness.minModelScore = static_cast<float>(value) / 1000.f;
        }
        if (ReadDword(key, L"LivenessMaxFaceHeightMilli", &value)) {
            settings.liveness.maxFaceHeightRatio = static_cast<float>(value) / 1000.f;
        }
        if (ReadDword(key, L"LivenessMinFaceHeightMilli", &value)) {
            settings.liveness.minFaceHeightRatio = static_cast<float>(value) / 1000.f;
        }
        if (ReadDword(key, L"LivenessBrightnessJump", &value)) {
            settings.liveness.maxBrightnessJump = static_cast<float>(value);
        }
        if (ReadDword(key, L"LivenessRealMilli", &value)) {
            settings.liveness.realThreshold = static_cast<float>(value) / 1000.f;
        }
        if (ReadDword(key, L"LivenessRealFrames", &value)) {
            settings.liveness.realFrames = static_cast<int>(value);
        }
        if (ReadDword(key, L"LivenessSpoofMilli", &value)) {
            settings.liveness.spoofThreshold = static_cast<float>(value) / 1000.f;
        }
        if (ReadDword(key, L"LivenessSpoofFrames", &value)) {
            settings.liveness.spoofFrames = static_cast<int>(value);
        }
        if (ReadDword(key, L"LivenessMotion", &value)) {
            settings.liveness.requireMotion = value != 0;
        }
        if (ReadDword(key, L"LivenessTurnMilli", &value)) {
            settings.liveness.minTurn = static_cast<float>(value) / 1000.f;
        }
        if (ReadDword(key, L"LivenessNonRigidMilli", &value)) {
            settings.liveness.minNonRigid = static_cast<float>(value) / 1000.f;
        }
        if (ReadDword(key, L"LivenessRealMeanMilli", &value)) {
            settings.liveness.realMean = static_cast<float>(value) / 1000.f;
        }
        if (ReadDword(key, L"LivenessRealFloorMilli", &value)) {
            settings.liveness.realFloor = static_cast<float>(value) / 1000.f;
        }
        if (ReadDword(key, L"LivenessChallenge", &value)) {
            if (value == 0) {
                settings.liveness.challengeMode = 0;
            }
        }
        if (ReadDword(key, L"LivenessChallengeTurnMilli", &value)) {
            settings.liveness.challengeTurn = static_cast<float>(value) / 1000.f;
        }
        if (ReadDword(key, L"LivenessChallengePitchMilli", &value)) {
            settings.liveness.challengePitch = static_cast<float>(value) / 1000.f;
        }
        if (ReadDword(key, L"LivenessChallengeReturnMilli", &value)) {
            settings.liveness.challengeReturn = static_cast<float>(value) / 1000.f;
        }
        if (ReadDword(key, L"LivenessChallengeTimeMs", &value)) {
            settings.liveness.challengeTimeMs = static_cast<int>(value);
        }
        if (ReadDword(key, L"CameraMirrored", &value)) {
            settings.liveness.cameraMirrored = value != 0;
        }
        if (ReadDword(key, L"LivenessDepth", &value)) {
            settings.liveness.requirePlanarity = value != 0;
        }
        if (ReadDword(key, L"LivenessParallaxMilli", &value)) {
            settings.liveness.minParallax = static_cast<float>(value) / 1000.f;
        }
        if (ReadDword(key, L"LivenessNoiseRatioMilli", &value)) {
            settings.liveness.minNoiseRatio = static_cast<float>(value) / 1000.f;
        }
        if (ReadDword(key, L"LivenessTrackPoints", &value)) {
            settings.liveness.minTrackPoints = static_cast<int>(value);
        }
        if (ReadDword(key, L"LivenessScreenFrame", &value)) {
            settings.liveness.rejectScreenFrame = value != 0;
        }
        if (ReadDword(key, L"LivenessScreenFrames", &value)) {
            settings.liveness.screenFrames = static_cast<int>(value);
        }
        if (ReadDword(key, L"LivenessMoireMilli", &value)) {
            settings.liveness.moireLimit = static_cast<float>(value) / 1000.f;
        }
        if (ReadDword(key, L"ChallengeMode", &value)) {
            settings.liveness.challengeMode = static_cast<int>(value);
        }
        if (ReadDword(key, L"LivenessPassiveWindowMs", &value)) {
            settings.liveness.passiveWindowMs = static_cast<int>(value);
        }
        if (ReadDword(key, L"LivenessPassiveDepthHits", &value)) {
            settings.liveness.passiveDepthHits = static_cast<int>(value);
        }
        if (ReadDword(key, L"CameraBackend", &value)) {
            settings.cameraBackend = static_cast<int>(value);
        }
        if (ReadDword(key, L"LivenessDebug", &value)) {
            settings.livenessDebug = value != 0;
        }
        settings.liveness = sanitizeLivenessConfig(settings.liveness);
        DWORD camera = 0;
        if (ReadDword(key, L"CameraIndex", &camera) && camera < 16) {
            settings.cameraIndex = static_cast<int>(camera);
        }
        ReadString(key, L"InstallDir", &settings.installDir);
        RegCloseKey(key);
    }
    if (IsDisabledByFile()) {
        settings.enabled = false;
    }
    return settings;
}

bool SaveEnabled(bool enabled, std::wstring* error) {
    HKEY key = nullptr;
    DWORD disposition = 0;
    const LONG created = RegCreateKeyExW(
        HKEY_LOCAL_MACHINE, FACELOGON_REG_KEY, 0, nullptr, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &key, &disposition);
    if (created != ERROR_SUCCESS) {
        if (error) {
            *error = L"Could not open HKLM\\SOFTWARE\\FaceLogon. " + FormatWin32(static_cast<DWORD>(created));
        }
        return false;
    }
    const DWORD value = enabled ? 1u : 0u;
    const LONG wrote = RegSetValueExW(key, L"Enabled", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
    RegCloseKey(key);
    if (wrote == ERROR_SUCCESS && enabled) {
        DeleteFileW((ProgramDataRoot() + L"\\DISABLED").c_str());
    }
    if (wrote != ERROR_SUCCESS) {
        if (error) {
            *error = L"Could not write the Enabled value. " + FormatWin32(static_cast<DWORD>(wrote));
        }
        return false;
    }
    return true;
}

bool IsDisabledByFile() {
    const std::wstring path = ProgramDataRoot() + L"\\DISABLED";
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool ReadBinaryFile(const std::wstring& path, std::vector<std::uint8_t>* out, std::wstring* error) {
    if (out == nullptr) {
        return false;
    }
    out->clear();
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        if (error) {
            *error = L"Could not open " + path + L". " + FormatWin32(GetLastError());
        }
        return false;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 || size.QuadPart > 1024 * 1024) {
        CloseHandle(file);
        if (error) {
            *error = L"Could not read " + path + L".";
        }
        return false;
    }
    out->resize(static_cast<std::size_t>(size.QuadPart));
    DWORD got = 0;
    const BOOL ok = out->empty() || ReadFile(file, out->data(), static_cast<DWORD>(out->size()), &got, nullptr);
    CloseHandle(file);
    if (!ok || got != out->size()) {
        out->clear();
        if (error) {
            *error = L"Could not read " + path + L".";
        }
        return false;
    }
    return true;
}

bool WriteBinaryFile(const std::wstring& path, const std::vector<std::uint8_t>& bytes, std::wstring* error) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        if (error) {
            *error = L"Could not write " + path + L". " + FormatWin32(GetLastError());
        }
        return false;
    }
    DWORD written = 0;
    const BOOL ok = bytes.empty() || WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
    CloseHandle(file);
    if (!ok || written != bytes.size()) {
        if (error) {
            *error = L"Could not write " + path + L".";
        }
        return false;
    }
    return true;
}

void LogLine(const wchar_t* component, const std::wstring& message) {
    std::lock_guard<std::mutex> lock(g_logMu);
    const std::wstring dir = LogsDir();
    CreateDirectoryW(ProgramDataRoot().c_str(), nullptr);
    CreateDirectoryW(dir.c_str(), nullptr);
    const std::wstring path = dir + L"\\facelogon.log";
    const WIN32_FILE_ATTRIBUTE_DATA info{};
    WIN32_FILE_ATTRIBUTE_DATA got{};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &got) && got.nFileSizeLow > 256u * 1024u &&
        got.nFileSizeHigh == 0) {
        const std::wstring old = dir + L"\\facelogon.log.old";
        MoveFileExW(path.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
    (void)info;
    HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    SYSTEMTIME time{};
    GetSystemTime(&time);
    wchar_t stamp[64]{};
    swprintf_s(stamp, L"%04u-%02u-%02uT%02u:%02u:%02uZ %s: ", time.wYear, time.wMonth, time.wDay, time.wHour,
               time.wMinute, time.wSecond, component ? component : L"facelogon");
    std::wstring line = stamp + message + L"\r\n";
    const std::string utf8 = WideToUtf8(line);
    DWORD written = 0;
    if (!utf8.empty()) {
        WriteFile(file, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
    }
    CloseHandle(file);
}

}  // namespace facelogon::win

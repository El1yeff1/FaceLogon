#include "credprov/common.hpp"

#include "facelogon/core.hpp"
#include "win/auth.hpp"
#include "win/gallery.hpp"
#include "win/process_util.hpp"
#include "win/scan_overlay.hpp"
#include "win/system.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <new>
#include <random>
#include <shlwapi.h>
#include <thread>

namespace {

constexpr UINT WM_APP_SCAN = WM_APP + 1;
// wparam carries the scan generation the prompt belongs to.
constexpr UINT WM_APP_PROMPT = WM_APP + 2;

struct IdentityChannel {
    std::wstring base;
    HANDLE accept = nullptr;
    HANDLE challenge = nullptr;
    HANDLE reject = nullptr;
    std::atomic<bool> answered{false};
    std::atomic<bool> challengeRequired{false};

    IdentityChannel() {
        std::random_device random;
        base = L"Local\\FaceLogonIdentity." + std::to_wstring(GetCurrentProcessId()) + L"." +
               std::to_wstring(GetTickCount64()) + L"." + std::to_wstring(random()) + L"." +
               std::to_wstring(random());
        accept = Create(base + L".accept");
        challenge = Create(base + L".challenge");
        reject = Create(base + L".reject");
    }
    IdentityChannel(const IdentityChannel&) = delete;
    IdentityChannel& operator=(const IdentityChannel&) = delete;
    ~IdentityChannel() {
        if (accept) CloseHandle(accept);
        if (challenge) CloseHandle(challenge);
        if (reject) CloseHandle(reject);
    }
    static HANDLE Create(const std::wstring& name) {
        HANDLE handle = CreateEventW(nullptr, TRUE, FALSE, name.c_str());
        if (handle != nullptr && GetLastError() == ERROR_ALREADY_EXISTS) {
            CloseHandle(handle);
            return nullptr;
        }
        return handle;
    }
    bool valid() const { return accept && challenge && reject; }
};

const wchar_t kNotRecognized[] = L"Face not recognized \u2014 click to try again or use your password.";

std::wstring FriendlyFailure(const facelogon::win::HelperLaunchResult& ran, const facelogon::HelperResult& parsed) {
    if (ran.cancelled || parsed.message == "cancelled") {
        return L"";
    }
    if (parsed.message == "camera_open_failed") {
        return L"The webcam could not be opened. Use your password.";
    }
    if (parsed.message == "no_face" || ran.timedOut) {
        return kNotRecognized;
    }
    if (parsed.message == "model_missing") {
        return L"Face recognition files are missing. Use your password.";
    }
    if (!ran.error.empty()) {
        return ran.error;
    }
    if (!parsed.message.empty()) {
        const std::wstring text = facelogon::win::Utf8ToWide(parsed.message);
        if (!text.empty()) {
            return text;
        }
    }
    return L"The camera did not verify a face. Use your password.";
}

bool SidAllowed(const std::wstring& sid, const std::vector<std::wstring>& allowed) {
    if (!facelogon::isSafeSid(facelogon::win::WideToUtf8(sid))) {
        return false;
    }
    if (allowed.empty()) {
        return true;
    }
    for (const auto& item : allowed) {
        if (_wcsicmp(item.c_str(), sid.c_str()) == 0) {
            return true;
        }
    }
    return false;
}

}  // namespace

class FaceCredential : public ICredentialProviderCredential2 {
public:
    explicit FaceCredential(IFaceHost* host) : host_(host) { DllAddRef(); }
    ~FaceCredential() {
        alive_.store(false);
        StopScan();
        CloseOverlay();
        if (hwnd_ != nullptr) {
            SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
            DestroyWindow(hwnd_);
            hwnd_ = nullptr;
        }
        if (events_ != nullptr) {
            events_->Release();
            events_ = nullptr;
        }
        DllRelease();
    }

    IFACEMETHODIMP QueryInterface(REFIID riid, void** object) override;
    IFACEMETHODIMP_(ULONG) AddRef() override;
    IFACEMETHODIMP_(ULONG) Release() override;
    IFACEMETHODIMP Advise(ICredentialProviderCredentialEvents* events) override;
    IFACEMETHODIMP UnAdvise() override;
    IFACEMETHODIMP SetSelected(BOOL* autoLogon) override;
    IFACEMETHODIMP SetDeselected() override;
    IFACEMETHODIMP GetFieldState(DWORD field, CREDENTIAL_PROVIDER_FIELD_STATE* state,
                                 CREDENTIAL_PROVIDER_FIELD_INTERACTIVE_STATE* interactive) override;
    IFACEMETHODIMP GetStringValue(DWORD field, LPWSTR* value) override;
    IFACEMETHODIMP GetBitmapValue(DWORD field, HBITMAP* bitmap) override;
    IFACEMETHODIMP GetCheckboxValue(DWORD, BOOL*, LPWSTR*) override { return E_NOTIMPL; }
    IFACEMETHODIMP GetSubmitButtonValue(DWORD field, DWORD* adjacent) override;
    IFACEMETHODIMP GetComboBoxValueCount(DWORD, DWORD*, DWORD*) override { return E_NOTIMPL; }
    IFACEMETHODIMP GetComboBoxValueAt(DWORD, DWORD, LPWSTR*) override { return E_NOTIMPL; }
    IFACEMETHODIMP SetStringValue(DWORD, LPCWSTR) override { return E_NOTIMPL; }
    IFACEMETHODIMP SetCheckboxValue(DWORD, BOOL) override { return E_NOTIMPL; }
    IFACEMETHODIMP SetComboBoxSelectedValue(DWORD, DWORD) override { return E_NOTIMPL; }
    IFACEMETHODIMP CommandLinkClicked(DWORD) override { return E_NOTIMPL; }
    IFACEMETHODIMP GetSerialization(CREDENTIAL_PROVIDER_GET_SERIALIZATION_RESPONSE* response,
                                    CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION* serialization, LPWSTR* status,
                                    CREDENTIAL_PROVIDER_STATUS_ICON* icon) override;
    IFACEMETHODIMP ReportResult(NTSTATUS status, NTSTATUS, LPWSTR* text, CREDENTIAL_PROVIDER_STATUS_ICON* icon) override;
    IFACEMETHODIMP GetUserSid(LPWSTR* sid) override;

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);
    void EnsureWindow();
    void SetStatus(const std::wstring& text);
    void StartScan();
    void StopScan();
    void ScanWorker(std::uint64_t generation);
    void OnScanFinished();
    void ShowOverlay();
    void OverlayResult(bool success);
    void CloseOverlay();

    LONG refs_ = 1;
    IFaceHost* host_ = nullptr;
    ICredentialProviderCredentialEvents* events_ = nullptr;
    HWND hwnd_ = nullptr;
    std::wstring status_ = L"Look at the camera to sign in.";
    std::wstring matchedSid_;
    bool matched_ = false;
    bool scanning_ = false;
    std::atomic<bool> alive_{true};
    std::uint64_t generation_ = 0;
    std::mutex mutex_;
    std::shared_ptr<facelogon::win::HelperSession> session_;
    std::thread worker_;
    facelogon::HelperResult probe_{};
    std::wstring probeError_;
    std::uint64_t probeGeneration_ = 0;
    facelogon::Challenge challenge_ = facelogon::Challenge::Left;
    std::vector<std::wstring> scanAllowed_;
    bool scanChallengeRequired_ = false;
    std::atomic<bool> naturalPrompt_{false};
    std::unique_ptr<facelogon::win::ScanOverlay> overlay_;
};

HRESULT FaceCredential::QueryInterface(REFIID riid, void** object) {
    if (object == nullptr) {
        return E_INVALIDARG;
    }
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ICredentialProviderCredential)) {
        *object = static_cast<ICredentialProviderCredential*>(this);
    } else if (IsEqualIID(riid, IID_ICredentialProviderCredential2)) {
        *object = static_cast<ICredentialProviderCredential2*>(this);
    } else {
        *object = nullptr;
        return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
}

ULONG FaceCredential::AddRef() {
    return static_cast<ULONG>(InterlockedIncrement(&refs_));
}

ULONG FaceCredential::Release() {
    const LONG left = InterlockedDecrement(&refs_);
    if (left == 0) {
        delete this;
    }
    return static_cast<ULONG>(left);
}

HRESULT FaceCredential::Advise(ICredentialProviderCredentialEvents* events) {
    if (events_ != nullptr) {
        events_->Release();
    }
    events_ = events;
    if (events_ != nullptr) {
        events_->AddRef();
    }
    return S_OK;
}

HRESULT FaceCredential::UnAdvise() {
    StopScan();
    CloseOverlay();
    if (events_ != nullptr) {
        events_->Release();
        events_ = nullptr;
    }
    return S_OK;
}

HRESULT FaceCredential::SetSelected(BOOL* autoLogon) {
    if (autoLogon != nullptr) {
        *autoLogon = FALSE;
    }
    if (!matched_) {
        StartScan();
    }
    return S_OK;
}

HRESULT FaceCredential::SetDeselected() {
    StopScan();
    CloseOverlay();
    matched_ = false;
    matchedSid_.clear();
    if (host_ != nullptr) {
        host_->CancelAutoLogon();
    }
    SetStatus(L"Look at the camera to sign in.");
    return S_OK;
}

HRESULT FaceCredential::GetFieldState(DWORD field, CREDENTIAL_PROVIDER_FIELD_STATE* state,
                                      CREDENTIAL_PROVIDER_FIELD_INTERACTIVE_STATE* interactive) {
    if (state == nullptr || interactive == nullptr) {
        return E_INVALIDARG;
    }
    *interactive = CPFIS_NONE;
    switch (field) {
        case FID_TILE:
        case FID_LABEL:
        case FID_STATUS:
            *state = CPFS_DISPLAY_IN_BOTH;
            return S_OK;
        case FID_SUBMIT:
            *state = CPFS_DISPLAY_IN_SELECTED_TILE;
            return S_OK;
        default:
            return E_INVALIDARG;
    }
}

HRESULT FaceCredential::GetStringValue(DWORD field, LPWSTR* value) {
    if (value == nullptr) {
        return E_INVALIDARG;
    }
    *value = nullptr;
    const wchar_t* text = nullptr;
    if (field == FID_LABEL) {
        text = L"Face unlock";
    } else if (field == FID_STATUS) {
        text = status_.c_str();
    } else {
        return E_INVALIDARG;
    }
    return SHStrDupW(text, value);
}

HRESULT FaceCredential::GetBitmapValue(DWORD field, HBITMAP* bitmap) {
    if (bitmap == nullptr) {
        return E_INVALIDARG;
    }
    *bitmap = nullptr;
    if (field != FID_TILE) {
        return E_INVALIDARG;
    }
    *bitmap = FaceLogonCreateTileBitmap();
    return *bitmap != nullptr ? S_OK : E_FAIL;
}

HRESULT FaceCredential::GetSubmitButtonValue(DWORD field, DWORD* adjacent) {
    if (adjacent == nullptr) {
        return E_INVALIDARG;
    }
    if (field != FID_SUBMIT) {
        return E_INVALIDARG;
    }
    *adjacent = FID_STATUS;
    return S_OK;
}

HRESULT FaceCredential::GetSerialization(CREDENTIAL_PROVIDER_GET_SERIALIZATION_RESPONSE* response,
                                         CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION* serialization, LPWSTR* status,
                                         CREDENTIAL_PROVIDER_STATUS_ICON* icon) {
    if (response == nullptr || serialization == nullptr) {
        return E_INVALIDARG;
    }
    *response = CPGSR_NO_CREDENTIAL_NOT_FINISHED;
    ZeroMemory(serialization, sizeof(*serialization));
    if (status != nullptr) {
        *status = nullptr;
    }
    if (icon != nullptr) {
        *icon = CPSI_NONE;
    }
    try {
        if (!matched_ || matchedSid_.empty() || host_ == nullptr) {
            if (!scanning_) {
                StartScan();
            }
            return S_OK;
        }
        if (!SidAllowed(matchedSid_, host_->AllowedSids())) {
            matched_ = false;
            SetStatus(L"That face is not enrolled for this sign-in. Use your password.");
            if (host_ != nullptr) {
                host_->CancelAutoLogon();
            }
            return S_OK;
        }
        facelogon::SecretBlob secret;
        std::wstring error;
        if (!facelogon::win::LoadSecret(matchedSid_, &secret, &error)) {
            matched_ = false;
            secret.wipe();
            if (host_ != nullptr) {
                host_->CancelAutoLogon();
            }
            SetStatus(error.empty() ? L"The stored sign-in secret is unavailable. Use your password." : error);
            return S_OK;
        }
        const HRESULT built = FaceLogonBuildSerialization(host_->Scenario(), secret, serialization, &error);
        secret.wipe();
        if (FAILED(built)) {
            matched_ = false;
            if (host_ != nullptr) {
                host_->CancelAutoLogon();
            }
            if (serialization->rgbSerialization != nullptr) {
                SecureZeroMemory(serialization->rgbSerialization, serialization->cbSerialization);
                CoTaskMemFree(serialization->rgbSerialization);
                serialization->rgbSerialization = nullptr;
                serialization->cbSerialization = 0;
            }
            SetStatus(error.empty() ? L"Could not prepare sign-in. Use your password." : error);
            return S_OK;
        }
        matched_ = false;
        matchedSid_.clear();
        if (host_ != nullptr) {
            host_->CancelAutoLogon();
        }
        *response = CPGSR_RETURN_CREDENTIAL_FINISHED;
        return S_OK;
    } catch (...) {
        if (host_ != nullptr) {
            host_->CancelAutoLogon();
        }
        return S_OK;
    }
}

HRESULT FaceCredential::ReportResult(NTSTATUS status, NTSTATUS, LPWSTR* text, CREDENTIAL_PROVIDER_STATUS_ICON* icon) {
    CloseOverlay();
    matched_ = false;
    matchedSid_.clear();
    if (host_ != nullptr) {
        host_->CancelAutoLogon();
    }
    if (text != nullptr) {
        *text = nullptr;
    }
    if (icon != nullptr) {
        *icon = CPSI_NONE;
    }
    if (status == 0) {
        return S_OK;
    }
    const wchar_t* message =
        L"FaceLogon could not sign in with the stored password. Open FaceLogon and choose Update password, or use your password.";
    SetStatus(message);
    facelogon::win::LogLine(L"credprov", L"sign-in was rejected by Windows");
    if (text != nullptr && FAILED(SHStrDupW(message, text))) {
        return E_OUTOFMEMORY;
    }
    if (icon != nullptr) {
        *icon = CPSI_ERROR;
    }
    return S_OK;
}

HRESULT FaceCredential::GetUserSid(LPWSTR* sid) {
    if (sid == nullptr) {
        return E_INVALIDARG;
    }
    *sid = nullptr;
    std::wstring value;
    if (host_ != nullptr) {
        const auto allowed = host_->AllowedSids();
        if (allowed.size() == 1) {
            value = allowed.front();
        }
    }
    if (value.empty() && matched_) {
        value = matchedSid_;
    }
    if (value.empty() || !facelogon::isSafeSid(facelogon::win::WideToUtf8(value))) {
        return E_FAIL;
    }
    return SHStrDupW(value.c_str(), sid);
}

void FaceCredential::SetStatus(const std::wstring& text) {
    status_ = text;
    if (events_ != nullptr) {
        events_->SetFieldString(this, FID_STATUS, status_.c_str());
    }
}

void FaceCredential::EnsureWindow() {
    if (hwnd_ != nullptr) {
        return;
    }
    static bool registered = false;
    if (!registered) {
        WNDCLASSW windowClass{};
        windowClass.lpfnWndProc = FaceCredential::WndProc;
        windowClass.hInstance = g_instance;
        windowClass.lpszClassName = L"FaceLogonHidden";
        RegisterClassW(&windowClass);
        registered = true;
    }
    hwnd_ = CreateWindowExW(0, L"FaceLogonHidden", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, g_instance, this);
    if (hwnd_ != nullptr) {
        SetWindowLongPtrW(hwnd_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    }
}

LRESULT CALLBACK FaceCredential::WndProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) {
        const auto* created = reinterpret_cast<CREATESTRUCTW*>(lparam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(created->lpCreateParams));
    }
    auto* self = reinterpret_cast<FaceCredential*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self != nullptr && message == WM_APP_SCAN && self->alive_.load()) {
        self->AddRef();
        self->OnScanFinished();
        self->Release();
        return 0;
    }
    if (self != nullptr && message == WM_APP_PROMPT && self->alive_.load()) {
        bool current = false;
        {
            std::lock_guard<std::mutex> lock(self->mutex_);
            current = static_cast<std::uint64_t>(wparam) == (self->generation_ & 0xFFFFFFFFull);
        }
        if (current && self->scanning_) {
            self->SetStatus(self->naturalPrompt_.load()
                                ? L"Blink naturally or smile slightly to finish signing in."
                                : facelogon::win::Utf8ToWide(facelogon::challengePrompt(self->challenge_)));
        }
        return 0;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

void FaceCredential::StartScan() {
    if (scanning_ || !alive_.load()) {
        return;
    }
    EnsureWindow();
    if (hwnd_ == nullptr) {
        SetStatus(L"Face unlock could not start. Use your password.");
        return;
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    scanning_ = true;
    const std::uint64_t generation = ++generation_;
    // A new random direction for every attempt, so a recorded video of an
    // earlier sign-in does not match what is asked now.
    try {
        std::random_device random;
        challenge_ = facelogon::challengeFromRandom(random());
    } catch (...) {
        challenge_ = facelogon::challengeFromRandom(static_cast<std::uint32_t>(GetTickCount64()));
    }
    {
        const auto settings = facelogon::win::LoadSettings();
        naturalPrompt_.store(false);
        if (settings.requireLiveness && settings.liveness.challengeMode >= 2 && !facelogon::usesNaturalLiveness(settings.liveness)) {
            SetStatus(facelogon::win::Utf8ToWide(facelogon::challengePrompt(challenge_)));
        } else {
            // The head movement is only asked for if the quick checks
            // cannot decide; the helper says so with a prompt line.
            SetStatus(L"Look at the camera...");
        }
    }
    scanAllowed_.clear();
    scanChallengeRequired_ = false;
    if (host_ != nullptr) {
        scanAllowed_ = host_->AllowedSids();
    }
    try {
        worker_ = std::thread([this, generation] { ScanWorker(generation); });
    } catch (...) {
        scanning_ = false;
        SetStatus(L"Face unlock could not start. Use your password.");
        return;
    }
    ShowOverlay();
}

// The scan indicator is only decoration. Nothing here may stop sign-in, so
// every failure is swallowed.
void FaceCredential::ShowOverlay() {
    try {
        const facelogon::win::Settings settings = facelogon::win::LoadSettings();
        if (!settings.showScanAnimation) {
            CloseOverlay();
            return;
        }
        if (!overlay_) {
            overlay_ = std::make_unique<facelogon::win::ScanOverlay>();
        }
        overlay_->Start(static_cast<int>(facelogon::scanWatchdogMs(settings.scanTimeoutSec)) + 2500);
    } catch (...) {
        facelogon::win::LogLine(L"credprov", L"scan indicator could not start");
    }
}

void FaceCredential::OverlayResult(bool success) {
    try {
        if (overlay_) {
            overlay_->Finish(success);
        }
    } catch (...) {
    }
}

void FaceCredential::CloseOverlay() {
    try {
        if (overlay_) {
            overlay_->Shutdown(300);
            overlay_.reset();
        }
    } catch (...) {
    }
}

void FaceCredential::StopScan() {
    std::shared_ptr<facelogon::win::HelperSession> session;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ++generation_;
        session = session_;
    }
    if (session) {
        session->Cancel();
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    scanning_ = false;
}

void FaceCredential::ScanWorker(std::uint64_t generation) {
    auto session = std::make_shared<facelogon::win::HelperSession>();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (generation != generation_) {
            return;
        }
        session_ = session;
    }
    const facelogon::win::Settings settings = facelogon::win::LoadSettings();
    facelogon::win::HelperLaunch launch;
    launch.exe = facelogon::win::HelperPath();
    launch.arguments = L"--probe --timeout " + std::to_wstring(settings.scanTimeoutSec) + L" --min-samples 2 --camera " +
                       std::to_wstring(settings.cameraIndex) + L" --cancel-event {cancel}";
    if (settings.requireLiveness) {
        launch.arguments += L" --require-liveness --challenge ";
        launch.arguments += facelogon::win::Utf8ToWide(facelogon::challengeName(challenge_));
    }
    // The helper stops itself and releases the camera when the scan time is
    // up. If it does not, it is stopped here a moment later. A new scan only
    // starts when the tile is chosen again.
    launch.timeoutMs = static_cast<DWORD>(facelogon::scanWatchdogMs(settings.scanTimeoutSec));
    HWND window = hwnd_;
    std::shared_ptr<IdentityChannel> identity;
    bool identityError = false;
    if (settings.requireLiveness && settings.liveness.challengeMode == 3) {
        try {
            identity = std::make_shared<IdentityChannel>();
            identityError = !identity->valid();
        } catch (...) {
            identityError = true;
        }
        if (!identityError) {
            launch.arguments += L" --identity-events " + identity->base;
        }
    }
    const auto allowedForScan = scanAllowed_;
    const float threshold = settings.threshold;
    launch.onLine = [this, window, generation, identity, allowedForScan, threshold](const std::string& line) {
        if (line.rfind("FACELOGON_PROMPT", 0) == 0 && window != nullptr) {
            naturalPrompt_.store(line.rfind("FACELOGON_PROMPT natural=blink", 0) == 0);
            PostMessageW(window, WM_APP_PROMPT, static_cast<WPARAM>(generation & 0xFFFFFFFFull), 0);
            return;
        }
        if (identity && line.rfind("FACELOGON_IDENTITY ", 0) == 0) {
            if (identity->answered.exchange(true)) {
                identity->challengeRequired.store(true);
                SetEvent(identity->reject);
                return;
            }
            std::vector<float> embedding;
            try {
                if (!facelogon::parseIdentityLine(line, &embedding)) {
                    SetEvent(identity->reject);
                    return;
                }
                std::vector<facelogon::GalleryEntry> gallery;
                for (const auto& item : facelogon::win::LoadGallery(allowedForScan)) {
                    facelogon::GalleryEntry entry;
                    entry.sid = facelogon::win::WideToUtf8(item.sid);
                    entry.embedding = item.embedding;
                    gallery.push_back(std::move(entry));
                }
                const auto match = facelogon::matchGallery(embedding, gallery, threshold, true, true);
                std::fill(embedding.begin(), embedding.end(), 0.f);
                if (!match.accepted || match.index < 0) {
                    SetEvent(identity->reject);
                } else if (facelogon::confidentIdentity(match, threshold)) {
                    SetEvent(identity->accept);
                } else {
                    identity->challengeRequired.store(true);
                    SetEvent(identity->challenge);
                }
            } catch (...) {
                std::fill(embedding.begin(), embedding.end(), 0.f);
                identity->challengeRequired.store(true);
                SetEvent(identity->reject);
            }
        }
    };
    std::wstring error;
    facelogon::HelperResult parsed;
    if (identityError) {
        error = L"Face unlock could not start. Use your password.";
    } else if (!session->Start(launch)) {
        error = session->Wait().error;
    } else {
        const auto ran = session->Wait();
        std::string parseError;
        if (ran.cancelled) {
            error = L"cancelled";
        } else if (!facelogon::parseHelperResult(ran.output, &parsed, &parseError) || parsed.embedding.empty() ||
                   parsed.status == facelogon::HelperStatus::Error) {
            error = FriendlyFailure(ran, parsed);
        }
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        session_.reset();
        if (generation != generation_ || !alive_.load()) {
            return;
        }
        if (identity && parsed.liveness) {
            const bool challenged = !parsed.challengeAsked.empty();
            const bool completed = challenged && parsed.challenge && parsed.depth && parsed.passive &&
                                   parsed.challengeAsked == facelogon::challengeName(challenge_);
            const bool natural = facelogon::usesNaturalLiveness(settings.liveness);
            const bool naturalValid = !parsed.naturalProof.empty() && parsed.passive && !parsed.screen;
            const bool extraCompleted = natural
                ? (naturalValid && parsed.naturalIdentity &&
                   (parsed.naturalProof == "blink" || parsed.naturalProof == "smile" ||
                    parsed.naturalProof == "blink_depth"))
                : completed;
            if ((challenged && !completed) ||
                (identity->challengeRequired.load() && !extraCompleted) ||
                (natural && !naturalValid) ||
                (!challenged && !identity->answered.load())) {
                parsed.liveness = false;
                parsed.message = "challenge_failed";
            }
        }
        scanChallengeRequired_ = identity && identity->challengeRequired.load();
        probe_ = std::move(parsed);
        probeError_ = error;
        probeGeneration_ = generation;
    }
    if (hwnd_ != nullptr) {
        PostMessageW(hwnd_, WM_APP_SCAN, 0, 0);
    }
}

void FaceCredential::OnScanFinished() {
    facelogon::HelperResult probe;
    std::wstring error;
    std::uint64_t generation = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        probe = std::move(probe_);
        error = probeError_;
        generation = probeGeneration_;
        probe_.embedding.clear();
        if (generation != generation_) {
            return;
        }
    }
    scanning_ = false;
    if (!error.empty()) {
        if (error != L"cancelled") {
            SetStatus(error);
            facelogon::win::LogLine(L"credprov", error);
            OverlayResult(false);
        } else if (overlay_) {
            overlay_->Hide();
        }
        return;
    }
    if (host_ == nullptr || probe.embedding.size() != static_cast<std::size_t>(facelogon::kDefaultEmbeddingDim)) {
        SetStatus(L"The camera did not return a usable face sample. Use your password.");
        OverlayResult(false);
        return;
    }
    const facelogon::win::Settings settings = facelogon::win::LoadSettings();
    const auto allowed = host_->AllowedSids();
    std::vector<facelogon::GalleryEntry> gallery;
    try {
        for (const auto& item : facelogon::win::LoadGallery(allowed)) {
            facelogon::GalleryEntry entry;
            entry.sid = facelogon::win::WideToUtf8(item.sid);
            entry.embedding = item.embedding;
            gallery.push_back(std::move(entry));
        }
    } catch (...) {
        SetStatus(L"Saved faces could not be read. Use your password.");
        OverlayResult(false);
        return;
    }
    auto match = facelogon::matchGallery(probe.embedding, gallery, settings.threshold, probe.liveness,
                                         settings.requireLiveness);
    if (settings.requireLiveness && settings.liveness.challengeMode == 3 && match.accepted) {
        const bool challenged = !probe.challengeAsked.empty();
        const bool natural = facelogon::usesNaturalLiveness(settings.liveness);
        const bool naturalValid = !probe.naturalProof.empty() && probe.passive && !probe.screen;
        bool completed = challenged && probe.challenge && probe.depth && probe.passive &&
                         probe.challengeAsked == facelogon::challengeName(challenge_);
        if (natural && !challenged) {
            completed = naturalValid && probe.naturalIdentity &&
                        (probe.naturalProof == "blink" || probe.naturalProof == "smile" ||
                         probe.naturalProof == "blink_depth");
        }
        if ((natural && !naturalValid) ||
            (!completed && (scanChallengeRequired_ || challenged ||
                            !facelogon::confidentIdentity(match, settings.threshold)))) {
            match.accepted = false;
        }
    }
    probe.embedding.clear();
    if (!match.accepted || match.index < 0) {
        std::wstring text = kNotRecognized;
        if (settings.requireLiveness && !match.decision.livenessPassed) {
            if (probe.message == "spoof_suspected" || probe.message == "screen_detected" ||
                probe.message == "planar_motion") {
                text = L"This looks like a photo or a screen, not a live face. Use your password.";
            } else if (probe.message == "natural_liveness_needed") {
                text = L"Blink naturally or smile slightly — click to try again or use your password.";
            } else if (probe.message == "face_too_close") {
                text = L"Move slightly back from the camera — click to try again or use your password.";
            } else if (probe.message == "face_too_far") {
                text = L"Move slightly closer to the camera — click to try again or use your password.";
            } else if (probe.message == "screen_flash") {
                text = L"Sudden screen glare detected — click to try again or use your password.";
            } else if (probe.message == "challenge_failed") {
                text = L"The head movement did not match what was asked \u2014 click to try again or use your password.";
            } else if (probe.message == "depth_unverified") {
                text = L"The face could not be checked in this light \u2014 click to try again or use your password.";
            } else if (probe.message == "face_changed") {
                text = L"A different face appeared during the check. Use your password.";
            } else if (probe.message == "antispoof_model_missing") {
                text = L"Face recognition files are missing. Use your password.";
            }
        }
        SetStatus(text);
        OverlayResult(false);
        facelogon::win::LogLine(L"credprov", L"no accept, best score " + std::to_wstring(match.score) +
                                                 (probe.liveness ? L" liveness=yes" : L" liveness=no ") +
                                                 facelogon::win::Utf8ToWide(probe.liveness ? std::string() : probe.message));
        return;
    }
    const std::wstring sid = facelogon::win::Utf8ToWide(gallery[static_cast<std::size_t>(match.index)].sid);
    if (!SidAllowed(sid, allowed)) {
        SetStatus(L"That face is not enrolled for this sign-in. Use your password.");
        OverlayResult(false);
        return;
    }
    OverlayResult(true);
    matchedSid_ = sid;
    matched_ = true;
    SetStatus(L"Face recognized. Signing in...");
    facelogon::win::LogLine(L"credprov", L"accepted " + sid + L" score " + std::to_wstring(match.score) +
                                             (probe.liveness ? L" liveness=yes" : L" liveness=no"));
    host_->RequestAutoLogon();
}

ICredentialProviderCredential* FaceCredentialCreate(IFaceHost* host) {
    try {
        auto* credential = new FaceCredential(host);
        return static_cast<ICredentialProviderCredential*>(credential);
    } catch (...) {
        return nullptr;
    }
}

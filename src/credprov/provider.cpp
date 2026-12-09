#include "credprov/common.hpp"

#include "win/gallery.hpp"
#include "win/system.hpp"

#include <new>
#include <shlwapi.h>
#include <string>
#include <vector>

class FaceProvider : public ICredentialProvider, public ICredentialProviderSetUserArray, public IFaceHost {
public:
    FaceProvider();
    ~FaceProvider() override;

    IFACEMETHODIMP QueryInterface(REFIID riid, void** object) override;
    IFACEMETHODIMP_(ULONG) AddRef() override;
    IFACEMETHODIMP_(ULONG) Release() override;

    IFACEMETHODIMP SetUsageScenario(CREDENTIAL_PROVIDER_USAGE_SCENARIO scenario, DWORD flags) override;
    IFACEMETHODIMP SetSerialization(const CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION*) override;
    IFACEMETHODIMP Advise(ICredentialProviderEvents* events, UINT_PTR context) override;
    IFACEMETHODIMP UnAdvise() override;
    IFACEMETHODIMP GetFieldDescriptorCount(DWORD* count) override;
    IFACEMETHODIMP GetFieldDescriptorAt(DWORD index, CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR** descriptor) override;
    IFACEMETHODIMP GetCredentialCount(DWORD* count, DWORD* defaultIndex, BOOL* autoLogon) override;
    IFACEMETHODIMP GetCredentialAt(DWORD index, ICredentialProviderCredential** credential) override;
    IFACEMETHODIMP SetUserArray(ICredentialProviderUserArray* users) override;

    void RequestAutoLogon() override;
    void CancelAutoLogon() override;
    std::vector<std::wstring> AllowedSids() override;
    CREDENTIAL_PROVIDER_USAGE_SCENARIO Scenario() const override;

private:
    bool SupportedScenario(CREDENTIAL_PROVIDER_USAGE_SCENARIO scenario) const;
    bool ShowTile() const;
    void RebuildAllowed();

    LONG refs_ = 1;
    CREDENTIAL_PROVIDER_USAGE_SCENARIO scenario_ = CPUS_INVALID;
    bool supported_ = false;
    bool autoLogon_ = false;
    ICredentialProviderEvents* events_ = nullptr;
    UINT_PTR adviseContext_ = 0;
    ICredentialProviderUserArray* users_ = nullptr;
    std::vector<std::wstring> allowed_;
    ICredentialProviderCredential* credential_ = nullptr;
};

ICredentialProviderCredential* FaceCredentialCreate(IFaceHost* host);

FaceProvider::FaceProvider() {
    DllAddRef();
}

FaceProvider::~FaceProvider() {
    if (credential_ != nullptr) {
        credential_->Release();
        credential_ = nullptr;
    }
    if (users_ != nullptr) {
        users_->Release();
        users_ = nullptr;
    }
    if (events_ != nullptr) {
        events_->Release();
        events_ = nullptr;
    }
    DllRelease();
}

HRESULT FaceProvider::QueryInterface(REFIID riid, void** object) {
    if (object == nullptr) {
        return E_INVALIDARG;
    }
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ICredentialProvider)) {
        *object = static_cast<ICredentialProvider*>(this);
    } else if (IsEqualIID(riid, IID_ICredentialProviderSetUserArray)) {
        *object = static_cast<ICredentialProviderSetUserArray*>(this);
    } else {
        *object = nullptr;
        return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
}

ULONG FaceProvider::AddRef() {
    return static_cast<ULONG>(InterlockedIncrement(&refs_));
}

ULONG FaceProvider::Release() {
    const LONG left = InterlockedDecrement(&refs_);
    if (left == 0) {
        delete this;
    }
    return static_cast<ULONG>(left);
}

bool FaceProvider::SupportedScenario(CREDENTIAL_PROVIDER_USAGE_SCENARIO scenario) const {
    return scenario == CPUS_LOGON || scenario == CPUS_UNLOCK_WORKSTATION;
}

HRESULT FaceProvider::SetUsageScenario(CREDENTIAL_PROVIDER_USAGE_SCENARIO scenario, DWORD) {
    scenario_ = scenario;
    supported_ = SupportedScenario(scenario);
    if (!supported_) {
        return E_NOTIMPL;
    }
    if (credential_ == nullptr) {
        credential_ = FaceCredentialCreate(this);
        if (credential_ == nullptr) {
            return E_OUTOFMEMORY;
        }
    }
    return S_OK;
}

HRESULT FaceProvider::SetSerialization(const CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION*) {
    return E_NOTIMPL;
}

HRESULT FaceProvider::Advise(ICredentialProviderEvents* events, UINT_PTR context) {
    if (events_ != nullptr) {
        events_->Release();
    }
    events_ = events;
    if (events_ != nullptr) {
        events_->AddRef();
    }
    adviseContext_ = context;
    return S_OK;
}

HRESULT FaceProvider::UnAdvise() {
    if (events_ != nullptr) {
        events_->Release();
        events_ = nullptr;
    }
    adviseContext_ = 0;
    return S_OK;
}

HRESULT FaceProvider::GetFieldDescriptorCount(DWORD* count) {
    if (count == nullptr) {
        return E_INVALIDARG;
    }
    *count = supported_ ? FID_COUNT : 0;
    return S_OK;
}

HRESULT FaceProvider::GetFieldDescriptorAt(DWORD index, CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR** descriptor) {
    if (descriptor == nullptr || !supported_ || index >= FID_COUNT) {
        return E_INVALIDARG;
    }
    struct Field {
        DWORD id;
        CREDENTIAL_PROVIDER_FIELD_TYPE type;
        const wchar_t* label;
    };
    static const Field kFields[FID_COUNT] = {
        {FID_TILE, CPFT_TILE_IMAGE, L"Face unlock"},
        {FID_LABEL, CPFT_LARGE_TEXT, L"Face unlock"},
        {FID_STATUS, CPFT_SMALL_TEXT, L"Status"},
        {FID_SUBMIT, CPFT_SUBMIT_BUTTON, L"Sign in"},
    };
    auto* copy = static_cast<CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR*>(CoTaskMemAlloc(sizeof(CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR)));
    if (copy == nullptr) {
        return E_OUTOFMEMORY;
    }
    ZeroMemory(copy, sizeof(*copy));
    copy->dwFieldID = kFields[index].id;
    copy->cpft = kFields[index].type;
    if (FAILED(SHStrDupW(kFields[index].label, &copy->pszLabel))) {
        CoTaskMemFree(copy);
        return E_OUTOFMEMORY;
    }
    *descriptor = copy;
    return S_OK;
}

bool FaceProvider::ShowTile() const {
    if (!supported_) {
        return false;
    }
    try {
        const facelogon::win::Settings settings = facelogon::win::LoadSettings();
        if (!settings.enabled) {
            return false;
        }
        return facelogon::win::CountEnrolled(allowed_) > 0;
    } catch (...) {
        return false;
    }
}

HRESULT FaceProvider::GetCredentialCount(DWORD* count, DWORD* defaultIndex, BOOL* autoLogon) {
    if (count == nullptr || defaultIndex == nullptr || autoLogon == nullptr) {
        return E_INVALIDARG;
    }
    *count = 0;
    *defaultIndex = CREDENTIAL_PROVIDER_NO_DEFAULT;
    *autoLogon = FALSE;
    try {
        if (!ShowTile() || credential_ == nullptr) {
            return S_OK;
        }
        *count = 1;
        if (autoLogon_) {
            *defaultIndex = 0;
            *autoLogon = TRUE;
        }
        return S_OK;
    } catch (...) {
        *count = 0;
        *autoLogon = FALSE;
        return S_OK;
    }
}

HRESULT FaceProvider::GetCredentialAt(DWORD index, ICredentialProviderCredential** credential) {
    if (credential == nullptr) {
        return E_INVALIDARG;
    }
    *credential = nullptr;
    if (!supported_ || credential_ == nullptr || index != 0) {
        return E_INVALIDARG;
    }
    return credential_->QueryInterface(IID_ICredentialProviderCredential, reinterpret_cast<void**>(credential));
}

void FaceProvider::RebuildAllowed() {
    allowed_.clear();
    if (users_ == nullptr) {
        return;
    }
    DWORD count = 0;
    if (FAILED(users_->GetCount(&count))) {
        return;
    }
    for (DWORD i = 0; i < count; ++i) {
        ICredentialProviderUser* user = nullptr;
        if (FAILED(users_->GetAt(i, &user)) || user == nullptr) {
            continue;
        }
        LPWSTR sid = nullptr;
        if (SUCCEEDED(user->GetSid(&sid)) && sid != nullptr) {
            const std::string utf8 = facelogon::win::WideToUtf8(sid);
            if (facelogon::isSafeSid(utf8)) {
                allowed_.push_back(sid);
            }
            CoTaskMemFree(sid);
        }
        user->Release();
    }
}

HRESULT FaceProvider::SetUserArray(ICredentialProviderUserArray* users) {
    if (users_ != nullptr) {
        users_->Release();
    }
    users_ = users;
    if (users_ != nullptr) {
        users_->AddRef();
    }
    RebuildAllowed();
    if (events_ != nullptr && !autoLogon_) {
        events_->CredentialsChanged(adviseContext_);
    }
    return S_OK;
}

void FaceProvider::RequestAutoLogon() {
    autoLogon_ = true;
    if (events_ != nullptr) {
        events_->CredentialsChanged(adviseContext_);
    }
}

void FaceProvider::CancelAutoLogon() {
    autoLogon_ = false;
}

std::vector<std::wstring> FaceProvider::AllowedSids() {
    return allowed_;
}

CREDENTIAL_PROVIDER_USAGE_SCENARIO FaceProvider::Scenario() const {
    return scenario_;
}

HRESULT FaceProviderCreate(REFIID riid, void** object) {
    if (object == nullptr) {
        return E_INVALIDARG;
    }
    *object = nullptr;
    auto* provider = new (std::nothrow) FaceProvider();
    if (provider == nullptr) {
        return E_OUTOFMEMORY;
    }
    const HRESULT hr = provider->QueryInterface(riid, object);
    provider->Release();
    return hr;
}

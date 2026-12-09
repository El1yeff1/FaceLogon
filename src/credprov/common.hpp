#pragma once

#include "win/win_pre.h"
#include "facelogon_version.h"

#include <windows.h>
#include <credentialprovider.h>

#include <string>
#include <vector>

#include "facelogon/core.hpp"

extern HINSTANCE g_instance;

void DllAddRef();
void DllRelease();

enum FieldId : DWORD {
    FID_TILE = 0,
    FID_LABEL = 1,
    FID_STATUS = 2,
    FID_SUBMIT = 3,
    FID_COUNT = 4,
};

// Narrow host surface so the credential tile can ask the provider to submit
// without depending on the provider class.
struct IFaceHost {
    virtual ~IFaceHost() = default;
    virtual void RequestAutoLogon() = 0;
    virtual void CancelAutoLogon() = 0;
    virtual std::vector<std::wstring> AllowedSids() = 0;
    virtual CREDENTIAL_PROVIDER_USAGE_SCENARIO Scenario() const = 0;
};

const GUID CLSID_FaceLogon = FACELOGON_CLSID_INIT;

HBITMAP FaceLogonCreateTileBitmap();

HRESULT FaceLogonBuildSerialization(CREDENTIAL_PROVIDER_USAGE_SCENARIO scenario,
                                    const facelogon::SecretBlob& secret,
                                    CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION* serialization,
                                    std::wstring* error);

HRESULT FaceProviderCreate(REFIID riid, void** object);

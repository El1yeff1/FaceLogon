#include "credprov/common.hpp"

#include "facelogon/core.hpp"
#include "win/system.hpp"

#include "win/nt_status.h"
#include <ntsecapi.h>

#include <cstddef>
#include <cstring>
#include <string>

namespace {

// Fail the Windows build if the documented x64 layout drifts from the SDK.
static_assert(sizeof(KERB_INTERACTIVE_UNLOCK_LOGON) == facelogon::KerbPackLayout::kSize, "KERB blob size");
static_assert(offsetof(KERB_INTERACTIVE_UNLOCK_LOGON, Logon.MessageType) == facelogon::KerbPackLayout::kMessageType,
              "message type offset");
static_assert(offsetof(KERB_INTERACTIVE_UNLOCK_LOGON, Logon.LogonDomainName.Length) == facelogon::KerbPackLayout::kDomainLen,
              "domain length offset");
static_assert(offsetof(KERB_INTERACTIVE_UNLOCK_LOGON, Logon.LogonDomainName.MaximumLength) ==
                  facelogon::KerbPackLayout::kDomainMax,
              "domain maximum offset");
static_assert(offsetof(KERB_INTERACTIVE_UNLOCK_LOGON, Logon.LogonDomainName.Buffer) == facelogon::KerbPackLayout::kDomainBuf,
              "domain buffer offset");
static_assert(offsetof(KERB_INTERACTIVE_UNLOCK_LOGON, Logon.UserName.Length) == facelogon::KerbPackLayout::kUserLen,
              "user length offset");
static_assert(offsetof(KERB_INTERACTIVE_UNLOCK_LOGON, Logon.UserName.Buffer) == facelogon::KerbPackLayout::kUserBuf,
              "user buffer offset");
static_assert(offsetof(KERB_INTERACTIVE_UNLOCK_LOGON, Logon.Password.Length) == facelogon::KerbPackLayout::kPassLen,
              "password length offset");
static_assert(offsetof(KERB_INTERACTIVE_UNLOCK_LOGON, Logon.Password.Buffer) == facelogon::KerbPackLayout::kPassBuf,
              "password buffer offset");
static_assert(offsetof(KERB_INTERACTIVE_UNLOCK_LOGON, LogonId) == facelogon::KerbPackLayout::kLogonId, "logon id offset");

HRESULT NegotiatePackage(ULONG* package) {
    HANDLE lsa = nullptr;
    const NTSTATUS connected = LsaConnectUntrusted(&lsa);
    if (connected != STATUS_SUCCESS) {
        return E_FAIL;
    }
    char name[] = "Negotiate";
    LSA_STRING packageName{};
    packageName.Buffer = name;
    packageName.Length = static_cast<USHORT>(sizeof(name) - 1);
    packageName.MaximumLength = static_cast<USHORT>(sizeof(name));
    ULONG id = 0;
    const NTSTATUS lookup = LsaLookupAuthenticationPackage(lsa, &packageName, &id);
    LsaDeregisterLogonProcess(lsa);
    if (lookup != STATUS_SUCCESS) {
        return E_FAIL;
    }
    *package = id;
    return S_OK;
}

}  // namespace

HRESULT FaceLogonBuildSerialization(CREDENTIAL_PROVIDER_USAGE_SCENARIO scenario,
                                    const facelogon::SecretBlob& secret,
                                    CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION* serialization,
                                    std::wstring* error) {
    if (serialization == nullptr) {
        return E_INVALIDARG;
    }
    ZeroMemory(serialization, sizeof(*serialization));
    ULONG package = 0;
    const HRESULT packageHr = NegotiatePackage(&package);
    if (FAILED(packageHr)) {
        if (error) {
            *error = L"Windows authentication package Negotiate is unavailable.";
        }
        return packageHr;
    }

    const auto type = scenario == CPUS_UNLOCK_WORKSTATION ? facelogon::LogonMessageType::WorkstationUnlock
                                                          : facelogon::LogonMessageType::Interactive;
    facelogon::PackedKerb packed;
    std::string packError;
    if (!facelogon::packKerbInteractiveUnlockLogon(secret.domain, secret.name, secret.password, type, &packed,
                                                   &packError)) {
        if (error) {
            *error = L"Could not pack the sign-in information.";
        }
        return E_FAIL;
    }

    const std::size_t size = packed.bytes.size();
    auto* buffer = static_cast<BYTE*>(CoTaskMemAlloc(size));
    if (buffer == nullptr) {
        packed.wipe();
        return E_OUTOFMEMORY;
    }
    memcpy(buffer, packed.bytes.data(), size);
    packed.wipe();

    serialization->ulAuthenticationPackage = package;
    serialization->clsidCredentialProvider = CLSID_FaceLogon;
    serialization->cbSerialization = static_cast<ULONG>(size);
    serialization->rgbSerialization = buffer;
    return S_OK;
}

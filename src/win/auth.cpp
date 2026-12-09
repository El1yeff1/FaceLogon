#include "win/auth.hpp"

#include "win/nt_status.h"
#include <ntsecapi.h>

#include <sddl.h>

#include <vector>

namespace facelogon::win {
namespace {

bool TokenSidString(HANDLE token, std::wstring* sid, std::wstring* error) {
    DWORD bytes = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &bytes);
    if (bytes == 0) {
        if (error) {
            *error = L"Could not read the account token. " + FormatWin32(GetLastError());
        }
        return false;
    }
    std::vector<unsigned char> buffer(bytes);
    if (!GetTokenInformation(token, TokenUser, buffer.data(), bytes, &bytes)) {
        if (error) {
            *error = L"Could not read the account token. " + FormatWin32(GetLastError());
        }
        return false;
    }
    const auto* user = reinterpret_cast<TOKEN_USER*>(buffer.data());
    LPWSTR raw = nullptr;
    if (!ConvertSidToStringSidW(user->User.Sid, &raw) || raw == nullptr) {
        if (error) {
            *error = L"Could not convert the account SID.";
        }
        return false;
    }
    *sid = raw;
    LocalFree(raw);
    return true;
}

bool LookupSid(PSID sid, AccountInfo* account, std::wstring* error) {
    WCHAR name[256]{};
    WCHAR domain[256]{};
    DWORD nameLen = 256;
    DWORD domainLen = 256;
    SID_NAME_USE use = SidTypeUnknown;
    if (!LookupAccountSidW(nullptr, sid, name, &nameLen, domain, &domainLen, &use)) {
        if (error) {
            *error = L"Could not look up the Windows account. " + FormatWin32(GetLastError());
        }
        return false;
    }
    LPWSTR raw = nullptr;
    if (!ConvertSidToStringSidW(sid, &raw) || raw == nullptr) {
        if (error) {
            *error = L"Could not convert the account SID.";
        }
        return false;
    }
    account->sid = raw;
    LocalFree(raw);
    account->name = name;
    account->domain = domain;
    account->qualified = account->domain + L"\\" + account->name;
    if (!isSafeSid(WideToUtf8(account->sid)) || account->name.empty() || account->domain.empty()) {
        if (error) {
            *error = L"The Windows account name could not be used.";
        }
        return false;
    }
    return true;
}

bool OpenPolicy(ACCESS_MASK access, LSA_HANDLE* policy, std::wstring* error) {
    LSA_OBJECT_ATTRIBUTES attributes{};
    attributes.Length = sizeof(attributes);
    const NTSTATUS status = LsaOpenPolicy(nullptr, &attributes, access, policy);
    if (status != STATUS_SUCCESS) {
        if (error) {
            *error = L"Could not open local security policy (NTSTATUS " +
                     std::to_wstring(static_cast<unsigned long>(status)) + L").";
        }
        return false;
    }
    return true;
}

LSA_UNICODE_STRING MakeLsaString(std::wstring& text) {
    LSA_UNICODE_STRING value{};
    value.Buffer = text.empty() ? nullptr : text.data();
    value.Length = static_cast<USHORT>(text.size() * sizeof(wchar_t));
    value.MaximumLength = static_cast<USHORT>(value.Length + sizeof(wchar_t));
    return value;
}

}  // namespace

bool IsProcessElevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return false;
    }
    TOKEN_ELEVATION elevation{};
    DWORD bytes = 0;
    const BOOL ok = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &bytes);
    CloseHandle(token);
    return ok && elevation.TokenIsElevated;
}

bool QueryCurrentAccount(AccountInfo* account, std::wstring* error) {
    if (account == nullptr) {
        return false;
    }
    *account = AccountInfo{};
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        if (error) {
            *error = L"Could not open the process token. " + FormatWin32(GetLastError());
        }
        return false;
    }
    DWORD bytes = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &bytes);
    std::vector<unsigned char> buffer(bytes ? bytes : 1);
    if (!GetTokenInformation(token, TokenUser, buffer.data(), static_cast<DWORD>(buffer.size()), &bytes)) {
        CloseHandle(token);
        if (error) {
            *error = L"Could not read the current account. " + FormatWin32(GetLastError());
        }
        return false;
    }
    CloseHandle(token);
    return LookupSid(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid, account, error);
}

bool QueryAccountBySid(const std::wstring& sidText, AccountInfo* account, std::wstring* error) {
    if (account == nullptr) {
        return false;
    }
    *account = AccountInfo{};
    if (!isSafeSid(WideToUtf8(sidText))) {
        if (error) {
            *error = L"The account id is not a Windows SID.";
        }
        return false;
    }
    PSID sid = nullptr;
    if (!ConvertStringSidToSidW(sidText.c_str(), &sid) || sid == nullptr) {
        if (error) {
            *error = L"The account id is not a Windows SID.";
        }
        return false;
    }
    const bool ok = LookupSid(sid, account, error);
    LocalFree(sid);
    return ok;
}

bool VerifyPassword(const AccountInfo& account, const std::wstring& password, std::wstring* error) {
    if (password.empty()) {
        if (error) {
            *error = L"Enter the Windows password for this account.";
        }
        return false;
    }
    auto tryLogon = [&](DWORD type) {
        HANDLE token = nullptr;
        const BOOL ok = LogonUserW(account.name.c_str(), account.domain.c_str(), password.c_str(), type,
                                   LOGON32_PROVIDER_DEFAULT, &token);
        if (ok && token) {
            CloseHandle(token);
        }
        return ok == TRUE;
    };
    if (tryLogon(LOGON32_LOGON_NETWORK)) {
        return true;
    }
    const DWORD first = GetLastError();
    if (first == ERROR_LOGON_FAILURE || first == ERROR_ACCOUNT_DISABLED || first == ERROR_ACCOUNT_LOCKED_OUT ||
        first == ERROR_ACCOUNT_RESTRICTION) {
        if (error) {
            *error = L"Windows did not accept that password for " + account.qualified + L".";
        }
        return false;
    }
    if (tryLogon(LOGON32_LOGON_INTERACTIVE)) {
        return true;
    }
    if (error) {
        *error = L"Windows did not accept that password for " + account.qualified + L". " + FormatWin32(GetLastError());
    }
    return false;
}

std::wstring SecretNameForSid(const std::wstring& sid) {
    return L"L$FaceLogon-" + sid;
}

bool StoreSecret(const std::wstring& sid, const SecretBlob& blob, std::wstring* error) {
    std::vector<std::uint8_t> packed;
    std::string packError;
    if (!packSecret(blob, &packed, &packError) || packed.size() > 60000) {
        if (error) {
            *error = L"Could not prepare the password secret.";
        }
        return false;
    }
    LSA_HANDLE policy = nullptr;
    if (!OpenPolicy(POLICY_CREATE_SECRET, &policy, error)) {
        secureWipe(packed);
        return false;
    }
    std::wstring name = SecretNameForSid(sid);
    LSA_UNICODE_STRING key = MakeLsaString(name);
    LSA_UNICODE_STRING data{};
    data.Buffer = reinterpret_cast<PWSTR>(packed.data());
    data.Length = static_cast<USHORT>(packed.size());
    data.MaximumLength = data.Length;
    const NTSTATUS status = LsaStorePrivateData(policy, &key, &data);
    LsaClose(policy);
    secureWipe(packed);
    if (status != STATUS_SUCCESS) {
        if (error) {
            *error = L"Could not store the sign-in secret (NTSTATUS " +
                     std::to_wstring(static_cast<unsigned long>(status)) + L").";
        }
        return false;
    }
    return true;
}

bool LoadSecret(const std::wstring& sid, SecretBlob* blob, std::wstring* error) {
    if (blob == nullptr) {
        return false;
    }
    blob->wipe();
    LSA_HANDLE policy = nullptr;
    if (!OpenPolicy(POLICY_GET_PRIVATE_INFORMATION, &policy, error)) {
        return false;
    }
    std::wstring name = SecretNameForSid(sid);
    LSA_UNICODE_STRING key = MakeLsaString(name);
    PLSA_UNICODE_STRING data = nullptr;
    const NTSTATUS status = LsaRetrievePrivateData(policy, &key, &data);
    LsaClose(policy);
    if (status != STATUS_SUCCESS || data == nullptr || data->Buffer == nullptr || data->Length == 0) {
        if (data) {
            LsaFreeMemory(data);
        }
        if (error) {
            *error = L"No stored sign-in secret was found for this account.";
        }
        return false;
    }
    std::string unpackError;
    const bool ok = unpackSecret(reinterpret_cast<const std::uint8_t*>(data->Buffer), data->Length, blob, &unpackError);
    SecureZeroMemory(data->Buffer, data->Length);
    LsaFreeMemory(data);
    if (!ok && error) {
        *error = L"The stored sign-in secret could not be read.";
    }
    return ok;
}

bool DeleteSecret(const std::wstring& sid, std::wstring* error) {
    LSA_HANDLE policy = nullptr;
    if (!OpenPolicy(POLICY_CREATE_SECRET, &policy, error)) {
        return false;
    }
    std::wstring name = SecretNameForSid(sid);
    LSA_UNICODE_STRING key = MakeLsaString(name);
    const NTSTATUS status = LsaStorePrivateData(policy, &key, nullptr);
    LsaClose(policy);
    if (status != STATUS_SUCCESS && status != STATUS_OBJECT_NAME_NOT_FOUND) {
        if (error) {
            *error = L"Could not delete the sign-in secret for " + sid + L".";
        }
        return false;
    }
    return true;
}

bool DeleteAllSecrets(std::wstring* summary) {
    int removed = 0;
    int failed = 0;
    WIN32_FIND_DATAW found{};
    const std::wstring pattern = UsersDir() + L"\\*";
    HANDLE search = FindFirstFileW(pattern.c_str(), &found);
    if (search != INVALID_HANDLE_VALUE) {
        do {
            if ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                continue;
            }
            if (wcscmp(found.cFileName, L".") == 0 || wcscmp(found.cFileName, L"..") == 0) {
                continue;
            }
            const std::wstring sid = found.cFileName;
            if (!isSafeSid(WideToUtf8(sid))) {
                continue;
            }
            std::wstring error;
            if (DeleteSecret(sid, &error)) {
                ++removed;
            } else {
                ++failed;
            }
        } while (FindNextFileW(search, &found));
        FindClose(search);
    }
    if (summary) {
        *summary = L"Removed " + std::to_wstring(removed) + L" sign-in secret(s).";
        if (failed > 0) {
            *summary += L" " + std::to_wstring(failed) + L" could not be removed.";
        }
    }
    return failed == 0;
}

bool GetPipeClientSid(HANDLE pipe, std::wstring* sid, std::wstring* error) {
    if (!ImpersonateNamedPipeClient(pipe)) {
        if (error) {
            *error = L"Could not identify the enrolling user. " + FormatWin32(GetLastError());
        }
        return false;
    }
    HANDLE token = nullptr;
    const BOOL opened = OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &token);
    RevertToSelf();
    if (!opened || token == nullptr) {
        if (error) {
            *error = L"Could not identify the enrolling user. " + FormatWin32(GetLastError());
        }
        return false;
    }
    const bool ok = TokenSidString(token, sid, error);
    CloseHandle(token);
    return ok;
}

}  // namespace facelogon::win

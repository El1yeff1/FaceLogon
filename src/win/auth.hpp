#pragma once

#include "win/system.hpp"

#include "facelogon/core.hpp"

namespace facelogon::win {

struct AccountInfo {
    std::wstring sid;
    std::wstring name;
    std::wstring domain;
    std::wstring qualified;
};

bool IsProcessElevated();
bool QueryCurrentAccount(AccountInfo* account, std::wstring* error);
bool QueryAccountBySid(const std::wstring& sid, AccountInfo* account, std::wstring* error);
bool VerifyPassword(const AccountInfo& account, const std::wstring& password, std::wstring* error);

std::wstring SecretNameForSid(const std::wstring& sid);
bool StoreSecret(const std::wstring& sid, const SecretBlob& blob, std::wstring* error);
bool LoadSecret(const std::wstring& sid, SecretBlob* blob, std::wstring* error);
bool DeleteSecret(const std::wstring& sid, std::wstring* error);
bool DeleteAllSecrets(std::wstring* summary);

// Server side of a named pipe. Returns the TokenUser SID of the connected client.
bool GetPipeClientSid(HANDLE pipe, std::wstring* sid, std::wstring* error);

}  // namespace facelogon::win

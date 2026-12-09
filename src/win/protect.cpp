#include "win/protect.hpp"

#include <aclapi.h>

#include <vector>

namespace facelogon::win {
namespace {

bool MakeSid(WELL_KNOWN_SID_TYPE type, std::vector<unsigned char>* buffer, PSID* sid) {
    DWORD bytes = 0;
    CreateWellKnownSid(type, nullptr, nullptr, &bytes);
    if (bytes == 0) {
        return false;
    }
    buffer->assign(bytes, 0);
    if (!CreateWellKnownSid(type, nullptr, buffer->data(), &bytes)) {
        return false;
    }
    *sid = buffer->data();
    return true;
}

bool ApplyAcl(const std::wstring& path, bool usersRead, bool usersTraverseOnly, std::wstring* error) {
    std::vector<unsigned char> systemBuf;
    std::vector<unsigned char> adminBuf;
    std::vector<unsigned char> usersBuf;
    PSID system = nullptr;
    PSID admins = nullptr;
    PSID users = nullptr;
    if (!MakeSid(WinLocalSystemSid, &systemBuf, &system) || !MakeSid(WinBuiltinAdministratorsSid, &adminBuf, &admins)) {
        if (error) {
            *error = L"Could not build the security descriptor.";
        }
        return false;
    }
    const bool wantUsers = usersRead || usersTraverseOnly;
    if (wantUsers && !MakeSid(WinBuiltinUsersSid, &usersBuf, &users)) {
        if (error) {
            *error = L"Could not build the users SID.";
        }
        return false;
    }

    EXPLICIT_ACCESSW entries[4]{};
    int count = 0;
    auto add = [&](PSID sid, DWORD access, DWORD inheritance, TRUSTEE_TYPE type) {
        entries[count].grfAccessPermissions = access;
        entries[count].grfAccessMode = SET_ACCESS;
        entries[count].grfInheritance = inheritance;
        entries[count].Trustee.TrusteeForm = TRUSTEE_IS_SID;
        entries[count].Trustee.TrusteeType = type;
        entries[count].Trustee.ptstrName = reinterpret_cast<LPWSTR>(sid);
        ++count;
    };
    add(system, GENERIC_ALL, SUB_CONTAINERS_AND_OBJECTS_INHERIT, TRUSTEE_IS_USER);
    add(admins, GENERIC_ALL, SUB_CONTAINERS_AND_OBJECTS_INHERIT, TRUSTEE_IS_WELL_KNOWN_GROUP);
    if (usersRead) {
        add(users, GENERIC_READ | GENERIC_EXECUTE, SUB_CONTAINERS_AND_OBJECTS_INHERIT, TRUSTEE_IS_WELL_KNOWN_GROUP);
    } else if (usersTraverseOnly) {
        add(users, FILE_TRAVERSE, NO_INHERITANCE, TRUSTEE_IS_WELL_KNOWN_GROUP);
    }

    PACL dacl = nullptr;
    const DWORD built = SetEntriesInAclW(static_cast<ULONG>(count), entries, nullptr, &dacl);
    if (built != ERROR_SUCCESS || dacl == nullptr) {
        if (error) {
            *error = L"Could not build the access list. " + FormatWin32(built);
        }
        return false;
    }
    std::wstring mutablePath = path;
    const DWORD applied = SetNamedSecurityInfoW(
        mutablePath.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr,
        nullptr, dacl, nullptr);
    LocalFree(dacl);
    if (applied != ERROR_SUCCESS) {
        if (error) {
            *error = L"Could not protect " + path + L". " + FormatWin32(applied);
        }
        return false;
    }
    return true;
}

bool MakeDir(const std::wstring& path) {
    if (CreateDirectoryW(path.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS) {
        return true;
    }
    return false;
}

}  // namespace

bool ApplyPrivateAcl(const std::wstring& path, std::wstring* error) {
    return ApplyAcl(path, false, false, error);
}

bool ApplyPublicAcl(const std::wstring& path, std::wstring* error) {
    return ApplyAcl(path, true, false, error);
}

bool ApplyInstallDirAcl(const std::wstring& path, std::wstring* error) {
    return ApplyAcl(path, true, false, error);
}

bool EnsureStoreLayout(std::wstring* error) {
    const std::wstring root = ProgramDataRoot();
    if (!MakeDir(root) || !MakeDir(UsersDir()) || !MakeDir(LogsDir()) || !MakeDir(PublicDir())) {
        if (error) {
            *error = L"Could not create " + root + L". " + FormatWin32(GetLastError());
        }
        return false;
    }
    if (!ApplyAcl(root, false, true, error)) {
        return false;
    }
    if (!ApplyPrivateAcl(UsersDir(), error) || !ApplyPrivateAcl(LogsDir(), error)) {
        return false;
    }
    if (!ApplyPublicAcl(PublicDir(), error)) {
        return false;
    }
    return true;
}

bool WritePublicMarker(const std::wstring& sid, int samples, std::wstring* error) {
    if (!isSafeSid(WideToUtf8(sid))) {
        if (error) {
            *error = L"Refusing to write a marker for an unexpected account id.";
        }
        return false;
    }
    if (!EnsureStoreLayout(error)) {
        return false;
    }
    const std::wstring path = PublicMarkerPath(sid);
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        if (error) {
            *error = L"Could not write the enrollment marker. " + FormatWin32(GetLastError());
        }
        return false;
    }
    const std::string text = formatEnrollMarker(samples);
    DWORD written = 0;
    const BOOL ok = WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
    CloseHandle(file);
    if (!ok) {
        if (error) {
            *error = L"Could not write the enrollment marker.";
        }
        return false;
    }
    ApplyPublicAcl(path, nullptr);
    return true;
}

bool RemovePublicMarker(const std::wstring& sid) {
    if (!isSafeSid(WideToUtf8(sid))) {
        return false;
    }
    return DeleteFileW(PublicMarkerPath(sid).c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND;
}

bool IsEnrolledMarker(const std::wstring& sid) {
    if (!isSafeSid(WideToUtf8(sid))) {
        return false;
    }
    const DWORD attrs = GetFileAttributesW(PublicMarkerPath(sid).c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

int EnrolledSampleCount(const std::wstring& sid) {
    if (!IsEnrolledMarker(sid)) {
        return 0;
    }
    std::vector<std::uint8_t> bytes;
    if (!ReadBinaryFile(PublicMarkerPath(sid), &bytes, nullptr) || bytes.size() > 4096) {
        return 1;
    }
    return parseEnrollMarkerSamples(std::string(bytes.begin(), bytes.end()));
}

}  // namespace facelogon::win

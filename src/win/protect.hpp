#pragma once

#include "win/system.hpp"

namespace facelogon::win {

bool EnsureStoreLayout(std::wstring* error);
bool ApplyPrivateAcl(const std::wstring& path, std::wstring* error);
bool ApplyPublicAcl(const std::wstring& path, std::wstring* error);
bool ApplyInstallDirAcl(const std::wstring& path, std::wstring* error);
bool WritePublicMarker(const std::wstring& sid, int samples, std::wstring* error);
bool RemovePublicMarker(const std::wstring& sid);
bool IsEnrolledMarker(const std::wstring& sid);
int EnrolledSampleCount(const std::wstring& sid);

}  // namespace facelogon::win

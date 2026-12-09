#pragma once

#include "win/system.hpp"

#include <vector>

namespace facelogon::win {

struct WinGalleryEntry {
    std::wstring sid;
    std::vector<float> embedding;
    int slot = 0;
    bool livenessAtEnroll = false;
};

std::vector<WinGalleryEntry> LoadGallery(const std::vector<std::wstring>& onlySids);
bool ReadProfileFile(const std::wstring& path, UserProfile* profile, std::wstring* error);
bool WriteProfileFile(const std::wstring& path, const UserProfile& profile, std::wstring* error);
int CountEnrolled(const std::vector<std::wstring>& onlySids);

}  // namespace facelogon::win

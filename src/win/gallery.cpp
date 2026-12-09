#include "win/gallery.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>

namespace facelogon::win {

std::vector<WinGalleryEntry> LoadGallery(const std::vector<std::wstring>& onlySids) {
    std::vector<WinGalleryEntry> gallery;
    std::error_code ec;
    const std::filesystem::path root(UsersDir());
    if (!std::filesystem::exists(root, ec)) {
        return gallery;
    }
    std::filesystem::directory_iterator it(root, ec);
    const std::filesystem::directory_iterator end;
    for (; !ec && it != end; it.increment(ec)) {
        const auto& entry = *it;
        if (!entry.is_directory(ec)) {
            continue;
        }
        const std::wstring sid = entry.path().filename().wstring();
        if (!isSafeSid(WideToUtf8(sid))) {
            continue;
        }
        if (!onlySids.empty()) {
            bool wanted = false;
            for (const auto& allowed : onlySids) {
                if (_wcsicmp(allowed.c_str(), sid.c_str()) == 0) {
                    wanted = true;
                    break;
                }
            }
            if (!wanted) {
                continue;
            }
        }
        // One entry per stored sample. The matcher keeps the best score, so
        // the account matches on whichever sample is closest.
        for (int slot = 0; slot < kMaxFaceSamples; ++slot) {
            EmbeddingFile file;
            std::vector<std::uint8_t> bytes;
            const std::wstring path = entry.path().wstring() + L"\\" + Utf8ToWide(faceSampleFileName(slot));
            if (!ReadBinaryFile(path, &bytes, nullptr) || !loadEmbeddingBytes(bytes.data(), bytes.size(), &file, nullptr)) {
                continue;
            }
            if (static_cast<int>(file.values.size()) != kDefaultEmbeddingDim) {
                continue;
            }
            WinGalleryEntry item;
            item.sid = sid;
            item.slot = slot;
            item.livenessAtEnroll = (file.flags & kEmbedFlagLiveness) != 0;
            item.embedding = std::move(file.values);
            gallery.push_back(std::move(item));
        }
    }
    return gallery;
}

int CountEnrolled(const std::vector<std::wstring>& onlySids) {
    std::vector<std::wstring> seen;
    for (const auto& item : LoadGallery(onlySids)) {
        bool known = false;
        for (const auto& sid : seen) {
            if (_wcsicmp(sid.c_str(), item.sid.c_str()) == 0) {
                known = true;
                break;
            }
        }
        if (!known) {
            seen.push_back(item.sid);
        }
    }
    return static_cast<int>(seen.size());
}

bool ReadProfileFile(const std::wstring& path, UserProfile* profile, std::wstring* error) {
    std::ifstream in(WideToUtf8(path), std::ios::binary);
    if (!in) {
        if (error) {
            *error = L"The account profile is missing.";
        }
        return false;
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    std::string parseError;
    if (!parseProfile(buffer.str(), profile, &parseError)) {
        if (error) {
            *error = L"The account profile could not be read.";
        }
        return false;
    }
    return true;
}

bool WriteProfileFile(const std::wstring& path, const UserProfile& profile, std::wstring* error) {
    const std::string text = formatProfile(profile);
    std::ofstream out(WideToUtf8(path), std::ios::binary | std::ios::trunc);
    if (!out) {
        if (error) {
            *error = L"Could not write the account profile.";
        }
        return false;
    }
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!out) {
        if (error) {
            *error = L"Could not write the account profile.";
        }
        return false;
    }
    return true;
}

}  // namespace facelogon::win

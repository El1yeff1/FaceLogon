#include "enroll/actions.hpp"

#include "facelogon/core.hpp"
#include "win/gallery.hpp"
#include "win/process_util.hpp"
#include "win/protect.hpp"
#include "win/scan_overlay.hpp"
#include "win/nt_status.h"
#include "win/system.hpp"

#include <sddl.h>
#include <shellapi.h>

#include <algorithm>
#include <cstring>
#include <atomic>
#include <random>
#include <thread>
#include <vector>

namespace {

bool ReadExact(HANDLE handle, void* data, DWORD size) {
    auto* bytes = static_cast<unsigned char*>(data);
    DWORD gotTotal = 0;
    while (gotTotal < size) {
        DWORD got = 0;
        if (!ReadFile(handle, bytes + gotTotal, size - gotTotal, &got, nullptr) || got == 0) {
            return false;
        }
        gotTotal += got;
    }
    return true;
}

bool WriteExact(HANDLE handle, const void* data, DWORD size) {
    const auto* bytes = static_cast<const unsigned char*>(data);
    DWORD sent = 0;
    while (sent < size) {
        DWORD wrote = 0;
        if (!WriteFile(handle, bytes + sent, size - sent, &wrote, nullptr) || wrote == 0) {
            return false;
        }
        sent += wrote;
    }
    return true;
}

bool WriteFrame(HANDLE handle, const std::vector<std::uint8_t>& payload) {
    const std::uint32_t size = static_cast<std::uint32_t>(payload.size());
    return WriteExact(handle, &size, sizeof(size)) && (size == 0 || WriteExact(handle, payload.data(), size));
}

bool ReadFrame(HANDLE handle, std::vector<std::uint8_t>* payload) {
    std::uint32_t size = 0;
    if (!ReadExact(handle, &size, sizeof(size)) || size > 2u * 1024u * 1024u) {
        return false;
    }
    payload->assign(size, 0);
    return size == 0 || ReadExact(handle, payload->data(), size);
}

bool SampleExists(const std::wstring& sid, int slot) {
    const std::wstring path = facelogon::win::SamplePath(sid, slot);
    return !path.empty() && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::vector<bool> PresentSamples(const std::wstring& sid) {
    std::vector<bool> present;
    for (int slot = 0; slot < facelogon::kMaxFaceSamples; ++slot) {
        present.push_back(SampleExists(sid, slot));
    }
    return present;
}

int CountSamples(const std::wstring& sid) {
    int count = 0;
    for (const bool here : PresentSamples(sid)) {
        count += here ? 1 : 0;
    }
    return count;
}

void DeleteExtraSamples(const std::wstring& sid) {
    for (int slot = 1; slot < facelogon::kMaxFaceSamples; ++slot) {
        const std::wstring path = facelogon::win::SamplePath(sid, slot);
        if (!path.empty()) {
            DeleteFileW(path.c_str());
        }
    }
}

std::wstring SampleCountText(int count) {
    return std::to_wstring(count) + L" of " + std::to_wstring(facelogon::kMaxFaceSamples) + L" face samples";
}

std::wstring SameAccount(const std::wstring& left, const std::wstring& right) {
    return _wcsicmp(left.c_str(), right.c_str()) == 0 ? left : std::wstring();
}

ActionResult ApplyCommit(const facelogon::CommitRequest& request, const std::wstring& expectedSid) {
    ActionResult result;
    if (SameAccount(facelogon::win::Utf8ToWide(request.sid), expectedSid).empty()) {
        result.message = L"This enrollment does not belong to the signed-in account.";
        return result;
    }
    facelogon::win::AccountInfo account;
    if (!facelogon::win::QueryAccountBySid(expectedSid, &account, &result.message)) {
        return result;
    }
    const bool writePassword = (request.flags & facelogon::kCommitWritePassword) != 0;
    const bool writeEmbedding = (request.flags & facelogon::kCommitWriteEmbedding) != 0;
    const bool compare = (request.flags & facelogon::kCommitCompare) != 0;
    const bool addSample = (request.flags & facelogon::kCommitAddSample) != 0;
    const bool clearExtra = (request.flags & facelogon::kCommitClearExtraSamples) != 0;
    if (writePassword) {
        const std::wstring suppliedName = facelogon::win::Utf16ToWide(request.name);
        if (!suppliedName.empty() && _wcsicmp(suppliedName.c_str(), account.name.c_str()) != 0) {
            result.message = L"The account name does not match the signed-in user.";
            return result;
        }
        std::wstring password = facelogon::win::Utf16ToWide(request.password);
        const bool accepted = facelogon::win::VerifyPassword(account, password, &result.message);
        if (!password.empty()) {
            SecureZeroMemory(password.data(), password.size() * sizeof(wchar_t));
        }
        password.clear();
        if (!accepted) {
            return result;
        }
    }

    facelogon::EmbeddingFile embedding;
    if (writeEmbedding || compare || addSample) {
        std::string error;
        if (!facelogon::loadEmbeddingBytes(request.embeddingFile.data(), request.embeddingFile.size(), &embedding, &error) ||
            static_cast<int>(embedding.values.size()) != facelogon::kDefaultEmbeddingDim) {
            result.message = L"The face sample was not valid.";
            return result;
        }
    }

    if (compare) {
        std::vector<facelogon::GalleryEntry> gallery;
        for (const auto& item : facelogon::win::LoadGallery(std::vector<std::wstring>{expectedSid})) {
            facelogon::GalleryEntry entry;
            entry.sid = facelogon::win::WideToUtf8(item.sid);
            entry.embedding = item.embedding;
            gallery.push_back(std::move(entry));
        }
        if (gallery.empty()) {
            result.message = L"This account does not have an enrolled face yet.";
            return result;
        }
        const auto settings = facelogon::win::LoadSettings();
        const bool live = (embedding.flags & facelogon::kEmbedFlagLiveness) != 0;
        const auto match = facelogon::matchGallery(embedding.values, gallery, settings.threshold, live, settings.requireLiveness);
        const int milli = static_cast<int>(match.score * 1000.f);
        std::wstring text = match.decision.aboveThreshold ? L"Face matched." : L"Face not matched.";
        text += L" Best similarity " + std::to_wstring(milli) + L"/1000 across " + SampleCountText(static_cast<int>(gallery.size())) +
                L" (threshold " + std::to_wstring(static_cast<int>(settings.threshold * 1000.f)) + L").";
        text += match.accepted ? L" This would unlock this account." : L" This would not unlock this account.";
        result.ok = true;
        result.message = text;
        return result;
    }

    if (!facelogon::win::EnsureStoreLayout(&result.message)) {
        return result;
    }
    const std::wstring userDir = facelogon::win::UserDir(expectedSid);
    CreateDirectoryW(userDir.c_str(), nullptr);
    if (!facelogon::win::ApplyPrivateAcl(userDir, &result.message)) {
        return result;
    }

    if (clearExtra && !writeEmbedding) {
        if (!SampleExists(expectedSid, 0)) {
            result.message = L"This account does not have an enrolled face yet.";
            return result;
        }
        DeleteExtraSamples(expectedSid);
        if (!facelogon::win::WritePublicMarker(expectedSid, CountSamples(expectedSid), &result.message)) {
            return result;
        }
        result.ok = true;
        result.message = L"Extra face samples removed. " + SampleCountText(CountSamples(expectedSid)) + L" stored.";
        facelogon::win::LogLine(L"enroll", result.message);
        return result;
    }

    if (addSample) {
        if (!SampleExists(expectedSid, 0)) {
            result.message = L"Enroll a face before adding another sample.";
            return result;
        }
        const int slot = facelogon::nextFreeSampleSlot(PresentSamples(expectedSid));
        if (slot < 0) {
            result.message = L"This account already has " + SampleCountText(facelogon::kMaxFaceSamples) +
                             L". Clear the extra samples first.";
            return result;
        }
        std::vector<std::uint8_t> bytes;
        std::string error;
        const std::wstring path = facelogon::win::SamplePath(expectedSid, slot);
        if (!facelogon::saveEmbeddingBytes(embedding, &bytes, &error) ||
            !facelogon::win::WriteBinaryFile(path, bytes, &result.message)) {
            result.message = result.message.empty() ? L"Could not store the face sample." : result.message;
            return result;
        }
        facelogon::win::ApplyPrivateAcl(path, nullptr);
        if (!facelogon::win::WritePublicMarker(expectedSid, CountSamples(expectedSid), &result.message)) {
            return result;
        }
        result.ok = true;
        result.message = L"Face sample added. " + SampleCountText(CountSamples(expectedSid)) + L" stored.";
        facelogon::win::LogLine(L"enroll", result.message);
        return result;
    }

    if (writeEmbedding) {
        DeleteExtraSamples(expectedSid);
        std::vector<std::uint8_t> bytes;
        std::string error;
        if (!facelogon::saveEmbeddingBytes(embedding, &bytes, &error) ||
            !facelogon::win::WriteBinaryFile(facelogon::win::EmbeddingPath(expectedSid), bytes, &result.message)) {
            result.message = result.message.empty() ? L"Could not store the face sample." : result.message;
            return result;
        }
        facelogon::UserProfile profile;
        profile.sid = facelogon::win::WideToUtf8(account.sid);
        profile.name = facelogon::win::WideToUtf8(account.name);
        profile.domain = facelogon::win::WideToUtf8(account.domain);
        profile.qualified = facelogon::win::WideToUtf8(account.qualified);
        if (!facelogon::win::WriteProfileFile(facelogon::win::ProfilePath(expectedSid), profile, &result.message)) {
            return result;
        }
        facelogon::win::ApplyPrivateAcl(facelogon::win::EmbeddingPath(expectedSid), nullptr);
        facelogon::win::ApplyPrivateAcl(facelogon::win::ProfilePath(expectedSid), nullptr);
    } else if (writePassword && GetFileAttributesW(facelogon::win::EmbeddingPath(expectedSid).c_str()) == INVALID_FILE_ATTRIBUTES) {
        result.message = L"Enroll a face before updating the stored password.";
        return result;
    }

    if (writePassword) {
        facelogon::SecretBlob blob;
        blob.name = facelogon::win::WideToUtf16(account.name);
        blob.domain = facelogon::win::WideToUtf16(account.domain);
        blob.password = request.password;
        if (!facelogon::win::StoreSecret(expectedSid, blob, &result.message)) {
            blob.wipe();
            if (writeEmbedding) {
                DeleteFileW(facelogon::win::EmbeddingPath(expectedSid).c_str());
                DeleteFileW(facelogon::win::ProfilePath(expectedSid).c_str());
                facelogon::win::RemovePublicMarker(expectedSid);
            }
            return result;
        }
        blob.wipe();
    }
    if (writeEmbedding || writePassword) {
        if (!facelogon::win::WritePublicMarker(expectedSid, std::max(1, CountSamples(expectedSid)), &result.message)) {
            return result;
        }
    }
    result.ok = true;
    result.message = writeEmbedding ? L"Face enrolled for " + account.qualified + L"."
                                    : L"Stored password updated for " + account.qualified + L".";
    facelogon::win::LogLine(L"enroll", result.message);
    return result;
}

std::wstring PipeName() {
    return L"\\\\.\\pipe\\FaceLogon." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64());
}

ActionResult Transact(const facelogon::CommitRequest& request) {
    ActionResult result;
    if (facelogon::win::IsProcessElevated()) {
        facelogon::win::AccountInfo self;
        if (!facelogon::win::QueryCurrentAccount(&self, &result.message)) {
            return result;
        }
        return ApplyCommit(request, self.sid);
    }

    const std::wstring pipe = PipeName();
    const std::wstring exe = facelogon::win::ThisExePath();
    const std::wstring params = L"--elevated-worker \"" + pipe + L"\"";
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NO_CONSOLE;
    info.lpVerb = L"runas";
    info.lpFile = exe.c_str();
    info.lpParameters = params.c_str();
    info.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&info)) {
        const DWORD code = GetLastError();
        result.message = code == ERROR_CANCELLED ? L"Administrator approval was cancelled. Nothing was saved."
                                                 : L"Could not ask for administrator approval. " + facelogon::win::FormatWin32(code);
        return result;
    }

    HANDLE client = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 1200 && client == INVALID_HANDLE_VALUE; ++attempt) {
        client = CreateFileW(pipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (client != INVALID_HANDLE_VALUE) {
            break;
        }
        if (WaitForSingleObject(info.hProcess, 0) == WAIT_OBJECT_0) {
            break;
        }
        Sleep(100);
    }
    if (client == INVALID_HANDLE_VALUE) {
        CloseHandle(info.hProcess);
        result.message = L"The elevated enrollment helper did not start. Nothing was saved.";
        return result;
    }

    std::vector<std::uint8_t> payload;
    std::string error;
    facelogon::CommitRequest copy = request;
    const bool packed = facelogon::packCommitRequest(copy, &payload, &error);
    copy.wipe();
    if (!packed) {
        CloseHandle(client);
        CloseHandle(info.hProcess);
        result.message = L"Could not prepare the enrollment request.";
        return result;
    }
    const bool wrote = WriteFrame(client, payload);
    facelogon::secureWipe(payload);
    std::vector<std::uint8_t> responseBytes;
    const bool read = wrote && ReadFrame(client, &responseBytes);
    CloseHandle(client);
    WaitForSingleObject(info.hProcess, 15000);
    CloseHandle(info.hProcess);
    if (!read) {
        result.message = L"The elevated enrollment helper did not answer.";
        return result;
    }
    facelogon::CommitResponse response;
    if (!facelogon::unpackCommitResponse(responseBytes.data(), responseBytes.size(), &response, &error)) {
        result.message = L"The enrollment response was not valid.";
        return result;
    }
    result.ok = response.code == 0;
    result.message = facelogon::win::Utf8ToWide(response.message);
    if (result.message.empty()) {
        result.message = result.ok ? L"Saved." : L"Enrollment failed.";
    }
    return result;
}

ActionResult Capture(bool enroll, const std::wstring& output, ProgressFn progress, const std::atomic<bool>* cancel,
                     const std::wstring& challenge = std::wstring()) {
    ActionResult result;
    const auto settings = facelogon::win::LoadSettings();
    auto session = std::make_shared<facelogon::win::HelperSession>();
    facelogon::win::HelperLaunch launch;
    launch.exe = facelogon::win::HelperPath();
    if (GetFileAttributesW(launch.exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        result.message = L"FaceLogonHelper.exe is not installed next to this program.";
        return result;
    }
    if (enroll) {
        launch.arguments = L"--enroll --out \"" + output + L"\" --samples 5 --timeout 25 --camera " +
                           std::to_wstring(settings.cameraIndex) + L" --cancel-event {cancel}";
    } else {
        launch.arguments = L"--probe --require-liveness --challenge " + challenge + L" --timeout " +
                           std::to_wstring(settings.scanTimeoutSec) + L" --min-samples 2 --camera " +
                           std::to_wstring(settings.cameraIndex) + L" --cancel-event {cancel}";
    }
    launch.timeoutMs = enroll ? 40000 : static_cast<DWORD>(facelogon::scanWatchdogMs(settings.scanTimeoutSec)) + 3000u;
    launch.onLine = [progress, enroll](const std::string& line) {
        if (line.rfind("FACELOGON_PROMPT natural=blink", 0) == 0 && progress) {
            progress(L"Blink naturally or smile slightly to finish the check.");
            return;
        }
        if (line.rfind("FACELOGON_PROMPT challenge=", 0) == 0 && progress) {
            facelogon::Challenge asked = facelogon::Challenge::Left;
            std::string name = line.substr(27);
            while (!name.empty() && (name.back() == '\r' || name.back() == ' ')) {
                name.pop_back();
            }
            if (facelogon::parseChallenge(name, &asked)) {
                progress(facelogon::win::Utf8ToWide(facelogon::challengePrompt(asked)));
            }
            return;
        }
        const auto parsed = facelogon::parseProgressLine(line);
        if (parsed.valid && progress && parsed.captured <= parsed.needed) {
            progress(L"Captured " + std::to_wstring(parsed.captured) + L" of " + std::to_wstring(parsed.needed) +
                     (enroll ? L". Look at the camera and move your head slightly." : L"."));
        }
    };
    if (!session->Start(launch)) {
        result.message = session->Wait().error;
        return result;
    }
    std::atomic<bool> finished{false};
    std::thread watcher([&] {
        while (!finished.load()) {
            if (cancel != nullptr && cancel->load()) {
                session->Cancel();
                return;
            }
            Sleep(100);
        }
    });
    const auto ran = session->Wait();
    finished.store(true);
    if (watcher.joinable()) {
        watcher.join();
    }
    if (cancel != nullptr && cancel->load()) {
        result.message = L"Cancelled.";
        return result;
    }
    facelogon::HelperResult parsed;
    std::string error;
    if (!facelogon::parseHelperResult(ran.output, &parsed, &error)) {
        result.message = ran.error.empty() ? L"The camera helper did not return a result." : ran.error;
        return result;
    }
    if (parsed.status == facelogon::HelperStatus::Error || (enroll && parsed.status != facelogon::HelperStatus::Enrolled)) {
        if (parsed.message == "camera_open_failed") {
            result.message = L"The webcam could not be opened. Close other camera apps and try again.";
        } else if (parsed.message == "no_face" || parsed.message == "not_enough_samples") {
            result.message = L"A face was not captured. Look at the camera in good light and try again.";
        } else if (parsed.message == "model_missing") {
            result.message = L"The YuNet or SFace model file is missing from the models folder.";
        } else {
            result.message = facelogon::win::Utf8ToWide(parsed.message);
            if (result.message.empty()) {
                result.message = L"Face capture failed.";
            }
        }
        return result;
    }
    result.ok = true;
    result.message = facelogon::win::Utf8ToWide(facelogon::formatHelperResult(parsed));
    return result;
}

std::wstring TempCapturePath() {
    wchar_t folder[MAX_PATH]{};
    GetTempPathW(MAX_PATH, folder);
    return std::wstring(folder) + L"FaceLogon-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
           std::to_wstring(GetTickCount64()) + L".bin";
}

}  // namespace

static ActionResult CaptureAndCommit(const facelogon::win::AccountInfo& account, const std::wstring& password,
                                     ProgressFn progress, const std::atomic<bool>* cancel, bool addSample) {
    ActionResult checked;
    if (!facelogon::win::VerifyPassword(account, password, &checked.message)) {
        return checked;
    }
    const std::wstring temp = TempCapturePath();
    ActionResult captured = Capture(true, temp, progress, cancel);
    if (!captured.ok) {
        DeleteFileW(temp.c_str());
        return captured;
    }
    std::vector<std::uint8_t> bytes;
    std::wstring error;
    if (!facelogon::win::ReadBinaryFile(temp, &bytes, &error)) {
        DeleteFileW(temp.c_str());
        captured.ok = false;
        captured.message = error.empty() ? L"The face sample file was missing." : error;
        return captured;
    }
    DeleteFileW(temp.c_str());
    facelogon::CommitRequest request;
    request.sid = facelogon::win::WideToUtf8(account.sid);
    request.name = facelogon::win::WideToUtf16(account.name);
    request.domain = facelogon::win::WideToUtf16(account.domain);
    if (addSample) {
        // The password was checked above. It is not stored again.
        request.flags = facelogon::kCommitAddSample;
    } else {
        request.flags = facelogon::kCommitWriteEmbedding | facelogon::kCommitWritePassword;
        request.password = facelogon::win::WideToUtf16(password);
    }
    request.embeddingFile = std::move(bytes);
    ActionResult saved = Transact(request);
    request.wipe();
    return saved;
}

ActionResult RunEnroll(const facelogon::win::AccountInfo& account, const std::wstring& password, ProgressFn progress,
                       const std::atomic<bool>* cancel) {
    return CaptureAndCommit(account, password, progress, cancel, false);
}

ActionResult RunAddSample(const facelogon::win::AccountInfo& account, const std::wstring& password, ProgressFn progress,
                          const std::atomic<bool>* cancel) {
    if (!facelogon::win::IsEnrolledMarker(account.sid)) {
        ActionResult result;
        result.message = L"Enroll a face before adding another sample.";
        return result;
    }
    if (facelogon::win::EnrolledSampleCount(account.sid) >= facelogon::kMaxFaceSamples) {
        ActionResult result;
        result.message = L"This account already has " + SampleCountText(facelogon::kMaxFaceSamples) +
                         L". Clear the extra samples first.";
        return result;
    }
    return CaptureAndCommit(account, password, progress, cancel, true);
}

ActionResult RunClearSamples(const facelogon::win::AccountInfo& account) {
    if (!facelogon::win::IsEnrolledMarker(account.sid)) {
        ActionResult result;
        result.message = L"This account is not enrolled yet.";
        return result;
    }
    facelogon::CommitRequest request;
    request.flags = facelogon::kCommitClearExtraSamples;
    request.sid = facelogon::win::WideToUtf8(account.sid);
    request.name = facelogon::win::WideToUtf16(account.name);
    request.domain = facelogon::win::WideToUtf16(account.domain);
    ActionResult saved = Transact(request);
    request.wipe();
    return saved;
}

namespace {

std::wstring LivenessSummary(const facelogon::HelperResult& parsed) {
    const int real = static_cast<int>(parsed.realScore * 1000.f);
    std::wstring text = parsed.liveness ? L" Liveness: passed." : L" Liveness: failed.";
    text += L" Anti-spoofing score " + std::to_wstring(real) + L"/1000";
    text += parsed.passive ? L" (live)." : L" (looks like a photo or a screen).";
    text += parsed.challenge ? L" Head movement: matched." : L" Head movement: did not match what was asked.";
    text += parsed.depth ? L" Depth: real 3D face." : L" Depth: moved like a flat picture or could not be checked.";
    if (parsed.screen) {
        text += L" A screen or photo edge was seen around the face.";
    }
    if (parsed.message == "face_changed") {
        text += L" A different face appeared during the check.";
    }
    if (parsed.message == "antispoof_model_missing") {
        text += L" An anti-spoofing model file is missing from the models folder.";
    }
    return text;
}

}  // namespace

ActionResult RunTest(const facelogon::win::AccountInfo& account, ProgressFn progress, const std::atomic<bool>* cancel) {
    if (!facelogon::win::IsEnrolledMarker(account.sid)) {
        ActionResult result;
        result.message = L"This account is not enrolled yet.";
        return result;
    }
    std::random_device random;
    const facelogon::Challenge challenge = facelogon::challengeFromRandom(random());
    if (progress) {
        progress(L"Look at the camera.");
    }
    // The same indicator the sign-in screen shows, so it can be previewed.
    const facelogon::win::Settings settings = facelogon::win::LoadSettings();
    facelogon::win::ScanOverlay overlay;
    if (settings.showScanAnimation) {
        overlay.Start(static_cast<int>(facelogon::scanWatchdogMs(settings.scanTimeoutSec)) + 6000);
    }
    auto showResult = [&overlay, &settings](bool success) {
        if (settings.showScanAnimation) {
            overlay.Finish(success);
            overlay.WaitUntilHidden(4000);
        }
    };
    ActionResult captured = Capture(false, L"", progress, cancel, facelogon::win::Utf8ToWide(facelogon::challengeName(challenge)));
    if (!captured.ok) {
        showResult(false);
        return captured;
    }
    facelogon::HelperResult parsed;
    std::string error;
    if (!facelogon::parseHelperResult(facelogon::win::WideToUtf8(captured.message), &parsed, &error) || parsed.embedding.empty()) {
        captured.ok = false;
        captured.message = L"The camera did not return a face sample.";
        showResult(false);
        return captured;
    }
    facelogon::EmbeddingFile file;
    file.values = parsed.embedding;
    file.sampleCount = static_cast<std::uint32_t>(parsed.samples);
    file.flags = parsed.liveness ? facelogon::kEmbedFlagLiveness : 0;
    facelogon::CommitRequest request;
    request.flags = facelogon::kCommitCompare;
    request.sid = facelogon::win::WideToUtf8(account.sid);
    request.name = facelogon::win::WideToUtf16(account.name);
    request.domain = facelogon::win::WideToUtf16(account.domain);
    if (!facelogon::saveEmbeddingBytes(file, &request.embeddingFile, &error)) {
        captured.ok = false;
        captured.message = L"Could not prepare the face sample.";
        showResult(false);
        return captured;
    }
    ActionResult compared = Transact(request);
    request.wipe();
    const bool wouldUnlock = compared.ok && compared.message.find(L"This would unlock") != std::wstring::npos;
    if (compared.ok) {
        compared.message += LivenessSummary(parsed);
    }
    showResult(wouldUnlock);
    return compared;
}

ActionResult RunUpdatePassword(const facelogon::win::AccountInfo& account, const std::wstring& password) {
    ActionResult checked;
    if (!facelogon::win::IsEnrolledMarker(account.sid)) {
        checked.message = L"This account is not enrolled yet.";
        return checked;
    }
    if (!facelogon::win::VerifyPassword(account, password, &checked.message)) {
        return checked;
    }
    facelogon::CommitRequest request;
    request.flags = facelogon::kCommitWritePassword;
    request.sid = facelogon::win::WideToUtf8(account.sid);
    request.name = facelogon::win::WideToUtf16(account.name);
    request.domain = facelogon::win::WideToUtf16(account.domain);
    request.password = facelogon::win::WideToUtf16(password);
    ActionResult saved = Transact(request);
    request.wipe();
    return saved;
}

ActionResult RunSetEnabled(bool enabled) {
    ActionResult result;
    if (facelogon::win::IsProcessElevated()) {
        result.ok = facelogon::win::SaveEnabled(enabled, &result.message);
        if (result.ok) {
            result.message = enabled ? L"Face unlock is enabled." : L"Face unlock is disabled. Password and PIN are unchanged.";
        }
        return result;
    }
    const std::wstring exe = facelogon::win::ThisExePath();
    const std::wstring params = enabled ? L"--set-enabled 1" : L"--set-enabled 0";
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NO_CONSOLE;
    info.lpVerb = L"runas";
    info.lpFile = exe.c_str();
    info.lpParameters = params.c_str();
    info.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&info)) {
        result.message = GetLastError() == ERROR_CANCELLED ? L"Administrator approval was cancelled."
                                                           : L"Could not ask for administrator approval.";
        return result;
    }
    WaitForSingleObject(info.hProcess, 120000);
    DWORD code = 1;
    GetExitCodeProcess(info.hProcess, &code);
    CloseHandle(info.hProcess);
    result.ok = code == 0;
    result.message = result.ok ? (enabled ? L"Face unlock is enabled." : L"Face unlock is disabled. Password and PIN are unchanged.")
                               : L"The setting was not changed.";
    return result;
}

int RunRepairAcl() {
    if (!facelogon::win::IsProcessElevated()) {
        return 1;
    }
    std::wstring error;
    return facelogon::win::EnsureStoreLayout(&error) ? 0 : 1;
}

int RunPurge() {
    if (!facelogon::win::IsProcessElevated()) {
        return 1;
    }
    std::wstring summary;
    const bool ok = facelogon::win::DeleteAllSecrets(&summary);
    facelogon::win::LogLine(L"enroll", summary);
    return ok ? 0 : 2;
}

int RunSetEnabledCommand(bool enabled) {
    if (!facelogon::win::IsProcessElevated()) {
        return 1;
    }
    std::wstring error;
    return facelogon::win::SaveEnabled(enabled, &error) ? 0 : 1;
}

int RunElevatedWorker(const std::wstring& pipeName) {
    if (!facelogon::win::IsProcessElevated() || pipeName.rfind(L"\\\\.\\pipe\\FaceLogon.", 0) != 0) {
        return 1;
    }
    PSECURITY_DESCRIPTOR security = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;BU)", SDDL_REVISION_1,
                                                             &security, nullptr)) {
        return 1;
    }
    SECURITY_ATTRIBUTES attributes{};
    attributes.nLength = sizeof(attributes);
    attributes.lpSecurityDescriptor = security;
    HANDLE pipe = CreateNamedPipeW(pipeName.c_str(), PIPE_ACCESS_DUPLEX,
                                   PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1,
                                   1 << 20, 1 << 20, 30000, &attributes);
    LocalFree(security);
    if (pipe == INVALID_HANDLE_VALUE) {
        return 1;
    }
    const BOOL connected = ConnectNamedPipe(pipe, nullptr) ? TRUE : (GetLastError() == ERROR_PIPE_CONNECTED);
    if (!connected) {
        CloseHandle(pipe);
        return 1;
    }
    std::vector<std::uint8_t> requestBytes;
    facelogon::CommitResponse response;
    response.code = 1;
    response.message = "The enrollment request could not be read.";
    if (ReadFrame(pipe, &requestBytes)) {
        facelogon::CommitRequest request;
        std::string error;
        std::wstring clientSid;
        std::wstring clientError;
        if (!facelogon::unpackCommitRequest(requestBytes.data(), requestBytes.size(), &request, &error)) {
            response.message = "The enrollment request was not valid.";
        } else if (!facelogon::win::GetPipeClientSid(pipe, &clientSid, &clientError)) {
            response.message = facelogon::win::WideToUtf8(clientError);
        } else {
            const std::wstring expected = facelogon::win::Utf8ToWide(request.sid);
            if (_wcsicmp(expected.c_str(), clientSid.c_str()) != 0) {
                response.message = "The request does not match the user who started FaceLogon.";
            } else {
                const ActionResult applied = ApplyCommit(request, clientSid);
                response.code = applied.ok ? 0u : 1u;
                response.message = facelogon::win::WideToUtf8(applied.message);
            }
        }
        request.wipe();
    }
    facelogon::secureWipe(requestBytes);
    std::vector<std::uint8_t> responseBytes;
    std::string packError;
    if (facelogon::packCommitResponse(response, &responseBytes, &packError)) {
        WriteFrame(pipe, responseBytes);
    }
    FlushFileBuffers(pipe);
    DisconnectNamedPipe(pipe);
    CloseHandle(pipe);
    return response.code == 0 ? 0 : 1;
}

ActionResult RunLoadEnrolledGallery(const facelogon::win::AccountInfo& account,
                                    std::vector<std::vector<float>>* embeddings) {
    ActionResult result;
    if (!embeddings) {
        result.message = L"Invalid destination.";
        return result;
    }
    embeddings->clear();
    if (account.sid.empty()) {
        result.message = L"Account SID is unavailable.";
        return result;
    }
    if (facelogon::win::IsProcessElevated()) {
        for (const auto& entry : facelogon::win::LoadGallery(std::vector<std::wstring>{account.sid})) {
            embeddings->push_back(entry.embedding);
        }
        result.ok = !embeddings->empty();
        result.message = result.ok ? L"Loaded enrolled face." : L"No enrolled face found for this account.";
        return result;
    }

    const std::wstring pipe = PipeName();
    const std::wstring exe = facelogon::win::ThisExePath();
    const std::wstring params = L"--elevated-gallery "" + pipe + L""";
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NO_CONSOLE;
    info.lpVerb = L"runas";
    info.lpFile = exe.c_str();
    info.lpParameters = params.c_str();
    info.nShow = SW_HIDE;
    if (!ShellExecuteExW(&info)) {
        const DWORD code = GetLastError();
        result.message = code == ERROR_CANCELLED ? L"Administrator approval was cancelled."
                                                 : L"Could not ask for administrator approval.";
        return result;
    }

    HANDLE client = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 600 && client == INVALID_HANDLE_VALUE; ++attempt) {
        client = CreateFileW(pipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (client != INVALID_HANDLE_VALUE) {
            break;
        }
        if (WaitForSingleObject(info.hProcess, 0) == WAIT_OBJECT_0) {
            break;
        }
        Sleep(100);
    }
    if (client == INVALID_HANDLE_VALUE) {
        CloseHandle(info.hProcess);
        result.message = L"Could not connect to elevated helper.";
        return result;
    }

    std::vector<std::uint8_t> responseBytes;
    const bool readOk = ReadFrame(client, &responseBytes);
    CloseHandle(client);
    WaitForSingleObject(info.hProcess, 10000);
    CloseHandle(info.hProcess);
    if (!readOk || responseBytes.size() < sizeof(std::uint32_t)) {
        result.message = L"Could not read enrolled face samples.";
        return result;
    }
    std::uint32_t count = 0;
    std::memcpy(&count, responseBytes.data(), sizeof(count));
    const std::size_t expectedBytes =
        sizeof(std::uint32_t) + static_cast<std::size_t>(count) * facelogon::kDefaultEmbeddingDim * sizeof(float);
    if (count == 0 || count > 32 || responseBytes.size() != expectedBytes) {
        result.message = L"No enrolled face samples were found.";
        return result;
    }
    const auto* floats = reinterpret_cast<const float*>(responseBytes.data() + sizeof(std::uint32_t));
    for (std::uint32_t i = 0; i < count; ++i) {
        const float* base = floats + static_cast<std::size_t>(i) * facelogon::kDefaultEmbeddingDim;
        embeddings->emplace_back(base, base + facelogon::kDefaultEmbeddingDim);
    }
    result.ok = true;
    result.message = L"Loaded enrolled face.";
    return result;
}

int RunElevatedGalleryWorker(const std::wstring& pipeName) {
    if (!facelogon::win::IsProcessElevated() || pipeName.rfind(L"\\\\.\\pipe\\FaceLogon.", 0) != 0) {
        return 1;
    }
    PSECURITY_DESCRIPTOR security = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;BU)", SDDL_REVISION_1,
                                                             &security, nullptr)) {
        return 1;
    }
    SECURITY_ATTRIBUTES attributes{};
    attributes.nLength = sizeof(attributes);
    attributes.lpSecurityDescriptor = security;
    HANDLE pipe = CreateNamedPipeW(pipeName.c_str(), PIPE_ACCESS_DUPLEX,
                                   PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1,
                                   1 << 16, 1 << 16, 30000, &attributes);
    LocalFree(security);
    if (pipe == INVALID_HANDLE_VALUE) {
        return 1;
    }
    const BOOL connected = ConnectNamedPipe(pipe, nullptr) ? TRUE : (GetLastError() == ERROR_PIPE_CONNECTED);
    if (!connected) {
        CloseHandle(pipe);
        return 1;
    }
    std::vector<std::uint8_t> payload;
    std::wstring clientSid;
    std::wstring clientError;
    std::uint32_t count = 0;
    if (facelogon::win::GetPipeClientSid(pipe, &clientSid, &clientError) && !clientSid.empty()) {
        const auto entries = facelogon::win::LoadGallery(std::vector<std::wstring>{clientSid});
        count = static_cast<std::uint32_t>(std::min<std::size_t>(entries.size(), 32));
        payload.resize(sizeof(std::uint32_t) + static_cast<std::size_t>(count) * facelogon::kDefaultEmbeddingDim * sizeof(float));
        std::memcpy(payload.data(), &count, sizeof(count));
        auto* out = reinterpret_cast<float*>(payload.data() + sizeof(std::uint32_t));
        for (std::uint32_t i = 0; i < count; ++i) {
            std::copy(entries[i].embedding.begin(), entries[i].embedding.end(),
                      out + static_cast<std::size_t>(i) * facelogon::kDefaultEmbeddingDim);
        }
    } else {
        payload.resize(sizeof(std::uint32_t), 0);
    }
    WriteFrame(pipe, payload);
    FlushFileBuffers(pipe);
    DisconnectNamedPipe(pipe);
    CloseHandle(pipe);
    return count > 0 ? 0 : 1;
}

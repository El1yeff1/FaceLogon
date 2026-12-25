#include "enroll/live_map.hpp"

#include "enroll/actions.hpp"
#include "enroll/resource.h"
#include "facelogon/core.hpp"
#include "win/gallery.hpp"
#include "win/live_protocol.hpp"
#include "win/protect.hpp"
#include "win/system.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <objidl.h>
namespace Gdiplus {
using std::max;
using std::min;
}  // namespace Gdiplus
#include <gdiplus.h>

namespace {

constexpr wchar_t kLiveClassName[] = L"FaceLogonLiveMapWindow";
constexpr UINT_PTR kTimerAnim = 1;
constexpr UINT WM_LIVE_FRAME = WM_APP + 20;
constexpr UINT WM_LIVE_STATUS = WM_APP + 21;
constexpr UINT WM_LIVE_GALLERY_DONE = WM_APP + 22;

constexpr int IDC_BTN_LOAD_ENROLLED = 201;
constexpr int IDC_BTN_PIN_REF = 202;
constexpr int IDC_BTN_PAUSE = 203;
constexpr int IDC_BTN_MIRROR = 204;
constexpr int IDC_BTN_CLOSE = 205;

constexpr int kMinClientW = 660;
constexpr int kMinClientH = 500;
constexpr int kStartClientW = 1040;
constexpr int kStartClientH = 680;
constexpr DWORD kLiveStyle = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;

bool ReadAll(HANDLE pipe, void* dst, std::size_t size) {
    auto* out = static_cast<unsigned char*>(dst);
    std::size_t gotTotal = 0;
    while (gotTotal < size) {
        DWORD got = 0;
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(size - gotTotal, 1u << 20));
        if (!ReadFile(pipe, out + gotTotal, chunk, &got, nullptr) || got == 0) {
            return false;
        }
        gotTotal += got;
    }
    return true;
}

void AddRoundRect(Gdiplus::GraphicsPath* path, float x, float y, float w, float h, float r) {
    const float radius = std::min(r, std::min(w, h) * 0.5f);
    if (radius <= 0.5f) {
        path->AddRectangle(Gdiplus::RectF(x, y, w, h));
        return;
    }
    const float d = radius * 2.f;
    path->AddArc(x, y, d, d, 180.f, 90.f);
    path->AddArc(x + w - d, y, d, d, 270.f, 90.f);
    path->AddArc(x + w - d, y + h - d, d, d, 0.f, 90.f);
    path->AddArc(x, y + h - d, d, d, 90.f, 90.f);
    path->CloseFigure();
}

void FillRoundRect(Gdiplus::Graphics& g, const Gdiplus::Brush& brush, float x, float y, float w, float h, float r) {
    Gdiplus::GraphicsPath path;
    AddRoundRect(&path, x, y, w, h, r);
    g.FillPath(&brush, &path);
}

void DrawRoundRect(Gdiplus::Graphics& g, const Gdiplus::Pen& pen, float x, float y, float w, float h, float r) {
    Gdiplus::GraphicsPath path;
    AddRoundRect(&path, x, y, w, h, r);
    g.DrawPath(&pen, &path);
}

std::wstring FormatFloat(float v, int decimals) {
    wchar_t buf[64]{};
    if (decimals == 1) {
        swprintf_s(buf, L"%.1f", static_cast<double>(v));
    } else if (decimals == 2) {
        swprintf_s(buf, L"%.2f", static_cast<double>(v));
    } else if (decimals == 3) {
        swprintf_s(buf, L"%.3f", static_cast<double>(v));
    } else {
        swprintf_s(buf, L"%.0f", static_cast<double>(v));
    }
    return buf;
}

std::wstring FormatPct(float v) {
    const float clamped = std::clamp(v * 100.f, 0.f, 100.f);
    return FormatFloat(clamped, 1) + L"%";
}

struct LiveState {
    HWND hwnd = nullptr;
    HWND parent = nullptr;
    HWND btnLoadEnrolled = nullptr;
    HWND btnPinRef = nullptr;
    HWND btnPause = nullptr;
    HWND btnMirror = nullptr;
    HWND btnClose = nullptr;
    HFONT uiFont = nullptr;

    facelogon::win::AccountInfo user;
    facelogon::win::Settings settings;
    bool accountEnrolledMarker = false;

    std::mutex dataMutex;
    facelogon::win::LivePacketHeader latest{};
    std::vector<std::uint8_t> frameBgr;
    int frameW = 0;
    int frameH = 0;
    bool hasFrame = false;
    std::wstring streamStatus = L"Starting camera and models...";

    // Reference embeddings for live matching (either enrolled samples or pinned frame).
    std::vector<std::vector<float>> refEmbeddings;
    bool refIsEnrolled = false;
    bool refIsPinned = false;
    bool loadingGallery = false;
    std::wstring galleryNotice;

    // UI toggles
    std::atomic<bool> paused{false};
    bool mirror = true;
    bool running = true;

    // Smoothed animation values for bars
    float smoothConf = 0.f;
    float smoothLive = 0.f;
    float smoothMatch = 0.f;

    // Helper process & reader thread
    HANDLE cancelEvent = nullptr;
    HANDLE helperProcess = nullptr;
    HANDLE readPipe = nullptr;
    std::thread readerThread;

    // Layout rects (in client pixels)
    RECT videoRect{};
    RECT panelRect{};
    RECT buttonAreaRect{};
};

int ScaleDpi(HWND hwnd, int dip) {
    const UINT dpi = GetDpiForWindow(hwnd);
    return MulDiv(dip, static_cast<int>(dpi == 0 ? 96 : dpi), 96);
}

float ScaleDpiF(HWND hwnd, float dip) {
    const UINT dpi = GetDpiForWindow(hwnd);
    return dip * (static_cast<float>(dpi == 0 ? 96 : dpi) / 96.f);
}

void UpdateButtonLabels(LiveState* st) {
    if (!st || !st->hwnd) {
        return;
    }
    bool isEnrolledLoaded = false;
    bool isPinned = false;
    bool loading = false;
    int refCount = 0;
    {
        std::lock_guard<std::mutex> lock(st->dataMutex);
        isEnrolledLoaded = st->refIsEnrolled && !st->refEmbeddings.empty();
        isPinned = st->refIsPinned && !st->refEmbeddings.empty();
        loading = st->loadingGallery;
        refCount = static_cast<int>(st->refEmbeddings.size());
    }
    if (isEnrolledLoaded) {
        const std::wstring label = L"Enrolled (" + std::to_wstring(refCount) + L")";
        SetWindowTextW(st->btnLoadEnrolled, label.c_str());
        EnableWindow(st->btnLoadEnrolled, FALSE);
    } else if (loading) {
        SetWindowTextW(st->btnLoadEnrolled, L"Loading...");
        EnableWindow(st->btnLoadEnrolled, FALSE);
    } else if (st->accountEnrolledMarker) {
        SetWindowTextW(st->btnLoadEnrolled, L"Load Enrolled (Admin)");
        EnableWindow(st->btnLoadEnrolled, TRUE);
    } else {
        SetWindowTextW(st->btnLoadEnrolled, L"Not Enrolled");
        EnableWindow(st->btnLoadEnrolled, FALSE);
    }

    SetWindowTextW(st->btnPinRef, isPinned ? L"Clear Pinned Ref" : L"Pin Current Face");
    SetWindowTextW(st->btnPause, st->paused.load() ? L"Resume" : L"Pause");
    SetWindowTextW(st->btnMirror, st->mirror ? L"Mirror: On" : L"Mirror: Off");
    SetWindowTextW(st->btnClose, L"Close");
}

void LayoutWindow(LiveState* st) {
    if (!st || !st->hwnd) {
        return;
    }
    RECT rc{};
    GetClientRect(st->hwnd, &rc);
    const int cw = rc.right - rc.left;
    const int ch = rc.bottom - rc.top;
    const int pad = ScaleDpi(st->hwnd, 14);
    const int gap = ScaleDpi(st->hwnd, 14);
    const int sideThreshold = ScaleDpi(st->hwnd, 780);

    if (cw >= sideThreshold) {
        const int panelW = std::clamp(cw * 34 / 100, ScaleDpi(st->hwnd, 300), ScaleDpi(st->hwnd, 380));
        const int videoW = std::max(ScaleDpi(st->hwnd, 260), cw - pad * 2 - gap - panelW);
        st->videoRect = RECT{pad, pad, pad + videoW, ch - pad};
        st->panelRect = RECT{pad + videoW + gap, pad, cw - pad, ch - pad};
    } else {
        const int videoH = std::max(ScaleDpi(st->hwnd, 200), (ch - pad * 2 - gap) * 52 / 100);
        st->videoRect = RECT{pad, pad, cw - pad, pad + videoH};
        st->panelRect = RECT{pad, pad + videoH + gap, cw - pad, ch - pad};
    }

    // Reserve bottom area of panelRect for the two rows of action buttons.
    const int btnH = ScaleDpi(st->hwnd, 32);
    const int btnGap = ScaleDpi(st->hwnd, 8);
    const int btnBlockH = btnH * 2 + btnGap + ScaleDpi(st->hwnd, 6);
    const int bx = st->panelRect.left;
    const int bw = std::max(ScaleDpi(st->hwnd, 180), static_cast<int>(st->panelRect.right - st->panelRect.left));
    const int by = std::max(static_cast<int>(st->panelRect.top), static_cast<int>(st->panelRect.bottom) - btnBlockH);
    st->buttonAreaRect = RECT{bx, by, bx + bw, st->panelRect.bottom};

    auto place = [](HWND h, int x, int y, int w, int ht) {
        if (h) {
            SetWindowPos(h, nullptr, x, y, std::max(1, w), std::max(1, ht), SWP_NOZORDER | SWP_NOACTIVATE);
        }
    };

    // Row 1: Load Enrolled | Pin Current Face
    const int r1y = by + ScaleDpi(st->hwnd, 4);
    const int r1w = (bw - btnGap) / 2;
    place(st->btnLoadEnrolled, bx, r1y, r1w, btnH);
    place(st->btnPinRef, bx + r1w + btnGap, r1y, bw - r1w - btnGap, btnH);

    // Row 2: Pause | Mirror | Close
    const int r2y = r1y + btnH + btnGap;
    const int r2w = (bw - btnGap * 2) / 3;
    place(st->btnPause, bx, r2y, r2w, btnH);
    place(st->btnMirror, bx + r2w + btnGap, r2y, r2w, btnH);
    place(st->btnClose, bx + (r2w + btnGap) * 2, r2y, bw - (r2w + btnGap) * 2, btnH);
}

void StopHelperStream(LiveState* st) {
    if (!st) {
        return;
    }
    st->running = false;
    if (st->cancelEvent) {
        SetEvent(st->cancelEvent);
    }
    if (st->readPipe) {
        CancelIoEx(st->readPipe, nullptr);
        CloseHandle(st->readPipe);
        st->readPipe = nullptr;
    }
    if (st->readerThread.joinable()) {
        st->readerThread.join();
    }
    if (st->helperProcess) {
        if (WaitForSingleObject(st->helperProcess, 1500) == WAIT_TIMEOUT) {
            TerminateProcess(st->helperProcess, 1);
        }
        CloseHandle(st->helperProcess);
        st->helperProcess = nullptr;
    }
    if (st->cancelEvent) {
        CloseHandle(st->cancelEvent);
        st->cancelEvent = nullptr;
    }
}

void StartHelperStream(LiveState* st) {
    const std::wstring helperExe = facelogon::win::HelperPath();
    if (GetFileAttributesW(helperExe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        std::lock_guard<std::mutex> lock(st->dataMutex);
        st->streamStatus = L"FaceLogonHelper.exe was not found next to this application.";
        return;
    }

    const std::wstring eventName =
        L"Local\\FaceLogonLiveCancel." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64());
    st->cancelEvent = CreateEventW(nullptr, TRUE, FALSE, eventName.c_str());

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE pipeRead = nullptr;
    HANDLE pipeWrite = nullptr;
    if (!CreatePipe(&pipeRead, &pipeWrite, &sa, 1 << 20)) {
        std::lock_guard<std::mutex> lock(st->dataMutex);
        st->streamStatus = L"Could not create camera stream pipe.";
        return;
    }
    SetHandleInformation(pipeRead, HANDLE_FLAG_INHERIT, 0);

    std::wstring cmd = L"\"" + helperExe + L"\" --live-stream --camera " +
                       std::to_wstring(st->settings.cameraIndex) +
                       L" --models \"" + facelogon::win::ModelsDir() +
                       L"\" --cancel-event \"" + eventName + L"\"";
    std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = pipeWrite;
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(helperExe.c_str(), cmdBuf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pipeRead);
        CloseHandle(pipeWrite);
        std::lock_guard<std::mutex> lock(st->dataMutex);
        st->streamStatus = L"Failed to launch FaceLogonHelper.exe.";
        return;
    }
    CloseHandle(pipeWrite);
    CloseHandle(pi.hThread);
    st->helperProcess = pi.hProcess;
    st->readPipe = pipeRead;

    st->readerThread = std::thread([st, pipeRead] {
        facelogon::win::LivePacketHeader hdr{};
        std::vector<std::uint8_t> pixels;
        while (st->running) {
            if (!ReadAll(pipeRead, &hdr, sizeof(hdr))) {
                break;
            }
            if (hdr.magic != facelogon::win::kLivePacketMagic || hdr.version != facelogon::win::kLivePacketVersion) {
                break;
            }
            if (hdr.frameWidth == 0 || hdr.frameHeight == 0 || hdr.frameWidth > 2048 || hdr.frameHeight > 2048 ||
                hdr.pixelBytes != hdr.frameWidth * hdr.frameHeight * 3u) {
                break;
            }
            pixels.resize(hdr.pixelBytes);
            if (!ReadAll(pipeRead, pixels.data(), hdr.pixelBytes)) {
                break;
            }
            if (!st->paused.load()) {
                {
                    std::lock_guard<std::mutex> lock(st->dataMutex);
                    st->latest = hdr;
                    st->frameW = static_cast<int>(hdr.frameWidth);
                    st->frameH = static_cast<int>(hdr.frameHeight);
                    st->frameBgr = pixels;
                    st->hasFrame = true;
                    st->streamStatus.clear();
                }
                if (st->hwnd) {
                    PostMessageW(st->hwnd, WM_LIVE_FRAME, 0, 0);
                }
            }
        }
        if (st->running && st->hwnd) {
            {
                std::lock_guard<std::mutex> lock(st->dataMutex);
                if (!st->hasFrame) {
                    st->streamStatus = L"Camera could not be opened or models are missing.";
                } else {
                    st->streamStatus = L"Camera stream ended.";
                }
            }
            PostMessageW(st->hwnd, WM_LIVE_STATUS, 0, 0);
        }
    });
}

void DrawProgressBar(Gdiplus::Graphics& g, float x, float y, float w, float h, float value01,
                     Gdiplus::Color fillColor, float threshold01 = -1.f) {
    Gdiplus::SolidBrush trackBrush(Gdiplus::Color(255, 29, 41, 63));
    FillRoundRect(g, trackBrush, x, y, w, h, h * 0.5f);

    const float clamped = std::clamp(value01, 0.f, 1.f);
    const float fillW = w * clamped;
    if (fillW > 1.f) {
        Gdiplus::SolidBrush barBrush(fillColor);
        FillRoundRect(g, barBrush, x, y, std::max(h, fillW), h, h * 0.5f);
    }

    if (threshold01 >= 0.f && threshold01 <= 1.f) {
        const float tx = x + w * threshold01;
        Gdiplus::Pen tickPen(Gdiplus::Color(230, 241, 245, 249), 1.6f);
        g.DrawLine(&tickPen, tx, y - 2.f, tx, y + h + 2.f);
    }
}

void PaintLiveWindow(LiveState* st, HDC hdc) {
    RECT rc{};
    GetClientRect(st->hwnd, &rc);
    const int cw = rc.right - rc.left;
    const int ch = rc.bottom - rc.top;
    if (cw <= 0 || ch <= 0) {
        return;
    }

    // Offscreen double buffer
    HDC memDc = CreateCompatibleDC(hdc);
    HBITMAP memBmp = CreateCompatibleBitmap(hdc, cw, ch);
    HGDIOBJ oldBmp = SelectObject(memDc, memBmp);

    {
        Gdiplus::Graphics g(memDc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);

        // Canvas background
        Gdiplus::SolidBrush bgBrush(Gdiplus::Color(255, 11, 17, 30));
        g.FillRectangle(&bgBrush, 0, 0, cw, ch);

        // Snapshot live data
        facelogon::win::LivePacketHeader hdr{};
        std::vector<std::uint8_t> bgr;
        int fw = 0;
        int fh = 0;
        bool hasFrame = false;
        std::wstring statusText;
        std::vector<std::vector<float>> refs;
        bool refEnrolled = false;
        bool refPinned = false;
        std::wstring galleryNotice;
        {
            std::lock_guard<std::mutex> lock(st->dataMutex);
            hdr = st->latest;
            fw = st->frameW;
            fh = st->frameH;
            hasFrame = st->hasFrame;
            if (hasFrame) {
                bgr = st->frameBgr;
            }
            statusText = st->streamStatus;
            refs = st->refEmbeddings;
            refEnrolled = st->refIsEnrolled;
            refPinned = st->refIsPinned;
            galleryNotice = st->galleryNotice;
        }

        const bool faceDetected = hasFrame && ((hdr.flags & facelogon::win::kLiveFlagFaceDetected) != 0);
        const bool hasEmbedding = faceDetected && ((hdr.flags & facelogon::win::kLiveFlagHasEmbedding) != 0);
        const bool livenessReady = (hdr.flags & facelogon::win::kLiveFlagLivenessReady) != 0;
        const bool lowLight = (hdr.flags & facelogon::win::kLiveFlagLowLight) != 0;
        const bool poseValid = (hdr.flags & facelogon::win::kLiveFlagPoseValid) != 0;
        const bool faceTooClose = (hdr.flags & facelogon::win::kLiveFlagFaceTooClose) != 0;
        const bool faceTooFar = (hdr.flags & facelogon::win::kLiveFlagFaceTooFar) != 0;
        const bool depthVerified = (hdr.flags & facelogon::win::kLiveFlagDepthVerified) != 0;
        const bool depthPlanar = (hdr.flags & facelogon::win::kLiveFlagDepthPlanar) != 0;
        const bool screenFlag = ((hdr.flags & facelogon::win::kLiveFlagScreenFrame) != 0) ||
                                ((hdr.flags & facelogon::win::kLiveFlagMoireHigh) != 0);

        // Compute match vs reference embeddings
        bool hasRef = !refs.empty();
        float bestSim = -1.f;
        float bestL2 = 2.f;
        bool isMatch = false;
        if (hasEmbedding && hasRef) {
            std::vector<float> liveEmb(hdr.embedding, hdr.embedding + facelogon::kDefaultEmbeddingDim);
            for (const auto& ref : refs) {
                const float sim = facelogon::cosineSimilarity(liveEmb, ref);
                if (sim > bestSim) {
                    bestSim = sim;
                }
            }
            bestL2 = std::sqrt(std::max(0.f, 2.f - 2.f * bestSim));
            isMatch = bestSim >= st->settings.threshold;
        }

        const float liveThreshold = st->settings.liveness.realThreshold;
        const float minModelFloor = st->settings.liveness.minModelScore;
        const bool bothModelsPass = (hdr.livenessV2 >= minModelFloor) && (hdr.livenessV1se >= minModelFloor);
        const bool livenessPass = !livenessReady || (bothModelsPass && hdr.livenessCombined >= liveThreshold && !screenFlag && !depthPlanar);
        const bool wouldUnlock = faceDetected && hasRef && isMatch && livenessPass;

        // Smooth bar transitions
        auto ease = [](float cur, float target) { return cur + (target - cur) * 0.28f; };
        st->smoothConf = ease(st->smoothConf, faceDetected ? hdr.detectConfidence : 0.f);
        st->smoothLive = ease(st->smoothLive, (faceDetected && livenessReady) ? hdr.livenessCombined : 0.f);
        st->smoothMatch = ease(st->smoothMatch, (hasEmbedding && hasRef) ? std::clamp(bestSim, 0.f, 1.f) : 0.f);

        // Determine theme accent color for current state
        Gdiplus::Color accent(255, 56, 189, 248);  // cyan default
        std::wstring verdictTitle = L"SEARCHING...";
        std::wstring verdictSub = L"Position your face in front of the camera";
        if (!hasFrame) {
            accent = Gdiplus::Color(255, 100, 116, 139);
            verdictTitle = L"INITIALIZING";
            verdictSub = statusText.empty() ? L"Starting camera and ONNX models..." : statusText;
        } else if (faceDetected) {
            if (faceTooClose) {
                accent = Gdiplus::Color(255, 244, 63, 94);  // rose
                verdictTitle = L"TOO CLOSE";
                verdictSub = L"Move back from camera (face " + FormatPct(hdr.faceHeightRatio) + L" of frame)";
            } else if (faceTooFar) {
                accent = Gdiplus::Color(255, 245, 158, 11);  // amber
                verdictTitle = L"TOO FAR";
                verdictSub = L"Move closer to camera for anti-spoof check";
            } else if (screenFlag) {
                accent = Gdiplus::Color(255, 244, 63, 94);
                verdictTitle = L"SCREEN DETECTED";
                verdictSub = L"Phone bezel or moire pattern detected";
            } else if (depthVerified && depthPlanar) {
                accent = Gdiplus::Color(255, 244, 63, 94);
                verdictTitle = L"FLAT / PLANAR";
                verdictSub = L"2D plane motion detected (no 3D head parallax)";
            } else if (livenessReady && !livenessPass) {
                accent = Gdiplus::Color(255, 245, 158, 11);  // amber
                verdictTitle = L"LOW LIVENESS";
                verdictSub = L"Needs V2 & V1SE >= " + FormatPct(minModelFloor) + L", avg >= " + FormatPct(liveThreshold);
            } else if (!hasRef) {
                accent = Gdiplus::Color(255, 56, 189, 248);  // cyan
                verdictTitle = L"FACE MAPPED";
                verdictSub = st->accountEnrolledMarker
                                 ? L"Click 'Load Enrolled' or 'Pin Current Face' to match"
                                 : L"Click 'Pin Current Face' to test live matching";
            } else if (isMatch) {
                accent = Gdiplus::Color(255, 16, 185, 129);  // emerald
                verdictTitle = L"MATCH";
                verdictSub = refEnrolled ? L"Matches enrolled face — would unlock" : L"Matches pinned reference face";
            } else {
                accent = Gdiplus::Color(255, 244, 63, 94);  // rose
                verdictTitle = L"NO MATCH";
                verdictSub = L"Below threshold (" + FormatFloat(st->settings.threshold, 3) + L")";
            }
        }

        const float s = ScaleDpiF(st->hwnd, 1.f);
        const Gdiplus::FontFamily fontFamily(L"Segoe UI");
        const Gdiplus::Font fTitle(&fontFamily, 15.f * s, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
        const Gdiplus::Font fCardTitle(&fontFamily, 11.f * s, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
        const Gdiplus::Font fValue(&fontFamily, 18.f * s, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
        const Gdiplus::Font fBody(&fontFamily, 11.5f * s, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
        const Gdiplus::Font fSmall(&fontFamily, 10.f * s, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
        const Gdiplus::Font fMicro(&fontFamily, 9.f * s, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);

        const Gdiplus::SolidBrush txtPrimary(Gdiplus::Color(255, 241, 245, 249));
        const Gdiplus::SolidBrush txtMuted(Gdiplus::Color(255, 148, 163, 184));
        const Gdiplus::SolidBrush txtAccent(accent);

        // ============================================================
        // 1. LEFT: VIDEO VIEWPORT + LIVE BIOMETRIC OVERLAY
        // ============================================================
        const float vx = static_cast<float>(st->videoRect.left);
        const float vy = static_cast<float>(st->videoRect.top);
        const float vw = static_cast<float>(st->videoRect.right - st->videoRect.left);
        const float vh = static_cast<float>(st->videoRect.bottom - st->videoRect.top);

        Gdiplus::SolidBrush videoBg(Gdiplus::Color(255, 8, 12, 21));
        FillRoundRect(g, videoBg, vx, vy, vw, vh, 12.f * s);

        // Clip drawing to rounded video card
        Gdiplus::GraphicsPath clipPath;
        AddRoundRect(&clipPath, vx, vy, vw, vh, 12.f * s);
        Gdiplus::GraphicsState savedState = g.Save();
        g.SetClip(&clipPath);

        float drawX = vx;
        float drawY = vy;
        float drawW = vw;
        float drawH = vh;

        if (hasFrame && fw > 0 && fh > 0 && bgr.size() == static_cast<std::size_t>(fw * fh * 3)) {
            const float aspect = static_cast<float>(fw) / static_cast<float>(fh);
            if (vw / vh > aspect) {
                drawH = vh;
                drawW = vh * aspect;
                drawX = vx + (vw - drawW) * 0.5f;
                drawY = vy;
            } else {
                drawW = vw;
                drawH = vw / aspect;
                drawX = vx;
                drawY = vy + (vh - drawH) * 0.5f;
            }

            // Convert BGR24 -> mirrored/normal top-down 32bpp RGB buffer for fast StretchDIBits
            std::vector<std::uint8_t> bgra(static_cast<std::size_t>(fw * fh * 4));
            for (int row = 0; row < fh; ++row) {
                const std::uint8_t* srcRow = bgr.data() + static_cast<std::size_t>(row * fw * 3);
                std::uint8_t* dstRow = bgra.data() + static_cast<std::size_t>(row * fw * 4);
                for (int col = 0; col < fw; ++col) {
                    const int srcCol = st->mirror ? (fw - 1 - col) : col;
                    dstRow[col * 4 + 0] = srcRow[srcCol * 3 + 0];
                    dstRow[col * 4 + 1] = srcRow[srcCol * 3 + 1];
                    dstRow[col * 4 + 2] = srcRow[srcCol * 3 + 2];
                    dstRow[col * 4 + 3] = 255;
                }
            }
            Gdiplus::Bitmap bmp(fw, fh, fw * 4, PixelFormat32bppARGB, bgra.data());
            g.SetInterpolationMode(Gdiplus::InterpolationModeBilinear);
            g.DrawImage(&bmp, drawX, drawY, drawW, drawH);

            // Live biometric overlay
            if (faceDetected) {
                const double tSec = static_cast<double>(GetTickCount64()) * 0.001;
                auto mapX = [&](float nx) {
                    const float mx = st->mirror ? (1.f - nx) : nx;
                    return drawX + mx * drawW;
                };
                auto mapY = [&](float ny) { return drawY + ny * drawH; };

                const float bx1 = st->mirror ? mapX(hdr.bboxX + hdr.bboxW) : mapX(hdr.bboxX);
                const float by1 = mapY(hdr.bboxY);
                const float bwPx = hdr.bboxW * drawW;
                const float bhPx = hdr.bboxH * drawH;

                // Subtle MiniFASNet 2.7x crop guide (dashed)
                {
                    const float cx = bx1 + bwPx * 0.5f;
                    const float cy = by1 + bhPx * 0.5f;
                    const float cropW = std::min(drawW, bwPx * 2.7f);
                    const float cropH = std::min(drawH, bhPx * 2.7f);
                    const float cl = std::clamp(cx - cropW * 0.5f, drawX + 2.f, drawX + drawW - cropW - 2.f);
                    const float ct = std::clamp(cy - cropH * 0.5f, drawY + 2.f, drawY + drawH - cropH - 2.f);
                    Gdiplus::Pen cropPen(Gdiplus::Color(70, 148, 163, 184), 1.0f * s);
                    cropPen.SetDashStyle(Gdiplus::DashStyleDash);
                    g.DrawRectangle(&cropPen, cl, ct, cropW, cropH);
                }

                // Faint face box fill + animated horizontal scanline sweep
                {
                    Gdiplus::SolidBrush tint(Gdiplus::Color(18, accent.GetR(), accent.GetG(), accent.GetB()));
                    g.FillRectangle(&tint, bx1, by1, bwPx, bhPx);

                    const float sweepPhase = static_cast<float>(0.5 - 0.5 * std::cos(tSec * 2.4));
                    const float scanY = by1 + sweepPhase * bhPx;
                    const float bandH = std::max(14.f * s, bhPx * 0.14f);
                    const float bandTop = std::max(by1, scanY - bandH);
                    Gdiplus::LinearGradientBrush sweepBrush(
                        Gdiplus::PointF(bx1, bandTop), Gdiplus::PointF(bx1, scanY + 1.f),
                        Gdiplus::Color(0, accent.GetR(), accent.GetG(), accent.GetB()),
                        Gdiplus::Color(95, accent.GetR(), accent.GetG(), accent.GetB()));
                    g.FillRectangle(&sweepBrush, bx1, bandTop, bwPx, scanY - bandTop);

                    Gdiplus::Pen scanLinePen(Gdiplus::Color(210, accent.GetR(), accent.GetG(), accent.GetB()), 1.6f * s);
                    g.DrawLine(&scanLinePen, bx1, scanY, bx1 + bwPx, scanY);
                }

                // Corner brackets around YuNet face box
                {
                    const float corner = std::clamp(std::min(bwPx, bhPx) * 0.22f, 12.f * s, 32.f * s);
                    Gdiplus::Pen glowPen(Gdiplus::Color(75, accent.GetR(), accent.GetG(), accent.GetB()), 5.0f * s);
                    Gdiplus::Pen boxPen(accent, 2.4f * s);
                    boxPen.SetStartCap(Gdiplus::LineCapRound);
                    boxPen.SetEndCap(Gdiplus::LineCapRound);

                    auto drawCorners = [&](const Gdiplus::Pen& p) {
                        // TL
                        g.DrawLine(&p, bx1, by1 + corner, bx1, by1);
                        g.DrawLine(&p, bx1, by1, bx1 + corner, by1);
                        // TR
                        g.DrawLine(&p, bx1 + bwPx - corner, by1, bx1 + bwPx, by1);
                        g.DrawLine(&p, bx1 + bwPx, by1, bx1 + bwPx, by1 + corner);
                        // BL
                        g.DrawLine(&p, bx1, by1 + bhPx - corner, bx1, by1 + bhPx);
                        g.DrawLine(&p, bx1, by1 + bhPx, bx1 + corner, by1 + bhPx);
                        // BR
                        g.DrawLine(&p, bx1 + bwPx - corner, by1 + bhPx, bx1 + bwPx, by1 + bhPx);
                        g.DrawLine(&p, bx1 + bwPx, by1 + bhPx - corner, bx1 + bwPx, by1 + bhPx);
                    };
                    drawCorners(glowPen);
                    drawCorners(boxPen);
                }

                // YuNet 5 keypoints & honest biometric mesh
                Gdiplus::PointF pts[5];
                for (int i = 0; i < 5; ++i) {
                    pts[i] = Gdiplus::PointF(mapX(hdr.landmarks[i * 2]), mapY(hdr.landmarks[i * 2 + 1]));
                }

                // Mesh edges connecting the 5 real YuNet landmarks
                {
                    Gdiplus::Pen meshPen(Gdiplus::Color(150, accent.GetR(), accent.GetG(), accent.GetB()), 1.5f * s);
                    // Eye bridge
                    g.DrawLine(&meshPen, pts[0], pts[1]);
                    // Upper triangle (eyes -> nose)
                    g.DrawLine(&meshPen, pts[0], pts[2]);
                    g.DrawLine(&meshPen, pts[1], pts[2]);
                    // Lower triangle (nose -> mouth corners)
                    g.DrawLine(&meshPen, pts[2], pts[3]);
                    g.DrawLine(&meshPen, pts[2], pts[4]);
                    // Mouth baseline
                    g.DrawLine(&meshPen, pts[3], pts[4]);
                    // Outer contour links (eye -> mouth corner)
                    Gdiplus::Pen outerPen(Gdiplus::Color(85, accent.GetR(), accent.GetG(), accent.GetB()), 1.1f * s);
                    g.DrawLine(&outerPen, pts[0], pts[3]);
                    g.DrawLine(&outerPen, pts[1], pts[4]);

                    // Yaw symmetry axis: eye midpoint -> nose tip
                    Gdiplus::PointF eyeMid((pts[0].X + pts[1].X) * 0.5f, (pts[0].Y + pts[1].Y) * 0.5f);
                    Gdiplus::Pen yawPen(Gdiplus::Color(190, 241, 245, 249), 1.2f * s);
                    yawPen.SetDashStyle(Gdiplus::DashStyleDot);
                    g.DrawLine(&yawPen, eyeMid, pts[2]);
                }

                // Animated keypoint nodes + labels
                const wchar_t* labels[5] = {L"R-EYE", L"L-EYE", L"NOSE", L"R-MTH", L"L-MTH"};
                const float pulse = static_cast<float>(0.5 + 0.5 * std::sin(tSec * 4.5));
                const bool showLabels = bwPx >= 115.f * s;
                for (int i = 0; i < 5; ++i) {
                    const float ringR = (5.5f + 3.0f * pulse) * s;
                    Gdiplus::Pen ringPen(Gdiplus::Color(static_cast<BYTE>(110 + 90 * (1.f - pulse)), accent.GetR(), accent.GetG(), accent.GetB()), 1.4f * s);
                    g.DrawEllipse(&ringPen, pts[i].X - ringR, pts[i].Y - ringR, ringR * 2.f, ringR * 2.f);

                    const float darkR = 4.2f * s;
                    Gdiplus::SolidBrush halo(Gdiplus::Color(220, 8, 12, 21));
                    g.FillEllipse(&halo, pts[i].X - darkR, pts[i].Y - darkR, darkR * 2.f, darkR * 2.f);

                    const float dotR = 2.8f * s;
                    Gdiplus::SolidBrush dot(Gdiplus::Color(255, 248, 250, 252));
                    g.FillEllipse(&dot, pts[i].X - dotR, pts[i].Y - dotR, dotR * 2.f, dotR * 2.f);

                    if (showLabels) {
                        Gdiplus::SolidBrush lblBg(Gdiplus::Color(150, 8, 12, 21));
                        const float lx = pts[i].X + 7.f * s;
                        const float ly = pts[i].Y - 7.f * s;
                        g.DrawString(labels[i], -1, &fMicro, Gdiplus::PointF(lx + 1.f, ly + 1.f), &lblBg);
                        g.DrawString(labels[i], -1, &fMicro, Gdiplus::PointF(lx, ly), &txtPrimary);
                    }
                }

                // Floating score tag above bounding box
                {
                    std::wstring tag = L"YuNet " + FormatPct(hdr.detectConfidence);
                    if (hasRef) {
                        tag += L"  •  Sim " + FormatFloat(bestSim, 3);
                    }
                    const float pillW = std::min(bwPx + 40.f * s, 210.f * s);
                    const float pillH = 22.f * s;
                    const float pillX = std::clamp(bx1, drawX + 6.f * s, drawX + drawW - pillW - 6.f * s);
                    const float pillY = std::max(drawY + 38.f * s, by1 - pillH - 6.f * s);
                    Gdiplus::SolidBrush tagBg(Gdiplus::Color(200, 11, 17, 30));
                    FillRoundRect(g, tagBg, pillX, pillY, pillW, pillH, 6.f * s);
                    Gdiplus::Pen tagBorder(Gdiplus::Color(180, accent.GetR(), accent.GetG(), accent.GetB()), 1.0f * s);
                    DrawRoundRect(g, tagBorder, pillX, pillY, pillW, pillH, 6.f * s);
                    g.DrawString(tag.c_str(), -1, &fMicro, Gdiplus::PointF(pillX + 8.f * s, pillY + 5.f * s), &txtPrimary);
                }
            }
        } else {
            // Centered placeholder message while camera starts
            Gdiplus::StringFormat fmt;
            fmt.SetAlignment(Gdiplus::StringAlignmentCenter);
            fmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);
            const std::wstring msg = statusText.empty() ? L"Starting camera and ONNX models..." : statusText;
            g.DrawString(msg.c_str(), -1, &fBody, Gdiplus::RectF(vx + 20.f, vy, vw - 40.f, vh), &fmt, &txtMuted);
        }

        // Top-left Live HUD badge
        {
            const float hx = vx + 12.f * s;
            const float hy = vy + 12.f * s;
            const bool isPaused = st->paused.load();
            std::wstring hudText = isPaused ? L"PAUSED" : (hasFrame ? (L"LIVE  •  " + FormatFloat(hdr.fps, 0) + L" FPS") : L"CONNECTING");
            const float pillW = 128.f * s;
            const float pillH = 26.f * s;
            Gdiplus::SolidBrush hudBg(Gdiplus::Color(195, 11, 17, 30));
            FillRoundRect(g, hudBg, hx, hy, pillW, pillH, 13.f * s);
            Gdiplus::Color dotCol = isPaused ? Gdiplus::Color(255, 245, 158, 11)
                                             : (hasFrame ? Gdiplus::Color(255, 16, 185, 129) : Gdiplus::Color(255, 148, 163, 184));
            Gdiplus::SolidBrush dotBrush(dotCol);
            g.FillEllipse(&dotBrush, hx + 10.f * s, hy + 9.f * s, 8.f * s, 8.f * s);
            g.DrawString(hudText.c_str(), -1, &fMicro, Gdiplus::PointF(hx + 24.f * s, hy + 7.f * s), &txtPrimary);

            if (lowLight && hasFrame) {
                const float lx = hx + pillW + 8.f * s;
                const float lw = 104.f * s;
                Gdiplus::SolidBrush llBg(Gdiplus::Color(195, 69, 39, 10));
                FillRoundRect(g, llBg, lx, hy, lw, pillH, 13.f * s);
                Gdiplus::SolidBrush llTxt(Gdiplus::Color(255, 251, 191, 36));
                g.DrawString(L"LOW-LIGHT LIFT", -1, &fMicro, Gdiplus::PointF(lx + 11.f * s, hy + 7.f * s), &llTxt);
            }
        }

        // Bottom-left honest pipeline attribution pill
        {
            const float bx = vx + 12.f * s;
            const float bh = 22.f * s;
            const float by = vy + vh - bh - 10.f * s;
            const float bw = std::min(vw - 24.f * s, 300.f * s);
            Gdiplus::SolidBrush pillBg(Gdiplus::Color(175, 11, 17, 30));
            FillRoundRect(g, pillBg, bx, by, bw, bh, 6.f * s);
            g.DrawString(L"YuNet 5-pt  •  SFace 128-D  •  MiniFASNet V2 + V1SE", -1, &fMicro,
                         Gdiplus::PointF(bx + 9.f * s, by + 5.f * s), &txtMuted);
        }

        g.Restore(savedState);

        // Video frame border
        Gdiplus::Pen videoBorder(Gdiplus::Color(140, accent.GetR(), accent.GetG(), accent.GetB()), 1.4f * s);
        DrawRoundRect(g, videoBorder, vx, vy, vw, vh, 12.f * s);

        // ============================================================
        // 2. RIGHT / BOTTOM: TELEMETRY CARDS
        // ============================================================
        const float px = static_cast<float>(st->panelRect.left);
        const float pw = static_cast<float>(st->panelRect.right - st->panelRect.left);
        const float cardsTop = static_cast<float>(st->panelRect.top);
        const float cardsBottom = static_cast<float>(st->buttonAreaRect.top) - 8.f * s;
        const float availH = std::max(80.f * s, cardsBottom - cardsTop);

        const Gdiplus::SolidBrush cardBg(Gdiplus::Color(255, 19, 28, 46));
        const Gdiplus::Pen cardBorder(Gdiplus::Color(255, 35, 49, 77), 1.0f * s);

        const float cardGap = 8.f * s;
        const float cardPad = 11.f * s;
        float cy = cardsTop;

        // Compact heights scale gracefully when window is short
        const bool compact = availH < 390.f * s;
        const float hVerdict = compact ? 58.f * s : 72.f * s;
        const float hDetect = compact ? 66.f * s : 84.f * s;
        const float hLive = compact ? 74.f * s : 96.f * s;
        const float hMatch = compact ? 92.f * s : 122.f * s;
        const float hPipe = compact ? 32.f * s : 40.f * s;

        // Card 1: Verdict Banner
        if (cy + hVerdict <= cardsBottom + 4.f) {
            Gdiplus::SolidBrush vBg(Gdiplus::Color(35, accent.GetR(), accent.GetG(), accent.GetB()));
            FillRoundRect(g, cardBg, px, cy, pw, hVerdict, 10.f * s);
            FillRoundRect(g, vBg, px, cy, pw, hVerdict, 10.f * s);
            Gdiplus::Pen vBorder(Gdiplus::Color(170, accent.GetR(), accent.GetG(), accent.GetB()), 1.4f * s);
            DrawRoundRect(g, vBorder, px, cy, pw, hVerdict, 10.f * s);

            // Accent left strip
            Gdiplus::SolidBrush strip(accent);
            FillRoundRect(g, strip, px + 6.f * s, cy + 10.f * s, 4.f * s, hVerdict - 20.f * s, 2.f * s);

            g.DrawString(verdictTitle.c_str(), -1, &fTitle, Gdiplus::PointF(px + 18.f * s, cy + (compact ? 8.f : 12.f) * s), &txtAccent);
            g.DrawString(verdictSub.c_str(), -1, &fSmall,
                         Gdiplus::RectF(px + 18.f * s, cy + (compact ? 30.f : 38.f) * s, pw - 26.f * s, 28.f * s), nullptr, &txtPrimary);
            cy += hVerdict + cardGap;
        }

        // Card 2: Detection & Head Pose (YuNet)
        if (cy + hDetect <= cardsBottom + 4.f) {
            FillRoundRect(g, cardBg, px, cy, pw, hDetect, 10.f * s);
            DrawRoundRect(g, cardBorder, px, cy, pw, hDetect, 10.f * s);

            g.DrawString(L"DETECTION  (YuNet 5-pt)", -1, &fCardTitle, Gdiplus::PointF(px + cardPad, cy + 8.f * s), &txtMuted);
            const std::wstring confStr = faceDetected ? FormatPct(hdr.detectConfidence) : L"—";
            Gdiplus::StringFormat rightFmt;
            rightFmt.SetAlignment(Gdiplus::StringAlignmentFar);
            g.DrawString(confStr.c_str(), -1, &fCardTitle,
                         Gdiplus::RectF(px + cardPad, cy + 8.f * s, pw - cardPad * 2.f, 18.f * s), &rightFmt, &txtPrimary);

            DrawProgressBar(g, px + cardPad, cy + 29.f * s, pw - cardPad * 2.f, 7.f * s, st->smoothConf,
                            Gdiplus::Color(255, 56, 189, 248), 0.60f);

            std::wstring poseStr = L"Head pose: —";
            if (faceDetected && poseValid) {
                const std::wstring distTag = faceTooClose ? L"TOO CLOSE" : (faceTooFar ? L"TOO FAR" : L"OK");
                poseStr = L"Yaw " + FormatFloat(hdr.yaw, 2) + L"  •  Pitch " + FormatFloat(hdr.pitch, 2) +
                          L"  •  Size " + FormatPct(hdr.faceHeightRatio) + L" (" + distTag + L")";
            }
            g.DrawString(poseStr.c_str(), -1, &fSmall, Gdiplus::PointF(px + cardPad, cy + (compact ? 43.f : 50.f) * s), &txtMuted);
            cy += hDetect + cardGap;
        }

        // Card 3: Anti-Spoof Liveness (MiniFASNet)
        if (cy + hLive <= cardsBottom + 4.f) {
            FillRoundRect(g, cardBg, px, cy, pw, hLive, 10.f * s);
            DrawRoundRect(g, cardBorder, px, cy, pw, hLive, 10.f * s);

            g.DrawString(L"LIVENESS  (MiniFASNet)", -1, &fCardTitle, Gdiplus::PointF(px + cardPad, cy + 8.f * s), &txtMuted);
            const std::wstring liveStr = (faceDetected && livenessReady) ? FormatPct(hdr.livenessCombined) : (livenessReady ? L"—" : L"No models");
            Gdiplus::StringFormat rightFmt;
            rightFmt.SetAlignment(Gdiplus::StringAlignmentFar);
            Gdiplus::Color liveCol = livenessPass ? Gdiplus::Color(255, 16, 185, 129) : Gdiplus::Color(255, 245, 158, 11);
            Gdiplus::SolidBrush liveTxtBrush(faceDetected ? liveCol : Gdiplus::Color(255, 148, 163, 184));
            g.DrawString(liveStr.c_str(), -1, &fCardTitle,
                         Gdiplus::RectF(px + cardPad, cy + 8.f * s, pw - cardPad * 2.f, 18.f * s), &rightFmt, &liveTxtBrush);

            DrawProgressBar(g, px + cardPad, cy + 29.f * s, pw - cardPad * 2.f, 7.f * s, st->smoothLive, liveCol, liveThreshold);

            std::wstring subLive = L"V2 (2.7x): —    V1SE (4.0x): —";
            if (faceDetected && livenessReady) {
                subLive = L"V2 (2.7x): " + FormatPct(hdr.livenessV2) + L"    V1SE (4.0x): " + FormatPct(hdr.livenessV1se);
            }
            g.DrawString(subLive.c_str(), -1, &fSmall, Gdiplus::PointF(px + cardPad, cy + (compact ? 45.f : 50.f) * s), &txtPrimary);
            if (!compact) {
                std::wstring depthTxt = depthVerified ? (depthPlanar ? L"Planar" : (L"3D " + FormatFloat(hdr.parallax, 3))) : L"Turn for 3D";
                const std::wstring thrNote = L"Parallax: " + depthTxt + L"  •  Moire: " + FormatFloat(hdr.moire, 2) + L"  •  Challenge: On";
                g.DrawString(thrNote.c_str(), -1, &fSmall, Gdiplus::PointF(px + cardPad, cy + 69.f * s), &txtMuted);
            }
            cy += hLive + cardGap;
        }

        // Card 4: Identity Match (SFace 128-D)
        if (cy + hMatch <= cardsBottom + 4.f) {
            FillRoundRect(g, cardBg, px, cy, pw, hMatch, 10.f * s);
            DrawRoundRect(g, cardBorder, px, cy, pw, hMatch, 10.f * s);

            g.DrawString(L"IDENTITY MATCH  (SFace 128-D)", -1, &fCardTitle, Gdiplus::PointF(px + cardPad, cy + 8.f * s), &txtMuted);

            Gdiplus::StringFormat rightFmt;
            rightFmt.SetAlignment(Gdiplus::StringAlignmentFar);
            std::wstring badgeTxt = hasRef ? (faceDetected ? (isMatch ? L"MATCH" : L"NO MATCH") : L"READY") : L"NO REF";
            Gdiplus::Color matchCol = !hasRef ? Gdiplus::Color(255, 148, 163, 184)
                                              : (!faceDetected ? Gdiplus::Color(255, 56, 189, 248)
                                                               : (isMatch ? Gdiplus::Color(255, 16, 185, 129) : Gdiplus::Color(255, 244, 63, 94)));
            Gdiplus::SolidBrush matchTxtBrush(matchCol);
            g.DrawString(badgeTxt.c_str(), -1, &fCardTitle,
                         Gdiplus::RectF(px + cardPad, cy + 8.f * s, pw - cardPad * 2.f, 18.f * s), &rightFmt, &matchTxtBrush);

            DrawProgressBar(g, px + cardPad, cy + 29.f * s, pw - cardPad * 2.f, 7.f * s, st->smoothMatch, matchCol, st->settings.threshold);

            std::wstring simLine = L"Similarity: —    L2 Dist: —";
            if (hasEmbedding && hasRef) {
                simLine = L"Similarity: " + FormatFloat(bestSim, 3) + L"    L2 Dist: " + FormatFloat(bestL2, 3);
            }
            g.DrawString(simLine.c_str(), -1, &fBody, Gdiplus::PointF(px + cardPad, cy + (compact ? 44.f : 48.f) * s), &txtPrimary);

            std::wstring refLine;
            if (refEnrolled) {
                refLine = L"Reference: Enrolled (" + std::to_wstring(refs.size()) + L" sample" + (refs.size() == 1 ? L"" : L"s") +
                          L")  •  Thr " + FormatFloat(st->settings.threshold, 3);
            } else if (refPinned) {
                refLine = L"Reference: Pinned face  •  Thr " + FormatFloat(st->settings.threshold, 3);
            } else if (!galleryNotice.empty()) {
                refLine = galleryNotice;
            } else {
                refLine = L"Reference: none loaded  •  Thr " + FormatFloat(st->settings.threshold, 3);
            }
            g.DrawString(refLine.c_str(), -1, &fSmall,
                         Gdiplus::RectF(px + cardPad, cy + (compact ? 66.f : 72.f) * s, pw - cardPad * 2.f, 40.f * s), nullptr, &txtMuted);
            cy += hMatch + cardGap;
        }

        // Card 5: Pipeline Latency
        if (cy + hPipe <= cardsBottom + 4.f) {
            FillRoundRect(g, cardBg, px, cy, pw, hPipe, 10.f * s);
            DrawRoundRect(g, cardBorder, px, cy, pw, hPipe, 10.f * s);
            std::wstring pipeLine = L"Det " + FormatFloat(hdr.detectMs, 1) + L"ms  •  Emb " + FormatFloat(hdr.embedMs, 1) +
                                    L"ms  •  Live " + FormatFloat(hdr.livenessMs, 1) + L"ms  •  Luma " + FormatFloat(hdr.brightness, 0);
            g.DrawString(pipeLine.c_str(), -1, &fSmall, Gdiplus::PointF(px + cardPad, cy + (compact ? 9.f : 12.f) * s), &txtMuted);
        }

        (void)wouldUnlock;
    }

    BitBlt(hdc, 0, 0, cw, ch, memDc, 0, 0, SRCCOPY);
    SelectObject(memDc, oldBmp);
    DeleteObject(memBmp);
    DeleteDC(memDc);
}

void DrawDarkButton(const DRAWITEMSTRUCT* dis) {
    if (!dis) {
        return;
    }
    const RECT rc = dis->rcItem;
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) {
        return;
    }
    const bool disabled = (dis->itemState & ODS_DISABLED) != 0;
    const bool pressed = (dis->itemState & ODS_SELECTED) != 0;
    const bool focused = (dis->itemState & ODS_FOCUS) != 0;
    const bool primary = (dis->CtlID == IDC_BTN_LOAD_ENROLLED || dis->CtlID == IDC_BTN_PIN_REF);

    Gdiplus::Graphics g(dis->hDC);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);

    Gdiplus::SolidBrush outerBg(Gdiplus::Color(255, 11, 17, 30));
    g.FillRectangle(&outerBg, rc.left, rc.top, w, h);

    Gdiplus::Color fillCol(255, 25, 37, 60);
    Gdiplus::Color borderCol(255, 48, 66, 100);
    Gdiplus::Color textCol(255, 241, 245, 249);
    if (disabled) {
        fillCol = Gdiplus::Color(255, 18, 25, 40);
        borderCol = Gdiplus::Color(255, 30, 41, 59);
        textCol = Gdiplus::Color(255, 100, 116, 139);
    } else if (primary) {
        fillCol = pressed ? Gdiplus::Color(255, 14, 116, 144) : Gdiplus::Color(255, 20, 72, 110);
        borderCol = Gdiplus::Color(255, 56, 189, 248);
    } else if (pressed) {
        fillCol = Gdiplus::Color(255, 36, 52, 82);
    }

    Gdiplus::SolidBrush fillBrush(fillCol);
    FillRoundRect(g, fillBrush, static_cast<float>(rc.left) + 0.5f, static_cast<float>(rc.top) + 0.5f,
                  static_cast<float>(w) - 1.f, static_cast<float>(h) - 1.f, 7.f);
    Gdiplus::Pen borderPen(focused ? Gdiplus::Color(255, 125, 211, 252) : borderCol, 1.1f);
    DrawRoundRect(g, borderPen, static_cast<float>(rc.left) + 0.5f, static_cast<float>(rc.top) + 0.5f,
                  static_cast<float>(w) - 1.f, static_cast<float>(h) - 1.f, 7.f);

    wchar_t text[128]{};
    GetWindowTextW(dis->hwndItem, text, 128);
    const Gdiplus::FontFamily ff(L"Segoe UI");
    const UINT dpi = GetDpiForWindow(dis->hwndItem);
    const float fontPx = 11.5f * (static_cast<float>(dpi == 0 ? 96 : dpi) / 96.f);
    const Gdiplus::Font font(&ff, fontPx, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
    Gdiplus::StringFormat fmt;
    fmt.SetAlignment(Gdiplus::StringAlignmentCenter);
    fmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    fmt.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
    fmt.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
    Gdiplus::SolidBrush txtBrush(textCol);
    g.DrawString(text, -1, &font, Gdiplus::RectF(static_cast<float>(rc.left + 4), static_cast<float>(rc.top),
                                                 static_cast<float>(w - 8), static_cast<float>(h)),
                 &fmt, &txtBrush);
}

void TryLoadGalleryDirect(LiveState* st) {
    if (st->user.sid.empty()) {
        return;
    }
    const auto entries = facelogon::win::LoadGallery(std::vector<std::wstring>{st->user.sid});
    if (!entries.empty()) {
        std::lock_guard<std::mutex> lock(st->dataMutex);
        st->refEmbeddings.clear();
        for (const auto& e : entries) {
            st->refEmbeddings.push_back(e.embedding);
        }
        st->refIsEnrolled = true;
        st->refIsPinned = false;
        st->galleryNotice.clear();
    }
}

void StartLoadGalleryElevated(LiveState* st) {
    {
        std::lock_guard<std::mutex> lock(st->dataMutex);
        if (st->loadingGallery) {
            return;
        }
        st->loadingGallery = true;
        st->galleryNotice = L"Requesting administrator approval...";
    }
    UpdateButtonLabels(st);
    InvalidateRect(st->hwnd, nullptr, FALSE);

    const auto account = st->user;
    HWND hwnd = st->hwnd;
    std::thread([st, account, hwnd] {
        std::vector<std::vector<float>> embeddings;
        const ActionResult res = RunLoadEnrolledGallery(account, &embeddings);
        if (IsWindow(hwnd)) {
            {
                std::lock_guard<std::mutex> lock(st->dataMutex);
                st->loadingGallery = false;
                if (res.ok && !embeddings.empty()) {
                    st->refEmbeddings = std::move(embeddings);
                    st->refIsEnrolled = true;
                    st->refIsPinned = false;
                    st->galleryNotice.clear();
                } else {
                    st->galleryNotice = res.message.empty() ? L"Could not load enrolled face." : res.message;
                }
            }
            PostMessageW(hwnd, WM_LIVE_GALLERY_DONE, 0, 0);
        }
    }).detach();
}

LRESULT CALLBACK LiveMapWndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    auto* st = reinterpret_cast<LiveState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lparam);
            st = static_cast<LiveState*>(cs->lpCreateParams);
            st->hwnd = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));

            auto makeBtn = [&](const wchar_t* label, int id) {
                return CreateWindowExW(0, L"BUTTON", label, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                                       0, 0, 100, 32, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                       cs->hInstance, nullptr);
            };
            st->btnLoadEnrolled = makeBtn(L"Load Enrolled", IDC_BTN_LOAD_ENROLLED);
            st->btnPinRef = makeBtn(L"Pin Current Face", IDC_BTN_PIN_REF);
            st->btnPause = makeBtn(L"Pause", IDC_BTN_PAUSE);
            st->btnMirror = makeBtn(L"Mirror: On", IDC_BTN_MIRROR);
            st->btnClose = makeBtn(L"Close", IDC_BTN_CLOSE);

            TryLoadGalleryDirect(st);
            LayoutWindow(st);
            UpdateButtonLabels(st);
            SetTimer(hwnd, kTimerAnim, 33, nullptr);
            StartHelperStream(st);
            return 0;
        }
        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lparam);
            const UINT dpi = GetDpiForWindow(hwnd);
            RECT r{0, 0, ScaleDpi(hwnd, kMinClientW), ScaleDpi(hwnd, kMinClientH)};
            AdjustWindowRectExForDpi(&r, kLiveStyle, FALSE, 0, dpi == 0 ? 96 : dpi);
            mmi->ptMinTrackSize.x = r.right - r.left;
            mmi->ptMinTrackSize.y = r.bottom - r.top;
            return 0;
        }
        case WM_SIZE:
            LayoutWindow(st);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_DPICHANGED: {
            const auto* suggested = reinterpret_cast<const RECT*>(lparam);
            SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                         suggested->right - suggested->left, suggested->bottom - suggested->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            LayoutWindow(st);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_TIMER:
            if (wparam == kTimerAnim) {
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        case WM_LIVE_FRAME:
        case WM_LIVE_STATUS:
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_LIVE_GALLERY_DONE:
            UpdateButtonLabels(st);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_DRAWITEM:
            DrawDarkButton(reinterpret_cast<const DRAWITEMSTRUCT*>(lparam));
            return TRUE;
        case WM_COMMAND: {
            const int id = LOWORD(wparam);
            if (id == IDC_BTN_CLOSE) {
                DestroyWindow(hwnd);
                return 0;
            }
            if (id == IDC_BTN_PAUSE) {
                st->paused.store(!st->paused.load());
                UpdateButtonLabels(st);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (id == IDC_BTN_MIRROR) {
                st->mirror = !st->mirror;
                UpdateButtonLabels(st);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (id == IDC_BTN_PIN_REF) {
                {
                    std::lock_guard<std::mutex> lock(st->dataMutex);
                    if (st->refIsPinned) {
                        st->refEmbeddings.clear();
                        st->refIsPinned = false;
                        st->refIsEnrolled = false;
                    } else if (st->hasFrame && ((st->latest.flags & facelogon::win::kLiveFlagHasEmbedding) != 0)) {
                        st->refEmbeddings.clear();
                        st->refEmbeddings.emplace_back(st->latest.embedding,
                                                       st->latest.embedding + facelogon::kDefaultEmbeddingDim);
                        st->refIsPinned = true;
                        st->refIsEnrolled = false;
                        st->galleryNotice.clear();
                    } else {
                        st->galleryNotice = L"Wait for a face to be detected before pinning.";
                    }
                }
                UpdateButtonLabels(st);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (id == IDC_BTN_LOAD_ENROLLED) {
                StartLoadGalleryElevated(st);
                return 0;
            }
            return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hwnd, &ps);
            PaintLiveWindow(st, hdc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            KillTimer(hwnd, kTimerAnim);
            StopHelperStream(st);
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
}

void FitLiveWindow(HWND hwnd) {
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &info)) {
        return;
    }
    const RECT work = info.rcWork;
    const int workW = work.right - work.left;
    const int workH = work.bottom - work.top;
    const UINT dpi = GetDpiForWindow(hwnd);
    RECT r{0, 0, ScaleDpi(hwnd, kStartClientW), ScaleDpi(hwnd, kStartClientH)};
    AdjustWindowRectExForDpi(&r, kLiveStyle, FALSE, 0, dpi == 0 ? 96 : dpi);
    const int width = std::min(static_cast<int>(r.right - r.left), workW);
    const int height = std::min(static_cast<int>(r.bottom - r.top), workH);
    SetWindowPos(hwnd, nullptr, work.left + (workW - width) / 2, work.top + (workH - height) / 2,
                 width, height, SWP_NOZORDER | SWP_NOACTIVATE);
}

}  // namespace

int RunLiveFaceMapWindow(HINSTANCE instance, HWND parent, const facelogon::win::AccountInfo& user) {
    Gdiplus::GdiplusStartupInput gdiInput;
    ULONG_PTR gdiToken = 0;
    const bool gdiOk = (Gdiplus::GdiplusStartup(&gdiToken, &gdiInput, nullptr) == Gdiplus::Ok);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = LiveMapWndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_APP));
    wc.hIconSm = wc.hIcon;
    wc.lpszClassName = kLiveClassName;
    wc.hbrBackground = nullptr;
    RegisterClassExW(&wc);

    LiveState state;
    state.parent = parent;
    state.user = user;
    state.settings = facelogon::win::LoadSettings();
    state.accountEnrolledMarker = !user.sid.empty() && facelogon::win::IsEnrolledMarker(user.sid);

    if (parent != nullptr) {
        EnableWindow(parent, FALSE);
    }

    HWND hwnd = CreateWindowExW(0, kLiveClassName, L"FaceLogon — Live Face Map", kLiveStyle,
                                CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
                                parent, nullptr, instance, &state);
    if (hwnd != nullptr) {
        FitLiveWindow(hwnd);
        ShowWindow(hwnd, SW_SHOW);
        UpdateWindow(hwnd);

        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (parent != nullptr) {
        EnableWindow(parent, TRUE);
        SetForegroundWindow(parent);
    }

    if (gdiOk) {
        Gdiplus::GdiplusShutdown(gdiToken);
    }
    return 0;
}

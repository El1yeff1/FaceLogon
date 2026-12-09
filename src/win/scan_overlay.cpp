#include "win/scan_overlay.hpp"

#include "facelogon/core.hpp"
#include "win/system.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <vector>

#include <objidl.h>
namespace Gdiplus {
using std::max;
using std::min;
}  // namespace Gdiplus
#include <gdiplus.h>

namespace facelogon::win {

namespace {

enum Command { kStart = 1, kFinish = 2, kHide = 3 };

constexpr wchar_t kClassName[] = L"FaceLogonScanOverlay";
constexpr float kPi = 3.14159265358979323846f;

// Panel size in device independent pixels.
constexpr float kPanelWidth = 128.f;
constexpr float kPanelHeight = 112.f;
constexpr float kPanelRadius = 38.f;
constexpr float kTopMargin = 10.f;

}  // namespace

struct OverlayShared {
    std::mutex mutex;
    std::vector<std::pair<int, int>> commands;
    HANDLE wake = nullptr;
    HANDLE hidden = nullptr;
    std::atomic<bool> quit{false};
    DWORD ownerThread = 0;

    ~OverlayShared() {
        if (wake != nullptr) {
            CloseHandle(wake);
        }
        if (hidden != nullptr) {
            CloseHandle(hidden);
        }
    }
};

namespace {

struct ThreadStart {
    std::shared_ptr<OverlayShared> shared;
    HMODULE module = nullptr;
};

std::int64_t NowMs() {
    return static_cast<std::int64_t>(GetTickCount64());
}

void UsePerMonitorDpi() {
    using SetContext = DPI_AWARENESS_CONTEXT(WINAPI*)(DPI_AWARENESS_CONTEXT);
    HMODULE user = GetModuleHandleW(L"user32.dll");
    if (user == nullptr) {
        return;
    }
    auto set = reinterpret_cast<SetContext>(reinterpret_cast<void*>(GetProcAddress(user, "SetThreadDpiAwarenessContext")));
    if (set != nullptr) {
        set(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    }
}

UINT MonitorDpi(HMONITOR monitor) {
    using GetDpi = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    UINT dpi = 0;
    HMODULE shcore = LoadLibraryExW(L"shcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (shcore != nullptr) {
        auto get = reinterpret_cast<GetDpi>(reinterpret_cast<void*>(GetProcAddress(shcore, "GetDpiForMonitor")));
        UINT x = 0;
        UINT y = 0;
        if (get != nullptr && SUCCEEDED(get(monitor, 0, &x, &y))) {
            dpi = x;
        }
        FreeLibrary(shcore);
    }
    if (dpi == 0) {
        HDC screen = GetDC(nullptr);
        if (screen != nullptr) {
            dpi = static_cast<UINT>(GetDeviceCaps(screen, LOGPIXELSX));
            ReleaseDC(nullptr, screen);
        }
    }
    return dpi >= 48 && dpi <= 960 ? dpi : 96;
}

LRESULT CALLBACK OverlayProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
        case WM_NCHITTEST:
            return HTTRANSPARENT;
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_ERASEBKGND:
            return 1;
        default:
            return DefWindowProcW(hwnd, message, wparam, lparam);
    }
}

Gdiplus::Color Rgba(float alpha, BYTE r, BYTE g, BYTE b) {
    const float a = alpha < 0.f ? 0.f : (alpha > 1.f ? 1.f : alpha);
    return Gdiplus::Color(static_cast<BYTE>(a * 255.f + 0.5f), r, g, b);
}

void AddRoundRect(Gdiplus::GraphicsPath* path, float x, float y, float w, float h, float r) {
    const float d = r * 2.f;
    path->AddArc(x, y, d, d, 180.f, 90.f);
    path->AddArc(x + w - d, y, d, d, 270.f, 90.f);
    path->AddArc(x + w - d, y + h - d, d, d, 0.f, 90.f);
    path->AddArc(x, y + h - d, d, d, 90.f, 90.f);
    path->CloseFigure();
}

// Draws the first share (0..1) of a polyline, so strokes can be drawn in.
void DrawPartial(Gdiplus::Graphics* g, Gdiplus::Pen* pen, const std::vector<Gdiplus::PointF>& points, float share) {
    if (points.size() < 2 || share <= 0.f) {
        return;
    }
    float total = 0.f;
    for (std::size_t i = 1; i < points.size(); ++i) {
        total += std::hypot(points[i].X - points[i - 1].X, points[i].Y - points[i - 1].Y);
    }
    float left = total * (share > 1.f ? 1.f : share);
    std::vector<Gdiplus::PointF> out{points[0]};
    for (std::size_t i = 1; i < points.size() && left > 0.f; ++i) {
        const float len = std::hypot(points[i].X - points[i - 1].X, points[i].Y - points[i - 1].Y);
        if (len <= left) {
            out.push_back(points[i]);
            left -= len;
        } else {
            const float t = len > 0.f ? left / len : 0.f;
            out.emplace_back(points[i - 1].X + (points[i].X - points[i - 1].X) * t,
                             points[i - 1].Y + (points[i].Y - points[i - 1].Y) * t);
            left = 0.f;
        }
    }
    if (out.size() >= 2) {
        g->DrawLines(pen, out.data(), static_cast<INT>(out.size()));
    }
}

class Renderer {
public:
    ~Renderer() { Release(); }

    bool Prepare(HWND hwnd) {
        HMONITOR monitor = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (monitor == nullptr || !GetMonitorInfoW(monitor, &info)) {
            return false;
        }
        scale_ = static_cast<float>(MonitorDpi(monitor)) / 96.f;
        const int width = static_cast<int>(std::ceil(kPanelWidth * 1.4f * scale_));
        const int height = static_cast<int>(std::ceil((kPanelHeight + kTopMargin + 6.f) * scale_));
        const int monitorWidth = info.rcMonitor.right - info.rcMonitor.left;
        origin_.x = info.rcMonitor.left + (monitorWidth - width) / 2;
        origin_.y = info.rcMonitor.top;
        if (width == width_ && height == height_ && bits_ != nullptr) {
            return true;
        }
        Release();
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(bmi.bmiHeader);
        bmi.bmiHeader.biWidth = width;
        bmi.bmiHeader.biHeight = -height;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        HDC screen = GetDC(hwnd);
        dc_ = CreateCompatibleDC(screen);
        bitmap_ = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &bits_, nullptr, 0);
        ReleaseDC(hwnd, screen);
        if (dc_ == nullptr || bitmap_ == nullptr || bits_ == nullptr) {
            Release();
            return false;
        }
        old_ = SelectObject(dc_, bitmap_);
        width_ = width;
        height_ = height;
        return true;
    }

    bool Draw(HWND hwnd, const OverlayFrame& frame) {
        if (bits_ == nullptr) {
            return false;
        }
        std::fill_n(static_cast<std::uint32_t*>(bits_), static_cast<std::size_t>(width_) * height_, 0u);
        {
            Gdiplus::Bitmap surface(width_, height_, width_ * 4, PixelFormat32bppPARGB, static_cast<BYTE*>(bits_));
            Gdiplus::Graphics g(&surface);
            g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
            g.SetCompositingQuality(Gdiplus::CompositingQualityHighQuality);
            g.ScaleTransform(scale_, scale_);
            Paint(&g, frame);
        }
        POINT source{0, 0};
        SIZE size{width_, height_};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        HDC screen = GetDC(nullptr);
        const BOOL ok = UpdateLayeredWindow(hwnd, screen, &origin_, &size, dc_, &source, 0, &blend, ULW_ALPHA);
        ReleaseDC(nullptr, screen);
        return ok != FALSE;
    }

private:
    void Paint(Gdiplus::Graphics* g, const OverlayFrame& frame) {
        const float areaWidth = static_cast<float>(width_) / scale_;
        const float alpha = std::min(1.f, frame.slide * 1.6f);
        const float x = (areaWidth - kPanelWidth) / 2.f + frame.shake * kPanelWidth;
        const float y = -kPanelHeight + (kPanelHeight + kTopMargin) * frame.slide;

        Gdiplus::GraphicsPath panel;
        AddRoundRect(&panel, x, y, kPanelWidth, kPanelHeight, kPanelRadius);
        Gdiplus::SolidBrush fill(Rgba(0.92f * alpha, 8, 8, 10));
        g->FillPath(&fill, &panel);
        Gdiplus::Pen edge(Rgba(0.10f * alpha, 255, 255, 255), 1.f);
        g->DrawPath(&edge, &panel);

        const float cx = x + kPanelWidth / 2.f;
        const float cy = y + kPanelHeight / 2.f;
        const float scanAlpha = alpha * (1.f - frame.morph);
        if (frame.glyph == OverlayGlyph::Scan || scanAlpha > 0.01f) {
            PaintScan(g, frame, cx, cy, frame.glyph == OverlayGlyph::Scan ? alpha : scanAlpha);
        }
        if (frame.glyph != OverlayGlyph::Scan) {
            PaintResult(g, frame, cx, cy, alpha * std::min(1.f, frame.morph * 1.5f));
        }
    }

    void PaintScan(Gdiplus::Graphics* g, const OverlayFrame& frame, float cx, float cy, float alpha) {
        // Ring of ticks with a bright head running around it.
        const int ticks = 32;
        for (int i = 0; i < ticks; ++i) {
            const float angle = 360.f * static_cast<float>(i) / ticks;
            float behind = std::fmod(frame.spin - angle + 720.f, 360.f);
            const float glow = std::max(0.f, 1.f - behind / 150.f);
            const float level = 0.16f + 0.84f * glow * glow;
            const float rad = (angle - 90.f) * kPi / 180.f;
            const float inner = 39.f;
            const float outer = 45.f + 2.f * glow;
            Gdiplus::Pen tick(Rgba(alpha * level, 255, 255, 255), 2.4f);
            tick.SetStartCap(Gdiplus::LineCapRound);
            tick.SetEndCap(Gdiplus::LineCapRound);
            g->DrawLine(&tick, cx + inner * std::cos(rad), cy + inner * std::sin(rad), cx + outer * std::cos(rad),
                        cy + outer * std::sin(rad));
        }

        // Face glyph: four corner brackets, eyes, nose and a smile.
        const float s = 1.f + 0.05f * frame.pulse;
        const float half = 19.f * s;
        const float arm = 7.f * s;
        Gdiplus::Pen line(Rgba(alpha * (0.78f + 0.22f * frame.pulse), 255, 255, 255), 2.6f);
        line.SetStartCap(Gdiplus::LineCapRound);
        line.SetEndCap(Gdiplus::LineCapRound);
        line.SetLineJoin(Gdiplus::LineJoinRound);
        for (int sx = -1; sx <= 1; sx += 2) {
            for (int sy = -1; sy <= 1; sy += 2) {
                const float ex = cx + sx * half;
                const float ey = cy + sy * half;
                Gdiplus::PointF bracket[] = {{ex, ey - sy * arm}, {ex, ey}, {ex - sx * arm, ey}};
                g->DrawLines(&line, bracket, 3);
            }
        }
        g->DrawLine(&line, cx - 7.f * s, cy - 7.f * s, cx - 7.f * s, cy - 2.f * s);
        g->DrawLine(&line, cx + 7.f * s, cy - 7.f * s, cx + 7.f * s, cy - 2.f * s);
        Gdiplus::PointF nose[] = {{cx + 0.5f * s, cy - 6.f * s}, {cx + 0.5f * s, cy + 3.f * s}, {cx - 2.5f * s, cy + 3.f * s}};
        g->DrawLines(&line, nose, 3);
        g->DrawArc(&line, cx - 8.f * s, cy - 3.f * s, 16.f * s, 11.f * s, 30.f, 120.f);
    }

    void PaintResult(Gdiplus::Graphics* g, const OverlayFrame& frame, float cx, float cy, float alpha) {
        const bool success = frame.glyph == OverlayGlyph::Success;
        const Gdiplus::Color color = success ? Rgba(alpha, 48, 209, 88) : Rgba(alpha, 255, 69, 58);
        Gdiplus::Pen ring(color, 3.4f);
        ring.SetStartCap(Gdiplus::LineCapRound);
        ring.SetEndCap(Gdiplus::LineCapRound);
        const float r = 30.f;
        const float sweep = 360.f * std::min(1.f, frame.morph * 1.15f);
        if (sweep > 0.5f) {
            g->DrawArc(&ring, cx - r, cy - r, 2.f * r, 2.f * r, -90.f, sweep);
        }
        Gdiplus::Pen mark(color, 4.f);
        mark.SetStartCap(Gdiplus::LineCapRound);
        mark.SetEndCap(Gdiplus::LineCapRound);
        mark.SetLineJoin(Gdiplus::LineJoinRound);
        const float drawn = std::max(0.f, (frame.morph - 0.25f) / 0.75f);
        if (success) {
            DrawPartial(g, &mark, {{cx - 12.f, cy + 1.f}, {cx - 4.f, cy + 9.f}, {cx + 13.f, cy - 9.f}}, drawn);
        } else {
            DrawPartial(g, &mark, {{cx - 10.f, cy - 10.f}, {cx + 10.f, cy + 10.f}}, drawn * 2.f);
            DrawPartial(g, &mark, {{cx + 10.f, cy - 10.f}, {cx - 10.f, cy + 10.f}}, drawn * 2.f - 1.f);
        }
    }

    void Release() {
        if (dc_ != nullptr) {
            if (old_ != nullptr) {
                SelectObject(dc_, old_);
            }
            DeleteDC(dc_);
        }
        if (bitmap_ != nullptr) {
            DeleteObject(bitmap_);
        }
        dc_ = nullptr;
        bitmap_ = nullptr;
        old_ = nullptr;
        bits_ = nullptr;
        width_ = 0;
        height_ = 0;
    }

    HDC dc_ = nullptr;
    HBITMAP bitmap_ = nullptr;
    HGDIOBJ old_ = nullptr;
    void* bits_ = nullptr;
    int width_ = 0;
    int height_ = 0;
    float scale_ = 1.f;
    POINT origin_{0, 0};
};

using DwmFlushFn = HRESULT(WINAPI*)();

void WaitForFrame(HANDLE wake, bool animating, DwmFlushFn flush) {
    if (!animating) {
        // Nothing runs while the indicator is hidden.
        MsgWaitForMultipleObjects(1, &wake, FALSE, INFINITE, QS_ALLINPUT);
        return;
    }
    // Pace frames to the display refresh where the compositor allows it,
    // otherwise sleep about one 60 Hz frame. New commands wake the loop.
    if (MsgWaitForMultipleObjects(1, &wake, FALSE, 0, QS_ALLINPUT) != WAIT_TIMEOUT) {
        return;
    }
    if (flush == nullptr || FAILED(flush())) {
        MsgWaitForMultipleObjects(1, &wake, FALSE, 15, QS_ALLINPUT);
    }
}

void RunOverlay(OverlayShared& shared) {
    // Use the same desktop as the thread that asked for the indicator, which
    // on the sign-in screen is the Winlogon desktop.
    if (shared.ownerThread != 0) {
        HDESK desk = GetThreadDesktop(shared.ownerThread);
        if (desk != nullptr && desk != GetThreadDesktop(GetCurrentThreadId())) {
            SetThreadDesktop(desk);
        }
    }
    UsePerMonitorDpi();

    Gdiplus::GdiplusStartupInput input;
    ULONG_PTR token = 0;
    if (Gdiplus::GdiplusStartup(&token, &input, nullptr) != Gdiplus::Ok) {
        LogLine(L"overlay", L"graphics startup failed");
        return;
    }

    HINSTANCE instance = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&OverlayProc), &instance);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = OverlayProc;
    wc.hInstance = instance;
    wc.lpszClassName = kClassName;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    const ATOM atom = RegisterClassExW(&wc);
    if (atom == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        LogLine(L"overlay", L"window class failed " + std::to_wstring(GetLastError()));
        Gdiplus::GdiplusShutdown(token);
        return;
    }
    HWND hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                kClassName, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, instance, nullptr);
    if (hwnd == nullptr) {
        LogLine(L"overlay", L"window failed " + std::to_wstring(GetLastError()));
        if (atom != 0) {
            UnregisterClassW(kClassName, instance);
        }
        Gdiplus::GdiplusShutdown(token);
        return;
    }

    HMODULE dwm = LoadLibraryExW(L"dwmapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto flush =
        dwm != nullptr ? reinterpret_cast<DwmFlushFn>(reinterpret_cast<void*>(GetProcAddress(dwm, "DwmFlush"))) : nullptr;
    {
        Renderer renderer;
        OverlayTiming timing;
        ScanAnimation animation(timing);
        bool shown = false;
        bool drawFailed = false;
        std::int64_t lastTopmost = 0;
        while (!shared.quit.load()) {
            std::vector<std::pair<int, int>> commands;
            {
                std::lock_guard<std::mutex> lock(shared.mutex);
                commands.swap(shared.commands);
            }
            for (const auto& command : commands) {
                const std::int64_t now = NowMs();
                if (command.first == kStart) {
                    timing.maxScanMs = command.second;
                    if (!animation.active()) {
                        animation = ScanAnimation(timing);
                    }
                    if (!renderer.Prepare(hwnd)) {
                        LogLine(L"overlay", L"drawing surface failed");
                        continue;
                    }
                    drawFailed = false;
                    animation.start(now);
                } else if (command.first == kFinish) {
                    animation.finish(command.second != 0, now);
                } else if (command.first == kHide) {
                    animation.hide(now);
                }
            }

            const std::int64_t now = NowMs();
            const OverlayFrame frame = animation.frame(now);
            if (frame.visible && !drawFailed) {
                if (!renderer.Draw(hwnd, frame)) {
                    drawFailed = true;
                    LogLine(L"overlay", L"update failed " + std::to_wstring(GetLastError()));
                }
                if (!shown) {
                    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
                    shown = true;
                }
                if (now - lastTopmost > 500) {
                    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
                    lastTopmost = now;
                }
            } else {
                if (shown) {
                    ShowWindow(hwnd, SW_HIDE);
                    shown = false;
                }
                animation.reset();
                std::lock_guard<std::mutex> lock(shared.mutex);
                if (shared.commands.empty()) {
                    SetEvent(shared.hidden);
                }
            }

            WaitForFrame(shared.wake, animation.active(), flush);
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
    }
    DestroyWindow(hwnd);
    UnregisterClassW(kClassName, instance);
    if (dwm != nullptr) {
        FreeLibrary(dwm);
    }
    Gdiplus::GdiplusShutdown(token);
}

DWORD WINAPI OverlayThread(LPVOID parameter) {
    ThreadStart* start = static_cast<ThreadStart*>(parameter);
    HMODULE module = start->module;
    try {
        std::shared_ptr<OverlayShared> shared = start->shared;
        delete start;
        start = nullptr;
        RunOverlay(*shared);
        SetEvent(shared->hidden);
    } catch (...) {
        delete start;
        LogLine(L"overlay", L"stopped after an error");
    }
    // Holding a reference to this module keeps the code loaded until the
    // thread is out of it, even if the sign-in screen releases the DLL.
    if (module != nullptr) {
        FreeLibraryAndExitThread(module, 0);
    }
    return 0;
}

}  // namespace

ScanOverlay::ScanOverlay() = default;

ScanOverlay::~ScanOverlay() {
    Shutdown();
}

bool ScanOverlay::EnsureThread() {
    if (thread_ != nullptr) {
        if (WaitForSingleObject(thread_, 0) == WAIT_TIMEOUT) {
            return true;
        }
        CloseHandle(thread_);
        thread_ = nullptr;
    }
    try {
        auto shared = std::make_shared<OverlayShared>();
        shared->wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        shared->hidden = CreateEventW(nullptr, TRUE, TRUE, nullptr);
        shared->ownerThread = GetCurrentThreadId();
        if (shared->wake == nullptr || shared->hidden == nullptr) {
            return false;
        }
        HMODULE module = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&OverlayThread),
                                &module)) {
            return false;
        }
        auto* start = new ThreadStart{shared, module};
        HANDLE thread = CreateThread(nullptr, 0, OverlayThread, start, 0, nullptr);
        if (thread == nullptr) {
            delete start;
            FreeLibrary(module);
            LogLine(L"overlay", L"thread failed " + std::to_wstring(GetLastError()));
            return false;
        }
        shared_ = shared;
        thread_ = thread;
        return true;
    } catch (...) {
        return false;
    }
}

void ScanOverlay::Post(int command, int value) {
    if (!shared_) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(shared_->mutex);
        shared_->commands.emplace_back(command, value);
        ResetEvent(shared_->hidden);
    }
    SetEvent(shared_->wake);
}

void ScanOverlay::Start(int maxScanMs) {
    try {
        if (!EnsureThread()) {
            return;
        }
        Post(kStart, maxScanMs);
    } catch (...) {
    }
}

void ScanOverlay::Finish(bool success) {
    try {
        Post(kFinish, success ? 1 : 0);
    } catch (...) {
    }
}

void ScanOverlay::Hide() {
    try {
        Post(kHide, 0);
    } catch (...) {
    }
}

bool ScanOverlay::WaitUntilHidden(DWORD timeoutMs) {
    if (!shared_ || thread_ == nullptr) {
        return true;
    }
    HANDLE handles[2] = {shared_->hidden, thread_};
    return WaitForMultipleObjects(2, handles, FALSE, timeoutMs) != WAIT_TIMEOUT;
}

void ScanOverlay::Shutdown(DWORD waitMs) {
    if (shared_) {
        shared_->quit.store(true);
        SetEvent(shared_->wake);
    }
    if (thread_ != nullptr) {
        // If the thread does not end in time it ends on its own a moment
        // later; it keeps its own reference to the shared state and module.
        WaitForSingleObject(thread_, waitMs);
        CloseHandle(thread_);
        thread_ = nullptr;
    }
    shared_.reset();
}

}  // namespace facelogon::win

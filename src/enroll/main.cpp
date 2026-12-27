#include "enroll/actions.hpp"
#include "enroll/live_map.hpp"
#include "enroll/resource.h"

#include "facelogon_version.h"
#include "win/protect.hpp"
#include "win/system.hpp"

#include <algorithm>
#include <atomic>
#include <commctrl.h>
#include <memory>
#include <shellapi.h>
#include <string>
#include <thread>
#include <vector>

namespace {

HINSTANCE g_instance = nullptr;

constexpr int IDC_ACCOUNT = 100;
constexpr int IDC_FACE = 101;
constexpr int IDC_GLOBAL = 102;
constexpr int IDC_PASSWORD = 103;
constexpr int IDC_SHOW = 104;
constexpr int IDC_ENROLL = 105;
constexpr int IDC_TEST = 106;
constexpr int IDC_UPDATE = 107;
constexpr int IDC_TOGGLE = 108;
constexpr int IDC_LOG = 109;
constexpr int IDC_PASSWORD_LABEL = 110;
constexpr int IDC_LOG_LABEL = 111;
constexpr int IDC_ADD_SAMPLE = 112;
constexpr int IDC_CLEAR_SAMPLES = 113;
constexpr int IDC_LIVE_MAP = 114;

// Layout sizes at 96 DPI. Everything is scaled to the window's DPI.
constexpr int kMinClientW = 420;
constexpr int kMinClientH = 500;
constexpr int kStartClientW = 620;
constexpr int kStartClientH = 620;
constexpr DWORD kWindowStyle = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
constexpr UINT WM_APP_DONE = WM_APP + 1;
constexpr UINT WM_APP_PROGRESS = WM_APP + 2;

struct Ui {
    HWND window = nullptr;
    HWND account = nullptr;
    HWND face = nullptr;
    HWND global = nullptr;
    HWND password = nullptr;
    HWND show = nullptr;
    HWND enroll = nullptr;
    HWND test = nullptr;
    HWND update = nullptr;
    HWND addSample = nullptr;
    HWND clearSamples = nullptr;
    HWND toggle = nullptr;
    HWND liveMap = nullptr;
    HWND log = nullptr;
    HFONT font = nullptr;
    HFONT titleFont = nullptr;
    HBRUSH background = nullptr;
    HBRUSH header = nullptr;
    facelogon::win::AccountInfo user;
    std::wstring logText;
    bool busy = false;
    std::shared_ptr<std::atomic<bool>> cancel = std::make_shared<std::atomic<bool>>(false);
};

int Scale(HWND window, int value) {
    const UINT dpi = GetDpiForWindow(window);
    return MulDiv(value, static_cast<int>(dpi == 0 ? 96 : dpi), 96);
}

void AppendLog(Ui* ui, const std::wstring& line) {
    if (!ui->logText.empty()) {
        ui->logText += L"\r\n";
    }
    ui->logText += line;
    SetWindowTextW(ui->log, ui->logText.c_str());
    SendMessageW(ui->log, EM_SETSEL, ui->logText.size(), ui->logText.size());
    SendMessageW(ui->log, EM_SCROLLCARET, 0, 0);
}

void SetBusy(Ui* ui, bool busy) {
    ui->busy = busy;
    EnableWindow(ui->enroll, !busy);
    EnableWindow(ui->test, !busy);
    EnableWindow(ui->update, !busy);
    EnableWindow(ui->addSample, !busy);
    EnableWindow(ui->clearSamples, !busy);
    EnableWindow(ui->toggle, !busy);
    EnableWindow(ui->liveMap, !busy);
    EnableWindow(ui->password, !busy);
}

std::wstring PasswordText(Ui* ui) {
    const int length = GetWindowTextLengthW(ui->password);
    std::wstring text(static_cast<std::size_t>(length), L'\0');
    if (length > 0) {
        GetWindowTextW(ui->password, text.data(), length + 1);
    }
    return text;
}

void ClearPassword(Ui* ui) {
    SetWindowTextW(ui->password, L"");
}

void Refresh(Ui* ui) {
    if (ui->user.qualified.empty()) {
        SetWindowTextW(ui->account, L"Account: unavailable");
    } else {
        SetWindowTextW(ui->account, (L"Account: " + ui->user.qualified).c_str());
    }
    const bool enrolled = !ui->user.sid.empty() && facelogon::win::IsEnrolledMarker(ui->user.sid);
    if (enrolled) {
        const int samples = facelogon::win::EnrolledSampleCount(ui->user.sid);
        const std::wstring text = L"Face: enrolled, " + std::to_wstring(samples) + L" of " +
                                  std::to_wstring(facelogon::kMaxFaceSamples) + L" samples";
        SetWindowTextW(ui->face, text.c_str());
    } else {
        SetWindowTextW(ui->face, L"Face: not enrolled");
    }
    const bool enabled = facelogon::win::LoadSettings().enabled && !facelogon::win::IsDisabledByFile();
    SetWindowTextW(ui->global, enabled ? L"Face unlock: enabled on this PC" : L"Face unlock: disabled on this PC");
    SetWindowTextW(ui->toggle, enabled ? L"Disable face unlock" : L"Enable face unlock");
}

void Layout(Ui* ui) {
    HWND w = ui->window;
    RECT client{};
    GetClientRect(w, &client);
    const int pad = Scale(w, 20);
    const int gap = Scale(w, 12);
    const int width = std::max(Scale(w, 200), static_cast<int>(client.right) - pad * 2);
    int y = Scale(w, 78);
    auto place = [](HWND control, int x, int top, int cw, int ch) {
        if (control != nullptr) {
            SetWindowPos(control, nullptr, x, top, cw, ch, SWP_NOZORDER | SWP_NOACTIVATE);
        }
    };
    const int line = Scale(w, 22);
    place(ui->account, pad, y, width, line);
    y += Scale(w, 26);
    place(ui->face, pad, y, width, line);
    y += Scale(w, 26);
    place(ui->global, pad, y, width, line);
    y += Scale(w, 36);
    place(GetDlgItem(w, IDC_PASSWORD_LABEL), pad, y, width, Scale(w, 20));
    y += Scale(w, 24);
    const int editH = Scale(w, 28);
    const int showW = std::min(Scale(w, 148), width / 3);
    place(ui->password, pad, y, width - showW - gap, editH);
    place(ui->show, pad + width - showW, y, showW, editH);
    y += Scale(w, 40);

    // Action buttons flow into as many columns as fit, up to three.
    const HWND buttons[] = {ui->enroll, ui->addSample, ui->test, ui->liveMap, ui->update, ui->clearSamples, ui->toggle};
    const int count = static_cast<int>(sizeof(buttons) / sizeof(buttons[0]));
    const int minButton = Scale(w, 150);
    int columns = std::clamp((width + gap) / (minButton + gap), 1, 3);
    const int buttonW = (width - gap * (columns - 1)) / columns;
    const int buttonH = Scale(w, 32);
    for (int i = 0; i < count; ++i) {
        const int col = i % columns;
        const int row = i / columns;
        place(buttons[i], pad + col * (buttonW + gap), y + row * (buttonH + gap), buttonW, buttonH);
    }
    const int rows = (count + columns - 1) / columns;
    y += rows * (buttonH + gap) + Scale(w, 8);

    place(GetDlgItem(w, IDC_LOG_LABEL), pad, y, width, Scale(w, 20));
    y += Scale(w, 24);
    const int logH = std::max(Scale(w, 60), static_cast<int>(client.bottom) - pad - y);
    place(ui->log, pad, y, width, logH);
}

void ApplyFonts(Ui* ui) {
    const int dpi = static_cast<int>(GetDpiForWindow(ui->window));
    HFONT font = CreateFontW(-MulDiv(10, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    HFONT title = CreateFontW(-MulDiv(18, dpi, 72), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    for (HWND child = GetWindow(ui->window, GW_CHILD); child != nullptr; child = GetWindow(child, GW_HWNDNEXT)) {
        SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    }
    if (ui->font) {
        DeleteObject(ui->font);
    }
    if (ui->titleFont) {
        DeleteObject(ui->titleFont);
    }
    ui->font = font;
    ui->titleFont = title;
}

SIZE WindowSizeForClient(HWND window, int clientW, int clientH) {
    const UINT dpi = GetDpiForWindow(window);
    RECT rect{0, 0, Scale(window, clientW), Scale(window, clientH)};
    AdjustWindowRectExForDpi(&rect, kWindowStyle, FALSE, 0, dpi == 0 ? 96 : dpi);
    return SIZE{rect.right - rect.left, rect.bottom - rect.top};
}

// Start at a comfortable size, but never larger than the monitor's work area,
// and center the window there.
void FitToWorkArea(HWND window) {
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &info)) {
        return;
    }
    const RECT work = info.rcWork;
    const int workW = work.right - work.left;
    const int workH = work.bottom - work.top;
    const SIZE wanted = WindowSizeForClient(window, kStartClientW, kStartClientH);
    const int width = std::min(static_cast<int>(wanted.cx), workW);
    const int height = std::min(static_cast<int>(wanted.cy), workH);
    SetWindowPos(window, nullptr, work.left + (workW - width) / 2, work.top + (workH - height) / 2, width, height,
                 SWP_NOZORDER | SWP_NOACTIVATE);
}

void StartAction(Ui* ui, int kind) {
    if (ui->busy) {
        return;
    }
    if (ui->user.sid.empty()) {
        AppendLog(ui, L"This Windows account could not be identified.");
        return;
    }
    std::wstring password = PasswordText(ui);
    if ((kind == IDC_ENROLL || kind == IDC_UPDATE || kind == IDC_ADD_SAMPLE) && password.empty()) {
        AppendLog(ui, L"Enter the Windows password for this account. It is checked before anything is saved.");
        return;
    }
    SetBusy(ui, true);
    AppendLog(ui, kind == IDC_TEST ? L"Looking at the camera..." : kind == IDC_TOGGLE ? L"Updating the setting..."
                                                                                     : L"Working...");
    auto cancel = ui->cancel;
    HWND window = ui->window;
    const auto user = ui->user;
    std::thread([window, kind, user, password = std::move(password), cancel]() mutable {
        ActionResult result;
        auto progress = [window, cancel](const std::wstring& line) {
            if (cancel->load()) {
                return;
            }
            auto* copy = new std::wstring(line);
            if (!PostMessageW(window, WM_APP_PROGRESS, 0, reinterpret_cast<LPARAM>(copy))) {
                delete copy;
            }
        };
        if (kind == IDC_ENROLL) {
            result = RunEnroll(user, password, progress, cancel.get());
        } else if (kind == IDC_ADD_SAMPLE) {
            result = RunAddSample(user, password, progress, cancel.get());
        } else if (kind == IDC_CLEAR_SAMPLES) {
            result = RunClearSamples(user);
        } else if (kind == IDC_TEST) {
            result = RunTest(user, progress, cancel.get());
        } else if (kind == IDC_UPDATE) {
            result = RunUpdatePassword(user, password);
        } else if (kind == IDC_TOGGLE) {
            const bool enable = !facelogon::win::LoadSettings().enabled || facelogon::win::IsDisabledByFile();
            result = RunSetEnabled(enable);
        }
        if (!password.empty()) {
            SecureZeroMemory(password.data(), password.size() * sizeof(wchar_t));
            password.clear();
        }
        auto* payload = new ActionResult(std::move(result));
        if (cancel->load() || !PostMessageW(window, WM_APP_DONE, 0, reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    }).detach();
    if (!password.empty()) {
        SecureZeroMemory(password.data(), password.size() * sizeof(wchar_t));
    }
    ClearPassword(ui);
}

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    auto* ui = reinterpret_cast<Ui*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    switch (message) {
        case WM_NCCREATE: {
            auto* created = reinterpret_cast<CREATESTRUCTW*>(lparam);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(created->lpCreateParams));
            return DefWindowProcW(window, message, wparam, lparam);
        }
        case WM_CREATE: {
            ui = reinterpret_cast<Ui*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
            ui->window = window;
            ui->background = CreateSolidBrush(RGB(245, 247, 250));
            ui->header = CreateSolidBrush(RGB(18, 58, 110));
            auto make = [&](const wchar_t* klass, const wchar_t* text, DWORD style, int id) {
                HWND control = CreateWindowExW(0, klass, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 10, window,
                                               reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), g_instance, nullptr);
                return control;
            };
            ui->account = make(L"STATIC", L"", 0, IDC_ACCOUNT);
            ui->face = make(L"STATIC", L"", 0, IDC_FACE);
            ui->global = make(L"STATIC", L"", 0, IDC_GLOBAL);
            make(L"STATIC", L"Windows password", 0, IDC_PASSWORD_LABEL);
            ui->password = make(L"EDIT", L"", WS_BORDER | ES_PASSWORD | ES_AUTOHSCROLL, IDC_PASSWORD);
            SendMessageW(ui->password, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"Used once, then stored for SYSTEM"));
            ui->show = make(L"BUTTON", L"Show password", BS_AUTOCHECKBOX, IDC_SHOW);
            ui->enroll = make(L"BUTTON", L"Enroll face", BS_PUSHBUTTON, IDC_ENROLL);
            ui->test = make(L"BUTTON", L"Test recognition", BS_PUSHBUTTON, IDC_TEST);
            ui->update = make(L"BUTTON", L"Update password", BS_PUSHBUTTON, IDC_UPDATE);
            ui->addSample = make(L"BUTTON", L"Add face sample", BS_PUSHBUTTON, IDC_ADD_SAMPLE);
            ui->clearSamples = make(L"BUTTON", L"Clear extra samples", BS_PUSHBUTTON, IDC_CLEAR_SAMPLES);
            ui->toggle = make(L"BUTTON", L"Disable face unlock", BS_PUSHBUTTON, IDC_TOGGLE);
            ui->liveMap = make(L"BUTTON", L"Verification view", BS_PUSHBUTTON, IDC_LIVE_MAP);
            make(L"STATIC", L"Activity", 0, IDC_LOG_LABEL);
            ui->log = make(L"EDIT", L"", WS_BORDER | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | WS_VSCROLL, IDC_LOG);
            ApplyFonts(ui);
            Layout(ui);
            std::wstring error;
            if (!facelogon::win::QueryCurrentAccount(&ui->user, &error)) {
                AppendLog(ui, error);
            }
            Refresh(ui);
            AppendLog(ui, L"Each Windows user enrolls their own face. Saving asks for administrator approval so the password secret stays readable only by SYSTEM.");
            AppendLog(ui, L"Add face sample stores up to " + std::to_wstring(facelogon::kMaxFaceSamples) +
                              L" looks per account, for example with and without glasses.");
            return 0;
        }
        case WM_COMMAND: {
            const int id = LOWORD(wparam);
            if (id == IDC_SHOW) {
                const bool show = SendMessageW(ui->show, BM_GETCHECK, 0, 0) == BST_CHECKED;
                SendMessageW(ui->password, EM_SETPASSWORDCHAR, show ? 0 : L'*', 0);
                InvalidateRect(ui->password, nullptr, TRUE);
                return 0;
            }
            if (id == IDC_LIVE_MAP) {
                if (!ui->busy) {
                    RunLiveFaceMapWindow(g_instance, window, ui->user);
                }
                return 0;
            }
            if (id == IDC_ENROLL || id == IDC_TEST || id == IDC_UPDATE || id == IDC_TOGGLE || id == IDC_ADD_SAMPLE ||
                id == IDC_CLEAR_SAMPLES) {
                StartAction(ui, id);
                return 0;
            }
            break;
        }
        case WM_APP_PROGRESS: {
            auto* line = reinterpret_cast<std::wstring*>(lparam);
            if (line != nullptr) {
                AppendLog(ui, *line);
                delete line;
            }
            return 0;
        }
        case WM_APP_DONE: {
            auto* result = reinterpret_cast<ActionResult*>(lparam);
            if (result != nullptr) {
                AppendLog(ui, result->message.empty() ? L"Done." : result->message);
                delete result;
            }
            SetBusy(ui, false);
            Refresh(ui);
            return 0;
        }
        case WM_ERASEBKGND: {
            RECT rect{};
            GetClientRect(window, &rect);
            FillRect(reinterpret_cast<HDC>(wparam), &rect, ui->background);
            RECT header = rect;
            header.bottom = Scale(window, 64);
            FillRect(reinterpret_cast<HDC>(wparam), &header, ui->header);
            return 1;
        }
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            HDC dc = BeginPaint(window, &paint);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(255, 255, 255));
            SelectObject(dc, ui->titleFont);
            RECT client{};
            GetClientRect(window, &client);
            const int right = std::max(Scale(window, 40), static_cast<int>(client.right) - Scale(window, 20));
            RECT title{Scale(window, 20), Scale(window, 8), right, Scale(window, 36)};
            DrawTextW(dc, L"FaceLogon", -1, &title, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
            SelectObject(dc, ui->font);
            RECT sub{Scale(window, 20), Scale(window, 34), right, Scale(window, 58)};
            DrawTextW(dc, L"Webcam sign-in for this Windows account", -1, &sub, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
            EndPaint(window, &paint);
            return 0;
        }
        case WM_CTLCOLORSTATIC: {
            HDC dc = reinterpret_cast<HDC>(wparam);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(30, 36, 48));
            return reinterpret_cast<LRESULT>(ui->background);
        }
        case WM_SIZE:
            if (ui != nullptr && ui->window != nullptr) {
                Layout(ui);
                InvalidateRect(window, nullptr, TRUE);
            }
            return 0;
        case WM_GETMINMAXINFO: {
            auto* info = reinterpret_cast<MINMAXINFO*>(lparam);
            const SIZE minimum = WindowSizeForClient(window, kMinClientW, kMinClientH);
            info->ptMinTrackSize.x = minimum.cx;
            info->ptMinTrackSize.y = minimum.cy;
            return 0;
        }
        case WM_DPICHANGED: {
            if (ui == nullptr || ui->window == nullptr) {
                break;
            }
            ApplyFonts(ui);
            const auto* suggested = reinterpret_cast<const RECT*>(lparam);
            SetWindowPos(window, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                         suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
            Layout(ui);
            InvalidateRect(window, nullptr, TRUE);
            return 0;
        }
        case WM_DESTROY:
            ui->cancel->store(true);
            if (ui->font) {
                DeleteObject(ui->font);
            }
            if (ui->titleFont) {
                DeleteObject(ui->titleFont);
            }
            if (ui->background) {
                DeleteObject(ui->background);
            }
            if (ui->header) {
                DeleteObject(ui->header);
            }
            PostQuitMessage(0);
            return 0;
        default:
            break;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

int RunGui(HINSTANCE instance, int show) {
    g_instance = instance;
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&controls);
    Ui ui;
    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.lpfnWndProc = WindowProc;
    windowClass.hInstance = instance;
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    // Large icon for Alt+Tab and the taskbar, small one for the title bar.
    windowClass.hIcon = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
                                                      GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0));
    windowClass.hIconSm = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
                                                        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
    windowClass.lpszClassName = L"FaceLogonWindow";
    windowClass.hbrBackground = nullptr;
    RegisterClassExW(&windowClass);
    HWND window = CreateWindowExW(0, L"FaceLogonWindow", L"FaceLogon", kWindowStyle, CW_USEDEFAULT, CW_USEDEFAULT,
                                  CW_USEDEFAULT, CW_USEDEFAULT, nullptr, nullptr, instance, &ui);
    if (window == nullptr) {
        return 1;
    }
    FitToWorkArea(window);
    ShowWindow(window, show);
    UpdateWindow(window);
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return static_cast<int>(message.wParam);
}

bool HasSwitch(const std::vector<std::wstring>& args, const wchar_t* name) {
    for (const auto& arg : args) {
        if (_wcsicmp(arg.c_str(), name) == 0) {
            return true;
        }
    }
    return false;
}

std::wstring SwitchValue(const std::vector<std::wstring>& args, const wchar_t* name) {
    for (std::size_t i = 0; i + 1 < args.size(); ++i) {
        if (_wcsicmp(args[i].c_str(), name) == 0) {
            return args[i + 1];
        }
    }
    return std::wstring();
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::wstring> args;
    if (argv != nullptr) {
        for (int i = 0; i < argc; ++i) {
            args.emplace_back(argv[i]);
        }
        LocalFree(argv);
    }
    if (HasSwitch(args, L"--repair-acl")) {
        return RunRepairAcl();
    }
    if (HasSwitch(args, L"--purge")) {
        return RunPurge();
    }
    if (HasSwitch(args, L"--set-enabled")) {
        return RunSetEnabledCommand(SwitchValue(args, L"--set-enabled") == L"1");
    }
    if (HasSwitch(args, L"--elevated-gallery")) {
        return RunElevatedGalleryWorker(SwitchValue(args, L"--elevated-gallery"));
    }
    if (HasSwitch(args, L"--live-map")) {
        facelogon::win::AccountInfo user;
        std::wstring err;
        facelogon::win::QueryCurrentAccount(&user, &err);
        return RunLiveFaceMapWindow(instance, nullptr, user);
    }
    if (HasSwitch(args, L"--elevated-worker")) {
        return RunElevatedWorker(SwitchValue(args, L"--elevated-worker"));
    }
    return RunGui(instance, show);
}

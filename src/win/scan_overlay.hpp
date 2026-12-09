#pragma once

#include "win_pre.h"

#include <windows.h>

#include <memory>

namespace facelogon::win {

struct OverlayShared;

// Small scan indicator that slides down from the top center of the primary
// monitor while a face scan runs. It lives on its own thread with its own
// window, never takes focus and lets every click through. All calls return
// at once. If anything about it fails, the failure is logged and the
// indicator simply does not appear.
class ScanOverlay {
public:
    ScanOverlay();
    ~ScanOverlay();
    ScanOverlay(const ScanOverlay&) = delete;
    ScanOverlay& operator=(const ScanOverlay&) = delete;

    // Shows the scanning animation. maxScanMs is how long to wait for a
    // result before showing a failure on its own.
    void Start(int maxScanMs);
    void Finish(bool success);
    // Slides away without a result.
    void Hide();
    // Waits until the indicator has gone up, for previews.
    bool WaitUntilHidden(DWORD timeoutMs);
    // Removes the window and ends the thread. Waits at most waitMs.
    void Shutdown(DWORD waitMs = 500);

private:
    bool EnsureThread();
    void Post(int command, int value);

    std::shared_ptr<OverlayShared> shared_;
    HANDLE thread_ = nullptr;
};

}  // namespace facelogon::win

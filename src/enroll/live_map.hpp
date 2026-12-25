#pragma once

#include "win/win_pre.h"
#include <windows.h>

#include "win/auth.hpp"

// Opens the resizable Live Face Map window. If modalParent is non-null,
// runs as a non-blocking owned window (or modal-style window if parent is null).
// Returns 0 on normal close.
int RunLiveFaceMapWindow(HINSTANCE instance, HWND parent, const facelogon::win::AccountInfo& user);

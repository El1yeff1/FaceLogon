#include "credprov/common.hpp"

namespace {

// Resource id of the sign-in tile picture, a 192 px copy of the app logo.
constexpr WORD kTileBitmap = 102;

}  // namespace

HBITMAP FaceLogonCreateTileBitmap() {
    return static_cast<HBITMAP>(
        LoadImageW(g_instance, MAKEINTRESOURCEW(kTileBitmap), IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION));
}


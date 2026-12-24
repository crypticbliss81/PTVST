// editor_ui.h - colors and small drawing helpers shared by the editor and the Tracker screens
#pragma once

#include <windows.h>
#include <cstdint>
#include <cstring>

namespace ptv {
namespace ui {

// ---- colors, 0xRRGGBB, index = patternTrackerColors index in the CE ----
enum : uint32_t {
    kTrackName = 0x000000,   // 0
    kBg = 0x080808,          // 1
    kNote = 0x00e8be,        // 2
    kInstr = 0xfef749,       // 3
    kFx1 = 0xbb58f1,         // 4
    kFx2 = 0x57f1ff,         // 5
    kNoteDim = 0x003933,     // 6
    kInstrDim = 0x453b1b,    // 7
    kFx1Dim = 0x321f3a,      // 8
    kFx2Dim = 0x183744,      // 9
    kSelect = 0xcd1818,      // 10
    kDivider = 0x0e0e0e,     // 11
    kTrackOff = 0x171717,    // 12
    kPlayhead = 0x000000,    // 13
    kTextSel = 0xffffff,     // 14
    kVLine = 0x000000,       // 15
    kStepNum = 0x575757,     // 16
    kGreen = 0x30cb3f,       // 17
    kUnfocused = 0x444344,   // 18
    kTrackOn = 0x575757,     // 19
    kTrackEnd = 0xfef749,    // 20
    // title and status bar (topBarLabelColors, bottomButtonsBgColors)
    kBarBg = 0x121212,
    kBarLine = 0x222222,
    kBarText = 0xffffff,
    kBarDim = 0x777777,
    kRed = 0xcd1818,
    kCursorHead = 0xc0c0c0,
    // menus, in the manner of BlissDaw: dark box with a shadow, light hover, yellow checks
    kMenuBg = 0x1e1e1e,
    kMenuHi = 0x3c3c3c,
    kMenuEdge = 0x4a4a4a,
    kMenuDim = 0x8a8a8a,
    kMenuOff = 0x555555,
    kMenuMark = 0xfef749,
};
inline COLORREF rgb(uint32_t c) { return RGB((c >> 16) & 255, (c >> 8) & 255, c & 255); }

inline void fill(HDC dc, int x, int y, int w, int h, uint32_t c)
{
    RECT r = {x, y, x + w, y + h};
    SetDCBrushColor(dc, rgb(c));
    FillRect(dc, &r, (HBRUSH)GetStockObject(DC_BRUSH));
}
inline void text(HDC dc, int x, int y, const char *s, uint32_t c)
{
    SetTextColor(dc, rgb(c));
    TextOutA(dc, x, y, s, (int)strlen(s));
}
// A frame of thickness th inside r
inline void frame(HDC dc, const RECT &r, int th, uint32_t c)
{
    fill(dc, r.left, r.top, r.right - r.left, th, c);
    fill(dc, r.left, r.bottom - th, r.right - r.left, th, c);
    fill(dc, r.left, r.top, th, r.bottom - r.top, c);
    fill(dc, r.right - th, r.top, th, r.bottom - r.top, c);
}

} // namespace ui
} // namespace ptv
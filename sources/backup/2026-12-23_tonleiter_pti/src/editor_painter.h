// editor_painter.h - drawing parts shared by the Tracker screens in editor_tools.cpp and editor_sample.cpp
#pragma once
#include "editor_tools.h"
#include "editor_ui.h"

#include <algorithm>
#include <string>

namespace ptv::tools {
using namespace ui;
using screens::Metrics;
inline constexpr uint32_t kArea = 0x080808, kLabelBg = 0x0c0c0c, kLine = 0x2c2c2c, kBox = 0x141414, kFill = 0xf2f2f2,
                   kDim = 0x9a9a9a, kOff = 0x4a4a4a, kList = 0xe0e0e0, kCell = 0x1c1c1c;

struct Painter {
    HDC dc; const Metrics &m; Layout &out; int focus;
    int th() const { return std::max(2, m.char_w/3); }
    Field *add(RECT r, Kind k, Style s, int index, int value, int lo, int hi)
    {
        if (out.count >= kMaxFields || r.right <= r.left || r.bottom <= r.top) return nullptr;
        Field &f = out.fields[out.count++];
        f = Field{};
        f.rect = f.track = r; f.kind = k; f.style = s; f.index = index; f.value = value; f.lo = lo; f.hi = hi;
        return &f;
    }
    bool focused(const Field *f) const { return f && f == &out.fields[focus]; }
    void ring(const Field *f, uint32_t c = kRed) { if (focused(f)) frame(dc, f->rect, th(), c); }
    void centre(const RECT &r, const char *s, uint32_t c)
    {
        screens::text_center(dc, r.left, r.right-r.left, r.top + (r.bottom-r.top-m.char_h)/2, m, s, c);
    }
    template <class L> void list(RECT r, Kind k, int index, int count, int sel, int lo, bool active, L label)
    {
        Field *f = add(r, k, List, index, lo+sel, lo, lo+count-1);
        if (!f) return;
        int rh = m.row_h*5/4, y0 = r.top + m.row_h/3, rows = std::max(1, (int)(r.bottom-y0)/rh);
        f->first = std::clamp(sel-rows/2, 0, std::max(0, count-rows)); f->row_h = rh;
        f->track = {r.left, y0, r.right, std::min<LONG>(r.bottom, y0 + rh*std::min(rows, count))};
        int chars = (r.right-r.left)/m.char_w - 2;
        for (int i = 0; i < rows && f->first+i < count; ++i) {
            int y = y0+i*rh, n = f->first+i;
            text(dc, r.left+m.char_w, y+(rh-m.char_h)/2, screens::cut(label(n), chars).c_str(), active ? kList : kOff);
            if (n == sel) frame(dc, {r.left+th()+2, y, r.right-th()-2, y+rh}, 2, focused(f) ? kRed : active ? kFill : kOff);
        }
        if (count > rows) {
            int h = rows*rh, size = std::max(m.row_h, h*rows/count);
            fill(dc, r.right-th(), y0 + (h-size)*f->first/(count-rows), std::max(2, th()/2), size, kOff);
        }
        ring(f);
    }
    // shown: -100..100 or 0..100
    void bar(RECT r, Kind k, int index, int value, int lo, int hi, int shown, bool active)
    {
        Field *f = add(r, k, BarV, index, value, lo, hi);
        if (!f) return;
        screens::draw_bar(dc, m, r, shown, lo < 0, active);
        f->track.top += m.row_h/2+2; f->track.bottom -= m.row_h/2+2;
        ring(f);
    }
    void button(RECT r, Kind k, int index, bool on, const char *label, uint32_t on_bg, uint32_t on_text)
    {
        Field *f = add(r, k, Button, index, on, 0, 1);
        if (!f) return;
        RECT b = {r.left+2, r.top+2, r.right-2, r.bottom-2};
        fill(dc, b.left, b.top, b.right-b.left, b.bottom-b.top, on ? on_bg : kCell);
        centre(b, label, on ? on_text : kDim);
        ring(f, on && on_bg == kRed ? kFill : kRed);
    }
    void vertical(RECT r, const char *s, uint32_t c)
    {
        LOGFONTW lf{};
        GetObjectW(GetCurrentObject(dc, OBJ_FONT), sizeof lf, &lf);
        lf.lfEscapement = lf.lfOrientation = 900;
        HFONT font = CreateFontIndirectW(&lf);
        HGDIOBJ old = SelectObject(dc, font);
        std::string t = screens::cut(s, (r.bottom-r.top)/m.char_w);
        text(dc, (r.left+r.right-m.char_h)/2, (r.top+r.bottom+(int)t.size()*m.char_w)/2, t.c_str(), c);
        SelectObject(dc, old);
        DeleteObject(font);
    }
};

} // namespace ptv::tools

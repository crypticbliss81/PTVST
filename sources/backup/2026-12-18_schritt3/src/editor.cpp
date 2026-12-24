// editor.cpp - plugin window: all tracks side by side, as many rows as fit
//
// Drawn with GDI into a back buffer at the real window size (never stretched).
// Colors are the CE default theme (core/source/Themes.cpp, patternTrackerColors).
// Like the Tracker, the cursor row (or the playhead while playing) stays in the middle.
#include "editor.h"
#include "ce_format.h"
#include "log.h"
#include "project_io.h"
#include "testhook.h"
#include "version.h"

#include "../third_party/vst3/vst3_c_api.h"

#include <windows.h>
#include <windowsx.h>
#include <shobjidl.h>
#include <cstdio>
#include <cstring>
#include <new>

#define CALL SMTG_STDMETHODCALLTYPE
typedef Steinberg_tresult tres;

namespace ptv {
namespace {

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
};
COLORREF rgb(uint32_t c) { return RGB((c >> 16) & 255, (c >> 8) & 255, c & 255); }

constexpr int kCellChars = 17;       // "C#4 M01 V100 P-50"
constexpr int kColStart[4] = {0, 4, 8, 13};
constexpr int kColChars[4] = {3, 3, 4, 4};
constexpr int kMinW = 480, kMinH = 320;

struct Layout {
    int font_px, char_w, char_h, row_h;
    int top_h, head_h, status_h;
    int grid_top, grid_h, rows, mid;
    int num_w, track_w, vis_tracks, cell_pad;
};

struct View {
    const Steinberg_IPlugViewVtbl *vtbl;
    std::atomic<int> refs{1};
    EditorOwner own;
    HWND hwnd = nullptr;
    Steinberg_IPlugFrame *frame = nullptr;
    int w = 1520, h = 820;
    int zoom = 0;                    // font px, 0 = automatic
    int cur_track = 0, cur_col = 0, cur_row = 0, first_track = 0;
    int top = 0;                     // step shown in the first grid row (last paint)
    RECT btn_open{}, btn_prev{}, btn_next{};   // title bar buttons (last paint)
    HFONT font = nullptr;
    int font_px = 0;
    int fit_w = 0, fit_n = 0;        // width and track count the font was chosen for
    Layout L{};
    // what the last paint showed, to skip needless redraws
    uint32_t seen_rev = 0;
    int seen_row = -2, seen_playing = -1;
    double seen_tempo = -1;
};

HINSTANCE g_hinst;
ATOM g_class;
const wchar_t kClassName[] = L"PTVST_Editor";

HINSTANCE this_module()
{
    if (!g_hinst) {
        HMODULE m = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCWSTR)(void *)&this_module, &m);
        g_hinst = m;
    }
    return g_hinst;
}

int window_dpi(HWND h)
{
    typedef UINT(WINAPI * Fn)(HWND);
    static Fn fn = (Fn)(void *)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
    UINT d = fn && h ? fn(h) : 96;
    return d ? (int)d : 96;
}

// ---- model access (always under the instance lock) ----
int track_count(View *v) { return v->own.inst->project.trackCount; }
int track_len(View *v, int t) { return v->own.inst->project.pat.track[t].length + 1; }

HFONT make_font(HDC dc, int px, int *char_w)
{
    HFONT f = CreateFontW(-px, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                          CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Roboto Mono");
    HGDIOBJ old = SelectObject(dc, f);
    wchar_t face[64] = {};
    GetTextFaceW(dc, 64, face);
    SelectObject(dc, old);
    if (_wcsicmp(face, L"Roboto Mono")) {       // not installed: fall back to Consolas
        DeleteObject(f);
        f = CreateFontW(-px, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                        CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
    }
    old = SelectObject(dc, f);
    TEXTMETRICW tm;
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, old);
    *char_w = tm.tmAveCharWidth > 0 ? tm.tmAveCharWidth : 8;
    return f;
}

constexpr int kNumChars = 5;             // row number column
constexpr int kTrackChars = kCellChars + 1;

// Font size: the user's zoom, or automatic: the largest size from 15 down to 10 px
// (at 96 dpi) at which all tracks fit side by side. Below that the view scrolls sideways.
void ensure_font(View *v, HDC dc)
{
    int dpi = window_dpi(v->hwnd);
    int n = track_count(v);
    int want = v->zoom, lo = 0;
    if (!want) {
        want = (15 * dpi + 48) / 96;
        lo = (10 * dpi + 48) / 96;
    } else lo = want;
    // reuse the current font if it is still the right choice
    if (v->font && v->font_px <= want && v->font_px >= lo && v->fit_w == v->w && v->fit_n == n) return;
    for (int px = want; px >= lo; px--) {
        int cw = 0;
        HFONT f = make_font(dc, px, &cw);
        bool fits = (kNumChars + kTrackChars * n) * cw <= v->w;
        if (fits || px == lo) {
            if (v->font) DeleteObject(v->font);
            v->font = f;
            v->font_px = px;
            break;
        }
        DeleteObject(f);
    }
    v->fit_w = v->w;
    v->fit_n = n;
}

void compute_layout(View *v, HDC dc)
{
    ensure_font(v, dc);
    HGDIOBJ old = SelectObject(dc, v->font);
    TEXTMETRICW tm;
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, old);
    Layout &L = v->L;
    L.font_px = v->font_px;
    L.char_w = tm.tmAveCharWidth > 0 ? tm.tmAveCharWidth : 8;
    L.char_h = tm.tmHeight;
    L.row_h = L.char_h + (L.char_h / 4 > 2 ? L.char_h / 4 : 2);
    L.top_h = L.row_h + L.row_h / 2;
    L.head_h = L.row_h;
    L.status_h = L.row_h;
    L.grid_top = L.top_h + L.head_h;
    L.grid_h = v->h - L.grid_top - L.status_h;
    L.rows = L.grid_h > L.row_h ? L.grid_h / L.row_h : 1;
    L.mid = L.rows / 2;
    L.num_w = L.char_w * kNumChars;
    int avail = v->w - L.num_w;
    int min_w = L.char_w * kTrackChars;
    int n = track_count(v);
    L.vis_tracks = avail / min_w;
    if (L.vis_tracks < 1) L.vis_tracks = 1;
    if (L.vis_tracks > n) L.vis_tracks = n;
    L.track_w = L.vis_tracks == n ? avail / n : min_w;   // stretch when everything fits
    L.cell_pad = (L.track_w - L.char_w * kCellChars) / 2;
    // keep the cursor track visible
    if (v->cur_track < v->first_track) v->first_track = v->cur_track;
    if (v->cur_track >= v->first_track + L.vis_tracks) v->first_track = v->cur_track - L.vis_tracks + 1;
    if (v->first_track > n - L.vis_tracks) v->first_track = n - L.vis_tracks;
    if (v->first_track < 0) v->first_track = 0;
}

void fill(HDC dc, int x, int y, int w, int h, uint32_t c)
{
    RECT r = {x, y, x + w, y + h};
    SetDCBrushColor(dc, rgb(c));
    FillRect(dc, &r, (HBRUSH)GetStockObject(DC_BRUSH));
}
void text(HDC dc, int x, int y, const char *s, uint32_t c)
{
    SetTextColor(dc, rgb(c));
    TextOutA(dc, x, y, s, (int)strlen(s));
}
void vgradient(HDC dc, int x, int y, int w, int h, uint32_t top, uint32_t bottom)
{
    if (w <= 0 || h <= 0) return;
    TRIVERTEX vx[2] = {};
    vx[0].x = x; vx[0].y = y;
    vx[0].Red = (COLOR16)(((top >> 16) & 255) << 8); vx[0].Green = (COLOR16)(((top >> 8) & 255) << 8); vx[0].Blue = (COLOR16)((top & 255) << 8);
    vx[1].x = x + w; vx[1].y = y + h;
    vx[1].Red = (COLOR16)(((bottom >> 16) & 255) << 8); vx[1].Green = (COLOR16)(((bottom >> 8) & 255) << 8); vx[1].Blue = (COLOR16)((bottom & 255) << 8);
    GRADIENT_RECT gr = {0, 1};
    GradientFill(dc, vx, 2, &gr, 1, GRADIENT_FILL_RECT_V);
}

void paint(View *v, HDC target)
{
    Instance &in = *v->own.inst;
    Transport &tr = in.transport;
    HDC dc = CreateCompatibleDC(target);
    HBITMAP bmp = CreateCompatibleBitmap(target, v->w, v->h);
    HGDIOBJ old_bmp = SelectObject(dc, bmp);

    std::lock_guard<std::mutex> g(in.lock);
    compute_layout(v, dc);
    const Layout &L = v->L;
    const Project &pr = in.project;
    HGDIOBJ old_font = SelectObject(dc, v->font);
    SetBkMode(dc, TRANSPARENT);
    int ty = (L.row_h - L.char_h) / 2;   // text offset inside a row

    int playing = tr.playing, play_row = tr.row;
    double tempo = tr.tempo;
    int n = pr.trackCount;
    if (v->cur_track > n - 1) v->cur_track = n - 1;
    int len_max = 1;
    for (int t = 0; t < n; t++) if (track_len(v, t) > len_max) len_max = track_len(v, t);
    if (v->cur_row >= len_max) v->cur_row = len_max - 1;
    int center = playing && play_row >= 0 ? play_row : v->cur_row;
    // Whole pattern fits: show it from step 1. Otherwise scroll like the Tracker,
    // with the cursor row (or the playhead) in the middle.
    int top = len_max <= L.rows ? 0 : center - L.mid;
    v->top = top;

    fill(dc, 0, 0, v->w, v->h, kBg);

    // ---- title bar ----
    fill(dc, 0, 0, v->w, L.top_h, kBarBg);
    fill(dc, 0, L.top_h - 1, v->w, 1, kBarLine);
    {
        int y = (L.top_h - L.char_h) / 2, x = L.char_w;
        char buf[160];
        text(dc, x, y, PTVST_NAME, kBarText);
        x += L.char_w * 7;
        // title bar buttons: a dark box with the label
        auto button = [&](int bx, const char *label, RECT *r) {
            int bw = (int)strlen(label) * L.char_w + L.char_w;
            *r = {bx, 2, bx + bw, L.top_h - 3};
            fill(dc, r->left, r->top, bw, r->bottom - r->top, kBarLine);
            text(dc, bx + L.char_w / 2, y, label, kBarText);
            return bw;
        };
        x += button(x, "Open", &v->btn_open) + L.char_w;
        x += button(x, "<", &v->btn_prev) + L.char_w / 2;
        snprintf(buf, sizeof buf, "Pattern %02d", pr.pattern);
        text(dc, x, y, buf, kBarText);
        x += L.char_w * 11;
        x += button(x, ">", &v->btn_next) + L.char_w * 2;
        snprintf(buf, sizeof buf, "Length %d", pr.pat.length());
        text(dc, x, y, buf, kBarDim);
        x += L.char_w * 11;
        if (tr.tempo_valid) snprintf(buf, sizeof buf, "Tempo %.1f", tempo);
        else snprintf(buf, sizeof buf, "Tempo --");
        text(dc, x, y, buf, kBarDim);
        x += L.char_w * 13;
        text(dc, x, y, playing ? "PLAY" : "STOP", playing ? kGreen : kBarDim);
        x += L.char_w * 6;
        if (playing && play_row >= 0) snprintf(buf, sizeof buf, "Step %d", play_row + 1);
        else snprintf(buf, sizeof buf, "Step %d", v->cur_row + 1);
        text(dc, x, y, buf, kBarDim);
        x += L.char_w * 10;
        if (in.rec) text(dc, x, y, "REC", kRed);
        x += L.char_w * 4;
        int nw = (int)pr.name.size() * L.char_w;
        if (v->w - nw - L.char_w > x + L.char_w * 10) text(dc, v->w - nw - L.char_w, y, pr.name.c_str(), kBarText);
    }

    // ---- track header ----
    int hy = L.top_h;
    for (int i = 0; i < L.vis_tracks; i++) {
        int t = v->first_track + i;
        int x = L.num_w + i * L.track_w;
        bool cur = t == v->cur_track;
        fill(dc, x + 1, hy + 1, L.track_w - 2, L.head_h - 2, cur ? kCursorHead : kTrackOn);
        char buf[32];
        snprintf(buf, sizeof buf, "%d %s", t + 1, pr.track_name[t].c_str());
        int maxc = L.track_w / (L.char_w > 0 ? L.char_w : 1) - 1;
        if (maxc < 1) maxc = 1;
        if ((int)strlen(buf) > maxc) buf[maxc] = 0;
        int tw = (int)strlen(buf) * L.char_w;
        text(dc, x + (L.track_w - tw) / 2, hy + ty, buf, kTrackName);
    }

    // ---- grid ----
    int gy = L.grid_top;
    // a darker row every step_div steps (CE: stepDevider = patternDiv + 1)
    int div = pr.step_div > 0 ? pr.step_div : 4;
    for (int r = 0; r < L.rows; r++) {
        int s = top + r;
        if (s < 0 || s >= len_max) continue;
        if (s % div == 0) fill(dc, 0, gy + r * L.row_h, v->w, L.row_h, kDivider);
    }
    // steps past the end of a shorter track
    for (int i = 0; i < L.vis_tracks; i++) {
        int t = v->first_track + i;
        int x = L.num_w + i * L.track_w;
        for (int r = 0; r < L.rows; r++) {
            int s = top + r;
            if (s >= track_len(v, t) && s < len_max) fill(dc, x, gy + r * L.row_h, L.track_w, L.row_h, kTrackOff);
        }
    }
    // playhead: dark bar with soft edges, like the Tracker
    if (playing && play_row >= 0) {
        int r = play_row - top;
        if (r >= 0 && r < L.rows) {
            int y = gy + r * L.row_h, sh = L.row_h / 2;
            vgradient(dc, L.num_w, y - sh, v->w - L.num_w, sh, kBg, kPlayhead);
            fill(dc, L.num_w, y, v->w - L.num_w, L.row_h, kPlayhead);
            vgradient(dc, L.num_w, y + L.row_h, v->w - L.num_w, sh, kPlayhead, kBg);
        }
    }
    // cursor cell
    int cur_r = v->cur_row - top;
    bool cursor_vis = cur_r >= 0 && cur_r < L.rows && v->cur_track >= v->first_track &&
                      v->cur_track < v->first_track + L.vis_tracks;
    if (cursor_vis) {
        int x = L.num_w + (v->cur_track - v->first_track) * L.track_w + L.cell_pad + kColStart[v->cur_col] * L.char_w;
        fill(dc, x - L.char_w / 4, gy + cur_r * L.row_h, kColChars[v->cur_col] * L.char_w + L.char_w / 2, L.row_h, kSelect);
    }
    // row numbers and cells
    for (int r = 0; r < L.rows; r++) {
        int s = top + r;
        if (s < 0 || s >= len_max) continue;
        int y = gy + r * L.row_h + ty;
        char buf[8];
        snprintf(buf, sizeof buf, "%3d", s + 1);
        text(dc, L.char_w, y, buf, s == center ? kTextSel : kStepNum);
        for (int i = 0; i < L.vis_tracks; i++) {
            int t = v->first_track + i;
            if (s >= track_len(v, t)) continue;
            const Step &st = pr.pat.track[t].step[s];
            int x = L.num_w + i * L.track_w + L.cell_pad;
            // Like the CE pattern editor: the first FX column shows fx[1], the second fx[0].
            char nt[5], it[4], f1[5], f2[5];
            ce::note_text(st, nt);
            ce::instr_text(st, it);
            ce::fx_text(st.fx[1], f1);
            ce::fx_text(st.fx[0], f2);
            bool cur = cursor_vis && t == v->cur_track && s == v->cur_row;
            text(dc, x + kColStart[0] * L.char_w, y, nt, cur && v->cur_col == 0 ? kTextSel : nt[0] == '-' ? kNoteDim : kNote);
            text(dc, x + kColStart[1] * L.char_w, y, it, cur && v->cur_col == 1 ? kTextSel : it[0] == '-' ? kInstrDim : kInstr);
            text(dc, x + kColStart[2] * L.char_w, y, f1, cur && v->cur_col == 2 ? kTextSel : f1[0] == '-' && f1[1] == '-' ? kFx1Dim : kFx1);
            text(dc, x + kColStart[3] * L.char_w, y, f2, cur && v->cur_col == 3 ? kTextSel : f2[0] == '-' && f2[1] == '-' ? kFx2Dim : kFx2);
        }
    }
    // vertical lines between tracks
    for (int i = 0; i <= L.vis_tracks; i++) fill(dc, L.num_w + i * L.track_w, hy, 1, L.head_h + L.rows * L.row_h, kVLine);
    // more tracks to the left / right
    if (v->first_track > 0) fill(dc, L.num_w, hy, 3, L.head_h, kRed);
    if (v->first_track + L.vis_tracks < n) fill(dc, L.num_w + L.vis_tracks * L.track_w - 3, hy, 3, L.head_h, kRed);
    // record mode: red frame around the whole tracker field (track header + grid)
    if (in.rec) {
        int th = L.char_w / 3 > 2 ? L.char_w / 3 : 2;
        int fy = hy, fh = v->h - L.status_h - hy;
        fill(dc, 0, fy, v->w, th, kRed);
        fill(dc, 0, fy + fh - th, v->w, th, kRed);
        fill(dc, 0, fy, th, fh, kRed);
        fill(dc, v->w - th, fy, th, fh, kRed);
    }

    // ---- status bar ----
    int sy = v->h - L.status_h;
    fill(dc, 0, sy, v->w, L.status_h, kBarBg);
    fill(dc, 0, sy, v->w, 1, kBarLine);
    {
        char buf[200];
        snprintf(buf, sizeof buf, "Tracks %d-%d of %d   Arrows/PgUp/PgDn/Tab: move   Ctrl+PgUp/PgDn: pattern   Ctrl+O: open   Esc: record   Ctrl+Wheel: zoom   Hardware: not connected",
                 v->first_track + 1, v->first_track + L.vis_tracks, n);
        text(dc, L.char_w, sy + ty, buf, kBarDim);
        const char *ver = PTVST_NAME " " PTVST_VERSION;
        int vw = (int)strlen(ver) * L.char_w;
        if (v->w - vw - L.char_w > L.char_w * (int)strlen(buf) + 2 * L.char_w) text(dc, v->w - vw - L.char_w, sy + ty, ver, kBarDim);
    }

    SelectObject(dc, old_font);
    BitBlt(target, 0, 0, v->w, v->h, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old_bmp);
    DeleteObject(bmp);
    DeleteDC(dc);

    v->seen_rev = in.project_rev;
    v->seen_row = play_row;
    v->seen_playing = playing;
    v->seen_tempo = tempo;
    PtvstTestInfo &ti = test_info();
    ti.vis_rows = L.rows;
    ti.vis_tracks = L.vis_tracks;
    ti.first_track = v->first_track;
    ti.track_w = L.track_w;
    ti.font_px = L.font_px;
    ti.cursor_track = v->cur_track;
    ti.cursor_col = v->cur_col;
    ti.cursor_row = v->cur_row;
    ti.num_w = L.num_w;
    ti.grid_top = L.grid_top;
    ti.row_h = L.row_h;
    ti.char_w = L.char_w;
    ti.cell_pad = L.cell_pad;
    ti.top = v->top;
    ti.rec = in.rec;
    ti.pattern = pr.pattern;
    ti.track_count = n;
    ti.paints++;
}

void redraw(View *v)
{
    if (v->hwnd) InvalidateRect(v->hwnd, nullptr, FALSE);
}

// ---- input ----
void move_cursor(View *v, int dtrack, int dcol, int drow)
{
    Instance &in = *v->own.inst;
    {
        std::lock_guard<std::mutex> g(in.lock);
        int n = track_count(v);
        if (dcol) {
            v->cur_col += dcol;
            if (v->cur_col < 0) {
                if (v->cur_track > 0) { v->cur_track--; v->cur_col = 3; }
                else v->cur_col = 0;
            } else if (v->cur_col > 3) {
                if (v->cur_track < n - 1) { v->cur_track++; v->cur_col = 0; }
                else v->cur_col = 3;
            }
        }
        v->cur_track += dtrack;
        if (v->cur_track < 0) v->cur_track = 0;
        if (v->cur_track > n - 1) v->cur_track = n - 1;
        int len = track_len(v, v->cur_track);
        v->cur_row += drow;
        if (v->cur_row < 0) v->cur_row = 0;
        if (v->cur_row > len - 1) v->cur_row = len - 1;
    }
    redraw(v);
}

void set_zoom(View *v, int px)
{
    if (px && px < 8) px = 8;
    if (px > 48) px = 48;
    v->zoom = px;
    {
        std::lock_guard<std::mutex> g(v->own.inst->lock);
        v->own.inst->prefs.zoom = px;
    }
    redraw(v);
}

void toggle_rec(View *v)
{
    Instance &in = *v->own.inst;
    in.rec = !in.rec;
    logf("editor", "instance %d: record mode %s", in.id, in.rec ? "on" : "off");
    redraw(v);
}

// Shows the next (dir > 0) or previous existing pattern of the project.
void change_pattern(View *v, int dir)
{
    Instance &in = *v->own.inst;
    int from, to;
    {
        std::lock_guard<std::mutex> g(in.lock);
        Project &p = in.project;
        from = p.pattern;
        to = p.next_pattern(from, dir);
        if (to != from) {
            p.select_pattern(to);
            in.pattern_length = p.pat.length();
        }
    }
    if (to == from) return;
    in.project_rev++;
    logf("editor", "instance %d: pattern %d -> %d", in.id, from, to);
    redraw(v);
}

// Asks for a project folder (the one holding project.mt). Empty if cancelled.
// *test is set when a test gave the folder (then no dialog or message box is shown).
std::wstring pick_folder(View *v, bool *test)
{
    PtvstTestInfo &ti = test_info();
    *test = ti.open_dir[0] != 0;
    if (*test) {
        std::wstring d = ti.open_dir;
        ti.open_dir[0] = 0;
        return d;
    }
    std::wstring result, start;
    {
        std::lock_guard<std::mutex> g(v->own.inst->lock);
        start = from_utf8(v->own.inst->project.folder);
    }
    HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IFileOpenDialog *dlg = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_IFileOpenDialog, (void **)&dlg))) {
        DWORD opt = 0;
        dlg->GetOptions(&opt);
        dlg->SetOptions(opt | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        dlg->SetTitle(L"Open Tracker project folder (the folder with project.mt)");
        if (!start.empty()) {
            size_t cut = start.find_last_of(L"\\/");      // start in the folder above the last project
            std::wstring parent = cut == std::wstring::npos ? start : start.substr(0, cut);
            IShellItem *si = nullptr;
            if (SUCCEEDED(SHCreateItemFromParsingName(parent.c_str(), nullptr, IID_IShellItem, (void **)&si))) {
                dlg->SetFolder(si);
                si->Release();
            }
        }
        if (SUCCEEDED(dlg->Show(GetAncestor(v->hwnd, GA_ROOT)))) {
            IShellItem *si = nullptr;
            if (SUCCEEDED(dlg->GetResult(&si))) {
                PWSTR path = nullptr;
                if (SUCCEEDED(si->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                    result = path;
                    CoTaskMemFree(path);
                }
                si->Release();
            }
        }
        dlg->Release();
    } else {
        logf("editor", "file dialog not available");
    }
    if (init == S_OK || init == S_FALSE) CoUninitialize();
    return result;
}

void open_project(View *v)
{
    bool test = false;
    std::wstring dir = pick_folder(v, &test);
    if (dir.empty()) return;
    Instance &in = *v->own.inst;
    Project p;
    LoadReport rep;
    std::string err;
    std::string dir8 = to_utf8(dir);
    if (!load_project_folder(dir, p, rep, err)) {
        logf("project", "instance %d: open \"%s\" failed: %s", in.id, dir8.c_str(), err.c_str());
        test_info().open_failed++;
        std::wstring msg = L"This folder is not a Tracker project:\n" + dir + L"\n\n" + from_utf8(err);
        if (!test) MessageBoxW(v->hwnd, msg.c_str(), L"PTVST", MB_OK | MB_ICONWARNING);
        return;
    }
    logf("project", "instance %d: opened \"%s\": project v%d, %d tracks, %d patterns, %d instruments, song %zu, tempo %.1f",
         in.id, dir8.c_str(), rep.project_version, p.trackCount, rep.patterns, rep.instruments, p.song.size(), p.tempo);
    for (const std::string &s : rep.problems) logf("project", "  skipped %s", s.c_str());
    {
        std::lock_guard<std::mutex> g(in.lock);
        in.project = std::move(p);
        in.pattern_length = in.project.pat.length();
    }
    v->cur_row = 0;
    v->first_track = 0;
    in.project_rev++;
    test_info().opened++;
    redraw(v);
}

bool on_key(View *v, int vk, bool ctrl, bool shift)
{
    switch (vk) {
    case VK_ESCAPE: toggle_rec(v); return true;
    case 'O': if (ctrl) { open_project(v); return true; } break;
    case VK_LEFT: move_cursor(v, 0, -1, 0); return true;
    case VK_RIGHT: move_cursor(v, 0, 1, 0); return true;
    case VK_UP: move_cursor(v, 0, 0, -1); return true;
    case VK_DOWN: move_cursor(v, 0, 0, 1); return true;
    case VK_PRIOR: if (ctrl) change_pattern(v, -1); else move_cursor(v, 0, 0, -16); return true;
    case VK_NEXT: if (ctrl) change_pattern(v, 1); else move_cursor(v, 0, 0, 16); return true;
    case VK_HOME: move_cursor(v, 0, 0, -kMaxSteps); return true;
    case VK_END: move_cursor(v, 0, 0, kMaxSteps); return true;
    case VK_TAB: move_cursor(v, shift ? -1 : 1, 0, 0); return true;
    case VK_OEM_PLUS: case VK_ADD: if (ctrl) { set_zoom(v, (v->zoom ? v->zoom : v->font_px) + 1); return true; } break;
    case VK_OEM_MINUS: case VK_SUBTRACT: if (ctrl) { set_zoom(v, (v->zoom ? v->zoom : v->font_px) - 1); return true; } break;
    case '0': case VK_NUMPAD0: if (ctrl) { set_zoom(v, 0); return true; } break;
    }
    return false;
}

void on_click(View *v, int x, int y)
{
    const Layout &L = v->L;
    POINT pt = {x, y};
    if (PtInRect(&v->btn_open, pt)) { open_project(v); return; }
    if (PtInRect(&v->btn_prev, pt)) { change_pattern(v, -1); return; }
    if (PtInRect(&v->btn_next, pt)) { change_pattern(v, 1); return; }
    if (x < L.num_w || y < L.grid_top || y >= L.grid_top + L.rows * L.row_h || L.track_w <= 0) return;
    int i = (x - L.num_w) / L.track_w;
    if (i >= L.vis_tracks) return;
    int t = v->first_track + i;
    int cx = (x - L.num_w - i * L.track_w - L.cell_pad) / (L.char_w > 0 ? L.char_w : 1);
    int col = cx < kColStart[1] ? 0 : cx < kColStart[2] ? 1 : cx < kColStart[3] ? 2 : 3;
    int r = (y - L.grid_top) / L.row_h;
    Instance &in = *v->own.inst;
    {
        std::lock_guard<std::mutex> g(in.lock);
        int s = v->top + r;     // rows as the last paint showed them
        if (s < 0 || s >= track_len(v, t)) return;
        v->cur_track = t;
        v->cur_col = col;
        v->cur_row = s;
    }
    redraw(v);
}

// Hosts like BlissDaw put the editor alone into a bare frame window that never passes
// keys on. When that frame holds the keyboard focus, take it, so the arrow keys work
// without clicking first. Never taken from a frame with other children (a docked editor).
void take_focus_from_frame(HWND hwnd)
{
    HWND parent = GetParent(hwnd);
    if (!parent || GetFocus() != parent) return;
    if (GetWindow(parent, GW_CHILD) != hwnd || GetWindow(hwnd, GW_HWNDNEXT)) return;
    SetFocus(hwnd);
}

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    View *v = (View *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
    case WM_NCCREATE: {
        v = (View *)((CREATESTRUCTW *)lp)->lpCreateParams;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)v);
        break;
    }
    case WM_CREATE:
        SetTimer(hwnd, 1, 30, nullptr);
        test_info().windows_alive++;
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, 1);
        test_info().windows_alive--;
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        if (v) paint(v, dc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_PRINTCLIENT:
        if (v) paint(v, (HDC)wp);
        return 0;
    case WM_SIZE:
        if (v) {
            v->w = LOWORD(lp);
            v->h = HIWORD(lp);
            redraw(v);
        }
        return 0;
    case WM_TIMER:
        if (v) {
            take_focus_from_frame(hwnd);
            Transport &tr = v->own.inst->transport;
            if (tr.row != v->seen_row || tr.playing != v->seen_playing || tr.tempo != v->seen_tempo ||
                v->own.inst->project_rev != v->seen_rev)
                redraw(v);
        }
        return 0;
    case WM_GETDLGCODE:
        return DLGC_WANTALLKEYS | DLGC_WANTARROWS | DLGC_WANTCHARS | DLGC_WANTTAB;
    case WM_KEYDOWN:
        if (v && on_key(v, (int)wp, GetKeyState(VK_CONTROL) < 0, GetKeyState(VK_SHIFT) < 0)) return 0;
        break;
    case WM_LBUTTONDOWN:
        SetFocus(hwnd);
        if (v) on_click(v, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;
    case WM_MOUSEWHEEL:
        if (v) {
            int notches = GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA;
            if (GET_KEYSTATE_WPARAM(wp) & MK_CONTROL) set_zoom(v, (v->zoom ? v->zoom : v->font_px) + notches);
            else move_cursor(v, 0, 0, -notches);
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool register_class()
{
    if (g_class) return true;
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof wc;
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = this_module();
    wc.hCursor = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW);
    wc.lpszClassName = kClassName;
    g_class = RegisterClassExW(&wc);
    if (!g_class) logf("editor", "RegisterClassEx failed, error %lu", GetLastError());
    return g_class != 0;
}

void destroy_window(View *v)
{
    if (v->hwnd) {
        DestroyWindow(v->hwnd);
        v->hwnd = nullptr;
    }
}

// ---- IPlugView ----
View *V(void *t) { return (View *)t; }
bool iid_eq(const void *a, const void *b) { return !memcmp(a, b, 16); }

tres CALL v_qi(void *t, const Steinberg_TUID iid, void **o)
{
    if (iid_eq(iid, Steinberg_FUnknown_iid) || iid_eq(iid, Steinberg_IPlugView_iid)) {
        V(t)->refs++;
        *o = t;
        return Steinberg_kResultOk;
    }
    *o = nullptr;
    return Steinberg_kNoInterface;
}
Steinberg_uint32 CALL v_addref(void *t) { return (Steinberg_uint32)++V(t)->refs; }
Steinberg_uint32 CALL v_release(void *t)
{
    View *v = V(t);
    int r = --v->refs;
    if (r == 0) {
        destroy_window(v);
        if (v->font) DeleteObject(v->font);
        EditorOwner o = v->own;
        delete v;
        test_info().views_alive--;
        o.release(o.obj);
    }
    return (Steinberg_uint32)r;
}
tres CALL v_supported(void *t, Steinberg_FIDString type)
{
    (void)t;
    return type && !strcmp(type, Steinberg_kPlatformTypeHWND) ? Steinberg_kResultTrue : Steinberg_kResultFalse;
}
tres CALL v_attached(void *t, void *parent, Steinberg_FIDString type)
{
    View *v = V(t);
    if (!parent || !type || strcmp(type, Steinberg_kPlatformTypeHWND)) return Steinberg_kResultFalse;
    if (!register_class()) return Steinberg_kResultFalse;
    destroy_window(v);
    v->hwnd = CreateWindowExW(0, kClassName, L"PTVST", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 0, 0, v->w, v->h,
                              (HWND)parent, nullptr, this_module(), v);
    if (!v->hwnd) {
        logf("editor", "CreateWindowEx failed, error %lu", GetLastError());
        return Steinberg_kResultFalse;
    }
    take_focus_from_frame(v->hwnd);
    logf("editor", "instance %d: window attached, %d x %d, dpi %d", v->own.inst->id, v->w, v->h, window_dpi(v->hwnd));
    return Steinberg_kResultOk;
}
tres CALL v_removed(void *t)
{
    View *v = V(t);
    logf("editor", "instance %d: window removed", v->own.inst->id);
    destroy_window(v);
    return Steinberg_kResultOk;
}
tres CALL v_wheel(void *t, float) { (void)t; return Steinberg_kResultFalse; }
// Keys the host sends through IPlugView (VST3 VirtualKeyCodes from pluginterfaces/base/keycodes.h).
tres CALL v_key_down(void *t, Steinberg_char16 ch, Steinberg_int16 code, Steinberg_int16 mods)
{
    View *v = V(t);
    int vk = 0;
    switch (code) {
    case 2: vk = VK_TAB; break;
    case 6: vk = VK_ESCAPE; break;
    case 9: vk = VK_END; break;
    case 10: vk = VK_HOME; break;
    case 11: vk = VK_LEFT; break;
    case 12: vk = VK_UP; break;
    case 13: vk = VK_RIGHT; break;
    case 14: vk = VK_DOWN; break;
    case 15: vk = VK_PRIOR; break;
    case 16: vk = VK_NEXT; break;
    case 0:
        if (ch == '+') vk = VK_OEM_PLUS;
        else if (ch == '-') vk = VK_OEM_MINUS;
        else if (ch == '0') vk = '0';
        else if (ch == 'o' || ch == 'O') vk = 'O';
        break;
    }
    bool shift = (mods & 1) != 0, ctrl = (mods & (4 | 8)) != 0;   // kShiftKey, kCommandKey (Ctrl on Windows), kControlKey
    return vk && on_key(v, vk, ctrl, shift) ? Steinberg_kResultTrue : Steinberg_kResultFalse;
}
tres CALL v_key_up(void *t, Steinberg_char16, Steinberg_int16, Steinberg_int16) { (void)t; return Steinberg_kResultFalse; }
tres CALL v_get_size(void *t, Steinberg_ViewRect *r)
{
    if (!r) return Steinberg_kInvalidArgument;
    r->left = r->top = 0;
    r->right = V(t)->w;
    r->bottom = V(t)->h;
    return Steinberg_kResultOk;
}
tres CALL v_on_size(void *t, Steinberg_ViewRect *r)
{
    View *v = V(t);
    if (!r) return Steinberg_kInvalidArgument;
    v->w = r->right - r->left;
    v->h = r->bottom - r->top;
    if (v->w < 1) v->w = 1;
    if (v->h < 1) v->h = 1;
    {
        std::lock_guard<std::mutex> g(v->own.inst->lock);
        v->own.inst->prefs.width = v->w;
        v->own.inst->prefs.height = v->h;
    }
    if (v->hwnd) SetWindowPos(v->hwnd, nullptr, 0, 0, v->w, v->h, SWP_NOZORDER | SWP_NOMOVE | SWP_NOACTIVATE);
    return Steinberg_kResultOk;
}
tres CALL v_focus(void *t, Steinberg_TBool) { (void)t; return Steinberg_kResultOk; }
tres CALL v_set_frame(void *t, Steinberg_IPlugFrame *f)
{
    V(t)->frame = f;
    return Steinberg_kResultOk;
}
tres CALL v_can_resize(void *t) { (void)t; return Steinberg_kResultTrue; }
tres CALL v_check_size(void *t, Steinberg_ViewRect *r)
{
    (void)t;
    if (!r) return Steinberg_kInvalidArgument;
    if (r->right - r->left < kMinW) r->right = r->left + kMinW;
    if (r->bottom - r->top < kMinH) r->bottom = r->top + kMinH;
    return Steinberg_kResultTrue;
}
const Steinberg_IPlugViewVtbl g_view_vt = {v_qi, v_addref, v_release, v_supported, v_attached, v_removed, v_wheel,
                                           v_key_down, v_key_up, v_get_size, v_on_size, v_focus, v_set_frame, v_can_resize,
                                           v_check_size};

} // namespace

Steinberg_IPlugView *editor_create(const EditorOwner &owner)
{
    View *v = new (std::nothrow) View;
    if (!v) return nullptr;
    v->vtbl = &g_view_vt;
    v->own = owner;
    {
        std::lock_guard<std::mutex> g(owner.inst->lock);
        v->w = owner.inst->prefs.width < kMinW ? kMinW : owner.inst->prefs.width;
        v->h = owner.inst->prefs.height < kMinH ? kMinH : owner.inst->prefs.height;
        v->zoom = owner.inst->prefs.zoom;
    }
    owner.addref(owner.obj);
    test_info().views_alive++;
    logf("editor", "instance %d: view created, %d x %d", owner.inst->id, v->w, v->h);
    return (Steinberg_IPlugView *)v;
}

void editor_shutdown()
{
    if (g_class) {
        UnregisterClassW(kClassName, this_module());
        g_class = 0;
    }
}

} // namespace ptv

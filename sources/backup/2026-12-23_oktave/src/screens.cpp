// screens.cpp - see screens.h
#include "screens.h"
#include "ce_format.h"
#include "ce_tables.h"
#include "editor_ui.h"
#include "project_io.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>

namespace ptv {
namespace screens {

using namespace ui;

namespace {

// screen colors (CE default theme: white bars on black, grey labels, red frame on the selection)
enum : uint32_t {
    kScrBg = 0x080808,
    kScrHead = 0x000000,
    kScrHeadLine = 0xffffff,
    kBarBox = 0x141414,
    kBarBoxOff = 0x0e0e0e,
    kBarFill = 0xf2f2f2,
    kBarFillOff = 0x262626,
    kLabelBg = 0x0c0c0c,
    kLabelLine = 0x2c2c2c,
    kLabelName = 0x9a9a9a,
    kLabelValue = 0xffffff,
    kLabelOff = 0x4a4a4a,
    kListText = 0xe0e0e0,
    kListDim = 0x8a8a8a,
    kScroll = 0x1c1c1c,
    kScrollThumb = 0x6a6a6a,
};

bool ends_with_i(const std::wstring &s, const wchar_t *ext)
{
    size_t k = wcslen(ext);
    return s.size() >= k && !_wcsicmp(s.c_str() + s.size() - k, ext);
}

bool is_root(const std::wstring &dir) { return dir.size() == 3 && dir[1] == L':' && dir[2] == L'\\'; }

std::wstring join(const std::wstring &dir, const std::wstring &name)
{
    if (dir.empty()) return name;
    return dir.back() == L'\\' ? dir + name : dir + L"\\" + name;
}

bool less_i(const Entry &a, const Entry &b) { return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0; }

} // namespace

// text cut to max_chars characters (monospace font)
std::string cut(const std::string &s, int max_chars)
{
    if (max_chars < 1) return std::string();
    return (int)s.size() > max_chars ? s.substr(0, (size_t)max_chars) : s;
}

void text_center(HDC dc, int x, int w, int y, const Metrics &m, const char *s, uint32_t c)
{
    std::string t = cut(s, w / (m.char_w > 0 ? m.char_w : 1));
    int tw = (int)t.size() * m.char_w;
    text(dc, x + (w - tw) / 2, y, t.c_str(), c);
}

// The strip below the title bar: screen name on the left, instrument on the right (CE titleBar)
int draw_header(HDC dc, const Metrics &m, RECT area, const char *title, const std::string &right)
{
    int h = m.row_h + m.row_h / 4;
    fill(dc, area.left, area.top, area.right - area.left, h, kScrHead);
    fill(dc, area.left, area.top + h - 1, area.right - area.left, 1, kScrHeadLine);
    int ty = area.top + (h - m.char_h) / 2;
    text(dc, area.left + m.char_w, ty, title, kBarText);
    int rw = (int)right.size() * m.char_w;
    int room = area.right - area.left - (int)strlen(title) * m.char_w - 4 * m.char_w;
    std::string r = cut(right, room / (m.char_w > 0 ? m.char_w : 1));
    rw = (int)r.size() * m.char_w;
    text(dc, area.right - rw - m.char_w, ty, r.c_str(), kBarText);
    return h;
}

// The label row at the bottom: 8 cells, name above value (CE: label[i], two lines)
int footer_height(const Metrics &m) { return 2 * m.row_h + m.row_h / 2; }

void draw_footer_cell(HDC dc, const Metrics &m, RECT r, const char *name, const char *value, bool active)
{
    int fh = r.bottom - r.top;
    if (value && value[0]) {
        int y1 = r.top + fh / 2 - m.char_h - 1, y2 = r.top + fh / 2 + 1;
        text_center(dc, r.left, r.right - r.left, y1, m, name, active ? kLabelName : kLabelOff);
        text_center(dc, r.left, r.right - r.left, y2, m, value, active ? kLabelValue : kLabelOff);
    } else {
        text_center(dc, r.left, r.right - r.left, r.top + (fh - m.char_h) / 2, m, name, active ? kLabelValue : kLabelOff);
    }
}

// A bar like cBar: box, then the fill from the bottom (0..100) or from the middle (-100..100)
void draw_bar(HDC dc, const Metrics &m, RECT col, int value, bool bipolar, bool active)
{
    int padx = (col.right - col.left) / 10, pady = m.row_h / 2;
    int x = col.left + padx, w = col.right - col.left - 2 * padx;
    int y = col.top + pady, h = col.bottom - col.top - 2 * pady;
    if (w < 4 || h < 8) return;
    fill(dc, x, y, w, h, active ? kBarBox : kBarBoxOff);
    int bx = x + 2, bw = w - 4, by = y + 2, bh = h - 4;
    uint32_t c = active ? kBarFill : kBarFillOff;
    int line = bh / 120 > 2 ? bh / 120 : 2;
    if (!bipolar) {
        if (value < 0) value = 0;
        if (value > 100) value = 100;
        int fh = bh * value / 100;
        if (fh < line) fh = line;
        fill(dc, bx, by + bh - fh, bw, fh, c);
    } else {
        if (value < -100) value = -100;
        if (value > 100) value = 100;
        int mid = by + bh / 2;
        int fh = (bh / 2) * (value < 0 ? -value : value) / 100;
        if (fh < line) fh = line;
        if (value >= 0) fill(dc, bx, mid - fh + (value == 0 ? line / 2 : 0), bw, fh, c);
        else fill(dc, bx, mid, bw, fh, c);
    }
}

namespace {
// the two page dots under "More" / "Back"
void draw_page_dots(HDC dc, const Metrics &m, RECT r, int page)
{
    int s = m.char_h / 3 > 3 ? m.char_h / 3 : 3;
    int cy = r.top + (r.bottom - r.top) / 2 + m.char_h / 2 + 1;
    int cx = r.left + (r.right - r.left) / 2;
    for (int i = 0; i < 2; i++) {
        int x = cx + (i == 0 ? -s - s / 2 : s / 2);
        HBRUSH br = CreateSolidBrush(rgb(i == page ? kLabelValue : kLabelOff));
        HGDIOBJ ob = SelectObject(dc, br);
        HGDIOBJ op = SelectObject(dc, GetStockObject(NULL_PEN));
        Ellipse(dc, x, cy, x + s + 1, cy + s + 1);
        SelectObject(dc, op);
        SelectObject(dc, ob);
        DeleteObject(br);
    }
}

const char *const kPlayModes[] = {"Single shot", "Forward loop", "Backward loop", "Pingpong loop",
                                  "Slice", "Beat slice", "Wavetable", "Granular"};

} // namespace

// ================= browser =================
void browse(Browser &b, const std::wstring &dir_in)
{
    std::wstring dir = dir_in;
    while (dir.size() > 3 && (dir.back() == L'\\' || dir.back() == L'/')) dir.pop_back();
    if (dir.size() == 2 && dir[1] == L':') dir += L'\\';
    b.dir = dir;
    b.items.clear();
    b.sel = 0;
    b.top = 0;
    if (dir.empty()) {                                  // the drives
        DWORD mask = GetLogicalDrives();
        for (int i = 0; i < 26; i++) {
            if (!(mask & (1u << i))) continue;
            Entry e;
            e.name = std::wstring(1, (wchar_t)(L'A' + i)) + L":";
            e.drive = true;
            b.items.push_back(e);
        }
        return;
    }
    Entry up;
    up.name = L"..";
    up.up = true;
    b.items.push_back(up);
    std::vector<Entry> dirs, files;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(join(dir, L"*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            std::wstring n = fd.cFileName;
            if (n.empty() || n[0] == L'.') continue;     // ".", "..", hidden Unix-style names
            if (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) continue;
            Entry e;
            e.name = n;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (!_wcsicmp(n.c_str(), L"workspace")) continue;
                e.dir = true;
                dirs.push_back(e);
            } else if (ends_with_i(n, L".wav") || ends_with_i(n, L".pti")) {
                files.push_back(e);
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::sort(dirs.begin(), dirs.end(), less_i);
    std::sort(files.begin(), files.end(), less_i);
    b.items.insert(b.items.end(), dirs.begin(), dirs.end());
    b.items.insert(b.items.end(), files.begin(), files.end());
}

void browse_up(Browser &b)
{
    if (b.dir.empty()) return;
    std::wstring from, parent;
    if (is_root(b.dir)) {
        from = b.dir.substr(0, 2);
        parent.clear();
    } else {
        size_t cut_at = b.dir.find_last_of(L'\\');
        if (cut_at == std::wstring::npos) return;
        from = b.dir.substr(cut_at + 1);
        parent = b.dir.substr(0, cut_at);
    }
    browse(b, parent);
    for (size_t i = 0; i < b.items.size(); i++)
        if (!_wcsicmp(b.items[i].name.c_str(), from.c_str()) && !b.items[i].up) b.sel = (int)i;
}

bool browse_enter(Browser &b)
{
    if (b.sel < 0 || b.sel >= (int)b.items.size()) return false;
    const Entry e = b.items[b.sel];
    if (e.up) { browse_up(b); return true; }
    if (e.drive) { browse(b, e.name + L"\\"); return true; }
    if (e.dir) { browse(b, join(b.dir, e.name)); return true; }
    return false;
}

std::string entry_text(const Entry &e)
{
    if (e.up) return "/..";
    if (e.dir) return "/" + to_utf8(e.name);
    return to_utf8(e.name);
}

std::wstring entry_path(const Browser &b, const Entry &e)
{
    if (e.drive) return e.name + L"\\";
    return join(b.dir, e.name);
}

// ================= file facts =================
WavInfo read_wav_info(const std::wstring &path)
{
    WavInfo w;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return w;
    auto rd = [&](void *p, DWORD n) { DWORD got = 0; return ReadFile(h, p, n, &got, nullptr) && got == n; };
    uint8_t riff[12];
    bool fmt = false;
    uint32_t data = 0;
    bool have_data = false;
    if (rd(riff, 12) && !memcmp(riff, "RIFF", 4) && !memcmp(riff + 8, "WAVE", 4)) {
        for (int k = 0; k < 64 && !(fmt && have_data); k++) {
            uint8_t ch[8];
            if (!rd(ch, 8)) break;
            uint32_t size = ch[4] | (ch[5] << 8) | (ch[6] << 16) | ((uint32_t)ch[7] << 24);
            if (!memcmp(ch, "fmt ", 4) && size >= 16) {
                uint8_t f[16];
                if (!rd(f, 16)) break;
                w.format = f[0] | (f[1] << 8);
                w.channels = f[2] | (f[3] << 8);
                w.rate = (int)(f[4] | (f[5] << 8) | (f[6] << 16) | ((uint32_t)f[7] << 24));
                w.bits = f[14] | (f[15] << 8);
                if (w.format == 0xFFFE && size >= 26) {          // WAVE_FORMAT_EXTENSIBLE: the sub format
                    uint8_t x[10];
                    if (rd(x, 10)) w.format = x[8] | (x[9] << 8);
                    size -= 10;
                }
                fmt = true;
                LARGE_INTEGER skip;
                skip.QuadPart = (LONGLONG)(size - 16) + (size & 1);
                SetFilePointerEx(h, skip, nullptr, FILE_CURRENT);
            } else {
                if (!memcmp(ch, "data", 4)) { data = size; have_data = true; }
                LARGE_INTEGER skip;
                skip.QuadPart = (LONGLONG)size + (size & 1);
                if (!have_data || !fmt) SetFilePointerEx(h, skip, nullptr, FILE_CURRENT);
            }
        }
    }
    CloseHandle(h);
    if (fmt && have_data && w.channels > 0 && w.bits > 0 && w.rate > 0) {
        w.frames = data / (uint32_t)(w.channels * ((w.bits + 7) / 8));
        w.ok = true;
    }
    return w;
}

std::vector<std::string> file_info(const std::wstring &path)
{
    std::vector<std::string> r;
    size_t s = path.find_last_of(L'\\');
    std::string name = to_utf8(s == std::wstring::npos ? path : path.substr(s + 1));
    char b[96];
    if (ends_with_i(path, L".wav")) {
        r.push_back(name);
        WavInfo w = read_wav_info(path);
        if (!w.ok) {
            r.push_back("Not a WAV file the");
            r.push_back("Tracker can read");
            return r;
        }
        snprintf(b, sizeof b, "%s, %d Hz", w.format == 3 ? "WAV float" : w.format == 1 ? "WAV" : "WAV (packed)", w.rate);
        r.push_back(b);
        if (w.channels == 1) snprintf(b, sizeof b, "%d bit, mono", w.bits);
        else if (w.channels == 2) snprintf(b, sizeof b, "%d bit, stereo", w.bits);
        else snprintf(b, sizeof b, "%d bit, %d channels", w.bits, w.channels);
        r.push_back(b);
        snprintf(b, sizeof b, "%.2f s", (double)w.frames / w.rate);
        r.push_back(b);
        snprintf(b, sizeof b, "%u samples", (unsigned)w.frames);
        r.push_back(b);
    } else if (ends_with_i(path, L".pti")) {
        r.push_back(name);
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        uint8_t d[512];
        DWORD got = 0;
        LARGE_INTEGER sz{};
        bool ok = h != INVALID_HANDLE_VALUE && GetFileSizeEx(h, &sz) && ReadFile(h, d, sizeof d, &got, nullptr);
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        ce::InstrumentInfo ii;
        std::string err;
        if (!ok || !ce::read_instrument_file(d, got, (size_t)sz.QuadPart, ii, err)) {
            r.push_back("Not a Tracker instrument");
            return r;
        }
        r.push_back("Tracker instrument");
        r.push_back("Sample: " + ii.in.sample);
        r.push_back(std::string("Mode: ") + (ii.in.play_mode < 8 ? kPlayModes[ii.in.play_mode] : "?"));
    }
    return r;
}

// ================= values =================
void volume_text(uint8_t v, char *out, size_t n)
{
    float a = ce::kAmpLog[v > 100 ? 100 : v];
    if (a <= 0.0f) snprintf(out, n, "-inf dB");
    else snprintf(out, n, "%0.02f dB", 20.0f * log10f(a));
}

void send_text(uint8_t v, char *out, size_t n)
{
    float a = ce::kSendsAmpLog[v > 100 ? 100 : v];
    if (a <= 0.0f) snprintf(out, n, "-inf dB");
    else snprintf(out, n, "%0.02f dB", 20.0f * log10f(a));
}

const char *filter_name(const Instrument &in)
{
    if (!in.filter_enable) return "Disabled";
    return in.filter_type == 0 ? "Low-pass" : in.filter_type == 1 ? "High-pass" : "Band-pass";
}

std::string instrument_label(int index, const Instrument &in)
{
    char b[64];
    if (in.active) snprintf(b, sizeof b, "%d. %s", index + 1, in.sample.c_str());
    else snprintf(b, sizeof b, "%d.", index + 1);
    return b;
}

// ================= Instrument Parameters =================
void draw_params(HDC dc, const Metrics &m, RECT area, int index, const Instrument &in, int page, int col,
                 ParamsDrawn &out)
{
    memset(&out, 0, sizeof out);
    fill(dc, area.left, area.top, area.right - area.left, area.bottom - area.top, kScrBg);
    int hh = draw_header(dc, m, area, page == 0 ? "Instrument Parameters 1/2" : "Instrument Effects",
                         instrument_label(index, in));
    int fh = footer_height(m);
    int top = area.top + hh, foot = area.bottom - fh;
    int w = area.right - area.left;
    fill(dc, area.left, foot, w, fh, kLabelBg);
    char v[kParamCols][32] = {};
    const char *names[kParamCols] = {};
    for (int i = 0; i < kParamCols; i++) {
        int x0 = area.left + w * i / kParamCols, x1 = area.left + w * (i + 1) / kParamCols;
        RECT c = {x0, top, x1, foot};
        RECT f = {x0, foot, x1, area.bottom};
        out.col[i] = {x0, top, x1, area.bottom};
        if (i > 0) fill(dc, x0, foot + fh / 6, 1, fh - fh / 3, kLabelLine);
        bool active = true;
        if (page == 0) {
            switch (i) {
            case 0: names[i] = "Volume"; volume_text(in.volume, v[i], 32); draw_bar(dc, m, c, in.volume, false, true); break;
            case 1:
                names[i] = "Panning";
                snprintf(v[i], 32, "%d", in.panning - 50);
                draw_bar(dc, m, c, in.panning * 2 - 100, true, true);
                break;
            case 2:
                names[i] = "Tune";
                snprintf(v[i], 32, "%d", in.tune);
                draw_bar(dc, m, c, in.tune * 100 / 24, true, true);
                break;
            case 3:
                names[i] = "Finetune";
                snprintf(v[i], 32, "%d", in.fine_tune);
                draw_bar(dc, m, c, in.fine_tune, true, true);
                break;
            case 4: {
                names[i] = "Filter Type";
                snprintf(v[i], 32, "%s", filter_name(in));
                static const char *const kModes[4] = {"Disabled", "Low-pass", "High-pass", "Band-pass"};
                int pos = !in.filter_enable ? 0 : in.filter_type == 0 ? 1 : in.filter_type == 1 ? 2 : 3;
                int rh = m.row_h + m.row_h / 4, ly = top + m.row_h / 3;
                for (int k = 0; k < 4; k++) {
                    int ry = ly + k * rh;
                    out.filter_mode[k] = {x0 + m.char_w / 2, ry, x1 - m.char_w / 2, ry + rh};
                    text(dc, x0 + m.char_w, ry + (rh - m.char_h) / 2, kModes[k], kListText);
                    if (k == pos) frame(dc, out.filter_mode[k], 2, kLabelValue);
                }
                break;
            }
            case 5: {
                names[i] = "Cutoff";
                int cv = (uint8_t)(in.cutoff * 100);
                snprintf(v[i], 32, "%d", cv);
                active = in.filter_enable;
                draw_bar(dc, m, c, cv, false, active);
                break;
            }
            case 6: {
                names[i] = "Resonance";
                int rv = (uint8_t)(((in.resonance - ce::kResonanceMin) / (ce::kResonanceMax - ce::kResonanceMin)) * 100);
                snprintf(v[i], 32, "%d", rv);
                active = in.filter_enable;
                draw_bar(dc, m, c, rv, false, active);
                break;
            }
            case 7: names[i] = "More"; break;
            }
        } else {
            switch (i) {
            case 0:
                names[i] = "Overdrive";
                snprintf(v[i], 32, "%d", in.overdrive);
                draw_bar(dc, m, c, in.overdrive, false, true);
                break;
            case 1: {
                names[i] = "Bit depth";
                snprintf(v[i], 32, "%d", in.bit_depth);
                int bd = (in.bit_depth - ce::kBitDepthMin) * 100 / (ce::kBitDepthMax - ce::kBitDepthMin);
                draw_bar(dc, m, c, bd, false, true);
                break;
            }
            case 2: names[i] = "Reverb send"; send_text(in.reverb_send, v[i], 32); draw_bar(dc, m, c, in.reverb_send, false, true); break;
            case 3: names[i] = "Delay send"; send_text(in.delay_send, v[i], 32); draw_bar(dc, m, c, in.delay_send, false, true); break;
            case 4: names[i] = "Instrument"; snprintf(v[i], 32, "MIDI Mapping"); active = false; break;
            case 5: names[i] = ""; break;
            case 6: names[i] = "Save .pti"; active = false; break;
            case 7: names[i] = "Back"; break;
            }
        }
        draw_footer_cell(dc, m, f, names[i], v[i], active);
        if (i == 7) draw_page_dots(dc, m, f, page);
        snprintf(out.name[i], sizeof out.name[i], "%s", names[i] ? names[i] : "");
        snprintf(out.value[i], sizeof out.value[i], "%s", v[i]);
    }
    // the chosen parameter: red frame (CE: frameData)
    if (col >= 0 && col < kParamCols) {
        RECT c = out.col[col];
        c.bottom = foot;
        int th = m.char_w / 3 > 2 ? m.char_w / 3 : 2;
        frame(dc, c, th, kRed);
    }
}

// ================= Sample Loader =================
void draw_loader(HDC dc, const Metrics &m, RECT area, Browser &b, const Project &pr, int cur_instr, int &instr_top,
                 int focus, const std::vector<std::string> &info, LoaderDrawn &out)
{
    fill(dc, area.left, area.top, area.right - area.left, area.bottom - area.top, kScrBg);
    int hh = draw_header(dc, m, area, "Sample Loader", instrument_label(cur_instr, pr.instrument[cur_instr]));
    int fh = footer_height(m);
    int top = area.top + hh, foot = area.bottom - fh;
    int w = area.right - area.left;
    auto colx = [&](int i) { return area.left + w * i / kParamCols; };
    out.files = {colx(0), top, colx(3), foot};
    out.instrs = {colx(3), top, colx(6), foot};
    out.info = {colx(6), top, area.right, foot};
    int th = m.char_w / 3 > 2 ? m.char_w / 3 : 2;
    int head = m.row_h + m.row_h / 2;
    int rh = m.row_h + m.row_h / 4;
    out.list_y = top + head;
    out.list_row_h = rh;
    int rows = (foot - out.list_y - th) / rh;
    if (rows < 1) rows = 1;
    out.file_rows = out.instr_rows = rows;

    auto panel_title = [&](const RECT &r, const std::string &t) {
        text_center(dc, r.left, r.right - r.left, top + (head - m.char_h) / 2, m, t.c_str(), kBarText);
    };
    auto list = [&](const RECT &r, int count, int sel, int &first, bool focused, auto &&row_text) {
        if (sel < first) first = sel;
        if (sel >= first + rows) first = sel - rows + 1;
        if (first > count - rows) first = count - rows;
        if (first < 0) first = 0;
        int maxc = (r.right - r.left - 3 * m.char_w) / (m.char_w > 0 ? m.char_w : 1);
        for (int k = 0; k < rows && first + k < count; k++) {
            int i = first + k, y = out.list_y + k * rh;
            std::string s = cut(row_text(i), maxc);
            text(dc, r.left + m.char_w, y + (rh - m.char_h) / 2, s.c_str(), kListText);
            if (i == sel)
                frame(dc, {r.left + th + 2, y, r.right - th - m.char_w / 2 - 2, y + rh}, 2, focused ? kRed : kLabelValue);
        }
        if (count > rows) {                                  // scroll bar
            int sx = r.right - th - m.char_w / 2, sw = m.char_w / 3 > 2 ? m.char_w / 3 : 2;
            int sy = out.list_y, sh = rows * rh;
            fill(dc, sx, sy, sw, sh, kScroll);
            int tsz = sh * rows / count;
            if (tsz < m.row_h) tsz = m.row_h;
            int ty = sy + (sh - tsz) * first / (count - rows);
            fill(dc, sx, ty, sw, tsz, kScrollThumb);
        }
        if (focused) frame(dc, r, th, kRed);
    };

    // files
    std::string where = b.dir.empty() ? "Computer" : to_utf8(b.dir);
    int title_chars = (out.files.right - out.files.left) / m.char_w - 2;
    if (title_chars > 3 && (int)where.size() > title_chars)
        where = "..." + where.substr(where.size() - (size_t)(title_chars - 3));
    panel_title(out.files, where);
    if (b.items.empty()) b.sel = 0;
    else if (b.sel >= (int)b.items.size()) b.sel = (int)b.items.size() - 1;
    list(out.files, (int)b.items.size(), b.sel, b.top, focus == 0, [&](int i) { return entry_text(b.items[i]); });
    if (b.items.empty())
        text(dc, out.files.left + m.char_w, out.list_y + (rh - m.char_h) / 2, "(nothing here)", kListDim);

    // instruments (CE listInstrumentSlots: "1.name")
    panel_title(out.instrs, "Instruments");
    list(out.instrs, kInstruments, cur_instr, instr_top, focus == 1, [&](int i) {
        char s[64];
        if (pr.instrument[i].active) snprintf(s, sizeof s, "%d.%s", i + 1, pr.instrument[i].sample.c_str());
        else snprintf(s, sizeof s, "%d.", i + 1);
        return std::string(s);
    });

    // information about the selected file
    panel_title(out.info, "File");
    int maxc = (out.info.right - out.info.left - 2 * m.char_w) / (m.char_w > 0 ? m.char_w : 1);
    for (size_t k = 0; k < info.size(); k++) {
        int y = out.list_y + (int)k * m.row_h;
        if (y + m.row_h > foot) break;
        text(dc, out.info.left + m.char_w, y, cut(info[k], maxc).c_str(), k == 0 ? kListText : kListDim);
    }
    fill(dc, out.info.left, top + th, 1, foot - top - 2 * th, kLabelLine);

    // label row (CE: Enter, Add next, Preview, Rename, Import, Delete unused, Preview Vol, Mem)
    fill(dc, area.left, foot, w, fh, kLabelBg);
    bool can_enter = focus == 0 && b.sel >= 0 && b.sel < (int)b.items.size() &&
                     (b.items[b.sel].dir || b.items[b.sel].up || b.items[b.sel].drive);
    struct Cell { const char *name, *value; bool active; };
    bool can_import = focus == 0 && b.sel >= 0 && b.sel < (int)b.items.size() &&
                      !b.items[b.sel].dir && !b.items[b.sel].up && !b.items[b.sel].drive;
    const Cell cells[kParamCols] = {{"Enter", "", can_enter},   {"Add next", "", false}, {"Preview", "", false},
                                    {"Rename", "", false},      {"Import", "", can_import}, {"Delete", "unused", false},
                                    {"Preview Vol", "--", false}, {"Mem: RAM", "--", false}};
    for (int i = 0; i < kParamCols; i++) {
        RECT f = {colx(i), foot, i == kParamCols - 1 ? area.right : colx(i + 1), area.bottom};
        out.footer[i] = f;
        if (i > 0) fill(dc, f.left, foot + fh / 6, 1, fh - fh / 3, kLabelLine);
        draw_footer_cell(dc, m, f, cells[i].name, cells[i].value, cells[i].active);
    }
}

} // namespace screens
} // namespace ptv

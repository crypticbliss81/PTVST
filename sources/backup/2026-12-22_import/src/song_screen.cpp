// song_screen.cpp - see song_screen.h
#include "song_screen.h"
#include "editor_ui.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace ptv {
namespace song {

using namespace ui;
using screens::Metrics;

namespace {
// CE: songPlayerColors, dark theme
constexpr uint32_t kText = 0xffffff, kBlock = 0xffffff, kNameMuted = 0x333333, kBlockMuted = 0x444344, kEmpty = 0x121212,
                   kArea = 0x0a0a0a, kScroll = 0x000000, kThumb = 0x575757, kBlockWaits = 0x8c8c8c, kLabelLine = 0x2c2c2c;

void play_icon(HDC dc, int x, int y, int size, bool loop)
{
    HGDIOBJ brush = SelectObject(dc, GetStockObject(DC_BRUSH)), pen = SelectObject(dc, GetStockObject(DC_PEN));
    SetDCBrushColor(dc, rgb(kText)); SetDCPenColor(dc, rgb(kText));
    if (!loop) {
        POINT p[] = {{x, y}, {x + size * 4 / 5, y + size / 2}, {x, y + size}};
        Polygon(dc, p, 3);
    } else {                                     // a ring with a gap at the top right, an arrow at its end
        HPEN thick = CreatePen(PS_SOLID, std::max(2, size / 7), rgb(kText));
        SelectObject(dc, thick);
        int a = size / 8;
        Arc(dc, x + a, y + a, x + size - a, y + size - a, x + size / 2, y, x + size, y + size / 2);
        SelectObject(dc, GetStockObject(DC_PEN));
        DeleteObject(thick);
        POINT p[] = {{x + size / 2, y - size / 8}, {x + size * 7 / 8, y + size / 6}, {x + size / 2, y + size * 9 / 20}};
        Polygon(dc, p, 3);
    }
    SelectObject(dc, brush); SelectObject(dc, pen);
}

void push(std::vector<Undo> &to, const Undo &u)
{
    if (to.size() == 100) to.erase(to.begin());
    to.push_back(u);
}

void store(Project &p, State &s, int number, const Pattern &next)
{
    const Pattern *old = find_pattern(p, number);
    Undo u;
    u.number = number;
    if (old) u.pattern = *old;
    push(s.undo, u);
    s.redo.clear();
    if (number == p.pattern) p.pat = next;
    p.patterns[number] = next;
}
} // namespace

Selection State::selection(int row) const
{
    return {std::min(track, from_track), std::abs(track - from_track) + 1, std::min(row, from_row), std::abs(row - from_row) + 1};
}

RECT Drawn::block(int track, int line) const
{
    int bx = x + track * (cell_w + gap), by = y + line * (cell_h + gap);
    return {bx, by, bx + cell_w, by + cell_h};
}

bool Drawn::block_at(POINT p, int &track, int &line) const
{
    if (!PtInRect(&grid, p) || p.y < y) return false;
    track = std::clamp((int)(p.x - x) / (cell_w + gap), 0, tracks - 1);
    line = (int)(p.y - y) / (cell_h + gap);
    return line < rows;
}

const Pattern *find_pattern(const Project &p, int number)
{
    if (number == p.pattern) return &p.pat;
    auto it = p.patterns.find(number);
    return it == p.patterns.end() ? nullptr : &it->second;
}

bool track_used(const Pattern &p, int track)     // CE: updatePatternBitmask
{
    const Track &t = p.track[track];
    for (int i = 0; i < p.length(); i++)
        if (t.step[i].note != kNoteEmpty || t.step[i].fx[0].type || t.step[i].fx[1].type || t.step[i].instrument >= kInstruments) return true;
    return false;
}

static bool pattern_used(const Pattern &p)
{
    for (int t = 0; t < kMaxTracks; t++) if (track_used(p, t)) return true;
    return false;
}

int empty_pattern(const Project &p)
{
    for (int n = 1; n <= kMaxPattern; n++) {
        const Pattern *q = find_pattern(p, n);
        if (!q || !pattern_used(*q)) return n;
    }
    return 0;
}

void copy_blocks(Project &p, State &s, int row)
{
    if (!s.copied) return;
    const int song = (int)p.song.size();
    const Selection to = s.selection(row);
    for (int i = 0; i < s.clip.rows && s.clip.row + i < song && to.row + i < song; i++) {
        const Pattern *from = find_pattern(p, p.song[s.clip.row + i]);
        const int number = p.song[to.row + i];
        const int tracks = std::min({s.clip.tracks, p.trackCount - s.clip.track, p.trackCount - to.track});
        if (!from || tracks < 1) continue;
        const Pattern source = *from;            // it may be the target as well
        const Pattern *old = find_pattern(p, number);
        Pattern next = old ? *old : Pattern();
        const bool fresh = !old || !pattern_used(*old);
        for (int t = 0; t < tracks; t++) {
            Track &d = next.track[to.track + t];
            for (int k = 0; k < kMaxSteps; k++) {
                Step x = source.track[s.clip.track + t].step[k];
                if (to.track + t >= 8 && x.instrument < kInstruments) {     // sample notes mean nothing to a MIDI track
                    if (!x.noteOff()) x.note = kNoteEmpty;
                    x.instrument = 0;
                }
                d.step[k] = x;
            }
        }
        const uint8_t length = tracks == p.trackCount || fresh ? source.track[0].length
                                                               : std::max(source.track[0].length, next.track[0].length);
        for (Track &t : next.track) t.length = length;
        store(p, s, number, next);
    }
}

void clear_blocks(Project &p, State &s, int row)
{
    const Selection at = s.selection(row);
    for (int i = 0; i < at.rows && at.row + i < (int)p.song.size(); i++) {
        const int number = p.song[at.row + i];
        const Pattern *old = find_pattern(p, number);
        if (!old) continue;
        Pattern next = *old;
        for (int t = at.track; t < at.track + at.tracks && t < p.trackCount; t++)
            for (Step &x : next.track[t].step) x = Step();
        store(p, s, number, next);
    }
}

void remember(const Project &p, State &s, int row, bool number_change)
{
    if (number_change && s.redo.empty() && !s.undo.empty() && s.undo.back().number_change && s.undo.back().row == row) return;
    Undo u;
    u.song = p.song; u.off = p.song_off; u.row = row; u.number_change = number_change;
    push(s.undo, u);
    s.redo.clear();
}

bool undo(Project &p, State &s, int &row, bool again)
{
    std::vector<Undo> &from = again ? s.redo : s.undo, &to = again ? s.undo : s.redo;
    if (from.empty()) return false;
    const Undo last = from.back();
    from.pop_back();
    Undo back;
    back.row = row;
    if (!last.number) {
        back.song = p.song; back.off = p.song_off; back.number_change = false;
        p.song = last.song; p.song_off = last.off;
        row = last.row;
    } else {
        const Pattern *now = find_pattern(p, last.number);
        back.number = last.number;
        if (now) back.pattern = *now;
        if (last.number == p.pattern) p.pat = last.pattern;
        p.patterns[last.number] = last.pattern;
    }
    push(to, back);
    return true;
}

bool toggle_block(Project &p, int entry, int track)
{
    if (entry < 0 || entry >= (int)p.song.size() || track < 0 || track >= p.trackCount) return false;
    const Pattern *q = find_pattern(p, p.song[entry]);
    if (p.song_off.size() < p.song.size()) p.song_off.resize(p.song.size(), 0);
    uint32_t &x = p.song_off[entry];
    const uint32_t off = 1u << track, on = off << 16;
    const bool now = !(x & off) && ((x & on) || (q && track_used(*q, track)));
    x = now ? (x & ~on) | off : (x & ~off) | on;
    return !now;
}

int next_number(const Project &p)
{
    if ((int)p.song.size() >= kMaxSong) return 0;
    return p.song.empty() ? p.pattern : std::min(p.song.back() + 1, kMaxPattern);
}

void draw(HDC dc, const Metrics &m, RECT area, const Project &p, const State &s, int row, int &top,
          const Playing &now, bool rec, bool shift, double bpm, bool external, Drawn &out)
{
    out = Drawn();
    const int w = area.right - area.left, th = std::max(2, m.char_w / 4), count = (int)p.song.size(), fresh = next_number(p);
    const int lines = count + (fresh ? 1 : 0);   // the free line below the last entry
    fill(dc, area.left, area.top, w, area.bottom - area.top, kBg);
    char b[48];
    snprintf(b, sizeof b, "%d/%d", row + 1, count);
    const int head = screens::draw_header(dc, m, area, "Song", b);
    const int foot = area.bottom - screens::footer_height(m);
    const uint32_t accent = rec ? kRed : kGreen;

    // ---- areas: blocks and list 7/8 of the width, tempo 1/8 ----
    const int split = area.left + w * 7 / 8, y0 = area.top + head;
    const int list_w = std::max(w / 5, 14 * m.char_w), pad = std::max(4, m.char_w / 2);
    fill(dc, area.left + 1, y0, split - area.left - 3, foot - y0, kArea);
    out.bar = {split, y0, area.right, foot};
    out.list = {split - list_w, y0, split - 3, foot};
    out.grid = {area.left, y0, out.list.left, foot};

    // ---- blocks ----
    size_t longest = 0;
    for (int t = 0; t < p.trackCount; t++) longest = std::max(longest, p.track_name[t].size());
    const int name_h = std::min((int)std::min<size_t>(longest, 14) * m.char_w + 2 * pad, std::max(2 * m.row_h, (foot - y0) / 3));
    out.gap = std::max(2, m.char_w / 3);
    out.tracks = std::max(1, p.trackCount);
    out.x = area.left + pad;
    out.y = y0 + name_h;
    out.cell_h = m.row_h * 6 / 5;
    out.cell_w = std::max(3, (int)(out.grid.right - pad - out.x - (out.tracks - 1) * out.gap) / out.tracks);
    const int pitch = out.cell_h + out.gap;
    out.rows = std::max(1, (int)(foot - pad - out.y) / pitch);
    // like the CE: the entry chosen stays off the first and last line while there are more
    const int margin = out.rows > 2 ? 1 : 0;
    top = std::min(top, std::max(0, row - margin));
    top = std::max(top, row + margin - out.rows + 1);
    top = std::clamp(top, 0, std::max(0, lines - out.rows));

    HFONT up = nullptr;                          // the same font, turned to read upwards
    LOGFONTW lf{};
    if (GetObjectW(GetCurrentObject(dc, OBJ_FONT), sizeof lf, &lf)) {
        lf.lfEscapement = lf.lfOrientation = 900;
        up = CreateFontIndirectW(&lf);
    }
    if (up) {
        HGDIOBJ old = SelectObject(dc, up);
        for (int t = 0; t < p.trackCount; t++) {
            std::string name = screens::cut(p.track_name[t], (name_h - 2 * pad) / std::max(1, m.char_w));
            text(dc, out.block(t, 0).left + (out.cell_w - m.char_h) / 2, out.y - pad, name.c_str(), p.mix[t].mute ? kNameMuted : kText);
        }
        SelectObject(dc, old);
        DeleteObject(up);
    }
    const Selection sel = s.selection(row);
    for (int line = 0; line < out.rows && top + line < count; line++) {
        const Pattern *q = find_pattern(p, p.song[top + line]);
        for (int t = 0; t < p.trackCount; t++) {
            RECT r = out.block(t, line);
            const bool used = q && track_used(*q, t);
            const uint32_t x = p.mask_at(top + line) >> t;
            const bool off = x & 1, on = used || (x & 0x10000);
            fill(dc, r.left, r.top, out.cell_w, out.cell_h, !on || off ? kEmpty : p.mix[t].mute ? kBlockMuted : used ? kBlock : kBlockWaits);
            if (off) frame(dc, r, 1, kThumb);             // does not play here, whatever its notes
        }
    }
    if (s.place == kGrid) {
        const int first = std::max(sel.row, top), last = std::min(sel.row + sel.rows, std::min(count, top + out.rows)) - 1;
        if (first <= last) {
            RECT a = out.block(sel.track, first - top), z = out.block(sel.track + sel.tracks - 1, last - top);
            frame(dc, {a.left - th, a.top - th, z.right + th, z.bottom + th}, th, accent);
        }
    }
    if (now.mode != Playing::Stopped && now.slot >= top && now.slot < top + out.rows && now.slot < count) {
        const Pattern *q = find_pattern(p, p.song[now.slot]);
        const int length = q ? q->length() : Pattern().length(), one = now.track;
        RECT a = out.block(one >= 0 ? one : 0, now.slot - top), z = out.block(one >= 0 ? one : out.tracks - 1, now.slot - top);
        fill(dc, a.left, a.top + std::clamp(now.row, 0, length) * (out.cell_h - th) / std::max(1, length), z.right - a.left, th, accent);
    }

    // ---- list of patterns ----
    screens::text_center(dc, out.list.left, list_w, out.y - pad - m.row_h, m, "Pattern", kText);
    const bool more = lines > out.rows;
    const int bar_w = list_w - 3 - (more ? pad * 2 : 0), icon = m.char_h * 2 / 3;
    for (int line = 0; line < out.rows && top + line < count; line++) {
        const int i = top + line, y = out.y + line * pitch, ty = y + (out.cell_h - m.char_h) / 2;
        if (now.mode != Playing::Stopped && now.slot == i)
            play_icon(dc, out.list.left + pad + th, y + (out.cell_h - icon) / 2, icon, now.mode == Playing::Loop);
        snprintf(b, sizeof b, "%d", (int)p.song[i]);
        text(dc, out.list.left + 4 * m.char_w, ty, b, kText);
        if (auto name = p.pattern_name.find(p.song[i]); name != p.pattern_name.end())
            text(dc, out.list.left + 8 * m.char_w, ty, screens::cut(name->second, (bar_w - th) / m.char_w - 8).c_str(), kText);
        if (i == row)
            frame(dc, {out.list.left, y - out.gap / 2, out.list.left + bar_w, y + out.cell_h + out.gap / 2}, th,
                  s.place != kList ? kText : accent);
    }
    if (fresh && count - top < out.rows) {
        const int y = out.y + (count - top) * pitch;
        snprintf(b, sizeof b, "+ %d", fresh);
        text(dc, out.list.left + 2 * m.char_w, y + (out.cell_h - m.char_h) / 2, b, kThumb);
        for (int t = 0; t < p.trackCount; t++) frame(dc, out.block(t, count - top), 1, kEmpty);
    }
    if (more) {
        const int x = split - 3 - pad, h = out.rows * pitch - out.gap, size = std::max(2 * th, h * out.rows / lines);
        fill(dc, x, out.y, th, h, kScroll);
        fill(dc, x, out.y + (h - size) * top / (lines - out.rows), th, size, kThumb);
    }

    // ---- tempo ----
    screens::draw_bar(dc, m, out.bar, std::clamp((int)(bpm * 100 / 800), 0, 100), false, !external);
    if (s.place == kTempo) frame(dc, out.bar, th, kRed);

    // ---- the eight buttons ----
    auto label = [&](int i, const char *one, const char *two) {
        snprintf(out.label[i][0], sizeof out.label[i][0], "%s", one);
        snprintf(out.label[i][1], sizeof out.label[i][1], "%s", two);
    };
    const bool one_block = rec && s.place == kGrid && sel.tracks == 1 && sel.rows == 1;
    switch (now.mode) {
    case Playing::Stopped:
        if (shift && one_block) label(0, "Preview", "Track");
        else label(0, "Play", "Pattern");
        label(1, "Play", "Song");
        break;
    case Playing::Song: label(0, "Loop", "Pattern"); label(1, "Stop", ""); break;
    case Playing::Loop: label(0, "Continue", "Song"); label(1, "Stop", ""); break;
    case Playing::Track: label(0, "Stop", ""); label(1, "Stop", ""); break;
    }
    label(2, "Undo", "");
    label(3, "Add", shift ? "Empty Slot" : "Slot");
    label(4, "Delete", "Slot");
    label(5, "<", "");
    label(6, ">", "");
    if (s.taps > 1) snprintf(b, sizeof b, "TAP %d/4", s.taps);
    else snprintf(b, sizeof b, external ? "Ext Tempo" : "Tempo");
    char value[16];
    snprintf(value, sizeof value, external ? "%.0f BPM" : "%.1f BPM", bpm);
    label(7, b, value);
    fill(dc, area.left, foot, w, area.bottom - foot, kBarBg);
    for (int i = 0; i < 8; i++) {
        const int x = area.left + w * i / 8, x2 = area.left + w * (i + 1) / 8;
        out.footer[i] = {x, foot, x2, area.bottom};
        const bool on = i < 2 || i == 7 ? i != 7 || !external : i != 2 || !s.undo.empty();
        if (i && i != 6) fill(dc, x, foot + pad, 1, area.bottom - foot - 2 * pad, kLabelLine);
        if (i != 5 && i != 6) screens::draw_footer_cell(dc, m, out.footer[i], out.label[i][0], out.label[i][1], on);
        if (rec && i >= 2 && i <= 6) {          // CE: a red line below the buttons that edit
            int a = i == 6 ? x : x + pad, z = i == 5 ? x2 : x2 - pad;
            fill(dc, a, area.bottom - th - 1, z - a, th, kRed);
        }
    }
    const RECT pair = {out.footer[5].left, foot, out.footer[6].right, area.bottom};   // "<  Pattern  >"
    if (row < count) snprintf(b, sizeof b, "Pattern %d", (int)p.song[row]);
    else snprintf(b, sizeof b, "Pattern");
    screens::draw_footer_cell(dc, m, pair, b, "", true);
    screens::draw_footer_cell(dc, m, {pair.left, foot, pair.left + 4 * m.char_w, area.bottom}, "<", "", true);
    screens::draw_footer_cell(dc, m, {pair.right - 4 * m.char_w, foot, pair.right, area.bottom}, ">", "", true);
}

} // namespace song
} // namespace ptv

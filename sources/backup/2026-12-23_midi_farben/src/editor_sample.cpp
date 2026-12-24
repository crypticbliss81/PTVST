// editor_sample.cpp - see editor_sample.h
#include "editor_sample.h"
#include "editor_painter.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace ptv::tools {
using screens::Metrics;
namespace {
constexpr uint32_t kWave = 0xe4e4e4, kWaveOut = 0x565656, kZone = 0x1b1b1b;
constexpr const char *kModes[] = {"1-Shot", "Forward Loop", "Backward Loop", "Pingpong Loop", "Slice", "Beat Slice", "Wavetable", "Granular"};
constexpr const char *kGrainShapes[] = {"Square", "Triangle", "Gauss"};
constexpr const char *kGrainLoops[] = {"Forward", "Backward", "Pingpong"};
constexpr int kGrainMin = 44, kGrainMax = 44100;

bool loops(const Instrument &in) { return in.play_mode >= 1 && in.play_mode <= 3; }
bool sliced(const Instrument &in) { return in.play_mode == 4 || in.play_mode == 5; }
std::string seconds(double frames)
{
    char b[24]; snprintf(b, sizeof b, "%.3fs", frames/44100);
    return b;
}
double point_frame(const SampleView &s, int point) { return s.frames() ? (double)(s.frames()-1)*point/65535 : 0; }
int table_windows(const Instrument &in, const SampleView &s) { return in.wavetable_size ? std::max(1, (int)(s.frames()/in.wavetable_size)) : 1; }

struct Columns {
    RECT a; int foot;
    int x(int c) const { return a.left + (a.right-a.left)*c/8; }
};

// One label of the bottom row. Its field reacts to clicks, Enter, wheel and Up/Down.
void cell(Painter &pt, const Columns &c, int at, int span, Kind k, const char *name, const std::string &value, bool active)
{
    RECT r = {c.x(at), c.foot, c.x(at+span), c.a.bottom};
    if (at) fill(pt.dc, r.left, r.top+(r.bottom-r.top)/6, 1, (r.bottom-r.top)*2/3, kLine);
    screens::draw_footer_cell(pt.dc, pt.m, r, name, value.c_str(), active);
    pt.ring(pt.add({r.left+2, r.top+2, r.right-2, r.bottom-2}, k, Cell, at, 0, 0, 0));
}

void find_peaks(SampleView &s, const edit::Clip &c, size_t from, size_t count, int w)
{
    SampleView::Peaks &p = s.peaks;
    if (p.serial == s.serial && p.from == from && p.count == count && p.w == w) return;
    p.serial = s.serial; p.from = from; p.count = count; p.w = w; p.channels = c.channels;
    for (int k = 0; k < c.channels; ++k) {
        p.lo[k].assign(w, 0); p.hi[k].assign(w, 0);
        for (int x = 0; x < w; ++x) {
            size_t a = from + count*x/w, b = std::max(a+1, from + count*(x+1)/w);
            if (a >= c.frames()) break;
            auto m = std::minmax_element(c.ch[k].begin()+a, c.ch[k].begin()+std::min(b, c.frames()));
            p.lo[k][x] = *m.first; p.hi[k][x] = *m.second;
        }
    }
}

// Two waveforms above each other for stereo. Frames outside in..out are drawn darker.
void draw_wave(Painter &pt, SampleView &s, const edit::Clip &c, RECT r, size_t from, size_t count, size_t in, size_t out)
{
    int w = r.right-r.left, h = (r.bottom-r.top)/c.channels;
    if (w < 2 || h < 8 || !c.frames() || !count) return;
    find_peaks(s, c, from, count, w);
    for (int k = 0; k < c.channels; ++k) {
        int mid = r.top + h*k + h/2, half = h/2-2;
        fill(pt.dc, r.left, mid, w, 1, kLine);
        for (int x = 0; x < w; ++x) {
            size_t at = from + count*x/w;
            if (at >= c.frames()) break;
            int y0 = mid - s.peaks.hi[k][x]*half/32768, y1 = mid - s.peaks.lo[k][x]*half/32768;
            fill(pt.dc, r.left+x, y0, 1, std::max(1, y1-y0+1), at >= in && at < out ? kWave : kWaveOut);
        }
    }
}

struct Marks {                                // vertical lines over the waveform
    Painter &pt; const SampleView &s; RECT r;
    int x(double frame) const { return r.left + (int)std::lround((frame-s.left)*(r.right-r.left)/(double)s.shown()); }
    void zone(double a, double b) const
    {
        int l = std::clamp(x(a), (int)r.left, (int)r.right), e = std::clamp(x(b), (int)r.left, (int)r.right);
        if (e > l) fill(pt.dc, l, r.top, e-l, r.bottom-r.top, kZone);
    }
    void line(double frame, uint32_t c, const char *label = "", bool bottom = false, bool before = false) const
    {
        int at = x(frame), w = pt.th()/2+1, lw = (int)strlen(label)*pt.m.char_w;
        if (at < r.left-1 || at > r.right+1) return;
        at = std::clamp(at, (int)r.left, (int)r.right-w);
        fill(pt.dc, at, r.top, w, r.bottom-r.top, c);
        if (!lw) return;
        int tx = before ? at-lw-6 : at+w, ty = bottom ? r.bottom-pt.m.char_h : r.top;
        fill(pt.dc, tx, ty, lw+6, pt.m.char_h, c);
        text(pt.dc, tx+3, ty, label, c == kInstr || c == kWave ? 0x000000 : 0xffffff);
    }
};

RECT wave_rect(const Metrics &m, const Columns &c, int top, int from, int to) { return {c.x(from)+m.char_w, top+m.row_h/2, c.x(to)-m.char_w, c.foot-m.row_h*3/2}; }

void draw_parameters(Painter &pt, Columns c, int top, SampleView &s)
{
    const Metrics &m = pt.m;
    const edit::EffectInfo &info = edit::kEffectInfo[s.effect];
    const int pages = (info.params+3)/4, first = std::clamp(s.param_page, 0, pages-1)*4;
    for (int k = 0; k < 4 && first+k < info.params; ++k) {
        const edit::Param &p = info.param[first+k];
        float v = s.value[s.effect][first+k];
        RECT r = {c.x(k), top, c.x(k+1), c.foot};
        const bool both = p.lo < 0 && p.hi > 0;
        Field *f = pt.add(r, SeParam, BarV, first+k, edit::param_position(p, v), 0, edit::param_steps(p));
        if (!f) return;
        screens::draw_bar(pt.dc, m, r, (int)std::lround(both ? v*100/p.hi : (v-p.lo)*100/(p.hi-p.lo)), both, true);
        f->track.top += m.row_h/2+2; f->track.bottom -= m.row_h/2+2;
        pt.ring(f);
        if (k) fill(pt.dc, c.x(k), c.foot+(c.a.bottom-c.foot)/6, 1, (c.a.bottom-c.foot)*2/3, kLine);
        screens::draw_footer_cell(pt.dc, m, {r.left, c.foot, r.right, c.a.bottom}, p.name, edit::param_text(p, v).c_str(), true);
    }
    if (pages > 1) cell(pt, c, 4, 1, SeMore, "More", std::to_string(first/4+1) + "/" + std::to_string(pages), true);
    cell(pt, c, 5, 1, SeBack, "Back", "", true);
    cell(pt, c, 6, 1, SePreview, s.playing ? "Stop" : "Preview", "", true);
    cell(pt, c, 7, 1, SeApply, "Apply", "", true);
    // The right half shows the part that is worked on: as it is, and after a preview what became of it.
    const edit::Clip &clip = s.has_result ? s.result.clip : s.clip;
    size_t from = s.has_result ? s.result.from : s.from, to = s.has_result ? s.result.to : s.to;
    RECT r = wave_rect(m, c, top, 4, 8);
    draw_wave(pt, s, clip, r, from, to-from, 0, clip.frames());
    if (s.play_at >= 0 && to > from) {
        int x = r.left + (int)((double)(s.play_at-(long long)from)*(r.right-r.left)/(double)(to-from));
        if (x >= r.left && x < r.right) fill(pt.dc, x, r.top, 2, r.bottom-r.top, kGreen);
    }
    std::string line = !s.note.empty() ? s.note : (s.has_result ? "Result " : "Selection ") + seconds((double)(to-from));
    text(pt.dc, r.left, r.bottom+m.row_h/4, screens::cut(line, (r.right-r.left)/m.char_w).c_str(), s.note.empty() ? kDim : kInstr);
}
} // namespace

// ================= state =================
void SampleView::show(edit::Clip c)
{
    clip = std::move(c);
    result = edit::Result{}; has_result = params = playing = false;
    from = 0; to = clip.frames(); zoom = 1; left = 0; play_at = -1; param_page = 0; note.clear(); confirm = SeWave;
    ++serial;
}
void SampleView::set_zoom(double z, double frame, double place)
{
    zoom = std::clamp(z, 1.0, max_zoom());
    left = std::clamp(frame - place*(double)shown(), 0.0, (double)(frames()-std::min(frames(), shown())));
}
void SampleView::follow(size_t frame)
{
    if ((double)frame < left || (double)frame > left + (double)shown()) set_zoom(zoom, (double)frame, 0.5);
}
bool is_sample_kind(Kind k) { return k >= SeWave; }
size_t frame_at(const SampleView &s, const RECT &r, int x)
{
    double at = std::clamp((double)(x-r.left)/std::max(1L, r.right-r.left), 0.0, 1.0);
    return std::min(s.frames(), (size_t)std::max(0.0, s.left + at*(double)s.shown() + 0.5));
}
void move_selection(SampleView &s, int which, long long frame)
{
    if (!s.frames()) return;
    if (which) s.to = (size_t)std::clamp<long long>(frame, (long long)s.from+1, (long long)s.frames());
    else s.from = (size_t)std::clamp<long long>(frame, 0, (long long)s.to-1);
}

// ================= Sample Editor =================
void draw_sample_editor(Painter &pt, RECT a, const Project &p, int instrument, SampleView &s)
{
    const Metrics &m = pt.m;
    const edit::EffectInfo &info = edit::kEffectInfo[std::clamp(s.effect, 0, edit::kEffects-1)];
    std::string title = !s.params ? info.params ? "Sample Editor 1/2" : "Sample Editor" : std::string("Sample Editor ") + info.name;
    int top = a.top + screens::draw_header(pt.dc, m, a, title.c_str(), screens::instrument_label(instrument, p.instrument[instrument]));
    Columns c{a, (int)a.bottom - screens::footer_height(m)};
    fill(pt.dc, a.left, c.foot, a.right-a.left, a.bottom-c.foot, kLabelBg);
    if (s.params) { draw_parameters(pt, c, top, s); return; }

    const bool have = s.frames() > 0;
    char zoom[16]; snprintf(zoom, sizeof zoom, "%.2f", s.zoom);
    if (!s.page) {
        cell(pt, c, 0, 1, SeStart, "Start", seconds((double)s.from), have);
        cell(pt, c, 1, 1, SeEnd, "End", seconds((double)s.to), have);
        cell(pt, c, 2, 1, SeZoom, "Zoom", zoom, have);
        cell(pt, c, 3, 1, SeUndo, "Undo", "", s.can_undo);
    } else {
        cell(pt, c, 0, 1, SeLoad, "Load", "WAV", true);
        cell(pt, c, 1, 1, SeExport, "Export", "WAV", have);
    }
    cell(pt, c, 4, 1, SeMore, "More", s.page ? "2/2" : "1/2", true);
    cell(pt, c, 5, 1, SePreview, s.playing ? "Stop" : "Preview", "", have);
    cell(pt, c, 6, 2, SeSelect, info.params ? "Select effect" : "Apply", info.name, have);
    pt.list({c.x(6), top, a.right, c.foot}, SeEffect, 0, edit::kEffects, s.effect, 0, true, [](int i) { return std::string(edit::kEffectInfo[i].name); });
    fill(pt.dc, c.x(6), top, 1, c.foot-top, kLine);

    RECT r = wave_rect(m, c, top, 0, 6);
    const Field *field = pt.add(r, SeWave, Wave, 0, 0, 0, 0);
    Marks marks{pt, s, r};
    if (have) {
        marks.zone((double)s.from, (double)s.to);
        draw_wave(pt, s, s.clip, r, (size_t)s.left, s.shown(), s.from, s.to);
        marks.line((double)s.from, kRed, "S");
        marks.line((double)s.to, kRed, "E", true, true);
        if (s.play_at >= 0) marks.line((double)s.play_at, kGreen);
        if (s.live_at >= 0) marks.line((double)s.live_at, kGreen);
    } else pt.centre(r, "No sample here. Choose another instrument, or More and Load WAV.", kDim);
    pt.ring(field);
    std::string line = s.note;
    if (line.empty() && have) line = "Selection " + seconds((double)(s.to-s.from)) + " of " + seconds((double)s.frames()) + (s.clip.channels == 2 ? ", stereo" : ", mono");
    text(pt.dc, r.left, r.bottom+m.row_h/4, screens::cut(line, (r.right-r.left)/m.char_w).c_str(), s.note.empty() ? kDim : kInstr);
}

// ================= Sample Playback =================
void draw_playback(Painter &pt, RECT a, const Project &p, int instrument, SampleView &s)
{
    const Metrics &m = pt.m;
    const Instrument &in = p.instrument[instrument];
    int top = a.top + screens::draw_header(pt.dc, m, a, "Sample Playback", screens::instrument_label(instrument, in));
    Columns c{a, (int)a.bottom - screens::footer_height(m)};
    fill(pt.dc, a.left, c.foot, a.right-a.left, a.bottom-c.foot, kLabelBg);
    const bool have = in.active && s.frames() > 0;
    const int mode = std::min<int>(in.play_mode, 7), slices = std::min<int>(in.slices, 48), slice = std::clamp<int>(in.selected_slice, 0, std::max(0, slices-1));
    const Kind chosen = pt.focus < kMaxFields ? pt.out.fields[pt.focus].kind : PbStart;      // from the last picture
    char zoom[16]; snprintf(zoom, sizeof zoom, "%.2f", s.zoom);
    RECT r = wave_rect(m, c, top, 0, 6);
    Marks marks{pt, s, r};
    auto wave = [&](double from, double to) {
        if (!have) { pt.centre(r, "No sample here. Choose another instrument or load one with F3.", kDim); return; }
        marks.zone(from, to);
        draw_wave(pt, s, s.clip, r, (size_t)s.left, s.shown(), (size_t)from, (size_t)std::max(from+1, to));
    };
    auto point = [&](Kind k) { return chosen == k ? kRed : kInstr; };
    std::string line;
    if (mode <= 3) {
        const int end = in.end > in.start ? in.end : 65535;
        wave(point_frame(s, in.start), point_frame(s, end));
        cell(pt, c, 0, 1, PbPreview, "Preview", "", have);
        cell(pt, c, 1, 1, PbStart, "Start", seconds(point_frame(s, in.start)), have);
        if (loops(in)) {
            cell(pt, c, 2, 1, PbLoop1, "Loop Start", seconds(point_frame(s, in.loop1)), have);
            cell(pt, c, 3, 1, PbLoop2, "Loop End", seconds(point_frame(s, in.loop2)), have);
        }
        cell(pt, c, 4, 1, PbEnd, "End", seconds(point_frame(s, end)), have);
        cell(pt, c, 5, 1, PbZoom, "Zoom", zoom, have);
        if (have) {
            marks.line(point_frame(s, in.start), point(PbStart), "S");
            if (loops(in)) {
                marks.line(point_frame(s, in.loop1), point(PbLoop1), "L1", true);
                marks.line(point_frame(s, in.loop2), point(PbLoop2), "L2", false, true);
            }
            marks.line(point_frame(s, end), point(PbEnd), "E", true, true);
        }
    } else if (sliced(in)) {
        double from = slices ? point_frame(s, in.slice_points[slice]) : 0;
        double to = slices && slice+1 < slices && !in.slice_play_through ? point_frame(s, in.slice_points[slice+1]) : (double)s.frames();
        wave(from, to);
        std::string number = slices ? std::to_string(slice+1) + "/" + std::to_string(slices) : "---";
        if (!s.slice_page) {
            cell(pt, c, 0, 1, PbSlice, "Slice", number, have && slices);
            cell(pt, c, 1, 1, PbAdjust, "Adjust", slices ? seconds(from) : "---", have && slices);
            cell(pt, c, 2, 1, PbAdd, "Add", "", have && slices < 48);
            cell(pt, c, 3, 1, PbRemove, "Remove", "", have && slices);
            cell(pt, c, 4, 1, PbZoom, "Zoom", zoom, have);
        } else {
            cell(pt, c, 0, 1, PbAuto, "Slice", "Auto", have);
            cell(pt, c, 1, 1, PbEvenly, "Slice", "Evenly", have);
            cell(pt, c, 2, 1, PbCount, "Slices", std::to_string(s.slice_count), have);
            cell(pt, c, 3, 1, PbThru, "Play Thru", in.slice_play_through ? "On" : "Off", have);
            cell(pt, c, 4, 1, PbPreview, "Preview", "", have && slices);
        }
        cell(pt, c, 5, 1, PbMore, "More", s.slice_page ? "2/2" : "1/2", true);
        if (have) for (int i = 0; i < slices; ++i) if (i != slice) marks.line(point_frame(s, in.slice_points[i]), kInstr);
        if (have && slices) marks.line(from, kRed, std::to_string(slice+1).c_str());
        if (mode == 5) line = in.slice_play_through ? "Each note plays from its slice on, from C2 up." : "Each note plays one slice, from C2 up. Pads and keys play on while they are held.";
        if (s.confirm != SeWave) line = "Replace the " + std::to_string(slices) + (slices == 1 ? " slice" : " slices") + "? Choose " + (s.confirm == PbAuto ? "Auto" : "Evenly") + " again.";
    } else if (mode == 6) {
        const int windows = table_windows(in, s), at = (int)std::min<uint32_t>(in.wavetable_window, windows-1);
        wave((double)at*in.wavetable_size, (double)(at+1)*in.wavetable_size);
        cell(pt, c, 0, 1, PbPreview, "Preview", "", have);
        cell(pt, c, 1, 1, PbPosition, "Position", std::to_string(at+1) + "/" + std::to_string(windows), have);
        cell(pt, c, 2, 1, PbWindow, "Window", std::to_string(in.wavetable_size), have);
        cell(pt, c, 5, 1, PbZoom, "Zoom", zoom, have);
    } else {
        double at = point_frame(s, in.grain_position), length = std::max<int>(in.grain_length, kGrainMin);
        wave(at-length/2, at+length/2);
        char ms[16]; snprintf(ms, sizeof ms, "%.1f ms", length/44.1);
        cell(pt, c, 0, 1, PbPreview, "Preview", "", have);
        cell(pt, c, 1, 1, PbPosition, "Position", seconds(at), have);
        cell(pt, c, 2, 1, PbLength, "Length", ms, have);
        cell(pt, c, 3, 1, PbShape, "Shape", kGrainShapes[std::min<int>(in.grain_shape, 2)], have);
        cell(pt, c, 4, 1, PbLoopType, "Loop", kGrainLoops[std::min<int>(in.grain_type, 2)], have);
        cell(pt, c, 5, 1, PbZoom, "Zoom", zoom, have);
        if (have) marks.line(at, kRed);
    }
    screens::draw_footer_cell(pt.dc, m, {c.x(6), c.foot, a.right, a.bottom}, "Play Mode", kModes[mode], in.active);
    fill(pt.dc, c.x(6), c.foot+(a.bottom-c.foot)/6, 1, (a.bottom-c.foot)*2/3, kLine);
    pt.list({c.x(6), top, a.right, c.foot}, PbMode, 0, 8, mode, 0, in.active, [](int i) { return std::string(kModes[i]); });
    fill(pt.dc, c.x(6), top, 1, c.foot-top, kLine);
    if (have && s.live_at >= 0) marks.line((double)s.live_at, kGreen);
    pt.ring(pt.add(r, PbWave, Wave, 0, 0, 0, 0));
    if (have && line.empty()) line = "Length " + seconds((double)s.frames()) + (s.clip.channels == 2 ? ", stereo" : ", mono");
    text(pt.dc, r.left, r.bottom+m.row_h/4, screens::cut(line, (r.right-r.left)/m.char_w).c_str(), s.confirm != SeWave ? kInstr : kDim);
}

namespace {
void set_point(Instrument &in, Kind k, int v)
{
    if (in.end <= in.start) in.end = 65535;
    const bool loop = loops(in);
    if (loop && (in.loop2 <= in.loop1 || in.loop1 < in.start || in.loop2 > in.end)) { in.loop1 = in.start; in.loop2 = in.end; }
    switch (k) {
    case PbStart: in.start = (uint16_t)std::clamp(v, 0, loop ? (int)in.loop1 : in.end-1); break;
    case PbEnd: in.end = (uint16_t)std::clamp(v, loop ? (int)in.loop2 : in.start+1, 65535); break;
    case PbLoop1: in.loop1 = (uint16_t)std::clamp<int>(v, in.start, in.loop2-1); break;
    default: in.loop2 = (uint16_t)std::clamp<int>(v, in.loop1+1, in.end); break;
    }
}
void set_slice(Instrument &in, int i, int v)       // stays between its neighbours
{
    int lo = i ? in.slice_points[i-1]+1 : 0, hi = i+1 < in.slices ? in.slice_points[i+1]-1 : 65535;
    if (lo <= hi) in.slice_points[i] = (uint16_t)std::clamp(v, lo, hi);
}
} // namespace

void playback_mode(Instrument &in, const SampleView &s, int mode)
{
    in.play_mode = (uint8_t)std::clamp(mode, 0, 7);
    if (loops(in)) set_point(in, PbLoop1, in.loop1);
    if (in.play_mode == 6) {
        int size = in.wavetable_size;
        if (size < 32 || size > 2048 || (size & (size-1))) size = 2048;
        while (size > 32 && (size_t)size > s.frames()) size /= 2;
        in.wavetable_size = (uint16_t)size;
        in.wavetable_window = std::min<uint32_t>(in.wavetable_window, table_windows(in, s)-1);
    }
    if (in.play_mode == 7) in.grain_length = (uint16_t)std::clamp<int>(in.grain_length, kGrainMin, kGrainMax);
}

bool playback_set(Instrument &in, SampleView &s, const Field &f, int value, bool relative)
{
    if (!in.active || !s.frames()) return false;
    const int step = std::max(1, (int)(65535/s.zoom/512)), d = relative ? value : 0;
    int slices = std::min<int>(in.slices, 48), slice = std::clamp<int>(in.selected_slice, 0, std::max(0, slices-1));
    in.slices = (uint8_t)slices;
    const Kind asked = s.confirm;
    s.confirm = SeWave;
    auto turn = [&](int v, int n) { return (uint8_t)std::clamp(std::min(v, n-1)-d, 0, n-1); };
    switch (f.kind) {
    case PbMode: playback_mode(in, s, relative ? f.value-d : value); break;
    case PbStart: set_point(in, PbStart, in.start+d*step); s.follow((size_t)point_frame(s, in.start)); break;
    case PbLoop1: set_point(in, PbLoop1, in.loop1+d*step); s.follow((size_t)point_frame(s, in.loop1)); break;
    case PbLoop2: set_point(in, PbLoop2, in.loop2+d*step); s.follow((size_t)point_frame(s, in.loop2)); break;
    case PbEnd: set_point(in, PbEnd, (in.end > in.start ? in.end : 65535)+d*step); s.follow((size_t)point_frame(s, in.end)); break;
    case PbSlice:
        if (!slices) return false;
        in.selected_slice = (uint8_t)std::clamp(slice+d, 0, slices-1);
        s.follow((size_t)point_frame(s, in.slice_points[in.selected_slice]));
        break;
    case PbAdjust:
        if (!slices) return false;
        set_slice(in, slice, in.slice_points[slice]+d*step);
        s.follow((size_t)point_frame(s, in.slice_points[slice]));
        break;
    case PbAdd: {                                  // halfway to the next one
        if (d || slices >= 48) return false;
        int at = 0, v = 0;
        if (slices) {
            int next = slice+1 < slices ? in.slice_points[slice+1] : 65535;
            v = (in.slice_points[slice]+next)/2; at = slice+1;
            if (v <= in.slice_points[slice] || v >= next) return false;
        }
        for (int i = slices; i > at; --i) in.slice_points[i] = in.slice_points[i-1];
        in.slice_points[at] = (uint16_t)v; in.slices = (uint8_t)(slices+1); in.selected_slice = (uint8_t)at;
        break;
    }
    case PbRemove:
        if (d || !slices) return false;
        for (int i = slice; i+1 < slices; ++i) in.slice_points[i] = in.slice_points[i+1];
        in.slice_points[slices-1] = 0; in.slices = (uint8_t)(slices-1);
        in.selected_slice = (uint8_t)std::max(0, std::min(slice, slices-2));
        break;
    case PbCount: s.slice_count = std::clamp(s.slice_count+d, 1, 48); return false;
    case PbAuto: case PbEvenly: {
        if (d) return false;
        if (slices && asked != f.kind) { s.confirm = f.kind; return false; }
        std::vector<uint16_t> at;
        if (f.kind == PbAuto) at = edit::find_slices(s.clip);
        else for (int i = 0; i < s.slice_count; ++i) at.push_back((uint16_t)(65536*i/s.slice_count));
        for (size_t i = 0; i < 48; ++i) in.slice_points[i] = i < at.size() ? at[i] : 0;
        in.slices = (uint8_t)at.size(); in.selected_slice = 0;
        s.follow((size_t)point_frame(s, in.slice_points[0]));
        break;
    }
    case PbThru: in.slice_play_through = relative ? d > 0 : !in.slice_play_through; break;
    case PbPosition:
        if (in.play_mode == 6) in.wavetable_window = (uint32_t)std::clamp((int)std::min<uint32_t>(in.wavetable_window, 65535)+d, 0, table_windows(in, s)-1);
        else in.grain_position = (uint16_t)std::clamp(in.grain_position+d*step, 0, 65535);
        break;
    case PbLength: in.grain_length = (uint16_t)std::clamp(in.grain_length+d*(in.grain_length >= 4410 ? 441 : 44), kGrainMin, kGrainMax); break;
    case PbShape: in.grain_shape = turn(in.grain_shape, 3); break;
    case PbLoopType: in.grain_type = turn(in.grain_type, 3); break;
    case PbWindow: {
        int size = std::clamp<int>(in.wavetable_size, 32, 2048);
        size = d > 0 ? size*2 : d < 0 ? size/2 : size;
        if (size < 32 || size > 2048 || (size_t)size > s.frames()) return false;
        in.wavetable_window = (uint32_t)((uint64_t)in.wavetable_window*in.wavetable_size/size);
        in.wavetable_size = (uint16_t)size;
        in.wavetable_window = std::min<uint32_t>(in.wavetable_window, table_windows(in, s)-1);
        break;
    }
    default: return false;
    }
    in.edited = in.playback_edited = true;
    return true;
}

bool playback_reset(Instrument &in, SampleView &s, Kind point)
{
    if (!in.active || !s.frames()) return false;
    switch (point) {
    case PbStart: set_point(in, point, 0); break;
    case PbLoop1: set_point(in, point, 1); break;
    case PbLoop2: set_point(in, point, 65534); break;
    case PbEnd: set_point(in, point, 65535); break;
    case PbPosition: if (in.play_mode == 6) in.wavetable_window = 0; else in.grain_position = 0; break;
    case PbLength: in.grain_length = 441; break;
    case PbShape: in.grain_shape = 0; break;
    case PbLoopType: in.grain_type = 0; break;
    default: return false;
    }
    in.edited = in.playback_edited = true;
    return true;
}

bool playback_drag(Instrument &in, SampleView &s, Kind point, size_t frame)
{
    if (!in.active || s.frames() < 2) return false;
    s.confirm = SeWave;
    int v = (int)std::min<uint64_t>(65535, (uint64_t)frame*65535/(s.frames()-1));
    switch (point) {
    case PbStart: case PbEnd: case PbLoop1: case PbLoop2: set_point(in, point, v); break;
    case PbAdjust: set_slice(in, std::min<int>(in.selected_slice, std::max(0, in.slices-1)), v); break;
    case PbPosition:
        if (in.play_mode == 6) in.wavetable_window = (uint32_t)std::min<size_t>(frame/std::max<int>(1, in.wavetable_size), table_windows(in, s)-1);
        else in.grain_position = (uint16_t)v;
        break;
    default: return false;
    }
    in.edited = in.playback_edited = true;
    return true;
}

Kind playback_point_at(Instrument &in, const SampleView &s, const RECT &wave, int x)
{
    if (in.play_mode >= 6) return PbPosition;
    double at = (double)frame_at(s, wave, x), best = 1e18;
    Kind found = PbStart;
    auto look = [&](int point, Kind k, int slice = -1) {
        double d = std::fabs(point_frame(s, point)-at);
        if (d < best) { best = d; found = k; if (slice >= 0) in.selected_slice = (uint8_t)slice; }
    };
    if (sliced(in)) {
        for (int i = 0; i < std::min<int>(in.slices, 48); ++i) look(in.slice_points[i], PbAdjust, i);
        return in.slices ? PbAdjust : PbSlice;
    }
    look(in.start, PbStart);
    if (loops(in)) { look(in.loop1, PbLoop1); look(in.loop2, PbLoop2); }
    const int end = in.end > in.start ? in.end : 65535;
    // Points on top of each other: the side of the click decides, so none gets stuck.
    if (at >= point_frame(s, end)) best = 1e18;
    look(end, PbEnd);
    if (at <= point_frame(s, in.start)) return PbStart;
    return found;
}
} // namespace ptv::tools

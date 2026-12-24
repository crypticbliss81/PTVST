// editor_tools.cpp - see editor_tools.h
#include "ce_format.h"
#include "ce_gain.h"
#include "editor_tools.h"
#include "editor_painter.h"
#include "editor_sample.h"
#include "settings.h"
#include "version.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <string>

namespace ptv::tools {
void draw_sample_editor(Painter &, RECT, const Project &, int instrument, SampleView &);
void draw_playback(Painter &, RECT, const Project &, int instrument, SampleView &);
namespace {

// CE: envelopesLabels; slot 3 is shared by wavetable position (enable bit 1) and granular length (bit 2)
struct Dest { const char *name; int slot, bit; };
constexpr Dest kDests[] = {{"Volume", 0, 0xff}, {"Panning", 1, 0xff}, {"Cutoff", 2, 0xff}, {"Wavetable Position", 3, 1},
                           {"Granular Position", 4, 0xff}, {"Granular Length", 3, 2}, {"Finetune", 5, 0xff}};
constexpr const char *kTypes[] = {"Off", "Envelope", "LFO", "WT Env", "WT LFO"};
constexpr const char *kShapes[] = {"Rev Saw", "Saw", "Triangle", "Square", "Random"};
constexpr const char *kSpeeds[] = {
    "128 steps", "96 steps", "64 steps", "48 steps", "32 steps", "24 steps", "16 steps", "12 steps", "8 steps", "6 steps",
    "4 steps", "3 steps", "2 steps", "3/2 step", "1 step", "3/4 step", "1/2 step", "3/8 step", "1/3 step", "1/4 step",
    "3/16 step", "1/6 step", "1/8 step", "1/12 step", "1/16 step", "1/24 step", "1/32 step", "1/48 step", "1/64 step"};
constexpr int kTimeMax = 10000, kTimeFine = 1000;   // CE: ENVELOPE_MICRO_RANGE takes the lower half of the bar

constexpr const char *kGroups[] = {"Project", "General", "About"};
struct Item { const char *name; Kind kind; };
constexpr Item kProjectItems[] = {{"Tracks", TrackCount}, {"Grid division", GridDivision},
                                  {"Project tempo", Tempo}, {"Transpose", Transpose},
                                  {"Notes scale", PadScale}, {"Root note", PadRoot}, {"Notes layout", PadLayout}};   // CE configMenu.cpp
constexpr const char *kScaleNames[] = {      // CE scales.h
    "Chromatic", "Minor", "Major", "Dorian", "Lyd Maj", "Lyd Min", "Locrian", "Phrygian", "PhrygDom", "Mixlydian", "Melo Min",
    "Harm Min", "BeBopMaj", "BeBopDor", "BeBopMix", "Blues Min", "Blues Maj", "Penta Min", "Penta Maj", "Hung Min", "Ukrainian",
    "Marva", "Todi", "Wholetone", "Dim", "SLocrian", "Hirajoshi", "In Sen", "Yo", "Iwato", "WholeHalf", "Kumoi", "Overtone",
    "DoubHarm", "Indian", "GypsyMin", "NeapoMaj", "NeapoMin", "Enigmatic"};
constexpr int kScaleCount = (int)std::size(kScaleNames);
std::string root_name(int i)                 // CE: allNotes[12 + root]
{
    Step s;
    char b[5];
    s.note = (int8_t)(12+i);
    ce::note_text(s, b);
    return b;
}
constexpr Item kGeneralItems[] = {{"Light pads when pressed", PadFeedback}, {"Repeat held arrow buttons", ArrowRepeat}};

// Performance names for small windows
constexpr const char *kShortFx[kPerfFxCount] = {"None", "Vol", "Pan", "Tune", "LP", "HP", "BP", "Delay", "Rev", "Bits", "Drive",
                                                "V-LFO", "P-LFO", "T-LFO", "F-LFO", "W-LFO", "Pos", "End", "Dir", "Rep", "Play", "Len"};

const Dest &dest_of(const Selection &s) { return kDests[std::clamp(s.dest, 0, 6)]; }
int warp_x(uint8_t w) { return (((w >> 4) & 15) ^ 8) - 8; }
int warp_y(uint8_t w) { return ((w & 15) ^ 8) - 8; }
int percent(float f) { return std::isfinite(f) ? (int)std::lround(std::clamp(f, -1.0f, 1.0f)*100) : 0; }
bool is_time(Kind k) { return k == EnvAttack || k == EnvDecay || k == EnvRelease; }
int time_bar(int ms) { return ms <= kTimeFine ? ms*50/kTimeFine : 50 + (std::min(ms, kTimeMax)-kTimeFine)*50/(kTimeMax-kTimeFine); }

// ================= Instrument Envelopes =================
void draw_envelopes(Painter &pt, RECT a, const Instrument &in, int instrument, const Selection &sel)
{
    const Metrics &m = pt.m;
    int top = a.top + screens::draw_header(pt.dc, m, a, "Instrument Envelopes", screens::instrument_label(instrument, in));
    int foot = a.bottom - screens::footer_height(m), w = a.right-a.left;
    auto x = [&](int c) { return (int)(a.left + w*c/8); };
    auto col = [&](int c, int span = 1) { return RECT{x(c), top, x(c+span), foot}; };
    const Dest &d = dest_of(sel);
    const Envelope &e = in.envelope[d.slot];
    const Lfo &l = in.lfo[d.slot];
    auto enabled = [&](const Dest &t) { return in.active && (in.envelope[t.slot].enable & t.bit) != 0; };
    bool on = enabled(d);
    int loop = e.loop <= 3 ? e.loop : 0, type = on ? loop+1 : 0;

    fill(pt.dc, a.left, foot, w, a.bottom-foot, kLabelBg);
    auto label = [&](int c, int span, const char *name, const char *value, bool active) {
        if (c) fill(pt.dc, x(c), foot+(a.bottom-foot)/6, 1, (a.bottom-foot)*2/3, kLine);
        screens::draw_footer_cell(pt.dc, m, {x(c), foot, x(c+span), a.bottom}, name, value, active);
    };
    pt.list(col(0, 2), EnvDest, 0, 7, std::clamp(sel.dest, 0, 6), 0, true, [](int i) { return std::string(kDests[i].name); });
    // a green mark: this destination is modulated
    const Field &lf = pt.out.fields[0];
    for (int i = 0; i < 7; ++i) {
        int s = m.char_h/3, y = lf.track.top + (i-lf.first)*lf.row_h;
        if (enabled(kDests[i]) && i >= lf.first && y+lf.row_h <= lf.track.bottom)
            fill(pt.dc, x(2)-2*m.char_w, y+(lf.row_h-s)/2, s, s, kGreen);
    }
    label(0, 2, "Destination", d.name, true);
    pt.list(col(2), EnvType, 0, 5, type, 0, in.active, [](int i) { return std::string(kTypes[i]); });
    label(2, 1, "Type", kTypes[type], in.active);
    fill(pt.dc, x(2), top, 1, foot-top, kLine);
    fill(pt.dc, x(3), top, 1, foot-top, kLine);

    char b[32];
    auto time = [&](int c, Kind k, const char *name, int ms) {
        snprintf(b, sizeof b, "%.3fs", ms/1000.0);
        pt.bar(col(c), k, 0, ms, 0, kTimeMax, time_bar(ms), on);
        label(c, 1, name, b, on);
    };
    auto level = [&](int c, Kind k, const char *name, int v, const char *fmt) {
        snprintf(b, sizeof b, fmt, v);
        pt.bar(col(c), k, 0, v, 0, 100, v, on);
        label(c, 1, name, b, on);
    };
    auto speeds = [&](int c) {
        int skip = d.slot ? 0 : 5, count = 29-skip, v = l.speed < count ? l.speed : 0;   // volume starts at 24 steps
        pt.list(col(c), LfoSpeed, 0, count, v, 0, on, [&](int i) { return std::string(kSpeeds[i+skip]); });
        label(c, 1, "Speed", kSpeeds[v+skip], on);
    };
    auto wave = [&](int c) {
        snprintf(b, sizeof b, "%c %03d", l.shape < 128 ? 'F' : 'U', l.shape%128+1);   // factory / user
        pt.bar(col(c), WtWave, 0, l.shape, 0, 255, l.shape*100/255, on);
        label(c, 1, "Wave", b, on);
    };
    int wx = warp_x(l.bend), wy = warp_y(l.bend);
    switch (loop) {
    case 0:
        time(3, EnvAttack, "Attack", e.attack); time(4, EnvDecay, "Decay", e.decay);
        level(5, EnvSustain, "Sustain", percent(e.sustain), "%d");
        time(6, EnvRelease, "Release", e.release); level(7, EnvAmount, "Amount", percent(e.amount), "%d");
        break;
    case 1: {
        int s = l.shape < 5 ? l.shape : 0;
        pt.list(col(3), LfoShape, 0, 5, s, 0, on, [](int i) { return std::string(kShapes[i]); });
        label(3, 1, "Shape", kShapes[s], on);
        speeds(4);
        level(5, LfoAmount, "Amount", percent(l.amount), "%d");
        break;
    }
    case 2: {
        wave(3);
        time(4, EnvDecay, "Duration", e.decay);
        int mid = (x(5)+x(6))/2;
        pt.bar({x(5), top, mid, foot}, WtWarpX, 0, wx, -7, 7, wx*100/7, on);
        pt.bar({mid, top, x(6), foot}, WtWarpY, 0, wy, -7, 7, wy*100/7, on);
        snprintf(b, sizeof b, "%+d / %+d", wx, wy);
        label(5, 1, "Warp X/Y", b, on);
        int s = std::min<int>(l.sustain, 100);
        level(6, WtSustain, "Sustain", s, s ? "%d%%" : "Off");
        level(7, EnvAmount, "Amount", percent(e.amount), "%d");
        break;
    }
    default:
        wave(3);
        speeds(4);
        snprintf(b, sizeof b, "%+d", wx);
        pt.bar(col(5), WtWarpX, 0, wx, -7, 7, wx*100/7, on); label(5, 1, "Warp X", b, on);
        snprintf(b, sizeof b, "%+d", wy);
        pt.bar(col(6), WtWarpY, 0, wy, -7, 7, wy*100/7, on); label(6, 1, "Warp Y", b, on);
        level(7, LfoAmount, "Amount", percent(l.amount), "%d");
    }
}

// ================= Mixer =================
uint32_t level_color(int v)      // CE showLevelBar: green up to 60, through yellow, red from 95
{
    if (v >= 95) return kRed;
    int red = kRed >> 16, green = (kGreen >> 8) & 255;
    if (v > 80) return (uint32_t)(red << 16 | (green*(95-v)/15) << 8);
    if (v > 60) return (uint32_t)((red*(v-60)/20) << 16 | green << 8);
    return kGreen;
}

void draw_mixer(Painter &pt, RECT a, const Project &p, const float *levels)
{
    const Metrics &m = pt.m;
    HDC dc = pt.dc;
    int top = a.top + screens::draw_header(dc, m, a, "Track Mixer", p.name), w = a.right-a.left;
    auto x = [&](int c) { return (int)(a.left + w*c/8); };
    int samples = std::min(p.trackCount, 8), midi = std::max(0, std::min(p.trackCount, 16)-8);
    int button_h = m.row_h*3/2, name_h = m.row_h*5/4, foot_h = screens::footer_height(m);
    int midi_y = a.bottom - (midi ? name_h+button_h : 0);
    int buttons_y = midi_y-button_h, foot = buttons_y-foot_h, pan_y = foot-m.row_h, bars = top+name_h;
    bool solo = false;
    for (int t = 0; t < p.trackCount && t < kMaxTracks; ++t) solo |= p.mix[t].solo;
    auto heard = [&](int t) { return !p.mix[t].mute && (!solo || p.mix[t].solo); };
    auto track_name = [&](int t, int y) {
        pt.centre({x(t%8), y, x(t%8+1), y+name_h}, p.track_name[t].c_str(), heard(t) ? kFill : kOff);
    };
    fill(dc, a.left, foot, w, foot_h, kLabelBg);

    // Fields in rows, so that Left/Right walks across the tracks.
    for (int t = 0; t < samples; ++t) {
        track_name(t, top);
        int third = (x(t+1)-x(t))/3, lx = x(t)+third/3, ly = bars+m.row_h/2, lh = pan_y-m.row_h/2-ly;
        float peak = levels ? levels[t] : 0;
        int v = meter_percent(peak);
        fill(dc, lx, ly, third-third/3, lh, kBox);
        fill(dc, lx, ly+lh-lh*v/100, third-third/3, lh*v/100, level_color(v));
        pt.bar({x(t)+third, bars, x(t+1), pan_y}, Volume, t, p.mix[t].volume, 0, 100, p.mix[t].volume, heard(t));
        if (t) fill(dc, x(t), top+m.row_h/2, 1, foot-top-m.row_h/2, kLine);
    }
    for (int t = 0; t < samples; ++t) {
        RECT r = {x(t)+2, pan_y, x(t+1)-2, foot};
        Field *f = pt.add(r, Pan, BarH, t, p.mix[t].pan, 0, 100);
        if (f) {
            f->track = {r.left+m.char_w, r.top, r.right-m.char_w, r.bottom};
            int span = f->track.right-f->track.left, mid = f->track.left+span/2, at = f->track.left+span*p.mix[t].pan/100;
            int h = std::max(4, m.row_h/3), y = r.top+(m.row_h-h)/2;
            fill(dc, f->track.left, y, span, h, kBox);
            fill(dc, std::min(mid, at)-1, y, std::abs(at-mid)+3, h, heard(t) ? kFill : kOff);
            pt.ring(f);
        }
        char db[24], pan[24];
        if (p.mix[t].volume) snprintf(db, sizeof db, "%.2f dB", 20*std::log10(mixAmpLogValues[std::min(100, (int)p.mix[t].volume)]));
        else snprintf(db, sizeof db, "-inf dB");
        snprintf(pan, sizeof pan, "Pan %d", p.mix[t].pan-50);
        RECT c = {x(t), foot, x(t+1), foot+foot_h};
        screens::text_center(dc, c.left, c.right-c.left, foot+foot_h/2-m.char_h-1, m, db, heard(t) ? kFill : kOff);
        screens::text_center(dc, c.left, c.right-c.left, foot+foot_h/2+1, m, pan, heard(t) ? kDim : kOff);
    }
    const bool wide = w/16-6 >= 7*m.char_w;
    auto buttons = [&](int from, int count, int y) {
        for (int t = from; t < from+count; ++t) {
            int l = x(t%8), mid = (x(t%8)+x(t%8+1))/2;
            pt.button({l+2, y, mid, y+button_h}, Mute, t, p.mix[t].mute, p.mix[t].mute && wide ? "Unmute" : "Mute", kRed, kFill);
        }
        for (int t = from; t < from+count; ++t) {
            int mid = (x(t%8)+x(t%8+1))/2, r = x(t%8+1);
            pt.button({mid, y, r-2, y+button_h}, Solo, t, p.mix[t].solo, p.mix[t].solo && wide ? "Unsolo" : "Solo", kInstr, 0x000000);
        }
    };
    buttons(0, samples, buttons_y);
    if (midi) {                   // MIDI tracks have no audio in PTVST: mute and solo only
        fill(dc, a.left, midi_y, w, 1, kLine);
        for (int t = 8; t < 8+midi; ++t) track_name(t, midi_y);
        buttons(8, midi, midi_y+name_h);
    }
}

// ================= Performance =================
void draw_performance(Painter &pt, RECT a, const Project &p)
{
    const Metrics &m = pt.m;
    HDC dc = pt.dc;
    int tracks = std::clamp(p.trackCount, 1, 16);
    int top = a.top + screens::draw_header(dc, m, a, "Performance FX", p.perf_tracks ? "" : "Click a track below to use the effects on it");
    int w = a.right-a.left, name_h = m.row_h*3/2, mute_h = m.row_h*5/4, cell_h = name_h+mute_h;
    int strip = a.bottom - cell_h*((tracks+7)/8), row_h = m.row_h*3/2, rows_y = top+m.row_h/3;
    auto x = [&](int i) { return (int)(a.left + w*i/kPerfSlots); };
    for (int i = 0; i < kPerfSlots; ++i) {
        const PerfSlot &s = p.perf[i];
        RECT r = {x(i)+2, rows_y, x(i+1)-2, rows_y+4*row_h};
        fill(dc, r.left, r.top, r.right-r.left, strip-r.top-m.row_h/4, kBox);
        Field *f = pt.add(r, PerfRow, List, i, s.row, 0, 3);
        if (!f) continue;
        f->row_h = row_h;
        for (int k = 0; k < 4; ++k) {
            std::string b = k && s.fx ? perf_text(s.fx, s.value[k]) : "---";
            RECT c = {r.left+2, r.top+k*row_h+2, r.right-2, r.top+(k+1)*row_h-2};
            bool on = s.fx && k == s.row;
            if (on) fill(dc, c.left, c.top, c.right-c.left, c.bottom-c.top, k ? kFill : kOff);
            pt.centre(c, b.c_str(), on && k ? 0x000000 : s.fx ? kList : kOff);
        }
        pt.ring(f);
    }
    for (int i = 0; i < kPerfSlots; ++i) {
        RECT r = {x(i)+2, rows_y+4*row_h, x(i+1)-2, strip-m.row_h/4};
        Field *f = pt.add(r, PerfFx, Name, i, p.perf[i].fx, 0, kPerfFxCount-1);
        if (!f) continue;
        const char *name = kPerfInfo[p.perf[i].fx].name;
        if ((int)strlen(name)*m.char_w > r.bottom-r.top) name = kShortFx[p.perf[i].fx];
        pt.vertical(r, name, p.perf[i].row && p.perf_tracks ? kFill : kDim);
        pt.ring(f);
    }
    auto tx = [&](int t) { return (int)(a.left + w*(t%8)/8); };
    auto tr = [&](int t) { return (int)(a.left + w*(t%8+1)/8); };
    for (int t = 0; t < tracks; ++t)
        pt.button({tx(t), strip+t/8*cell_h, tr(t), strip+t/8*cell_h+name_h}, PerfTrack, t, (p.perf_tracks >> t) & 1,
                  p.track_name[t].c_str(), kRed, kFill);
    for (int t = 0; t < tracks; ++t)
        pt.button({tx(t), strip+t/8*cell_h+name_h, tr(t), strip+(t/8+1)*cell_h}, Mute, t, p.mix[t].mute,
                  p.mix[t].mute ? "Unmute" : "Mute", kOff, kFill);
}

// ================= Config =================
void draw_config(Painter &pt, RECT a, const Project &p, const Selection &sel)
{
    const Metrics &m = pt.m;
    HDC dc = pt.dc;
    int top = a.top + screens::draw_header(dc, m, a, "Config", p.name), w = a.right-a.left;
    int foot = a.bottom - screens::footer_height(m), x1 = a.left+w/4, x2 = a.left+w*3/4;
    int group = std::clamp(sel.group, 0, 2);
    fill(dc, a.left, foot, w, a.bottom-foot, kLabelBg);
    auto label = [&](int l, int r, const char *name, const char *value) {
        screens::draw_footer_cell(dc, m, {l, foot, r, a.bottom}, name, value, true);
        if (l > a.left) { fill(dc, l, foot+(a.bottom-foot)/6, 1, (a.bottom-foot)*2/3, kLine); fill(dc, l, top, 1, foot-top, kLine); }
    };
    pt.list({a.left, top, x1, foot}, CfgGroup, 0, 3, group, 0, true, [](int i) { return std::string(kGroups[i]); });
    label(a.left, x1, "Group", kGroups[group]);
    if (group == 2) {
        const char *lines[] = {PTVST_NAME " " PTVST_VERSION " by " PTVST_VENDOR, "",
                               "Based on the Polyend Tracker Community Edition.",
                               "Free of charge, see the licenses folder.", "",
                               "VST is a trademark of Steinberg Media Technologies GmbH.",
                               "ASIO is a trademark of Steinberg Media Technologies GmbH."};
        int y = top+m.row_h;
        for (const char *s : lines) { text(dc, x1+2*m.char_w, y, s, y == top+m.row_h ? kFill : kDim); y += m.row_h*5/4; }
        label(x1, a.right, "", "");
        return;
    }
    const Item *items = group ? kGeneralItems : kProjectItems;
    int count = (int)(group ? std::size(kGeneralItems) : std::size(kProjectItems)), item = std::clamp(sel.item, 0, count-1);
    Settings st = settings();
    auto value_text = [&](Kind k) {
        char b[24];
        switch (k) {
        case TrackCount: snprintf(b, sizeof b, "%d", p.trackCount); break;
        case GridDivision: snprintf(b, sizeof b, "%d", p.step_div); break;
        case Tempo: snprintf(b, sizeof b, "%.1f BPM", p.tempo); break;
        case Transpose: snprintf(b, sizeof b, "%+d", p.transpose); break;
        case PadScale: return std::string(kScaleNames[std::min((int)p.pad_scale, kScaleCount-1)]);
        case PadRoot: return root_name(std::min<int>(p.pad_root, 36));
        case PadLayout: snprintf(b, sizeof b, "%d", std::min<int>(p.pad_layout, 11)+1); break;
        case PadFeedback: return std::string(st.pad_feedback ? "On" : "Off");
        default: return std::string(st.arrow_repeat ? "On" : "Off");
        }
        return std::string(b);
    };
    int chars = (x2-x1)/m.char_w-3;
    pt.list({x1, top, x2, foot}, CfgItem, group, count, item, 0, true, [&](int i) {
        std::string s = items[i].name, v = value_text(items[i].kind);
        int gap = chars-(int)s.size()-(int)v.size();
        return s + std::string((size_t)std::max(1, gap), ' ') + v;
    });
    label(x1, x2, "Setting", items[item].name);
    RECT r = {x2, top, a.right, foot};
    auto number = [](int lo) { return [lo](int i) { return std::to_string(lo+i); }; };
    Kind k = items[item].kind;
    switch (k) {
    case TrackCount: pt.list(r, k, 0, 4, std::clamp((p.trackCount+3)/4-1, 0, 3), 0, true, [](int i) { return std::to_string(4*(i+1)); }); break;
    case GridDivision: pt.list(r, k, 0, 16, std::clamp(p.step_div, 1, 16)-1, 1, true, number(1)); break;
    case Tempo: pt.list(r, k, 0, 980, std::clamp((int)std::lround(p.tempo), 20, 999)-20, 20, true, number(20)); break;
    case Transpose: pt.list(r, k, 0, 49, std::clamp(p.transpose, -24, 24)+24, -24, true, [](int i) {
        char b[8]; snprintf(b, sizeof b, "%+d", i-24); return std::string(b); }); break;
    case PadScale: pt.list(r, k, 0, kScaleCount, std::min((int)p.pad_scale, kScaleCount-1), 0, true, [](int i) { return std::string(kScaleNames[i]); }); break;
    case PadRoot: pt.list(r, k, 0, 37, std::min<int>(p.pad_root, 36), 0, true, root_name); break;
    case PadLayout: pt.list(r, k, 0, 12, std::min<int>(p.pad_layout, 11), 0, true, number(1)); break;
    default: pt.list(r, k, 0, 2, k == PadFeedback ? st.pad_feedback : st.arrow_repeat, 0, true,
                     [](int i) { return std::string(i ? "On" : "Off"); });
    }
    label(x2, a.right, "Value", value_text(k).c_str());
    if (k == PadScale || k == PadRoot) text(dc, x1+m.char_w, foot-m.row_h*3/2, "For the pads of the Tracker.", kDim);
    if (k == PadLayout) text(dc, x1+m.char_w, foot-m.row_h*3/2, "Notes from one row of pads to the next.", kDim);
    if (k == Tempo) text(dc, x1+m.char_w, foot-m.row_h*3/2, "A running DAW sets the tempo itself.", kDim);
}
} // namespace

void draw(HDC dc, const Metrics &m, RECT a, Screen screen, const Project &p, int instrument,
          const Selection &sel, int focus, const float *levels, SampleView &sample, Layout &out)
{
    out.count = 0;
    fill(dc, a.left, a.top, a.right-a.left, a.bottom-a.top, kArea);
    Painter pt{dc, m, out, std::clamp(focus, 0, kMaxFields-1)};
    instrument = std::clamp(instrument, 0, kInstruments-1);
    switch (screen) {
    case EnvelopeScreen: draw_envelopes(pt, a, p.instrument[instrument], instrument, sel); break;
    case MixerScreen: draw_mixer(pt, a, p, levels); break;
    case PerformanceScreen: draw_performance(pt, a, p); break;
    case SampleEditScreen: draw_sample_editor(pt, a, p, instrument, sample); break;
    case PlaybackScreen: draw_playback(pt, a, p, instrument, sample); break;
    default: draw_config(pt, a, p, sel);
    }
}

bool value_at(const Field &f, int x, int y, int &value)
{
    double at;
    switch (f.style) {
    case Button: value = !f.value; return true;
    case Name: case Cell: case Wave: return false;
    case List:
        if (y < f.track.top || y >= f.track.bottom) return false;
        value = std::min(f.hi, f.lo + f.first + (int)(y-f.track.top)/f.row_h);
        return true;
    case BarV: at = (double)(f.track.bottom-y)/std::max(1L, f.track.bottom-f.track.top); break;
    default: at = (double)(x-f.track.left)/std::max(1L, f.track.right-f.track.left);
    }
    at = std::clamp(at, 0.0, 1.0);
    if (is_time(f.kind)) value = at <= 0.5 ? (int)(at*2*kTimeFine) : kTimeFine + (int)((at-0.5)*2*(kTimeMax-kTimeFine));
    else value = f.lo + (int)std::lround(at*(f.hi-f.lo));
    return true;
}

bool set(Project &p, int instrument, Selection &sel, const Field &f, int value)
{
    value = std::clamp(value, f.lo, f.hi);
    switch (f.kind) {
    case EnvDest: sel.dest = value; return false;
    case CfgGroup: sel.group = value; sel.item = 0; return false;
    case CfgItem: sel.item = value; return false;
    case PadFeedback: case ArrowRepeat: {
        Settings s = settings();
        (f.kind == PadFeedback ? s.pad_feedback : s.arrow_repeat) = value != 0;
        set_settings(s);
        return false;
    }
    case TrackCount: p.trackCount = 4*(value+1); return true;
    case GridDivision: p.step_div = value; return true;
    case Tempo: p.tempo = (float)value; return true;
    case Transpose: p.transpose = value; return true;
    case PadScale: p.pad_scale = (uint8_t)value; p.pads_edited = true; return true;
    case PadRoot: p.pad_root = (uint8_t)value; p.pads_edited = true; return true;
    case PadLayout: p.pad_layout = (uint8_t)value; p.pads_edited = true; return true;
    default: break;
    }
    if (f.kind >= Volume && f.kind <= Solo) {
        TrackMix &m = p.mix[std::clamp(f.index, 0, kMaxTracks-1)];
        if (f.kind == Volume) m.volume = (uint8_t)value;
        else if (f.kind == Pan) m.pan = (uint8_t)value;
        else (f.kind == Mute ? m.mute : m.solo) = value != 0;
        return true;
    }
    if (f.kind == PerfTrack) {
        unsigned bit = 1u << std::clamp(f.index, 0, 15);
        p.perf_tracks = (uint16_t)(value ? p.perf_tracks | bit : p.perf_tracks & ~bit);
        return true;
    }
    if (f.kind == PerfRow || f.kind == PerfFx) {
        PerfSlot &s = p.perf[std::clamp(f.index, 0, kPerfSlots-1)];
        if (f.kind == PerfFx) { s = perf_preset(value); return true; }
        if (!s.fx) return false;
        s.row = (uint8_t)value;
        // CE: an effect runs in one slot at a time, and only one of the three filters does.
        auto filter = [](int fx) { return fx >= kPerfLowPass && fx <= kPerfBandPass; };
        if (value) for (PerfSlot &o : p.perf)
            if (&o != &s && (o.fx == s.fx || (filter(o.fx) && filter(s.fx)))) o.row = 0;
        return true;
    }
    Instrument &in = p.instrument[std::clamp(instrument, 0, kInstruments-1)];
    if (!in.active) return false;
    const Dest &d = dest_of(sel);
    Envelope &e = in.envelope[d.slot];
    Lfo &l = in.lfo[d.slot];
    switch (f.kind) {
    case EnvType:
        if (d.slot == 3) e.enable = (uint8_t)(value ? e.enable | d.bit : e.enable & ~d.bit);
        else e.enable = value != 0;
        if (value) {
            e.loop = (uint8_t)(value-1);
            if (e.loop < 2) l.shape = std::min<uint8_t>(l.shape, 4);       // only the wavetable types have 256 shapes
        }
        break;
    case EnvAttack: e.attack = (uint16_t)value; break;
    case EnvDecay: e.decay = (uint16_t)value; break;
    case EnvSustain: e.sustain = value/100.0f; break;
    case EnvRelease: e.release = (uint16_t)value; break;
    case EnvAmount: e.amount = value/100.0f; break;
    case LfoShape: case WtWave: l.shape = (uint8_t)value; break;
    case LfoSpeed: l.speed = (uint8_t)value; break;
    case LfoAmount: l.amount = value/100.0f; break;
    case WtWarpX: l.bend = (uint8_t)((value & 15) << 4 | (l.bend & 15)); break;
    case WtWarpY: l.bend = (uint8_t)((l.bend & 0xf0) | (value & 15)); break;
    case WtSustain: l.sustain = (uint8_t)value; break;
    default: return false;
    }
    in.edited = in.env_edited = true;
    return true;
}

// CE defaultInstrumentParams (mtStructs.h). Only values of envelopes and LFOs have one.
bool reset(Project &p, int instrument, Selection &sel, const Field &f)
{
    switch (f.kind) {
    case EnvAttack: return set(p, instrument, sel, f, dest_of(sel).slot ? 3000 : 10);
    case EnvRelease: return set(p, instrument, sel, f, 1000);
    case EnvSustain: case EnvAmount: return set(p, instrument, sel, f, 100);
    case LfoAmount: return set(p, instrument, sel, f, 50);
    case LfoShape: return set(p, instrument, sel, f, 2);         // triangle
    case EnvDecay: case LfoSpeed: case WtWave: case WtWarpX: case WtWarpY: case WtSustain: return set(p, instrument, sel, f, 0);
    default: return false;
    }
}

bool adjust(Project &p, int instrument, Selection &sel, const Field &f, int delta)
{
    if (f.kind == PerfRow) {                       // the value in use; its row is chosen with a click or Enter
        PerfSlot &s = p.perf[std::clamp(f.index, 0, kPerfSlots-1)];
        if (!s.fx) return false;
        if (!s.row) return set(p, instrument, sel, f, 1);
        const PerfInfo &i = kPerfInfo[s.fx];
        s.value[s.row] = (int16_t)std::clamp(s.value[s.row]+delta, i.lo, i.hi);
        return true;
    }
    if (f.style == Button) return set(p, instrument, sel, f, delta > 0);
    int value = f.value;
    if (f.style == List) value -= delta;           // up = the line above
    else if (is_time(f.kind)) value += delta*(value+delta >= kTimeFine ? 100 : 10);
    else value += delta;
    return set(p, instrument, sel, f, value);
}

const char *hint(Screen s)
{
    switch (s) {
    case MixerScreen: return "Left/Right: track   Up/Down or wheel: value   Enter: mute   F1: pattern";
    case PerformanceScreen: return "Click: use value   Wheel: change   Wheel on name: other effect   F1: pattern, ends effects";
    case SampleEditScreen: return "Drag in the waveform: select   Wheel: zoom or change   Left/Right: field   Enter: choose   F4: playback   F1: pattern";
    case PlaybackScreen: return "Drag a line in the waveform   Wheel or Up/Down: change   Left/Right: field   F4: sample editor   F1: pattern";
    default: return "Left/Right: column   Up/Down or wheel: change   Click: choose   F1: pattern";
    }
}
int meter_percent(float peak) { return peak > 0.001f ? std::clamp((int)std::lround(100 + 20*std::log10(peak)*100/60), 0, 100) : 0; }
uint32_t meter_color(int percent) { return level_color(percent); }
} // namespace ptv::tools

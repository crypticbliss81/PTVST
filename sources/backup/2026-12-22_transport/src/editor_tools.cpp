#include "editor_tools.h"
#include "editor_ui.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace ptv::tools {
using namespace ui;
namespace {
constexpr uint32_t bg = 0x101010, panel = 0x252525, edge = 0x454545, fillc = 0x478f87;
void field(HDC dc, const screens::Metrics &m, Layout &out, RECT r, Kind kind, int index,
           const char *label, int val, int lo, int hi, bool button, int focus)
{
    if (out.count >= 80 || r.right <= r.left || r.bottom <= r.top) return;
    int n = out.count++;
    out.fields[n] = {r, kind, index, val, lo, hi, button};
    fill(dc, r.left+1, r.top+1, r.right-r.left-2, r.bottom-r.top-2, n == focus ? kSelect : panel);
    fill(dc, r.left, r.bottom-1, r.right-r.left, 1, edge);
    int x = r.left + m.char_w/2, y = r.top + (r.bottom-r.top-m.char_h)/2;
    if (!button && r.bottom-r.top >= 3*m.row_h) {
        int width = r.right-r.left-2*m.char_w;
        if (width > 0) {
            int amount = (int)((long long)width*(val-lo)/std::max(1,hi-lo));
            fill(dc, r.left+m.char_w, r.bottom-m.row_h/2, width, std::max(2,m.row_h/5), edge);
            fill(dc, r.left+m.char_w, r.bottom-m.row_h/2, amount, std::max(2,m.row_h/5), fillc);
        }
        y = r.top + m.row_h/3;
    }
    char b[96];
    if (button) snprintf(b, sizeof b, "%s%s", label, val ? " *" : "");
    else snprintf(b, sizeof b, "%s  %d", label, val);
    int maxchars = std::max(1, (int)(r.right-x)/std::max(1,m.char_w));
    b[std::min((int)strlen(b), maxchars)] = 0;
    text(dc, x, y, b, button && val ? kMenuMark : kBarText);
}
}

void draw(HDC dc, const screens::Metrics &m, RECT a, Screen screen, const Project &p,
          int instrument, int env, int focus, Layout &out)
{
    out = {};
    fill(dc, a.left, a.top, a.right-a.left, a.bottom-a.top, bg);
    const char *titles[] = {"Instrument Envelopes", "Mixer", "Performance", "Project Config"};
    fill(dc, a.left, a.top, a.right-a.left, 2*m.row_h, panel);
    text(dc, a.left+m.char_w, a.top+m.row_h/2, titles[screen], kBarText);
    int top = a.top+2*m.row_h, width = a.right-a.left;
    auto add = [&](RECT r, Kind k, int idx, const char *name, int v, int lo, int hi, bool button=false) {
        field(dc, m, out, r, k, idx, name, v, lo, hi, button, focus);
    };
    if (screen == EnvelopeScreen) {
        static const char *names[] = {"Amp", "Pan", "Cutoff", "WT / Grain", "Grain pos", "Fine tune"};
        env = std::clamp(env, 0, 5);
        for (int i=0; i<6; ++i)
            add({a.left+width*i/6,top,a.left+width*(i+1)/6,top+2*m.row_h}, EnvSelect, i, names[i], i==env, 0, 1, true);
        top += 2*m.row_h;
        const Instrument &in = p.instrument[std::clamp(instrument,0,kInstruments-1)];
        const Envelope &e = in.envelope[env]; const Lfo &l = in.lfo[env];
        bool table = e.loop == 2 || e.loop == 3;      // wavetable envelope / LFO: 256 shapes
        int on_bit = env == 3 && in.play_mode == 7 ? 2 : env == 3 ? 1 : 0xff;
        struct Spec { Kind k; const char *name; int v, lo, hi; bool btn; };
        auto pct = [](float f) { return std::isfinite(f) ? (int)std::round(std::clamp(f,-1.0f,1.0f)*100) : 0; };
        Spec fields[] = {
            {EnvEnable,"Enable",(e.enable & on_bit) != 0,0,1,true}, {EnvLoop,"Loop",e.loop,0,3,false},
            {EnvAmount,"Amount %",pct(e.amount),-100,100,false}, {EnvDelay,"Delay ms",e.delay,0,10000,false},
            {EnvAttack,"Attack ms",e.attack,0,10000,false}, {EnvHold,"Hold ms",e.hold,0,10000,false},
            {EnvDecay,"Decay ms",e.decay,0,10000,false}, {EnvSustain,"Sustain %",pct(e.sustain),0,100,false},
            {EnvRelease,"Release ms",e.release,0,10000,false}, {LfoShape,table ? "WT shape" : "LFO shape",l.shape,0,table ? 255 : 4,false},
            {LfoSpeed,"LFO speed",l.speed,0,env ? 28 : 23,false}, {LfoAmount,"LFO amount %",pct(l.amount),-100,100,false}
        };
        int rh = std::max(3*m.row_h, std::min(5*m.row_h, (int)(a.bottom-top)/3));
        for (int i=0; i<12; ++i) {
            int c=i%4, row=i/4;
            add({a.left+width*c/4,top+rh*row,a.left+width*(c+1)/4,top+rh*(row+1)},
                fields[i].k, env, fields[i].name, fields[i].v, fields[i].lo, fields[i].hi, fields[i].btn);
        }
    } else if (screen == MixerScreen || screen == PerformanceScreen) {
        if (screen == PerformanceScreen) {
            add({a.left,top,a.left+width/2,top+3*m.row_h}, Transpose, 0, "Transpose", p.transpose, -24, 24);
            top += 3*m.row_h;
        }
            int rh = std::max(m.row_h, std::min(2*m.row_h, (int)(a.bottom-top)/std::max(1,p.trackCount)));
        for (int t=0; t<p.trackCount && t<kMaxTracks && top+(t+1)*rh<=a.bottom; ++t) {
            int y=top+t*rh, labelw=std::min(width/3, 14*m.char_w);
            char name[32]; snprintf(name,sizeof name,"%02d %.12s",t+1,p.track_name[t].c_str());
            text(dc,a.left+m.char_w,y+(rh-m.char_h)/2,name,kBarText);
            int x=a.left+labelw, rem=a.right-x, parts=screen==MixerScreen ? 4 : 2;
            const TrackMix &mix=p.mix[t];
            for (int c=0;c<parts;++c) {
                RECT r{x+rem*c/parts,y,x+rem*(c+1)/parts,y+rh};
                if (screen==MixerScreen && c==0) add(r,Volume,t,"Vol",mix.volume,0,100);
                else if (screen==MixerScreen && c==1) add(r,Pan,t,"Pan",mix.pan,0,100);
                else if (c==parts-2) add(r,Mute,t,"Mute",mix.mute,0,1,true);
                else add(r,Solo,t,"Solo",mix.solo,0,1,true);
            }
        }
    } else {
        int rh=4*m.row_h;
        add({a.left,top,a.left+width/3,top+rh},TrackCount,0,"Tracks",p.trackCount,4,16);
        add({a.left+width/3,top,a.left+2*width/3,top+rh},GridDivision,0,"Grid division",p.step_div,1,16);
        add({a.left+2*width/3,top,a.right,top+rh},Tempo,0,"Project BPM", (int)std::round(p.tempo),20,999);
        text(dc,a.left+m.char_w,top+rh+m.row_h,"DAW tempo takes priority during plugin playback.",kBarDim);
    }
}

bool set(Project &p, int instrument, int &env, const Field &f, int value)
{
    value = std::clamp(value, f.lo, f.hi);
    if (f.kind == EnvSelect) { env = std::clamp(f.index,0,5); return false; }
    if (f.kind >= EnvEnable && f.kind <= LfoAmount) {
        Instrument &in = p.instrument[std::clamp(instrument,0,kInstruments-1)];
        if (!in.active) return false;
        Envelope &e = in.envelope[std::clamp(f.index,0,5)]; Lfo &l = in.lfo[std::clamp(f.index,0,5)];
        switch (f.kind) {
        case EnvEnable:
            if (f.index == 3) {               // CE: bit 0 wavetable position, bit 1 grain length
                int bit = in.play_mode == 7 ? 2 : 1;
                e.enable = (uint8_t)(value ? e.enable | bit : e.enable & ~bit);
            } else e.enable = value;
            break;
        case EnvAmount: e.amount = value/100.0f; break;
        case EnvDelay: e.delay = value; break; case EnvAttack: e.attack = value; break;
        case EnvHold: e.hold = value; break; case EnvDecay: e.decay = value; break;
        case EnvSustain: e.sustain = value/100.0f; break; case EnvRelease: e.release = value; break;
        case EnvLoop: e.loop = value; if (value < 2) l.shape = std::min<uint8_t>(l.shape, 4); break; case LfoShape: l.shape = value; break;
        case LfoSpeed: l.speed = value; break; case LfoAmount: l.amount = value/100.0f; break;
        default: return false;
        }
        in.edited = in.env_edited = true; return true;
    }
    if (f.kind == Transpose) { p.transpose = value; return true; }
    if (f.kind == TrackCount) { p.trackCount = value <= 4 ? 4 : value <= 8 ? 8 : value <= 12 ? 12 : 16; return true; }
    if (f.kind == GridDivision) { p.step_div = value; return true; }
    if (f.kind == Tempo) { p.tempo = (float)value; return true; }
    if (f.index < 0 || f.index >= kMaxTracks) return false;
    TrackMix &m = p.mix[f.index];
    switch (f.kind) {
    case Volume: m.volume = value; return true; case Pan: m.pan = value; return true;
    case Mute: m.mute = value; return true; case Solo: m.solo = value; return true;
    default: return false;
    }
}
} // namespace ptv::tools

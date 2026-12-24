// model.cpp - see model.h
#include "model.h"
#include "ce_gain.h"
#include <cmath>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace ptv {

const PerfInfo kPerfInfo[kPerfFxCount] = {
    {"None", 0, 0, {0, 0, 0}},
    {"Volume/Velocity", -100, 100, {-10, -25, -100}},
    {"Sample panning", -100, 100, {-50, 50, -25}},
    {"Tune", -48, 48, {12, -12, 7}},
    {"Sample LP cutoff", -100, 100, {-30, -50, -70}},
    {"Sample HP cutoff", -100, 100, {-60, -45, -30}},
    {"Sample BP cutoff", -100, 100, {-30, -45, -60}},
    {"Sample delay send", -100, 100, {30, 60, 100}},
    {"Sample reverb snd", -100, 100, {30, 60, 100}},
    {"Sample bit depth", -12, 12, {-6, -9, -12}},
    {"Sample overdrive", -100, 100, {30, 60, 100}},
    {"Volume LFO speed", -23, 23, {2, 4, -2}},
    {"Panning LFO speed", -28, 28, {2, 4, -2}},
    {"Finetune LFO spd", -28, 28, {2, 4, -2}},
    {"Filter LFO speed", -28, 28, {2, 4, -2}},
    {"Gran/Wt LFO speed", -28, 28, {2, 4, -2}},
    {"Sample position", -100, 100, {10, 25, 50}},
    {"Sample end", -100, 100, {-25, -50, -75}},
    {"Sample playback", 0, 1, {1, 0, 0}},
    {"Step repeater", 0, 15, {5, 8, 11}},
    {"Pattern play mode", 0, 22, {1, 2, 3}},
    {"Pattern length", 0, 8, {5, 4, 3}},
};

std::string perf_text(int fx, int value)
{
    static const char *const repeats[] = {"Off", "16", "12", "8", "6", "4", "3", "2", "1", "1/2", "1/3", "1/4", "1/6", "1/8", "1/12", "1/16"};
    char b[16];
    switch (fx) {
    case kPerfDirection: return value ? "<<<" : ">>>";
    case kPerfRepeat: return repeats[value < 0 || value > 15 ? 0 : value];
    case kPerfPlayMode:
        if (value < 3) return value == 1 ? "Back" : value == 2 ? "Rnd" : "Fwd";
        snprintf(b, sizeof b, "C%d", value-2);
        return b;
    case kPerfPatternLength: return value < 1 || value > 8 ? "---" : std::to_string(1 << (value-1));
    }
    if (!value) return "---";
    snprintf(b, sizeof b, "%+d", value);
    return b;
}

PerfSlot perf_preset(int fx)
{
    PerfSlot s;
    if (fx <= 0 || fx >= kPerfFxCount) return s;
    s.fx = (uint8_t)fx;
    for (int i = 0; i < 3; i++) s.value[i + 1] = kPerfInfo[fx].preset[i];
    return s;
}

Project::Project() { clear(); }

void Project::clear()
{
    name = "New project";
    folder.clear();
    trackCount = 16;
    pattern = 1;
    pat = Pattern();
    patterns.clear();
    patterns[1] = pat;
    pattern_name.clear();
    song.assign(1, 1);
    song_off.clear();
    tempo = 130.0f;
    step_div = 4;
    for (int t = 0; t < kMaxTracks; t++) {     // CE: strMtValues::setDefaultTrackName
        char b[16];
        snprintf(b, sizeof b, t < 8 ? "Track %d" : "Midi %d", t + 1);
        track_name[t] = b;
    }
    for (Instrument &i : instrument) i = Instrument();
    for (TrackMix &m : mix) m = TrackMix();
    transpose = 0;
    for (int i = 0; i < kPerfSlots; i++) perf[i] = perf_preset(i + 1);
    perf_tracks = 0;
}

void Project::select_pattern(int n)
{
    if (n < 1) n = 1;
    if (n > kMaxPattern) n = kMaxPattern;
    static const Pattern blank;              // a new pattern nothing was written into leaves no trace
    if (patterns.count(pattern) || memcmp(&pat, &blank, sizeof blank)) patterns[pattern] = pat;
    pattern = n;
    auto it = patterns.find(n);
    pat = it != patterns.end() ? it->second : Pattern();
}

// ---- state ----
// "PTVS", u32 version, then fields in order. Little endian, as on x86.
namespace {
struct Writer {
    std::vector<uint8_t> d;
    void raw(const void *p, size_t n) { d.insert(d.end(), (const uint8_t *)p, (const uint8_t *)p + n); }
    void u32(uint32_t v) { raw(&v, 4); }
    void i32(int32_t v) { raw(&v, 4); }
    void str(const std::string &s)
    {
        size_t n = s.size() > 1024 ? 1024 : s.size();
        u32((uint32_t)n);
        raw(s.data(), n);
    }
    void pattern(const Pattern &p)
    {
        for (const Track &t : p.track) {
            raw(&t.length, 1);
            for (const Step &s : t.step) {
                uint8_t b[8] = {(uint8_t)s.note, s.instrument, s.fx[0].type, s.fx[0].value,
                                s.fx[1].type, s.fx[1].value, (uint8_t)s.volume, (uint8_t)s.micromove};
                raw(b, 8);
            }
        }
    }
};
struct Reader {
    const uint8_t *d;
    size_t n, pos = 0;
    bool ok = true;
    bool raw(void *p, size_t k)
    {
        if (!ok || n - pos < k) return ok = false;
        memcpy(p, d + pos, k);
        pos += k;
        return true;
    }
    uint32_t u32() { uint32_t v = 0; raw(&v, 4); return v; }
    int32_t i32() { int32_t v = 0; raw(&v, 4); return v; }
    std::string str(size_t max)
    {
        uint32_t k = u32();
        if (!ok || k > max || n - pos < k) {
            ok = false;
            return std::string();
        }
        std::string s((const char *)d + pos, k);
        pos += k;
        return s;
    }
    void pattern(Pattern &p)
    {
        for (Track &t : p.track) {
            raw(&t.length, 1);
            if (t.length >= kMaxSteps) t.length = kMaxSteps - 1;
            for (Step &s : t.step) {
                uint8_t b[8];
                if (!raw(b, 8)) return;
                s.note = (int8_t)b[0];
                if (s.note < kNoteOff) s.note = kNoteEmpty;
                s.instrument = b[1];
                s.fx[0] = {b[2], b[3]};
                s.fx[1] = {b[4], b[5]};
                s.volume = (int8_t)b[6];
                s.micromove = (int8_t)b[7];
            }
        }
    }
};
int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
constexpr uint32_t kStateVersion = 8;
constexpr size_t kInstrParamBytes = 32;   // version 3: instrument parameters, per instrument

void put_params(uint8_t *b, const Instrument &i)
{
    auto p16 = [&](int at, uint16_t v) { b[at] = (uint8_t)v; b[at + 1] = (uint8_t)(v >> 8); };
    auto pf = [&](int at, float f) { uint32_t u; memcpy(&u, &f, 4); for (int k = 0; k < 4; k++) b[at + k] = (uint8_t)(u >> (8 * k)); };
    b[0] = i.volume; p16(1, (uint16_t)i.panning); b[3] = (uint8_t)i.tune; b[4] = (uint8_t)i.fine_tune;
    b[5] = i.filter_enable ? 1 : 0; b[6] = i.filter_type; pf(7, i.cutoff); pf(11, i.resonance);
    b[15] = i.overdrive; b[16] = i.bit_depth; b[17] = i.reverb_send; b[18] = i.delay_send;
    p16(19, i.glide); p16(21, i.start); p16(23, i.loop1); p16(25, i.loop2); p16(27, i.end); b[29] = i.slices;
}

void get_params(const uint8_t *b, Instrument &i)
{
    auto g16 = [&](int at) { return (uint16_t)(b[at] | (b[at + 1] << 8)); };
    auto gf = [&](int at) { uint32_t u = 0; for (int k = 0; k < 4; k++) u |= (uint32_t)b[at + k] << (8 * k); float f; memcpy(&f, &u, 4); return f == f ? f : 0.0f; };
    i.volume = b[0] > 100 ? 100 : b[0]; i.panning = (int16_t)g16(1); i.tune = (int8_t)b[3]; i.fine_tune = (int8_t)b[4];
    i.filter_enable = b[5] != 0; i.filter_type = b[6]; i.cutoff = gf(7); i.resonance = gf(11);
    i.overdrive = b[15]; i.bit_depth = b[16]; i.reverb_send = b[17]; i.delay_send = b[18];
    i.glide = g16(19); i.start = g16(21); i.loop1 = g16(23); i.loop2 = g16(25); i.end = g16(27); i.slices = b[29];
}
} // namespace

std::vector<uint8_t> save_state(const Project &p, const EditorPrefs &e)
{
    Writer w;
    w.raw("PTVS", 4);
    w.u32(kStateVersion);
    w.str(p.name.size() > 255 ? p.name.substr(0, 255) : p.name);
    w.i32(p.trackCount);
    w.i32(p.pattern);
    w.i32(e.width);
    w.i32(e.height);
    w.i32(e.zoom);
    // version 2
    w.str(p.folder);
    uint32_t tb;
    memcpy(&tb, &p.tempo, 4);
    w.u32(tb);
    w.i32(p.step_div);
    for (const std::string &s : p.track_name) w.str(s);
    w.u32((uint32_t)p.song.size());
    w.raw(p.song.data(), p.song.size());
    for (const Instrument &i : p.instrument) {
        uint8_t b[2] = {(uint8_t)(i.active ? 1 : 0), i.play_mode};
        w.raw(b, 2);
        w.str(i.sample);
    }
    // every pattern, the shown one as it is now
    std::map<int, Pattern> all = p.patterns;
    all[p.pattern] = p.pat;
    w.u32((uint32_t)all.size());
    for (const auto &kv : all) {
        w.i32(kv.first);
        w.pattern(kv.second);
    }
    // version 3
    for (const Instrument &i : p.instrument) {
        uint8_t b[kInstrParamBytes] = {};
        put_params(b, i);
        w.raw(b, kInstrParamBytes);
    }
    for (const Instrument &i : p.instrument) w.str(i.source_path);
    for (const Instrument &i : p.instrument) { uint8_t b = (i.edited ? 1 : 0) | (i.env_edited ? 2 : 0) | (i.playback_edited ? 4 : 0); w.raw(&b, 1); }
    // Version 6: CE envelope and LFO parameters.
    for (const Instrument &i : p.instrument) {
        w.raw(i.envelope, sizeof i.envelope);
        w.raw(i.lfo, sizeof i.lfo);
    }
    // Version 7: sample playback settings.
    for (const Instrument &i : p.instrument) {
        w.raw(i.slice_points, sizeof i.slice_points);
        w.raw(&i.selected_slice, 1);
        uint8_t through = i.slice_play_through ? 1 : 0;
        w.raw(&through, 1);
        w.u32(i.wavetable_size); w.u32(i.wavetable_window);
        w.u32(i.grain_length); w.u32(i.grain_position);
        w.raw(&i.grain_shape, 1); w.raw(&i.grain_type, 1);
    }
    for (const TrackMix &m : p.mix) {
        uint8_t b[] = {m.volume, m.pan, (uint8_t)m.mute, (uint8_t)m.solo};
        w.raw(b, sizeof b);
    }
    w.i32(p.transpose);
    // Optional block behind version 8: older plugin versions ignore it and still open the state.
    w.raw("PERF", 4);
    for (const PerfSlot &s : p.perf) {
        w.raw(&s.fx, 1);
        for (int i = 1; i < 4; i++) w.i32(s.value[i]);
    }
    if (!p.pattern_name.empty()) {               // optional as well
        w.raw("PNAM", 4);
        w.u32((uint32_t)p.pattern_name.size());
        for (const auto &kv : p.pattern_name) { w.i32(kv.first); w.str(kv.second); }
    }
    if (std::any_of(p.song_off.begin(), p.song_off.end(), [](uint32_t x) { return x != 0; })) {
        w.raw("SOFF", 4);
        w.u32((uint32_t)p.song.size());
        for (size_t i = 0; i < p.song.size(); i++) w.u32(p.mask_at((int)i));
    }
    if (const Project fresh; p.pads_edited || p.pad_scale != fresh.pad_scale || p.pad_layout != fresh.pad_layout || p.pad_root != fresh.pad_root) {
        w.raw("PADS", 4);
        const uint8_t b[4] = {p.pad_scale, p.pad_layout, p.pad_root, p.pads_edited};
        w.raw(b, 4);
    }
    w.raw("MLOG", 4);                          // track volumes on the Tracker's curve; before 0.24 they were percent
    return w.d;
}

std::vector<uint8_t> project_image(Project p)
{
    p.select_pattern(1);
    return save_state(p, EditorPrefs());
}

bool load_state(Project &p, EditorPrefs &e, const uint8_t *d, size_t n)
{
    Reader r{d, n};
    char magic[4];
    if (!r.raw(magic, 4) || memcmp(magic, "PTVS", 4)) return false;
    uint32_t ver = r.u32();
    if (!r.ok || ver < 1 || ver > kStateVersion) return false;
    Project q;
    EditorPrefs f;
    q.name = r.str(255);
    q.trackCount = clampi(r.i32(), 1, kMaxTracks);
    q.pattern = clampi(r.i32(), 1, kMaxPattern);
    f.width = clampi(r.i32(), 320, 8192);
    f.height = clampi(r.i32(), 200, 8192);
    f.zoom = clampi(r.i32(), 0, 96);
    if (!r.ok) return false;
    q.patterns.clear();
    if (ver == 1) {
        r.pattern(q.pat);
        q.patterns[q.pattern] = q.pat;
        q.song.assign(1, (uint8_t)q.pattern);
    } else {
        q.folder = r.str(1024);
        uint32_t tb = r.u32();
        memcpy(&q.tempo, &tb, 4);
        if (!(q.tempo > 0.0f && q.tempo <= 1000.0f)) q.tempo = 130.0f;
        q.step_div = clampi(r.i32(), 1, 16);
        for (std::string &s : q.track_name) s = r.str(64);
        uint32_t ns = r.u32();
        if (!r.ok || ns > 255) return false;
        q.song.assign(ns, 0);
        r.raw(q.song.data(), ns);
        for (Instrument &i : q.instrument) {
            uint8_t b[2] = {};
            r.raw(b, 2);
            i.active = b[0] != 0;
            i.play_mode = b[1];
            i.sample = r.str(64);
        }
        uint32_t np = r.u32();
        if (!r.ok || np > kMaxPattern) return false;
        for (uint32_t k = 0; k < np && r.ok; k++) {
            int num = r.i32();
            if (num < 1 || num > kMaxPattern) return false;
            Pattern pt;
            r.pattern(pt);
            q.patterns[num] = pt;
        }
        auto it = q.patterns.find(q.pattern);
        q.pat = it != q.patterns.end() ? it->second : Pattern();
        if (ver >= 3) {
            for (Instrument &i : q.instrument) {
                uint8_t b[kInstrParamBytes] = {};
                r.raw(b, kInstrParamBytes);
                get_params(b, i);
            }
        }
        if (ver >= 4) {
            for (Instrument &i : q.instrument) i.source_path = r.str(1024);
        }
        if (ver >= 5) {
            for (Instrument &i : q.instrument) { uint8_t b = 0; r.raw(&b, 1); i.edited = b != 0; i.env_edited = (b & 2) != 0; i.playback_edited = (b & 4) != 0; }
        }
        if (ver >= 6) {
            for (Instrument &i : q.instrument) {
                r.raw(i.envelope, sizeof i.envelope);
                r.raw(i.lfo, sizeof i.lfo);
            }
        }
        if (ver >= 7) {
            for (Instrument &i : q.instrument) {
                r.raw(i.slice_points, sizeof i.slice_points);
                r.raw(&i.selected_slice, 1);
                uint8_t through = 0; r.raw(&through, 1); i.slice_play_through = through != 0;
                i.wavetable_size = (uint16_t)r.u32(); i.wavetable_window = r.u32();
                i.grain_length = (uint16_t)r.u32(); i.grain_position = (uint16_t)r.u32();
                r.raw(&i.grain_shape, 1); r.raw(&i.grain_type, 1);
            }
        }
        if (ver >= 8) {
            for (TrackMix &m : q.mix) {
                uint8_t b[4]{}; r.raw(b, sizeof b);
                m.volume = b[0] > 100 ? 100 : b[0]; m.pan = b[1] > 100 ? 100 : b[1];
                m.mute = b[2] != 0; m.solo = b[3] != 0;
            }
            q.transpose = clampi(r.i32(), -24, 24);
            if (r.ok && n - r.pos >= 4 + kPerfSlots * 13 && !memcmp(d + r.pos, "PERF", 4)) {
                r.pos += 4;
                for (PerfSlot &s : q.perf) {
                    s = PerfSlot();
                    r.raw(&s.fx, 1);
                    if (s.fx >= kPerfFxCount) s.fx = kPerfNone;
                    for (int i = 1; i < 4; i++) s.value[i] = (int16_t)clampi(r.i32(), kPerfInfo[s.fx].lo, kPerfInfo[s.fx].hi);
                }
            }
            if (r.ok && n - r.pos >= 8 && !memcmp(d + r.pos, "PNAM", 4)) {
                r.pos += 4;
                for (uint32_t k = r.u32(); k && r.ok; k--) {
                    int num = r.i32();
                    std::string s = r.str(64);
                    if (r.ok && num >= 1 && num <= kMaxPattern && !s.empty()) q.pattern_name[num] = s;
                }
            }
            if (r.ok && n - r.pos >= 8 && !memcmp(d + r.pos, "SOFF", 4)) {
                r.pos += 4;
                if (r.u32() != q.song.size()) return false;
                q.song_off.assign(q.song.size(), 0);
                for (uint32_t &x : q.song_off) x = r.u32();
            }
            if (r.ok && n - r.pos >= 8 && !memcmp(d + r.pos, "PADS", 4)) {
                r.pos += 4;
                uint8_t b[4] = {};
                r.raw(b, 4);
                q.pad_scale = b[0]; q.pad_layout = b[1]; q.pad_root = b[2]; q.pads_edited = b[3] != 0;
            }
        }
    }
    if (!r.ok) return false;
    if (n < 4 || memcmp(d + n - 4, "MLOG", 4)) for (TrackMix &m : q.mix) {
        const float want = ver >= 8 ? m.volume / 100.0f : 1.0f;
        int best = 0;
        for (int i = 1; i <= 100; i++) if (std::abs(mixAmpLogValues[i] - want) < std::abs(mixAmpLogValues[best] - want)) best = i;
        m.volume = (uint8_t)best;
    }
    if (q.patterns.empty()) q.patterns[q.pattern] = q.pat;
    p = q;
    e = f;
    return true;
}

} // namespace ptv

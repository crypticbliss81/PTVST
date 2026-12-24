// model.cpp - see model.h
#include "model.h"

#include <cstdio>
#include <cstring>

namespace ptv {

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
    song.assign(1, 1);
    tempo = 130.0f;
    step_div = 4;
    for (int t = 0; t < kMaxTracks; t++) {     // CE: strMtValues::setDefaultTrackName
        char b[16];
        snprintf(b, sizeof b, t < 8 ? "Track %d" : "Midi %d", t + 1);
        track_name[t] = b;
    }
    for (Instrument &i : instrument) i = Instrument();
}

void Project::select_pattern(int n)
{
    if (n < 1) n = 1;
    if (n > kMaxPattern) n = kMaxPattern;
    patterns[pattern] = pat;
    pattern = n;
    auto it = patterns.find(n);
    pat = it != patterns.end() ? it->second : Pattern();
}

int Project::next_pattern(int n, int dir) const
{
    if (dir > 0) {
        auto it = patterns.upper_bound(n);
        return it != patterns.end() ? it->first : n;
    }
    auto it = patterns.lower_bound(n);
    if (it == patterns.begin()) return n;
    return (--it)->first;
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
constexpr uint32_t kStateVersion = 2;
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
    return w.d;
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
    }
    if (!r.ok) return false;
    if (q.patterns.empty()) q.patterns[q.pattern] = q.pat;
    p = q;
    e = f;
    return true;
}

} // namespace ptv

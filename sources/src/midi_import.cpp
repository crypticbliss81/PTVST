// midi_import.cpp - see midi_import.h
#include "midi_import.h"
#include "ce_format.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <wchar.h>

namespace ptv {

bool is_midi_name(const std::wstring &path)
{
    const size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    const wchar_t *ext = path.c_str() + dot;
    return !_wcsicmp(ext, L".mid") || !_wcsicmp(ext, L".midi") || !_wcsicmp(ext, L".smf");
}

namespace {
struct Reader {
    const uint8_t *d;
    size_t at, end;
    bool ok = true;
    int byte() { if (at >= end) { ok = false; return 0; } return d[at++]; }
    uint32_t number()                // variable length, at most 4 bytes
    {
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) { const int b = byte(); v = v << 7 | (b & 127); if (!(b & 128)) return v; }
        ok = false;
        return 0;
    }
};
uint32_t be(const uint8_t *d, int n) { uint32_t v = 0; while (n--) v = v << 8 | *d++; return v; }

// A damaged end keeps what came before it.
void read_track(Reader r, double quarter, MidiPart (&channels)[16])
{
    struct Held { bool on = false; size_t index = 0; };
    std::vector<Held> held(16*128);
    uint64_t now = 0;
    int status = 0;
    while (r.ok && r.at < r.end) {
        now += r.number();
        int first = r.byte();
        if (!r.ok) break;
        const double at = (double)now / quarter;
        if (first == 0xFF) {
            const int type = r.byte();
            const uint32_t size = r.number();
            if (!r.ok || type == 0x2F || size > r.end - r.at) break;
            r.at += size; status = 0;
            continue;
        }
        if (first == 0xF0 || first == 0xF7) {
            const uint32_t size = r.number();
            if (!r.ok || size > r.end - r.at) break;
            r.at += size; status = 0;
            continue;
        }
        if (first & 128) { status = first; first = r.byte(); }
        if (status < 0x80 || status >= 0xF0) break;
        const int kind = status >> 4, channel = status & 15, second = kind == 0xC || kind == 0xD ? 0 : r.byte();
        if (!r.ok) break;
        if (kind != 8 && kind != 9) continue;
        const int pitch = first & 127;
        Held &h = held[channel*128 + pitch];
        if (h.on) { channels[channel][h.index].end = at; h.on = false; }      // also a note played again before its end
        if (kind == 9 && (second & 127)) {
            h = {true, channels[channel].size()};
            channels[channel].push_back({at, -1, pitch, second & 127, channel});
        }
    }
    const double last = (double)now / quarter;
    for (MidiPart &c : channels) for (MidiNote &n : c) if (n.end < n.start) n.end = std::max(last, n.start + 0.25);
}
} // namespace

bool read_midi(const uint8_t *d, size_t n, std::vector<MidiPart> &parts, std::string &err)
{
    if (n < 14 || be(d, 4) != 0x4D546864 || be(d+4, 4) < 6 || be(d+4, 4) > n-8) { err = "This is not a MIDI file."; return false; }
    const uint32_t division = be(d+12, 2);
    if (!division || (division & 0x8000)) { err = "MIDI files with SMPTE time are not supported."; return false; }
    std::vector<MidiPart> found;
    for (size_t at = 8 + be(d+4, 4); n - at >= 8;) {
        const uint32_t id = be(d+at, 4);
        const size_t size = std::min<size_t>(be(d+at+4, 4), n-at-8);
        at += 8;
        if (id == 0x4D54726B) {
            MidiPart channels[16];
            read_track({d, at, at+size}, division, channels);
            for (MidiPart &c : channels) if (!c.empty()) found.push_back(std::move(c));
        }
        at += size;
    }
    if (found.empty()) { err = "There are no notes in the file."; return false; }
    parts = std::move(found);
    return true;
}

namespace {
constexpr double kChord = 0.2;       // steps: notes this close start together, also when played by hand
int micromove_value(int ticks)       // the smallest value with this delay in 48ths of a step
{
    Step s; s.note = 60;
    for (int v = 0; v <= 100; ++v) { s.micromove = (int8_t)v; if (std::lround(ce::micromove_delay(s)*48) >= ticks) return v; }
    return 100;
}
} // namespace

MidiReport place_midi(const std::vector<MidiPart> &parts, Project &p, int first_track, int instrument)
{
    MidiReport rep;
    double first = -1;
    for (const MidiPart &part : parts) for (const MidiNote &n : part) if (first < 0 || n.start < first) first = n.start;
    if (first < 0 || first_track < 0) return rep;
    const double skip = std::floor(first/4 + 1e-6)*4;
    int need = 0;
    std::vector<std::pair<int, int>> offs;       // track, step
    for (size_t i = 0; i < parts.size(); ++i) {
        const int t = first_track + (int)i;
        if (t >= std::min(p.trackCount, kMaxTracks)) { rep.missing++; continue; }
        const bool midi = t >= 8;
        int number = midi ? 48 + instrument % 16 : instrument;
        Track &track = p.pat.track[t];
        for (int s = track.length; s >= 0; --s) if (track.step[s].note >= 0) number = track.step[s].instrument;     // the first one
        for (Step &s : track.step) s = Step{};
        rep.tracks++;

        struct Out { int step, ticks, end; MidiNote note; };
        std::vector<Out> out;
        for (size_t k = 0; k < parts[i].size();) {
            size_t e = k + 1;
            MidiNote best = parts[i][k];
            const double start = (best.start - skip)*4;
            bool usable = false;
            for (e = k; e < parts[i].size() && (parts[i][e].start - skip)*4 - start < kChord; ++e) {
                const MidiNote &n = parts[i][e];
                if (n.pitch - 12 < ce::kMinNote || n.pitch - 12 > ce::kMaxNote) { rep.range++; continue; }
                if (usable) rep.chords++;
                if (!usable || n.pitch > best.pitch) best = n;
                usable = true;
            }
            k = e;
            if (!usable) continue;
            const long long ticks = std::llround((best.start - skip)*4*48);
            const long long step = ticks/48;
            if (step >= kMaxSteps) { rep.late++; continue; }
            if (!out.empty() && out.back().step == step) { rep.close++; continue; }
            const double stop = std::min((best.end - skip)*4, (double)kMaxSteps);
            out.push_back({(int)step, (int)(ticks%48), std::max((int)step+1, (int)std::lround(stop)), best});
        }

        // Samples: the loudest note plays at the level of the instrument, softer ones below it. MIDI: the velocity itself.
        int loudest = 1, level = 100;
        for (const Out &o : out) loudest = std::max(loudest, o.note.velocity);
        if (!midi && number < kInstruments && p.instrument[number].active) level = std::min(100, (int)p.instrument[number].volume);
        for (size_t k = 0; k < out.size(); ++k) {
            const Out &o = out[k];
            Step &s = track.step[o.step];
            s.note = (int8_t)(o.note.pitch - 12);
            s.instrument = (uint8_t)number;
            if (o.ticks) s.micromove = (int8_t)micromove_value(o.ticks);
            const int volume = midi ? (int)std::lround(o.note.velocity*100/127.0) : (int)std::lround((double)level*o.note.velocity/loudest);
            if (volume != level) s.volume = (int8_t)std::clamp(volume, midi ? 1 : 0, 100);
            rep.notes++;
            need = std::max(need, o.step + 1);
            // A note off in the gap behind the note. Samples of one step or less ring out: drums.
            const bool gap = k + 1 == out.size() || o.end < out[k+1].step;
            if (!midi && (o.note.end - o.note.start)*4 < 1.05) continue;
            need = std::max(need, o.end);
            if (gap) offs.push_back({t, o.end});
        }
    }
    if (need > p.pat.length()) {
        rep.length = std::min(kMaxSteps, (need + 15)/16*16);
        for (Track &t : p.pat.track) t.length = (uint8_t)(rep.length - 1);
    }
    for (const auto &o : offs) if (o.second < p.pat.length()) p.pat.track[o.first].step[o.second].note = kNoteOff;
    return rep;
}

} // namespace ptv

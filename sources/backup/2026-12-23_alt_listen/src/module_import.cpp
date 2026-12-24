// module_import.cpp - see module_import.h
#include "module_import.h"
#include "ce_format.h"
#include "ce_gain.h"
#include "project_io.h"
#include "sample_edit.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwctype>
#include <set>

namespace ptv {
namespace {
using Bytes = std::vector<uint8_t>;

constexpr int kTracks = ce::kSampleTracks;       // only tracks 1-8 play samples

struct Reader {                                  // reads past the end give 0
    const Bytes &b;
    uint32_t u8(size_t p) const { return p < b.size() ? b[p] : 0; }
    uint32_t be16(size_t p) const { return u8(p) << 8 | u8(p+1); }
    uint32_t le16(size_t p) const { return u8(p) | u8(p+1) << 8; }
    uint32_t le32(size_t p) const { return le16(p) | le16(p+2) << 16; }
    bool is(size_t p, const char *s) const { return p + strlen(s) <= b.size() && !memcmp(b.data()+p, s, strlen(s)); }
    std::string text(size_t p, size_t n) const   // printable ASCII without blanks at the ends
    {
        std::string s;
        for (size_t i = 0; i < n && u8(p+i); i++) s += u8(p+i) >= 32 && u8(p+i) < 127 ? (char)u8(p+i) : ' ';
        size_t a = s.find_first_not_of(' '), z = s.find_last_not_of(' ');
        return a == std::string::npos ? "" : s.substr(a, z-a+1);
    }
};

// Module volumes are linear, 0-64. 64 = the Tracker's 50 (0 dB).
uint8_t volume_of(double v)
{
    const double want = std::clamp(v, 0.0, 64.0) / 64;
    int best = 0;
    for (int i = 1; i <= 50; i++) if (std::abs(ampLogValues[i]-want) < std::abs(ampLogValues[best]-want)) best = i;
    return (uint8_t)best;
}

// Module samples mostly use the full range, and a few of them together are far over 0 dB. At a third of it, with
// the mixer at its usual 80, a track shows 80 % at most and four tracks together stay below 0 dB. The files are
// made quieter, not the volumes: those have few steps at the quiet end.
bool write_sample(const std::wstring &path, edit::Clip &clip)
{
    for (int c = 0; c < clip.channels; c++) for (int16_t &x : clip.ch[c]) x = (int16_t)std::lround(x / 3.0);
    return !path.empty() && edit::write_wav(path, clip);
}

Instrument sample_instrument(const std::string &name, const std::wstring &path)
{
    Instrument i;
    i.active = true;
    i.volume = 50;
    i.panning = 50;
    i.bit_depth = 16;
    i.cutoff = 1.0f;
    i.end = 65535;
    i.sample = name.empty() ? "-" : name.substr(0, 31);
    i.source_path = to_utf8(path);
    return i;
}

void set_loop(Instrument &i, double from, double to, double length, bool ping_pong)
{
    auto point = [&](double x) { return (uint16_t)std::clamp(x / length * 65535 + 0.5, 1.0, 65534.0); };
    i.loop1 = point(from);
    i.loop2 = point(to);
    i.play_mode = i.loop2 > i.loop1 ? ping_pong ? 3 : 1 : 0;
}

// The rows of the song in the order they play, to find where the tempo really changes: a Tracker step lasts a
// quarter of a beat, a module row "speed" ticks, 24 of them to a beat.
struct Speed { int track, row, speed, bpm; };    // 0 = not set there
void set_tempo(Project &p, int speed, int bpm, const std::map<int, std::vector<Speed>> &changes, ModuleReport &rep)
{
    auto tempo = [&] { return std::clamp(bpm * 6.0 / speed, 10.0, 400.0); };
    struct Mark { int pattern, row, track; double bpm; };
    std::vector<Mark> marks;
    std::set<int> seen;
    bool begun = false, varies = false;
    for (uint8_t number : p.song) {
        if (!seen.insert(number).second) continue;
        auto it = changes.find(number);
        const Pattern &pat = p.patterns[number];
        for (int row = 0; row < pat.length(); row++) {
            int track = -1;
            if (it != changes.end()) for (const Speed &c : it->second) if (c.row == row) {
                if (c.speed) speed = c.speed;
                if (c.bpm) bpm = c.bpm;
                track = std::min(c.track, kTracks-1);
            }
            if (!begun) { p.tempo = (float)tempo(); begun = true; continue; }
            if (track < 0) continue;             // wherever the module sets it: the pattern may come back at another tempo
            varies |= std::abs(tempo()-p.tempo) >= 0.5;
            marks.push_back({number, row, track, tempo()});
        }
    }
    if (!varies) return;
    marks.push_back({p.song[0], 0, 0, p.tempo});         // the song starts again at its first tempo
    for (const Mark &m : marks)
        for (int k = 0; k < kTracks; k++) {
            Fx &fx = p.patterns[m.pattern].track[(m.track+k) % kTracks].step[m.row].fx[1];
            if (fx.type) continue;
            fx.type = ce::FX_TEMPO;
            fx.value = (uint8_t)std::clamp((int)(m.bpm/2 + 0.5), 5, 200);
            break;
        }
    rep.notes.push_back("The tempo changes are T effects now, in steps of 2 BPM. In a DAW the tempo of the DAW counts instead.");
}

void finish(Project &p, const std::string &name, const std::string &title, ModuleReport &rep)
{
    p.name = tracker_name(name.empty() ? title : name);
    p.trackCount = 8;
    p.pattern = p.song.empty() ? 1 : p.song[0];
    p.pat = p.patterns[p.pattern];
    rep.patterns = (int)p.patterns.size();
}

void lost_channels(int lost, ModuleReport &rep)
{
    if (lost > 0) rep.lost.push_back(std::to_string(lost) + (lost == 1 ? " channel" : " channels") + " left out: the Tracker plays samples on 8 tracks.");
}

// ---- MOD ----
int mod_channels(const Reader &r)                // 0: no known mark
{
    for (const char *s : {"M.K.", "M!K!", "M&K!", "N.T.", "FLT4", "4CHN"}) if (r.is(1080, s)) return 4;
    for (const char *s : {"CD81", "OKTA", "OCTA"}) if (r.is(1080, s)) return 8;
    auto digit = [&](size_t p) { return r.u8(p) >= '0' && r.u8(p) <= '9' ? (int)r.u8(p)-'0' : -1; };
    if (r.is(1081, "CHN") && digit(1080) > 0) return digit(1080);
    if ((r.is(1082, "CH") || r.is(1082, "CN")) && digit(1080) >= 0 && digit(1081) >= 0) return digit(1080)*10 + digit(1081);
    return 0;
}

bool import_mod(const Bytes &file, const std::string &title, const std::function<std::wstring(int)> &wav_path,
                Project &out, ModuleReport &rep, std::string &err)
{
    const Reader r{file};
    if (r.is(0, "PP20") || r.is(0, "XPKF") || r.is(44, "PACK")) { err = "The module is packed. Unpack it first."; return false; }
    if (r.is(0, "PK\3\4")) { err = "This is a ZIP archive. Unpack it first."; return false; }
    if (r.is(0, "MMD") && r.u8(3) >= '0' && r.u8(3) <= '3') { err = "This is an OctaMED file, which PTVST cannot read."; return false; }
    if (r.is(1080, "FLT8")) { err = "8 channel Startrekker modules are not supported."; return false; }
    int channels = mod_channels(r);
    const int samples = channels ? 31 : 15;      // the first modules had no mark and 15 samples
    if (!channels) channels = 4;
    const size_t song = 20 + (size_t)samples*30, order = song + 2, patterns = order + 128 + (samples == 31 ? 4 : 0);
    const size_t row_size = (size_t)channels*4, pattern_size = row_size*64;
    const int length = (int)r.u8(song);
    bool good = file.size() > patterns && length >= 1 && length <= 128;
    size_t sound = 0;
    for (int i = 0; good && i < samples; i++) {
        const size_t h = 20 + (size_t)i*30;
        sound += r.be16(h+22)*2;
        good = r.u8(h+24) < 16 && r.u8(h+25) <= 64;
    }
    int in_song = 0, in_list = 0;                // the list may hold patterns the song does not reach
    for (int i = 0; i < 128; i++) {
        const int n = (int)r.u8(order+i);
        in_list = std::max(in_list, n);
        if (i < length) in_song = std::max(in_song, n);
    }
    int count = in_list + 1;
    if (in_list > 127 || patterns + count*pattern_size + sound > file.size()) {
        const int less = in_song + 1;
        if (in_list > 127 || patterns + less*pattern_size + sound <= file.size()) count = less;
    }
    if (!good || !sound || in_song > 127 || patterns + (in_song+1)*pattern_size > file.size()) { err = "This is not a MOD file."; return false; }

    Project p;
    p.song.clear();
    p.patterns.clear();
    for (int i = 0; i < length; i++) p.song.push_back((uint8_t)(r.u8(order+i)+1));

    // samples: 8 bit, signed
    uint32_t bytes[31]{};
    size_t at = patterns + count*pattern_size;
    int cut = 0;
    for (int i = 0; i < samples; i++) {
        const size_t h = 20 + (size_t)i*30;
        const uint32_t size = r.be16(h+22)*2;
        if (size > 2 && at < file.size()) {
            const uint32_t have = (uint32_t)std::min<size_t>(size, file.size()-at);
            cut += have < size;
            edit::Clip clip;
            clip.ch[0].resize(size);
            for (uint32_t k = 0; k < have; k++) clip.ch[0][k] = (int16_t)((int8_t)file[at+k]*256);
            const std::wstring path = wav_path(i);
            if (!write_sample(path, clip)) { err = "Cannot write the samples of the module."; return false; }
            Instrument in = sample_instrument(r.text(h, 22), path);
            in.volume = volume_of(r.u8(h+25));
            const int fine = (int)r.u8(h+24);
            in.fine_tune = (int8_t)std::lround((fine > 7 ? fine-16 : fine)*12.5 + 6);   // + 6: 8287 Hz is not quite note 31
            const uint32_t start = r.be16(h+26)*2, loop = r.be16(h+28)*2;
            if (loop > 2 && start < size) set_loop(in, start, std::min(size, start+loop), size, false);
            p.instrument[i] = in;
            bytes[i] = size;
            rep.samples++;
        }
        at += size;
    }

    std::map<int, std::vector<Speed>> speeds;
    std::set<int> lost;
    bool other = false;
    for (int n = 0; n < count; n++) {
        Pattern &pat = p.patterns[n+1];
        int rows = 64, last[99]{}, period_before[99]{};
        const size_t base = patterns + n*pattern_size;
        for (int row = 0; row < rows; row++) for (int c = 0; c < channels; c++) {
            const size_t q = base + row*row_size + (size_t)c*4;
            const int period = (int)(r.be16(q) & 0xfff), effect = (int)(r.u8(q+2) & 15), value = (int)r.u8(q+3);
            int instrument = (int)((r.u8(q) & 0xf0) | r.u8(q+2) >> 4);
            // The end of the pattern becomes its length: the same on the Tracker and in PTVST
            if (effect == 13 || effect == 11) { rows = row+1; other |= effect == 11 || value; }
            if (effect == 15 && value) speeds[n+1].push_back({c, row, value < 32 ? value : 0, value < 32 ? 0 : value});
            if (c >= kTracks) { if (period) lost.insert(c); continue; }
            Step &s = pat.track[c].step[row];
            if (instrument > samples) instrument = 0;
            if (instrument) last[c] = instrument;
            if (period) {
                const int note = (int)std::lround(12*std::log2(1712.0/period)) + 7;     // C-2 of the Amiga, 8287 Hz, is note 31
                if (note >= 0 && note <= ce::kMaxNote && last[c]) {
                    s.note = (int8_t)note;
                    s.instrument = (uint8_t)(last[c]-1);
                }
            }
            switch (effect) {
            case 0: other |= value != 0; break;                                         // arpeggio
            case 3: case 5:                                                             // slide to the note
                if (effect == 3 && value && s.note >= 0 && period_before[c]) {
                    // The Tracker wants the time in percent of a step; 6 ticks to a step
                    s.fx[0].type = ce::FX_GLIDE;
                    s.fx[0].value = (uint8_t)std::clamp((int)std::lround(std::abs(period-period_before[c])*100.0/(value*6)), 1, 100);
                }
                other |= effect == 5;
                break;
            case 8: s.fx[0].type = ce::FX_PANNING; s.fx[0].value = (uint8_t)(value*100/255); break;
            case 9: {
                const uint32_t size = s.note >= 0 ? bytes[s.instrument] : 0;
                if (size && value && (uint32_t)value*256 < size) {
                    s.fx[0].type = ce::FX_POSITION;
                    s.fx[0].value = (uint8_t)std::lround(value*256*100.0/size);
                }
                break;
            }
            case 12: s.fx[0].type = ce::FX_VOLUME; s.fx[0].value = volume_of(value); break;
            case 11: case 13: case 15: break;
            default: other = true; break;
            }
            if (period) period_before[c] = period;
        }
        for (Track &t : pat.track) t.length = (uint8_t)(rows-1);
    }
    lost_channels((int)lost.size(), rep);
    if (other) rep.notes.push_back("Effects the Tracker does not know (arpeggio, vibrato, volume slides, jumps) are left out.");
    if (cut) rep.lost.push_back("The file ends too early: some samples are cut off.");
    set_tempo(p, 6, 125, speeds, rep);
    finish(p, r.text(0, 20), title, rep);
    rep.kind = "MOD";
    rep.channels = channels;
    out = std::move(p);
    return true;
}

// ---- IT ----
bool import_it(const Bytes &file, const std::string &title, const std::function<std::wstring(int)> &wav_path,
               Project &out, ModuleReport &rep, std::string &err)
{
    const Reader r{file};
    const int orders = (int)r.le16(0x20), instruments = (int)r.le16(0x22), samples = (int)r.le16(0x24), count = (int)r.le16(0x26);
    const bool by_instrument = r.le16(0x2c) & 4;
    const size_t list = 0xc0 + (size_t)orders, sample_list = list + (size_t)instruments*4, pattern_list = sample_list + (size_t)samples*4;
    if (pattern_list + (size_t)count*4 > file.size() || !count) { err = "This is not a complete IT file."; return false; }
    if (by_instrument && r.le16(0x2a) < 0x200) { err = "IT files older than version 2.00 are not supported."; return false; }

    Project p;
    p.song.clear();
    p.patterns.clear();
    for (int i = 0; i < orders && p.song.size() < 255; i++) {
        const int n = (int)r.u8(0xc0+(size_t)i);
        if (n == 255) break;                     // end of the song; 254 is only a mark
        if (n < count && n < kMaxPattern) p.song.push_back((uint8_t)(n+1));
    }

    // A slot for each instrument (or sample). The note at which a sample keeps its pitch goes into the notes.
    int shift[kInstruments]{};
    uint32_t frames[kInstruments]{};
    int packed = 0, broken = 0;
    const int slots = by_instrument ? instruments : samples;
    for (int i = 0; i < slots && i < kInstruments; i++) {
        size_t ins = 0;
        int number = i+1;
        std::string name;
        double gain = 1;
        if (by_instrument) {
            ins = r.le32(list+(size_t)i*4);
            if (!r.is(ins, "IMPI")) continue;
            name = r.text(ins+0x20, 26);
            gain = std::min(128u, r.u8(ins+0x18))/128.0;
            number = (int)r.u8(ins+0x41+60*2);   // the sample at C5, else the first one, like the CE
            for (int k = 0; k < 120 && !number; k++) number = (int)r.u8(ins+0x41+(size_t)k*2);
        }
        if (number < 1 || number > samples) continue;
        const size_t h = r.le32(sample_list+(size_t)(number-1)*4);
        if (!r.is(h, "IMPS")) continue;
        const uint32_t flags = r.u8(h+0x12), size = r.le32(h+0x30), rate = r.le32(h+0x3c), convert = r.u8(h+0x2e);
        if (!(flags & 1) || !size) continue;
        if (flags & 8) { packed++; continue; }
        const size_t data = r.le32(h+0x48), width = flags & 2 ? 2 : 1, channels = flags & 4 ? 2 : 1;
        if (data >= file.size() || size > (file.size()-data)/(width*channels)) { broken++; continue; }
        edit::Clip clip;
        clip.channels = (int)channels;
        for (size_t c = 0; c < channels; c++) {  // stereo: first the whole left side, then the right one
            clip.ch[c].resize(size);
            uint32_t sum = 0;
            for (uint32_t k = 0; k < size; k++) {
                const size_t q = data + (c*size + k)*width;
                uint32_t x = width == 2 ? convert & 2 ? r.be16(q) : r.le16(q) : r.u8(q) << 8;
                if (convert & 4) x = sum += x;   // stored as differences
                if (!(convert & 1)) x ^= 0x8000; // unsigned
                clip.ch[c][k] = (int16_t)(uint16_t)x;
            }
        }
        const std::wstring path = wav_path(i);
        if (!write_sample(path, clip)) { err = "Cannot write the samples of the module."; return false; }
        if (name.empty()) name = r.text(h+0x14, 26);
        Instrument in = sample_instrument(name, path);
        in.volume = volume_of(std::min(64u, r.u8(h+0x13))*gain*std::min(64u, r.u8(h+0x11))/64);
        const double tune = 12*std::log2(std::max(1u, rate)/44100.0);
        shift[i] = (int)std::lround(tune);
        in.fine_tune = (int8_t)std::lround((tune-shift[i])*100);
        const uint32_t from = r.le32(h+0x34), to = std::min(size, r.le32(h+0x38));
        if ((flags & 0x10) && to > from) set_loop(in, from, to, size, flags & 0x40);
        p.instrument[i] = in;
        frames[i] = size;
        rep.samples++;
    }

    std::map<int, std::vector<Speed>> speeds;
    std::map<int, int> track_of;                 // the first 8 channels with notes
    std::set<int> lost;
    bool other = false, too_long = false;
    for (int n = 0; n < count && n < kMaxPattern; n++) {
        Pattern &pat = p.patterns[n+1];
        const size_t base = r.le32(pattern_list+(size_t)n*4);
        int rows = base ? (int)r.le16(base+2) : 64;      // no offset: 64 empty rows
        if (rows > kMaxSteps) { rows = kMaxSteps; too_long = true; }
        rows = std::max(1, rows);
        struct Last { int mask = 0, note = 0, instrument = 0, volume = 0, command = 0, value = 0, playing = 0; } last[64];
        size_t q = base+8;
        const size_t end = std::min(file.size(), q + (base ? r.le16(base) : 0));
        for (int row = 0; row < rows && q < end;) {
            const int channel_byte = (int)r.u8(q++);
            if (!channel_byte) { row++; continue; }
            const int c = (channel_byte-1) & 63;
            Last &l = last[c];
            if (channel_byte & 128) l.mask = (int)r.u8(q++);
            const int m = l.mask;
            if (m & 1) l.note = (int)r.u8(q++);
            if (m & 2) l.instrument = (int)r.u8(q++);
            if (m & 4) l.volume = (int)r.u8(q++);
            if (m & 8) { l.command = (int)r.u8(q++); l.value = (int)r.u8(q++); }
            const bool has_note = m & 0x11, has_volume = m & 0x44;
            const int command = m & 0x88 ? l.command : 0;
            if (m & 0x22 && l.instrument) l.playing = l.instrument;
            if (command == 2 || command == 3) { rows = row+1; other |= command == 2 || l.value; }
            if ((command == 1 && l.value) || (command == 20 && l.value >= 32))
                speeds[n+1].push_back({0, row, command == 1 ? l.value : 0, command == 20 ? l.value : 0});
            auto it = track_of.find(c);
            if (it == track_of.end()) {
                if (!has_note) continue;
                if ((int)track_of.size() == kTracks) { lost.insert(c); continue; }
                it = track_of.emplace(c, (int)track_of.size()).first;
            }
            Step &s = pat.track[it->second].step[row];
            const int slot = l.playing-1;
            if (has_note) {
                if (l.note == 255) s.note = kNoteOff;
                else if (l.note == 254) s.note = kNoteOffCut;
                else if (l.note >= 120) s.note = kNoteOffFade;
                else if (slot >= 0 && slot < kInstruments) {
                    const int note = l.note + shift[slot];           // C5 there and here
                    if (note >= 0 && note <= ce::kMaxNote) { s.note = (int8_t)note; s.instrument = (uint8_t)slot; }
                }
            }
            if (has_volume) {
                if (l.volume <= 64) { s.fx[0].type = ce::FX_VOLUME; s.fx[0].value = volume_of(l.volume); }
                else if (l.volume >= 128 && l.volume <= 192) { s.fx[0].type = ce::FX_PANNING; s.fx[0].value = (uint8_t)((l.volume-128)*100/64); }
                else other = true;
            }
            switch (command) {
            case 0: case 1: case 2: case 3: case 20: break;
            case 15:                             // sample offset
                if (s.note >= 0 && l.value && (uint32_t)l.value*256 < frames[s.instrument]) {
                    s.fx[1].type = ce::FX_POSITION;
                    s.fx[1].value = (uint8_t)std::lround(l.value*256*100.0/frames[s.instrument]);
                }
                break;
            case 24: s.fx[1].type = ce::FX_PANNING; s.fx[1].value = (uint8_t)(l.value*100/255); break;
            default: other = true; break;
            }
        }
        for (Track &t : pat.track) t.length = (uint8_t)(rows-1);
    }
    lost_channels((int)lost.size(), rep);
    if (slots > kInstruments) rep.lost.push_back("Only the first 48 instruments fit into a project.");
    if (packed) rep.lost.push_back(std::to_string(packed) + " compressed samples are left out. Save the module without compression to get them.");
    if (broken) rep.lost.push_back(std::to_string(broken) + " samples are damaged and left out.");
    if (too_long) rep.lost.push_back("Patterns longer than 128 rows are cut off.");
    if (other) rep.notes.push_back("Effects the Tracker does not know (arpeggio, vibrato, slides, jumps) are left out.");
    set_tempo(p, std::max(1, (int)r.u8(0x32)), std::max(32, (int)r.u8(0x33)), speeds, rep);
    finish(p, r.text(4, 26), title, rep);
    rep.kind = "IT";
    rep.channels = (int)(track_of.size()+lost.size());
    out = std::move(p);
    return true;
}
} // namespace

bool is_module_name(const std::wstring &path)
{
    std::wstring n = path.substr(path.find_last_of(L"\\/") + 1);
    for (wchar_t &c : n) c = (wchar_t)towlower(c);
    auto ends = [&](const wchar_t *e) { size_t l = wcslen(e); return n.size() > l && !n.compare(n.size()-l, l, e); };
    return ends(L".mod") || ends(L".it") || !n.compare(0, 4, L"mod.");
}

bool import_module(const Bytes &file, const std::string &title, const std::function<std::wstring(int)> &wav_path,
                   Project &out, ModuleReport &rep, std::string &err)
{
    rep = ModuleReport();
    if (file.size() > 0xc0 && !memcmp(file.data(), "IMPM", 4)) return import_it(file, title, wav_path, out, rep, err);
    return import_mod(file, title, wav_path, out, rep, err);
}
} // namespace ptv

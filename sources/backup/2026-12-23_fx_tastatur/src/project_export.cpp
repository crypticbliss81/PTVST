// Tracker project and sample export. A project folder is created only on an explicit save.
#include "project_io.h"
#include "ce_format.h"
#include "ce_gain.h"
#include "screens.h"
#include "audio_engine.h"
#include <windows.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>

namespace ptv {
namespace {
namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;
uint16_t u16(const uint8_t *p) { return p[0] | (p[1] << 8); }
uint32_t u32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
void put16(Bytes &b, size_t p, uint16_t x) { b[p] = (uint8_t)x; b[p+1] = (uint8_t)(x >> 8); }
void put32(Bytes &b, size_t p, uint32_t x) { for (int i = 0; i < 4; i++) b[p+i] = (uint8_t)(x >> (8*i)); }
uint32_t crc32(const uint8_t *p, size_t n)
{
    uint32_t c = 0xffffffffu;
    while (n--) {
        c ^= *p++;
        for (int i = 0; i < 8; i++) c = (c >> 1) ^ ((c & 1) ? 0xedb88320u : 0u);
    }
    return c ^ 0xffffffffu;
}
bool read(const fs::path &p, Bytes &b)
{
    std::error_code ec;
    auto n = fs::file_size(p, ec);
    if (ec || n > 512ull * 1024 * 1024) return false;
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    b.resize((size_t)n);
    return !n || !!f.read((char *)b.data(), (std::streamsize)n);
}
bool write(const fs::path &p, const Bytes &b)
{
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    if (!b.empty()) f.write((const char *)b.data(), (std::streamsize)b.size());
    f.close();
    return !!f;
}
std::wstring slot_name(const wchar_t *prefix, int slot, const wchar_t *ext)
{
    wchar_t b[64];
    swprintf(b, 64, L"%ls%02d%ls", prefix, slot + 1, ext);
    return b;
}
bool same(const fs::path &a, const fs::path &b)
{
    std::error_code ec;
    return fs::equivalent(a, b, ec) && !ec;
}
bool copy_flat(const fs::path &src, const fs::path &dst)
{
    std::error_code ec;
    if (!fs::exists(src, ec)) return !ec;
    for (fs::directory_iterator it(src, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec) || ec) continue;
        fs::path target = dst / it->path().filename();
        if (same(it->path(), target)) continue;
        if (!fs::copy_file(it->path(), target, fs::copy_options::overwrite_existing, ec) || ec) return false;
    }
    return !ec;
}
// Convert a WAV to the Tracker's 44.1 kHz PCM format. Only mono and stereo are accepted.
bool tracker_wav(const fs::path &path, Bytes &out, uint32_t &frames)
{
    Bytes b;
    if (!read(path, b) || b.size() < 12 || memcmp(b.data(), "RIFF", 4) || memcmp(b.data()+8, "WAVE", 4)) return false;
    int fmt = 0, ch = 0, bits = 0, rate = 0;
    size_t off = 0, len = 0;
    for (size_t p = 12; p + 8 <= b.size();) {
        size_t n = u32(b.data()+p+4), data = p+8;
        if (n > b.size()-data) return false;
        if (!memcmp(b.data()+p, "fmt ", 4) && n >= 16) {
            fmt = u16(b.data()+data); ch = u16(b.data()+data+2); rate = (int)u32(b.data()+data+4); bits = u16(b.data()+data+14);
            if (fmt == 0xfffe && n >= 40) fmt = u16(b.data()+data+24);
        }
        if (!memcmp(b.data()+p, "data", 4)) { off = data; len = n; }
        p = data + n + (n & 1);
    }
    if (!off || (ch != 1 && ch != 2) || rate < 8000 || rate > 192000 ||
        !((fmt == 1 && (bits == 16 || bits == 24 || bits == 32)) || (fmt == 3 && bits == 32))) return false;
    size_t stride = (size_t)ch * (bits / 8), count = len / stride;
    if (!count) return false;
    double target = (double)count * 44100 / rate;
    if (target < 1 || target > 44100.0 * 1200) return false;
    frames = (uint32_t)target;
    out.assign(44 + (size_t)frames * ch * 2, 0);
    memcpy(out.data(), "RIFF", 4); put32(out, 4, (uint32_t)out.size()-8);
    memcpy(out.data()+8, "WAVEfmt ", 8); put32(out, 16, 16); put16(out, 20, 1); put16(out, 22, (uint16_t)ch);
    put32(out, 24, 44100); put32(out, 28, 44100 * ch * 2); put16(out, 32, (uint16_t)(ch*2)); put16(out, 34, 16);
    memcpy(out.data()+36, "data", 4); put32(out, 40, (uint32_t)out.size()-44);
    auto sample = [&](size_t i, int c) {
        const uint8_t *p = b.data()+off+i*stride+c*(bits/8);
        if (fmt == 3) { uint32_t v = u32(p); float x; memcpy(&x, &v, 4); return std::isfinite(x) ? x : 0.0f; }
        if (bits == 16) return (float)(int16_t)u16(p) / 32768.0f;
        if (bits == 24) { int32_t x = p[0] | (p[1]<<8) | (p[2]<<16); if (x & 0x800000) x -= 0x1000000; return (float)x / 8388608.0f; }
        return (float)(int32_t)u32(p) / 2147483648.0f;
    };
    if (fmt == 1 && bits == 16 && rate == 44100) {        // already in the Tracker's format: bit for bit
        memcpy(out.data()+44, b.data()+off, (size_t)frames*ch*2);
        return true;
    }
    for (uint32_t i = 0; i < frames; i++) {
        double pos = (double)i * rate / 44100;
        size_t a = (std::min)((size_t)pos, count-1), z = (std::min)(a+1, count-1);
        float frac = (float)(pos - a);
        for (int c = 0; c < ch; c++) {
            float x = sample(a,c) * (1-frac) + sample(z,c) * frac;
            x = (std::max)(-1.0f, (std::min)(1.0f, x));
            put16(out, 44 + ((size_t)i*ch+c)*2, (uint16_t)(int16_t)(x*32767));
        }
    }
    return true;
}
// The Tracker keeps stereo samples in .pti files as all of the left channel, then all of the right one (VoiceStreamManager.cpp).
Bytes planar(const uint8_t *d, uint32_t frames, int ch)
{
    Bytes b((size_t)frames*ch*2);
    for (uint32_t i = 0; i < frames; i++) for (int c = 0; c < ch; c++) memcpy(&b[((size_t)c*frames+i)*2], d+((size_t)i*ch+c)*2, 2);
    return b;
}
// The sample of a .pti: 44 bytes of room for a WAV header, then PCM with the channels side by side.
// Like the CE (isPtiFileValid, setupInstrumentStream): stereo only when the size fits exactly, else mono. Files of other
// programs announce a few frames more than they have; these stay silent, so that the slices keep their places.
bool pti_audio(const Bytes &pti, const ce::InstrumentInfo &info, Bytes &wav, uint32_t &frames, int &ch)
{
    frames = u32(pti.data()+16+44);
    if (!frames || frames > 44100u*1200 || info.data_offset+2 > pti.size()) return false;
    const size_t bytes = pti.size()-info.data_offset;
    ch = bytes == (size_t)frames*4 ? 2 : 1;
    wav.assign(44+(size_t)frames*ch*2, 0);
    if (ch == 1) {
        memcpy(&wav[44], pti.data()+info.data_offset, (std::min)(bytes/2, (size_t)frames)*2);
        return true;
    }
    const uint8_t *d = pti.data()+info.data_offset;
    for (uint32_t i = 0; i < frames; i++) for (int c = 0; c < ch; c++) memcpy(&wav[44+((size_t)i*ch+c)*2], d+((size_t)c*frames+i)*2, 2);
    return true;
}
Bytes instrument_header(const Instrument &in, uint32_t frames)
{
    Bytes b(392, 0);
    b[0] = 'T'; b[1] = 'I'; b[2] = 1;
    for (int i = 8; i < 12; i++) b[i] = 9;
    put16(b, 12, 372);
    b[16] = 1;
    memcpy(b.data()+21, in.sample.data(), (std::min)(in.sample.size(), (size_t)31));
    put32(b, 16+44, frames);
    b[16+60] = in.play_mode;
    put16(b, 16+62, in.start); put16(b, 16+64, in.loop1); put16(b, 16+66, in.loop2); put16(b, 16+68, in.end);
    put16(b, 16+48, in.wavetable_size);
    put32(b, 16+72, in.wavetable_window);
    memcpy(b.data()+16+76, in.envelope, sizeof in.envelope);
    memcpy(b.data()+16+196, in.lfo, sizeof in.lfo);
    memcpy(b.data()+16+244, &in.cutoff, 4);
    memcpy(b.data()+16+248, &in.resonance, 4);
    b[16+252] = in.filter_type; b[16+253] = in.filter_enable; b[16+254] = (uint8_t)in.tune; b[16+255] = (uint8_t)in.fine_tune;
    b[16+256] = in.volume; put16(b, 16+258, (uint16_t)in.glide); put16(b, 16+260, (uint16_t)in.panning); b[16+262] = in.delay_send;
    b[16+263] = in.slice_play_through;
    for (int j = 0; j < 48; ++j) put16(b, 16+264+j*2, in.slice_points[j]);
    b[16+360] = in.slices; b[16+361] = in.selected_slice;
    put16(b, 16+362, in.grain_length); put16(b, 16+364, in.grain_position);
    b[16+366] = in.grain_shape; b[16+367] = in.grain_type;
    b[16+368] = in.reverb_send; b[16+369] = in.overdrive; b[16+370] = in.bit_depth;
    put32(b, 388, crc32(b.data(), 388));
    return b;
}
bool is_wav(const std::string &s)
{
    return s.size() >= 4 && !_stricmp(s.c_str()+s.size()-4, ".wav");
}
// DAW states before version 6 hold no envelopes: their defaults must not replace the ones in the file.
bool envelopes_known(const Instrument &in)
{
    const Instrument none;
    return in.env_edited || memcmp(in.envelope, none.envelope, sizeof in.envelope) || memcmp(in.lfo, none.lfo, sizeof in.lfo);
}
bool update_instrument(const fs::path &path, const Instrument &in)
{
    Bytes b;
    if (!read(path, b) || b.size() < 388 || b[0] != 'T' || b[1] != 'I') return false;
    size_t size = u16(b.data()+12);
    if (size < 260 || size + 20 > b.size()) return false;
    uint8_t *d = b.data()+16;
    auto p16 = [&](int at, uint16_t x) { d[at] = (uint8_t)x; d[at+1] = (uint8_t)(x >> 8); };
    auto pf = [&](int at, float x) { memcpy(d+at, &x, 4); };
    if (envelopes_known(in)) {
        memcpy(d+76, in.envelope, sizeof in.envelope);
        memcpy(d+196, in.lfo, sizeof in.lfo);
    }
    if (in.playback_edited) {
        d[60] = b[8] <= 1 && in.play_mode > 4 ? (uint8_t)(in.play_mode-1) : in.play_mode;
        if (size >= 372) {
            p16(48, in.wavetable_size); put32(b, 16+72, in.wavetable_window); d[263] = in.slice_play_through;
            for (int j = 0; j < 48; ++j) p16(264+j*2, in.slice_points[j]);
            d[360] = in.slices; d[361] = in.selected_slice;
            p16(362, in.grain_length); p16(364, in.grain_position); d[366] = in.grain_shape; d[367] = in.grain_type;
        }
    }
    pf(244, in.cutoff); pf(248, in.resonance);
    d[252] = in.filter_type; d[253] = in.filter_enable; d[254] = (uint8_t)in.tune; d[255] = (uint8_t)in.fine_tune;
    p16(62, in.start); p16(64, in.loop1); p16(66, in.loop2); p16(68, in.end);
    int vol = in.volume;
    if (b[8] <= 8) {
        int best = 0, distance = 1000;
        for (int v = 0; v <= 100; v++) {
            uint8_t converted = (uint8_t)v;
            if (b[8] <= 4) converted = ce::volume_1117_to_1118(converted);
            if (b[8] <= 8) converted = ce::volume_1300_to_1302(converted);
            int diff = abs((int)converted - vol);
            if (diff < distance) { distance = diff; best = v; }
        }
        vol = best;
    }
    d[256] = (uint8_t)vol; p16(260, (uint16_t)in.panning); d[262] = in.delay_send;
    if (size > 370) { d[368] = in.reverb_send; d[369] = in.overdrive; d[370] = in.bit_depth; }
    put32(b, 16+size, crc32(b.data(), 16+size));
    return write(path, b);
}
int instrument_slot(const std::wstring &name)
{
    const wchar_t *p = name.c_str();
    if (!_wcsnicmp(p, L"instrument_", 11)) p += 11;
    if (*p < L'0' || *p > L'9') return -1;
    int n = (int)wcstol(p, nullptr, 10);
    return n >= 1 && n <= kInstruments ? n-1 : -1;
}
} // namespace

std::string tracker_name(const std::string &utf8)
{
    std::string out;
    for (wchar_t c : from_utf8(utf8)) {
        switch (c) {
        case 0xe4: out += "ae"; break;
        case 0xf6: out += "oe"; break;
        case 0xfc: out += "ue"; break;
        case 0xc4: out += "Ae"; break;
        case 0xd6: out += "Oe"; break;
        case 0xdc: out += "Ue"; break;
        case 0xdf: out += "ss"; break;
        default: out += c < 32 || c > 126 || wcschr(L"\\/:*?\"<>|", c) ? '_' : (char)c;
        }
    }
    if (out.size() > 32) out.resize(32);
    size_t a = out.find_first_not_of(' '), z = out.find_last_not_of(" .");     // Windows drops dots and blanks at the end
    return a == std::string::npos || z == std::string::npos || z < a ? "Project" : out.substr(a, z-a+1);
}

bool save_project_folder(const std::wstring &dir, const Project &p, std::string &err)
{
    if (p.name.empty() || p.name.size() > 32 || std::any_of(p.name.begin(), p.name.end(), [](unsigned char c) { return c < 32 || c > 126; })) {
        err = "Tracker project names must contain at most 32 ASCII characters.";
        return false;
    }
    fs::path dst(dir), src(from_utf8(p.folder));
    std::error_code ec;
    bool existing = fs::exists(dst, ec);
    if (ec) { err = "Cannot access the destination."; return false; }
    const bool made = existing && fs::is_directory(dst, ec) && fs::is_empty(dst, ec) && !ec;   // an empty folder is as good as a new one
    if (made) existing = false;
    if (existing && (!same(src, dst) || !fs::exists(dst / L".ptvst-project", ec))) {
        err = "The destination already exists. Choose a new project name.";
        return false;
    }
    Bytes mt;
    if (!p.folder.empty() && !read(src / L"project.mt", mt)) {
        err = "The original project folder is unavailable."; return false;
    }
    if (mt.empty()) {
        mt.assign(2324, 0);
        mt[0] = 'M'; mt[1] = 'T';
        for (int i = 8; i < 12; i++) mt[i] = 18;
        put16(mt, 12, 2324);
        mt[272+6] = 11;
        mt[272+7] = 24;
        mt[272+8] = 8;
        mt[272+180] = 32;
        for (int t = 0; t < 8; t++) {
            memcpy(mt.data()+272+792+t*21, p.track_name[t].data(), (std::min)(p.track_name[t].size(), (size_t)20));
            mt[272+960+t] = 100;
            memcpy(mt.data()+272+1267+t*8, p.track_name[t+8].data(), (std::min)(p.track_name[t+8].size(), (size_t)7));
        }
        mt[272+968] = mt[272+969] = mt[272+973] = 100;
        mt[272+1001] = 1;
    }
    if (mt.size() < 460 || mt[0] != 'M' || mt[1] != 'T') { err = "Invalid project metadata."; return false; }
    size_t declared = u16(mt.data()+12);
    if (declared > mt.size() || declared < 460) { err = "Invalid project metadata size."; return false; }
    if (!existing && !made && !fs::create_directory(dst, ec)) { err = "Cannot create the project folder."; return false; }
    for (const wchar_t *part : {L"patterns", L"instruments", L"samples"}) {
        fs::create_directory(dst / part, ec);
        if (ec) { err = "Cannot create project subfolders."; return false; }
    }
    if (!p.folder.empty() && !existing) {
        for (const wchar_t *part : {L"instruments", L"samples"}) {
            if (!copy_flat(src / part, dst / part)) { err = "Cannot copy the original project assets."; return false; }
        }
    }
    for (int i = 0; i < kInstruments; i++) {
        const Instrument &in = p.instrument[i];
        if (!in.active || in.source_path.empty()) continue;
        if (is_wav(in.source_path)) {
            // Write the metadata and the sample to their respective project folders.
            Bytes wav; uint32_t frames = 0;
            if (!tracker_wav(from_utf8(in.source_path), wav, frames) ||
                !write(dst / L"samples" / slot_name(L"instr", i, L".wav"), wav) ||
                !write(dst / L"instruments" / slot_name(L"instrument_", i, L".mti"), instrument_header(in, frames))) {
                err = "Cannot export an imported WAV instrument."; return false;
            }
            // A .pti of the same slot would win over the .mti when the project is opened. It is kept under another name.
            std::vector<fs::path> old;
            for (fs::directory_iterator it(dst / L"instruments", ec), end; !ec && it != end; it.increment(ec))
                if (instrument_slot(it->path().filename().wstring()) == i && !_wcsicmp(it->path().extension().c_str(), L".pti")) old.push_back(it->path());
            for (const fs::path &f : old) {
                fs::path away = f; away += L".old";
                if (!MoveFileExW(f.c_str(), away.c_str(), MOVEFILE_REPLACE_EXISTING)) { err = "Cannot replace an instrument."; return false; }
            }
        } else {
            wchar_t name[48]; swprintf(name, 48, L"%d Instrument.pti", i+1);
            fs::path target = dst / L"instruments" / name;
            if (!same(from_utf8(in.source_path), target) && !fs::copy_file(from_utf8(in.source_path), target, fs::copy_options::overwrite_existing, ec)) {
                err = "Cannot copy an imported instrument."; return false;
            }
        }
    }
    {
        fs::path idir = dst / L"instruments";
        for (fs::directory_iterator it(idir, ec), end; !ec && it != end; it.increment(ec)) {
            int slot = instrument_slot(it->path().filename().wstring());
            if (slot < 0 || !p.instrument[slot].edited) continue;
            std::wstring ext = it->path().extension().wstring();
            if (_wcsicmp(ext.c_str(), L".mti") && _wcsicmp(ext.c_str(), L".pti")) continue;
            if (!update_instrument(it->path(), p.instrument[slot])) { err = "Cannot update instrument parameters."; return false; }
        }
        if (ec) { err = "Cannot inspect the instrument folder."; return false; }
    }
    size_t shift = mt[8] <= 1 ? 4 : 0;
    memset(mt.data()+16, 0, 256);
    for (size_t i = 0; i < p.song.size() && i < 255; i++) mt[16+i] = p.song[i];
    mt[276] = (uint8_t)p.pattern;
    uint32_t tempo; memcpy(&tempo, &p.tempo, 4); put32(mt, 272+176-shift, tempo);
    put16(mt, 272+180-shift, (uint16_t)p.pat.length());
    // The pads stay as the file has them unless they were set here. Projects made by PTVST before 0.29 have layout 0 by
    // mistake, which shifts the pads (see load_project_folder).
    if (mt[8] > 9) {
        Bytes mark;
        if (p.pads_edited) { mt[272+5] = p.pad_scale; mt[272+6] = p.pad_layout; mt[272+7] = p.pad_root; }
        else if (!mt[272+6] && read(src / L".ptvst-project", mark) && (mark.size() < 4 || memcmp(mark.data(), "PTV2", 4)))
            mt[272+6] = p.pad_layout ? p.pad_layout : 11;
    }
    if (mt[8] > 9) mt[272+1000-shift] = (uint8_t)(p.step_div-1);
    if (mt[8] > 4 && declared >= 272+968) for (int t = 0; t < 8; t++) {
        int best = 0;                            // in the scale of the file's version
        auto off = [&](int v) { return std::abs((int)ce::mixer_volume(mt[8], (uint8_t)v) - (int)p.mix[t].volume); };
        for (int v = 1; v <= 100; v++) if (off(v) < off(best)) best = v;
        mt[272+960+t] = (uint8_t)best;
        mt[272+28+t] = p.mix[t].mute;
    }
    if (mt[8] > 17 && declared >= 2324) {
        mt[272+1789] = (uint8_t)((std::max)(1, (std::min)(4, p.trackCount/4))-1);
        memset(mt.data()+272+1792, 0, 33);
        memcpy(mt.data()+272+1792, p.name.data(), (std::min)(p.name.size(), (size_t)32));
    } else if (mt[8] >= 10 && declared >= 36) {
        // Older project files end with a 32-byte project name and the CRC.
        memset(mt.data()+declared-36, 0, 32);
        memcpy(mt.data()+declared-36, p.name.data(), (std::min)(p.name.size(), (size_t)31));
    }
    put32(mt, declared-4, crc32(mt.data(), declared-4));
    std::map<int, Pattern> patterns = p.patterns;
    patterns[p.pattern] = p.pat;
    for (uint8_t n : p.song) patterns.emplace(n, Pattern());     // in the song, but nothing written yet
    for (const auto &kv : patterns) {
        Bytes b = ce::write_pattern(kv.second);
        put32(b, b.size()-4, crc32(b.data(), b.size()-4));
        if (!write(dst / L"patterns" / slot_name(L"pattern_", kv.first-1, L".mtp"), b)) {
            err = "Cannot write a pattern file."; return false;
        }
    }
    Bytes names;                                 // the names, on top of the file the project came with
    const bool had = !p.folder.empty() && read(src / L"patterns" / L"patternsMetadata", names);
    if (!had) names.clear();
    if (had || !p.pattern_name.empty()) {
        ce::write_pattern_names(names, p.pattern_name);
        if (!write(dst / L"patterns" / L"patternsMetadata", names)) { err = "Cannot write the pattern names."; return false; }
    }
    Bytes own{'P','T','V','2'};                  // read back in load_project_folder; the Tracker does not know it
    if (std::any_of(p.song_off.begin(), p.song_off.end(), [](uint32_t x) { return x != 0; }))
        for (size_t i = 0; i < p.song.size(); i++) {
            own.push_back(p.song[i]);
            for (int k = 0; k < 4; k++) own.push_back((uint8_t)(p.mask_at((int)i) >> (8 * k)));
        }
    for (char c : {'M', 'I', 'X', 'R'}) own.push_back((uint8_t)c);
    for (const TrackMix &m : p.mix) for (int x : {(int)m.volume, (int)m.pan, (int)m.mute, (int)m.solo}) own.push_back((uint8_t)x);
    if (!write(dst / L"project.mt", mt) || !write(dst / L".ptvst-project", own)) {
        err = "Cannot write the project metadata."; return false;
    }
    return true;
}

bool export_samples(const std::wstring &dir, const Project &p, std::string &err)
{
    fs::path dst(dir), src(from_utf8(p.folder));
    if (std::none_of(std::begin(p.instrument), std::end(p.instrument), [](const Instrument &in) { return in.active; })) {
        err = "The project has no samples yet.";
        return false;
    }
    for (int i = 0; i < kInstruments; i++) {
        const Instrument &in = p.instrument[i];
        if (!in.active) continue;
        fs::path target = dst / slot_name(L"instr", i, L".wav");
        std::error_code ec;
        if (fs::exists(target, ec)) { err = "A destination sample already exists."; return false; }
        if (!in.source_path.empty() && is_wav(in.source_path)) {
            if (!fs::copy_file(from_utf8(in.source_path), target, ec)) { err = "Cannot copy a sample."; return false; }
        } else {
            fs::path original = src / L"samples" / slot_name(L"instr", i, L".wav");
            if (in.source_path.empty() && fs::exists(original, ec)) {
                if (!fs::copy_file(original, target, ec)) { err = "Cannot copy a project sample."; return false; }
                continue;
            }
            fs::path pti_path = from_utf8(in.source_path);
            if (pti_path.empty()) {
                ec.clear();
                for (fs::directory_iterator it(src / L"instruments", ec), end; !ec && it != end; it.increment(ec)) {
                    if (instrument_slot(it->path().filename().wstring()) == i && !_wcsicmp(it->path().extension().c_str(), L".pti")) {
                        pti_path = it->path(); break;
                    }
                }
            }
            Bytes pti;
            ce::InstrumentInfo info;
            std::string why;
            if (pti_path.empty() || !read(pti_path, pti) || !ce::read_instrument_file(pti.data(), pti.size(), pti.size(), info, why) ||
                info.data_offset > pti.size()) { err = "Cannot read an imported PTI sample."; return false; }
            Bytes wav; uint32_t frames; int channels;
            if (!pti_audio(pti, info, wav, frames, channels)) { err = "Invalid PTI sample length."; return false; }
            const size_t bytes = wav.size()-44;
            memcpy(wav.data(), "RIFF", 4); put32(wav, 4, (uint32_t)bytes+36);
            memcpy(wav.data()+8, "WAVEfmt ", 8); put32(wav, 16, 16); put16(wav, 20, 1); put16(wav, 22, channels);
            put32(wav, 24, 44100); put32(wav, 28, 44100*channels*2); put16(wav, 32, channels*2); put16(wav, 34, 16);
            memcpy(wav.data()+36, "data", 4); put32(wav, 40, (uint32_t)bytes);
            if (!write(target, wav)) { err = "Cannot write a sample."; return false; }
        }
    }
    return true;
}

bool export_instruments(const std::wstring &dir, const Project &p, std::string &err)
{
    const fs::path src(from_utf8(p.folder));
    bool any = false;
    for (int i = 0; i < kInstruments; i++) {
        const Instrument &in = p.instrument[i];
        if (!in.active) continue;
        any = true;
        const std::string number = std::to_string(i+1);
        std::string name = in.sample;
        if (is_wav(name)) name.resize(name.size()-4);
        name = tracker_name(name.empty() ? "Instrument" : name).substr(0, 24);
        while (!name.empty() && (name.back() == ' ' || name.back() == '.')) name.pop_back();
        const fs::path target = fs::path(dir) / from_utf8((i < 9 ? "0" : "") + number + " " + name + ".pti");
        fs::path pti, wav;
        if (is_wav(in.source_path)) wav = from_utf8(in.source_path);
        else if (!in.source_path.empty()) pti = from_utf8(in.source_path);
        else {
            std::error_code ec;
            for (fs::directory_iterator it(src / L"instruments", ec), end; !ec && it != end; it.increment(ec))
                if (instrument_slot(it->path().filename().wstring()) == i && !_wcsicmp(it->path().extension().c_str(), L".pti")) { pti = it->path(); break; }
            if (pti.empty()) wav = src / L"samples" / slot_name(L"instr", i, L".wav");
        }
        Bytes b; uint32_t frames = 0; ce::InstrumentInfo info; std::string why;
        if (!pti.empty()) {                      // the file as it is, with what was changed since
            if (!read(pti, b) || !ce::read_instrument_file(b.data(), b.size(), b.size(), info, why)) { err = "Cannot read the file of instrument " + number + "."; return false; }
            if (!write(target, b) || (in.edited && !update_instrument(target, in))) { err = "Cannot write instrument " + number + "."; return false; }
            continue;
        }
        if (!tracker_wav(wav, b, frames)) { err = "Cannot read the sample of instrument " + number + "."; return false; }
        Bytes out = instrument_header(in, frames);
        const Bytes audio = planar(b.data()+44, frames, u16(b.data()+22));
        out.insert(out.end(), audio.begin(), audio.end());
        if (!write(target, out)) { err = "Cannot write instrument " + number + "."; return false; }
    }
    if (!any) err = "The project has no instruments yet.";
    return any;
}

// The song once from start to end through the engine that also plays it, 44.1 kHz, 16 bit.
bool export_mixdown(const std::wstring &file, const Project &project, std::string &err, float &peak, double &seconds)
{
    constexpr int rate = 44100, block = 256;
    peak = 0; seconds = 0;
    Project p = project;
    for (PerfSlot &s : p.perf) s.row = 0;        // the effects of the Performance screen are for playing live
    p.perf_tracks = 0;
    p.patterns[p.pattern] = p.pat;
    long long steps = 0;
    for (uint8_t n : p.song) { auto it = p.patterns.find(n); steps += it != p.patterns.end() ? it->second.length() : Pattern().length(); }
    const int song = p.song.empty() ? 0 : 1;
    if (!song) steps = p.pat.length();
    const double base = p.tempo > 0 ? p.tempo : 130.0, end = steps/4.0;

    const std::wstring part = file + L".part";   // a file that is there already stays until the new one is complete
    std::ofstream out(fs::path(part), std::ios::binary | std::ios::trunc);
    if (!out) { err = "Cannot create the file."; return false; }
    auto fail = [&](const char *why) { out.close(); DeleteFileW(part.c_str()); err = why; return false; };
    Bytes h(44, 0);
    out.write((char *)h.data(), 44);
    uint64_t frames = 0;
    auto put = [&](const float *l, const float *r, size_t n) {
        int16_t pcm[block*2];
        for (size_t i = 0; i < n; i++) {
            peak = (std::max)(peak, (std::max)(std::abs(l[i]), std::abs(r[i])));
            pcm[2*i] = (int16_t)std::lround((std::max)(-1.0f, (std::min)(1.0f, l[i]))*32767);
            pcm[2*i+1] = (int16_t)std::lround((std::max)(-1.0f, (std::min)(1.0f, r[i]))*32767);
        }
        out.write((char *)pcm, (std::streamsize)(n*4));
        frames += n;
    };
    auto engine = std::make_unique<AudioEngine>();
    AudioEngine &a = *engine;
    a.prepare(rate);
    a.publish(p);
    a.begin();
    a.follow_tempo(true);
    a.drop_tempo();
    float l[block], r[block];
    double at = 0;
    const char *wrong = nullptr;
    while (!a.stopped() && !wrong) {
        const double left = (end-at)*60*rate/(a.fx_tempo() > 0 ? a.fx_tempo() : base);
        if (left < 1e-3) break;                  // one frame more would start the song again
        const int n = (int)(std::min)((double)block, std::ceil(left-1e-3));
        a.render(l, r, n, true, at, base, rate, song);
        at = a.position();
        put(l, r, (size_t)n);
        if (frames > 0x3f000000u) wrong = "The song is too long for a WAV file.";
        if (!out) wrong = "Cannot write the file. Is the disk full?";
    }
    std::vector<float> tl, tr;                   // delay and reverb fade out
    size_t heard = 0;
    while (!wrong && tl.size() < rate*20u && tl.size() < heard + rate*2u) {
        a.render(l, r, block, false, at, base, rate, song);
        for (int i = 0; i < block; i++) {
            tl.push_back(l[i]); tr.push_back(r[i]);
            if (std::abs(l[i]) > 1e-4f || std::abs(r[i]) > 1e-4f) heard = tl.size();
        }
    }
    a.end();
    if (wrong) return fail(wrong);
    for (size_t i = 0; i < heard; i += block) put(&tl[i], &tr[i], (std::min)((size_t)block, heard-i));
    if (peak < 1e-5f) return fail("The song is silent.");
    const uint32_t bytes = (uint32_t)(frames*4);
    memcpy(h.data(), "RIFF", 4); put32(h, 4, bytes+36); memcpy(h.data()+8, "WAVEfmt ", 8);
    put32(h, 16, 16); put16(h, 20, 1); put16(h, 22, 2); put32(h, 24, rate); put32(h, 28, rate*4);
    put16(h, 32, 4); put16(h, 34, 16); memcpy(h.data()+36, "data", 4); put32(h, 40, bytes);
    out.seekp(0);
    out.write((char *)h.data(), 44);
    out.close();
    if (!out) return fail("Cannot write the file. Is the disk full?");
    if (!MoveFileExW(part.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING)) return fail("Cannot replace the file. Is it open in another program?");
    seconds = (double)frames/rate;
    return true;
}

bool export_stems(const std::wstring &dir, const Project &p, std::string &err)
{
    // This offline renderer handles notes, note off, tuning, volume and pan.
    // Tracker FX, envelopes and looping are not rendered yet.
    constexpr int rate = 44100;
    struct Sample { Bytes wav; uint32_t frames = 0; int channels = 0; };
    std::array<Sample, kInstruments> samples;
    fs::path src(from_utf8(p.folder)), dst(dir);
    auto load = [&](int slot) {
        if (slot < 0 || slot >= kInstruments || !p.instrument[slot].active) return false;
        Sample &s = samples[slot];
        if (s.frames) return true;
        const Instrument &in = p.instrument[slot];
        fs::path wav;
        if (is_wav(in.source_path)) wav = from_utf8(in.source_path);
        else if (in.source_path.empty()) wav = src / L"samples" / slot_name(L"instr", slot, L".wav");
        if (!wav.empty() && tracker_wav(wav, s.wav, s.frames)) {
            s.channels = u16(s.wav.data()+22); return true;
        }
        fs::path pti;
        if (!in.source_path.empty() && !is_wav(in.source_path)) pti = from_utf8(in.source_path);
        else {
            std::error_code ec;
            for (fs::directory_iterator it(src / L"instruments", ec), end; !ec && it != end; it.increment(ec)) {
                if (instrument_slot(it->path().filename().wstring()) == slot && !_wcsicmp(it->path().extension().c_str(), L".pti")) {
                    pti = it->path(); break;
                }
            }
        }
        Bytes raw; ce::InstrumentInfo info; std::string why;
        if (pti.empty() || !read(pti, raw) || !ce::read_instrument_file(raw.data(), raw.size(), raw.size(), info, why)) return false;
        uint32_t frames; int ch;
        if (!pti_audio(raw, info, s.wav, frames, ch)) { s.wav.clear(); return false; }
        s.frames = frames; s.channels = ch;
        return true;
    };
    static const Pattern blank;
    std::vector<const Pattern *> order;
    std::vector<uint16_t> off;                   // tracks that do not play there
    for (size_t i = 0; i < p.song.size(); i++) {
        const uint8_t num = p.song[i];
        if (num == p.pattern) order.push_back(&p.pat);
        else { auto it = p.patterns.find(num); order.push_back(it != p.patterns.end() ? &it->second : &blank); }
        off.push_back(p.off_at((int)i));
    }
    if (order.empty()) { order.push_back(&p.pat); off.push_back(0); }
    bool heard = false;                          // a note without a sample stays silent, as in the program
    for (size_t i = 0; i < order.size(); i++) for (int t = 0; t < 8; t++) for (int r = 0; r <= order[i]->track[t].length; r++) {
        const Step &st = order[i]->track[t].step[r];
        if (off[i] & (1u << t)) break;
        if (st.note >= 0 && load(st.instrument)) heard = true;
    }
    if (!heard) { err = "Nothing to export: the song has no notes with a sample."; return false; }
    double bpm = p.tempo > 0 ? p.tempo : 130;
    std::vector<double> begins{0};               // where each row starts, in samples; tempo effects change its length
    bool stop = false;
    for (size_t i = 0; i < order.size(); i++) for (int r = 0; r < order[i]->length(); r++) {
        bool last = stop;
        for (int t = 0; t < p.trackCount && t < kMaxTracks; t++) {
            if ((off[i] & (1u << t)) || r > order[i]->track[t].length) continue;
            const double set = ce::tempo_effect(order[i]->track[t].step[r]);
            if (set > 0) bpm = set;
            if (set < 0) stop = true;
        }
        begins.push_back(begins.back() + (last ? 0 : rate * 60.0 / (bpm * 4)));     // nothing after STP
    }
    double total = begins.back();
    if (!(total > 0 && total < (double)(0xffffffffu-36)/4)) { err = "The song is too long for a WAV file."; return false; }
    for (int t = 0; t < 8 && t < p.trackCount; t++) {
        std::error_code ec;
        if (fs::exists(dst / slot_name(L"track_", t, L".wav"), ec)) { err = "A destination stem already exists."; return false; }
    }
    for (int t = 0; t < 8 && t < p.trackCount; t++) {
        fs::path file = dst / slot_name(L"track_", t, L".wav");
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        if (!out) { err = "Cannot create a stem."; return false; }
        uint32_t frames = (uint32_t)total, bytes = frames*4;
        Bytes h(44, 0); memcpy(h.data(), "RIFF", 4); put32(h, 4, bytes+36); memcpy(h.data()+8, "WAVEfmt ", 8);
        put32(h, 16, 16); put16(h, 20, 1); put16(h, 22, 2); put32(h, 24, rate); put32(h, 28, rate*4);
        put16(h, 32, 4); put16(h, 34, 16); memcpy(h.data()+36, "data", 4); put32(h, 40, bytes);
        out.write((char *)h.data(), 44);
        int voice = -1; double pos = 0, speed = 1; float gain = 0, pan = 0.5f;
        uint32_t written = 0; size_t row = 0;
        int16_t block[8192]; int used = 0;
        const float mix_gain = mixAmpLogValues[(std::min)(100, (int)p.mix[t].volume)], mix_pan = p.mix[t].pan / 100.0f;   // as heard
        const float mix_l = mix_gain*(std::min)(1.0f, 2*(1-mix_pan)), mix_r = mix_gain*(std::min)(1.0f, 2*mix_pan);
        for (size_t i = 0; i < order.size(); i++) for (int r = 0; r < order[i]->length(); r++, row++) {
            const Pattern *pat = order[i];
            const Step &st = pat->track[t].step[r];
            const auto fire = [&] {
                if (st.noteOff()) voice = -1;
                if (st.note >= 0 && (st.instrument >= kInstruments || !samples[st.instrument].frames)) voice = -1;
                else if (st.note >= 0) {
                    voice = st.instrument; pos = 0;
                    const Instrument &in = p.instrument[voice];
                    speed = pow(2.0, (st.note - ce::kOriginalNote + in.tune + in.fine_tune/100.0)/12.0);
                    gain = ampLogValues[(std::min)(100, (int)in.volume)]; pan = (std::max)(0.0f, (std::min)(1.0f, in.panning / 100.0f));
                }
                if (st.volume >= 0) gain = ampLogValues[(std::min)(100, (int)st.volume)];
                for (const Fx &fx : st.fx) {
                    if (fx.type == ce::FX_VOLUME) gain = ampLogValues[(std::min)(100, (int)fx.value)];
                    if (fx.type == ce::FX_PANNING) pan = (std::min)(100, (int)fx.value) / 100.0f;
                }
            };
            uint32_t until = (std::min)(frames, (uint32_t)begins[row+1]);
            const uint32_t late = (uint32_t)(begins[row] + ce::micromove_delay(st)*(begins[row+1]-begins[row]));
            bool waiting = !(off[i] & (1u << t)) && r <= pat->track[t].length;
            if (off[i] & (1u << t)) voice = -1;
            while (written < until) {
                if (waiting && written >= late) { waiting = false; fire(); }
                float l = 0, rr = 0;
                if (voice >= 0) {
                    Sample &s = samples[voice];
                    size_t a = (size_t)pos;
                    if (a >= s.frames) voice = -1;
                    else {
                        size_t z = (std::min)(a+1, (size_t)s.frames-1);
                        float frac = (float)(pos-a);
                        auto at = [&](size_t n, int ch) { return (int16_t)u16(s.wav.data()+44+(n*s.channels+ch)*2) / 32768.0f; };
                        l = (at(a,0)*(1-frac)+at(z,0)*frac)*gain*(pan > 0.5f ? 2*(1-pan) : 1);
                        int ch = s.channels-1;
                        rr = (at(a,ch)*(1-frac)+at(z,ch)*frac)*gain*(pan < 0.5f ? 2*pan : 1);
                        pos += speed;
                        l *= mix_l; rr *= mix_r;
                    }
                }
                block[used++] = (int16_t)((std::max)(-1.0f, (std::min)(1.0f, l))*32767);
                block[used++] = (int16_t)((std::max)(-1.0f, (std::min)(1.0f, rr))*32767);
                written++;
                if (used == 8192) { out.write((char *)block, used*2); used = 0; }
            }
        }
        if (used) out.write((char *)block, used*2);
        out.close();
        if (!out) { err = "Cannot write a stem."; return false; }
    }
    return true;
}

bool load_sample_audio(const Project &p, int slot, std::vector<float> &stereo)
{
    stereo.clear();
    if (slot < 0 || slot >= kInstruments || !p.instrument[slot].active) return false;
    const Instrument &in = p.instrument[slot];
    fs::path src(from_utf8(p.folder)), wav;
    if (is_wav(in.source_path)) wav = from_utf8(in.source_path);
    else if (in.source_path.empty()) wav = src / L"samples" / slot_name(L"instr", slot, L".wav");
    Bytes b;
    uint32_t frames = 0;
    int ch = 0;
    if (!wav.empty() && tracker_wav(wav, b, frames)) ch = u16(b.data()+22);
    else {
        fs::path pti;
        if (!in.source_path.empty() && !is_wav(in.source_path)) pti = from_utf8(in.source_path);
        else {
            std::error_code ec;
            for (fs::directory_iterator it(src / L"instruments", ec), end; !ec && it != end; it.increment(ec)) {
                if (instrument_slot(it->path().filename().wstring()) == slot && !_wcsicmp(it->path().extension().c_str(), L".pti")) {
                    pti = it->path(); break;
                }
            }
        }
        Bytes raw; ce::InstrumentInfo info; std::string err;
        if (pti.empty() || !read(pti, raw) || !ce::read_instrument_file(raw.data(), raw.size(), raw.size(), info, err)) return false;
        if (!pti_audio(raw, info, b, frames, ch)) return false;
    }
    if (!frames || !ch) return false;
    stereo.resize((size_t)frames * 2);
    for (uint32_t i = 0; i < frames; i++) {
        for (int c = 0; c < 2; c++)
            stereo[(size_t)i*2+c] = (int16_t)u16(b.data()+44+((size_t)i*ch+(ch == 1 ? 0 : c))*2) / 32768.0f;
    }
    return true;
}

bool sample_peaks(const Project &p, int slot, std::vector<float> &peaks)
{
    peaks.clear();
    std::vector<float> stereo;
    if (!load_sample_audio(p, slot, stereo)) return false;
    size_t frames = stereo.size()/2;
    peaks.assign(512, 0);
    for (size_t i = 0; i < frames; i++) {
        size_t bin = (uint64_t)i * peaks.size() / frames;
        for (int c = 0; c < 2; c++) {
            float value = fabs(stereo[i*2+c]);
            if (value > peaks[bin]) peaks[bin] = value;
        }
    }
    return true;
}
} // namespace ptv

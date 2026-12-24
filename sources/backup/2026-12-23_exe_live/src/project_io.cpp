// project_io.cpp - see project_io.h
#include "project_io.h"
#include "ce_format.h"

#include <algorithm>
#include <windows.h>
#include <cstdlib>
#include <cwchar>

namespace ptv {

std::string to_utf8(const std::wstring &s)
{
    if (s.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string r((size_t)(n > 0 ? n : 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), &r[0], n, nullptr, nullptr);
    return r;
}

std::wstring from_utf8(const std::string &s)
{
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring r((size_t)(n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &r[0], n);
    return r;
}

namespace {

// Reads at most max bytes. Returns false if the file cannot be opened or is larger than max
// (unless partial is set: then the first max bytes are enough).
bool read_file(const std::wstring &path, std::vector<uint8_t> &out, size_t max, bool partial = false, size_t *file_size = nullptr)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz;
    bool ok = GetFileSizeEx(h, &sz) != 0;
    if (ok && file_size) *file_size = (size_t)sz.QuadPart;
    if (ok && (unsigned long long)sz.QuadPart > max && !partial) ok = false;
    if (ok) {
        size_t n = (unsigned long long)sz.QuadPart > max ? max : (size_t)sz.QuadPart;
        out.assign(n, 0);
        DWORD got = 0;
        ok = n == 0 || (ReadFile(h, out.data(), (DWORD)n, &got, nullptr) && got == n);
    }
    CloseHandle(h);
    return ok;
}

// Lists file names in dir matching pattern (e.g. L"*.mtp").
std::vector<std::wstring> list_files(const std::wstring &dir, const wchar_t *pattern)
{
    std::vector<std::wstring> r;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\" + pattern).c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return r;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) r.push_back(fd.cFileName);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return r;
}

// "pattern_07.mtp" -> 7, "instrument_03.mti" -> 3, "12 kick.pti" -> 12; 0 if no number.
int number_in(const std::wstring &name, const wchar_t *prefix)
{
    size_t k = wcslen(prefix);
    if (_wcsnicmp(name.c_str(), prefix, k)) return 0;
    const wchar_t *p = name.c_str() + k;
    if (*p < L'0' || *p > L'9') return 0;
    return (int)wcstol(p, nullptr, 10);
}

std::string base_name(const std::wstring &dir)
{
    std::wstring d = dir;
    while (!d.empty() && (d.back() == L'\\' || d.back() == L'/')) d.pop_back();
    size_t s = d.find_last_of(L"\\/");
    return to_utf8(s == std::wstring::npos ? d : d.substr(s + 1));
}

} // namespace

bool load_project_folder(const std::wstring &dir_in, Project &out, LoadReport &rep, std::string &err)
{
    std::wstring dir = dir_in;
    while (dir.size() > 3 && (dir.back() == L'\\' || dir.back() == L'/')) dir.pop_back();
    rep = LoadReport();

    std::vector<uint8_t> buf;
    if (!read_file(dir + L"\\project.mt", buf, 64 * 1024)) {
        err = "no project.mt in this folder";
        return false;
    }
    ce::ProjectInfo info;
    if (!ce::read_project_file(buf.data(), buf.size(), info, err)) return false;
    rep.project_version = info.version;

    Project p;
    p.patterns.clear();
    p.name = base_name(dir);
    p.folder = to_utf8(dir);
    p.trackCount = info.track_count;
    p.tempo = info.tempo;
    p.step_div = info.step_div;
    p.pad_scale = info.pad_scale; p.pad_layout = info.pad_layout; p.pad_root = (uint8_t)info.root_note;
    p.song = info.song;
    for (int t = 0; t < kMaxTracks; t++) p.track_name[t] = info.track_name[t];

    // instruments: old "instrument_NN.mti", new "NN name.pti" (a .pti wins over a .mti)
    std::wstring idir = dir + L"\\instruments";
    uint8_t play_mode[kInstruments];
    for (uint8_t &m : play_mode) m = ce::kPlayModeUnknown;
    bool from_pti[kInstruments] = {};
    for (const std::wstring &f : list_files(idir, L"*.*")) {
        bool pti = f.size() > 4 && !_wcsicmp(f.c_str() + f.size() - 4, L".pti");
        bool mti = f.size() > 4 && !_wcsicmp(f.c_str() + f.size() - 4, L".mti");
        if (!pti && !mti) continue;
        int num = pti ? number_in(f, L"") : number_in(f, L"instrument_");
        if (num < 1 || num > kInstruments || (mti && from_pti[num - 1])) continue;
        ce::InstrumentInfo ii;
        std::string e;
        size_t fsize = 0;
        if (!read_file(idir + L"\\" + f, buf, 512, true, &fsize) ||
            !ce::read_instrument_file(buf.data(), buf.size(), fsize, ii, e)) {
            rep.problems.push_back("instruments/" + to_utf8(f) + ": " + (e.empty() ? "cannot read" : e));
            continue;
        }
        // like WorkspaceProjectLoad: an instrument that loads is active, its name without ".wav"
        Instrument &in = p.instrument[num - 1];
        in = ii.in;
        in.active = true;
        if (in.sample.size() > 4 && !_stricmp(in.sample.c_str() + in.sample.size() - 4, ".wav"))
            in.sample.resize(in.sample.size() - 4);
        play_mode[num - 1] = ii.in.play_mode;
        from_pti[num - 1] = pti;
        rep.instruments++;
    }

    // patterns
    std::wstring pdir = dir + L"\\patterns";
    for (const std::wstring &f : list_files(pdir, L"pattern_*.mtp")) {
        int num = number_in(f, L"pattern_");
        if (num < 1 || num > kMaxPattern) continue;
        std::string e;
        Pattern pt;
        if (!read_file(pdir + L"\\" + f, buf, 64 * 1024)) e = "cannot read";
        else ce::read_pattern(buf.data(), buf.size(), info.root_note, play_mode, pt, e);
        if (!e.empty()) {
            rep.problems.push_back("patterns/" + to_utf8(f) + ": " + e);
            continue;
        }
        p.patterns[num] = pt;
        rep.patterns++;
    }
    if (p.patterns.empty()) p.patterns[1] = Pattern();
    if (read_file(pdir + L"\\patternsMetadata", buf, 64 * 1024)) p.pattern_name = ce::read_pattern_names(buf);

    // .ptvst-project: "PTV2" ("PTVS" before 0.30), then for each entry of the song its pattern and its song_off (u32; u16 before 0.20).
    // Dropped when the song was changed elsewhere.
    // At the end "MIXR" and volume, pan, mute, solo of each track; project.mt has volume and mute of tracks 1-8 only.
    for (int t = 0; t < ce::kSampleTracks; t++) { p.mix[t].volume = info.track_volume[t]; p.mix[t].mute = info.track_mute[t]; }
    const bool own = read_file(dir + L"\\.ptvst-project", buf, 4096);
    // PTVST before 0.29 wrote layout 0 into new projects; since 0.30 the file starts with "PTV2" and 0 is meant.
    if (own && !p.pad_layout && (buf.size() < 4 || memcmp(buf.data(), "PTV2", 4))) p.pad_layout = Project{}.pad_layout;
    constexpr size_t kMix = 4 + kMaxTracks * 4;
    if (own && buf.size() >= 4 + kMix && !memcmp(buf.data() + buf.size() - kMix, "MIXR", 4)) {
        const uint8_t *m = buf.data() + buf.size() - kMix + 4;
        for (int t = 0; t < kMaxTracks; t++, m += 4) {
            if (t >= ce::kSampleTracks) { p.mix[t].volume = m[0] > 100 ? 100 : m[0]; p.mix[t].mute = m[2] != 0; }
            p.mix[t].pan = m[1] > 100 ? 100 : m[1];
            p.mix[t].solo = m[3] != 0;
        }
        buf.resize(buf.size() - kMix);
    } else if (own && std::all_of(info.track_volume, info.track_volume + ce::kSampleTracks, [](uint8_t x) { return x == 100; }))
        for (TrackMix &m : p.mix) m.volume = 86;  // new projects before 0.24 had 100 there and played at 0 dB
    if (own && !p.song.empty() &&
        (buf.size() == 4 + p.song.size() * 5 || buf.size() == 4 + p.song.size() * 3)) {
        const size_t each = (buf.size() - 4) / p.song.size();
        bool same = true;
        std::vector<uint32_t> off(p.song.size());
        for (size_t i = 0; i < p.song.size(); i++) {
            const uint8_t *e = buf.data() + 4 + i * each;
            same = same && e[0] == p.song[i];
            for (size_t k = 1; k < each; k++) off[i] |= (uint32_t)e[k] << (8 * (k - 1));
        }
        if (same) p.song_off = off;
    }

    // pattern shown first: the one the Tracker had open, else the first of the song
    int first = info.actual_pattern;
    if (!p.patterns.count(first) && !p.song.empty() && p.patterns.count(p.song[0])) first = p.song[0];
    if (!p.patterns.count(first)) first = p.patterns.begin()->first;
    p.pattern = first;
    p.pat = p.patterns[first];
    out = p;
    return true;
}

} // namespace ptv

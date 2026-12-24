// screens.h - the Tracker screens besides the pattern, rebuilt after the CE (MIT, see
// licenses/LICENSE-TRACKER-CE.txt):
//   Instrument Parameters  core/interface/instrumentEditor/gInstrEdit.cpp (pages 1 and 2)
//   Sample Loader          core/interface/sampleImporter/gSampleImport.cpp, fSampleImport.cpp,
//                          core/source/FileBrowser.cpp (kSamplesBrowser)
// Both only show for now: changing values, preview and import come with the sound engine
// (step 5) and editing (step 6).
#pragma once

#include "model.h"

#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>

namespace ptv {
namespace screens {

// ---- file browser of the Sample Loader ----
struct Entry {
    std::wstring name;
    bool dir = false;        // a folder (shown as "/name")
    bool up = false;         // "/.."
    bool drive = false;      // a drive in the drive list ("C:")
};
struct Browser {
    std::wstring dir;        // folder shown (no trailing backslash except "C:\"), empty = the drives
    std::vector<Entry> items;
    int sel = 0, top = 0;
};
// Lists dir like the CE: "/.." first (except in the drive list), then folders, then .wav and .pti
// files, both sorted without case. Left out: hidden and system entries, names starting with '.',
// and "Workspace". From a drive root, "/.." leads to the list of drives.
void browse(Browser &b, const std::wstring &dir);
// Enter on the selected entry: opens the folder or goes up. False for a file (nothing happens).
bool browse_enter(Browser &b);
// One folder up; the folder we came from is selected.
void browse_up(Browser &b);
std::string entry_text(const Entry &e);                       // "/Drums", "/..", "kick.wav", "C:"
std::wstring entry_path(const Browser &b, const Entry &e);    // full path of a file or folder

// ---- facts about the selected file ----
struct WavInfo {
    bool ok = false;
    int format = 0;          // 1 PCM, 3 float
    int rate = 0, bits = 0, channels = 0;
    uint32_t frames = 0;
};
WavInfo read_wav_info(const std::wstring &path);
// Lines for the info panel of the Sample Loader (file name, format, length)
std::vector<std::string> file_info(const std::wstring &path);

// ---- values as the CE instrument editor shows them ----
void volume_text(uint8_t v, char *out, size_t n);    // "-inf dB", "-1.94 dB"
void send_text(uint8_t v, char *out, size_t n);
const char *filter_name(const Instrument &in);       // "Disabled", "Low-pass", "High-pass", "Band-pass"
std::string instrument_label(int index, const Instrument &in);   // "3. kick.wav" (index from 0)

// ---- drawing (the font is already selected in dc) ----
struct Metrics {
    int char_w, char_h, row_h;
};

// Parts shared with editor_tools
std::string cut(const std::string &s, int max_chars);
void text_center(HDC dc, int x, int w, int y, const Metrics &m, const char *s, uint32_t c);
int draw_header(HDC dc, const Metrics &m, RECT area, const char *title, const std::string &right);   // returns its height
int footer_height(const Metrics &m);
void draw_footer_cell(HDC dc, const Metrics &m, RECT r, const char *name, const char *value, bool active);
void draw_bar(HDC dc, const Metrics &m, RECT col, int value, bool bipolar, bool active);

constexpr int kParamCols = 8;
struct ParamsDrawn {
    RECT col[kParamCols];                // whole column, for clicks
    RECT filter_mode[4];                 // Disabled, Low-pass, High-pass, Band-pass
    char name[kParamCols][32];           // label texts as drawn (for the tests)
    char value[kParamCols][32];
};
// area: below the title bar down to the status bar. page 0/1, col 0-7.
void draw_params(HDC dc, const Metrics &m, RECT area, int index, const Instrument &in, int page, int col,
                 ParamsDrawn &out);

struct LoaderDrawn {
    RECT files{}, instrs{}, info{};      // list panels
    int list_y = 0, list_row_h = 1;      // first row and row height of both lists
    int file_rows = 1, instr_rows = 1;   // rows that fit
    RECT footer[kParamCols];
};
// focus: 0 file list, 1 instrument list. instr_top is kept in view of cur_instr.
void draw_loader(HDC dc, const Metrics &m, RECT area, Browser &b, const Project &pr, int cur_instr, int &instr_top,
                 int focus, const std::vector<std::string> &info, LoaderDrawn &out);

} // namespace screens
} // namespace ptv

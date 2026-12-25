// editor.cpp - plugin window: all tracks side by side, as many rows as fit
//
// Drawn with GDI into a back buffer at the real window size (never stretched).
// Colors are the CE default theme (core/source/Themes.cpp, patternTrackerColors).
// Like the Tracker, the cursor row (or the playhead while playing) stays in the middle.
#include "editor.h"
#include "drop_target.h"
#include "midi_import.h"
#include "song_screen.h"
#include "ce_format.h"
#include "editor_ui.h"
#include "editor_tools.h"
#include "editor_sample.h"
#include "screens.h"
#include "log.h"
#include "module_import.h"
#include "pattern_fill.h"
#include "project_io.h"
#include "settings.h"
#include "testhook.h"
#include "tracker_link.h"
#include "version.h"

#include "../third_party/vst3/vst3_c_api.h"

#include <windows.h>
#include <windowsx.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <commdlg.h>
#include <shlwapi.h>
#include <cstdio>
#include <algorithm>
#include <cstring>
#include <new>
#include <random>
#include <string>
#include <utility>
#include <vector>

#define CALL SMTG_STDMETHODCALLTYPE
typedef Steinberg_tresult tres;

namespace ptv {
namespace {

using namespace ui;

constexpr int kCellChars = 17;       // "C#4 M01 V100 P-50"
constexpr int kColStart[4] = {0, 4, 8, 13};
constexpr int kColChars[4] = {3, 3, 4, 4};
constexpr int kMinW = 480, kMinH = 320;

struct Layout {
    int font_px, char_w, char_h, row_h;
    int top_h, head_h, status_h;
    int grid_top, grid_h, rows, mid;
    int num_w, track_w, vis_tracks, cell_pad;
};

// ---- menu bar ----
enum MenuKind { kMenuItem, kMenuSep, kMenuHead, kMenuInfo, kMenuSub };   // same order as HostEntry::Kind
struct MenuEntry {
    MenuKind kind;
    int act;
    std::string text, keys;
    bool check, radio, dis;
    RECT r;                          // set by the last paint
};
enum { kMenuFile, kMenuEdit, kMenuView, kMenuTrack, kMenuHardware, kMenus };
const char *const kMenuTitles[kMenus] = {"FILE", "EDIT", "VIEW", "TRACK", "HARDWARE"};
enum { kPrefDisplay, kPrefAudio, kPrefGeneral, kPrefTabs };       // pages of the Preferences
const char *const kPrefTitles[kPrefTabs] = {"Display", "Audio", "General"};
enum MenuAct {
    aNone, aOpen, aReload, aShowFolder, aVst, aDrive, aRec, aPrevPattern, aNextPattern, aFirstStep, aLastStep,
    aUndo, aCut, aCopy, aPaste, aDelete, aFontAuto, aPadFeedback, aArrowRepeat, aOpenLog,
    aScrPattern, aScrParams, aScrEffects, aScrLoader, aPrevInstr, aNextInstr, aScrSong, aScrRecorder, aScrSample, aNew,
    aSave, aSaveAs, aExportProject, aExportSamples, aExportStems,
    aScrEnvelopes, aScrMixer, aScrPerformance, aScrConfig, aScrPlayback, aNamePattern, aImport, aImportModule, aImportPattern, aImportInstrument, aImportSample,
    aExportInstruments, aMixdown, aPrefs, aFill, aMicView,
    aFont = 100,                     // + font size in px
    aZoom = 200,                     // + display zoom in percent, 0 = automatic
    aSteps = 500,                    // + steps per pattern
    aEditStep = 700,                 // + steps the cursor goes on after a note
    aHost = 1000                     // + id of an entry of the standalone program (EditorHost)
};

// screens, as on the Tracker
enum { kScrPattern, kScrParams, kScrLoader, kScrSong, kScrRecorder, kScrSample,
       kScrEnvelopes, kScrMixer, kScrPerformance, kScrConfig, kScrPlayback };

struct View;
struct Dropped final : DropHandler {     // files dragged onto the window
    View *v = nullptr;
    bool added = false;
    int track = -1;                      // the track they would go to, -1 = none
    bool over(POINT at, bool midi) override;
    void leave() override;
    void drop(POINT at, std::vector<std::wstring> files, std::vector<MidiBytes> midi) override;
};
constexpr UINT kMsgFiles = WM_APP + 71;  // wp: std::vector<std::wstring> *, files dropped

struct View {
    const Steinberg_IPlugViewVtbl *vtbl;
    std::atomic<int> refs{1};
    EditorOwner own;
    HWND hwnd = nullptr;
    Dropped dropped;
    Steinberg_IPlugFrame *frame = nullptr;
    int w = 1520, h = 820;
    int zoom = 0;                    // font px, 0 = automatic
    int cur_track = 0, cur_col = 0, cur_row = 0, first_track = 0;
    int top = 0;                     // step shown in the first grid row (last paint)
    RECT btn_open{}, btn_prev{}, btn_next{};   // title bar buttons (last paint)
    RECT btn_vst{}, btn_drive{};
    RECT mbar[kMenus] = {};          // menu titles (last paint)
    int menu_open = -1;              // menu shown, -1 none
    int menu_hover = -1;             // entry under the mouse or chosen by keys
    int bar_hover = -1;              // title under the mouse
    bool tracking_leave = false;
    std::vector<MenuEntry> menu;     // entries of the menu shown
    RECT menu_box{};
    int sub_open = -1;               // submenu shown (id of the EditorHost), -1 none
    int sub_hover = -1;
    bool sub_keys = false;           // the arrow keys are in the submenu
    std::vector<MenuEntry> sub;
    RECT sub_box{};
    RECT btn_play{}, btn_tempo{};    // title bar of PTVST.exe
    RECT btn_length{}, btn_step{};   // steps per pattern and steps after a note, work like the tempo
    enum { kTempo, kLength, kStep };
    int edit_length = kTempo, press_length = kTempo;    // which of them is typed / held with the mouse
    DWORD length_at = 0;             // last change of the length and the undo steps then: one drag is one undo step
    size_t length_undo = 0;
    bool prefs = false;              // the Preferences are open
    int prefs_tab = kPrefDisplay, prefs_hover = -1;
    std::vector<MenuEntry> prefs_rows;
    RECT prefs_box{}, prefs_close{}, prefs_tabs[kPrefTabs]{};
    bool tempo_edit = false, tempo_fresh = false;   // typing a tempo; fresh: the first digit replaces it
    std::string tempo_text;
    bool tempo_press = false, tempo_moved = false;  // mouse button held on the tempo; moved: dragging, not a click
    int tempo_y = 0;
    std::string notice;              // shown in the status bar for some seconds
    DWORD notice_at = 0;
    bool notice_bad = false;
    int naming = 0;                  // pattern whose name is being typed, 0 = none
    std::string name_text;
    RECT name_box{}, btn_name{};     // btn_name: "Pattern 01" in the title bar
    // Tracker screens (screens.h)
    int screen = kScrPattern;
    tools::Layout tools_layout{};
    int tool_focus = 0;
    tools::Selection tool_sel;
    float levels[8]{};           // mixer meters, falling back slowly
    float master[2]{};           // the same for the sum
    DWORD clip_at[2]{};          // when it was too loud, 0 = not lately
    RECT master_box{};
    bool tool_drag = false;
    struct Undo { int pattern; Pattern data; };
    std::vector<Undo> undo, redo;
    unsigned loaded = 0;         // Instance::loaded the undo steps belong to
    std::vector<Step> clipboard;
    int clip_tracks = 0, clip_rows = 0;
    bool selecting = false;
    int anchor_track = 0, anchor_row = 0;
    // Copy, Note, Instr, Fx on the Tracker
    std::shared_ptr<Pattern> clip_pattern;   // the whole pattern at the last Copy
    Fx last_fx{ce::FX_VOLUME, 100};  // for a step without an effect
    unsigned edit_tag = 0;           // one turn of the encoder or one held key is one undo step
    DWORD edit_at = 0;
    size_t edit_undo = 0;
    bool mic_view = false;           // the effect columns show Micro-move and Volume (CE isMicVolView)
    bool note_tap = false;           // Note pressed in its own column and nothing else since then
    bool from_note = false, instr_used = false;     // Instr pressed in the note column; an instrument was chosen meanwhile
    PerfSlot clip_perf;
    bool has_clip_perf = false;
    Instrument clip_instr;           // Sample Loader: the instrument copied, active when there is one
    edit::Clip clip_sample;
    int song_row = 0, song_top = 0;  // Song: entry chosen, first one shown
    song::State sg;
    song::Drawn sd;
    int follow_slot = -1;            // entry the pattern shown was last set to while playing
    RECT recorder_button{}, recorder_save{};
    bool param_drag = false;
    int param_y = 0;
    tools::SampleView sample;        // Sample Editor and Sample Playback
    std::string sample_key;          // what sample.clip was read from
    uint32_t sample_rev = 0;
    struct SampleUndo { int slot; Instrument before; std::string source; bool whole = false; };   // source: the file the change produced; whole: another instrument was put there
    std::vector<SampleUndo> sample_undo;
    int wave_drag = 0;               // 1 start or point, 2 end of the selection
    tools::Kind drag_point = tools::PbStart;
    size_t drag_from = 0;
    DWORD preview_at = 0;            // when the preview was started
    bool preview_heard = false, note_on = false;
    int note_pitch = 0;
    DWORD note_until = 0;            // end of a note started with Enter, 0 = with the mouse button
    bool recording_was_active = false;
    int octave = 4;
    int key_pitch[256] = {}, key_channel[256] = {};
    bool space_down = false;
    DWORD focus_until = 0;           // want_focus takes the keyboard focus until then, 0 = no more
    bool key_seen = false;           // the first key is in the log
    int instr_digit = -1;            // first digit of an instrument; in the last two columns 0 while typing, -2 after a minus
    std::string typed;               // digits of the value so far
    int cur_instr = 0;               // instrument shown and chosen, 0-47
    int params_page = 0, params_col = 0;
    int loader_focus = 0;            // 0 file list, 1 instrument list
    int instr_top = 0;
    bool browser_ready = false;
    screens::Browser br;
    std::vector<std::string> info;   // facts about the selected file
    screens::ParamsDrawn pd{};
    screens::LoaderDrawn ld{};
    // Tracker controls in VST mode (tracker_link.h)
    uint32_t seen_link_rev = 0;
    unsigned soft_down = 0, soft_used = 0;   // Mixer: buttons 0-7 held; the encoder changed their volume
    int perf_page = 0;               // Performance: buttons 0-7 are tracks 1-8 or 9-16
    bool held[33] = {};              // buttons held, CE numbering
    struct Pad { int pitch = 0, channel = 0; bool live = false, chord = false; int track = -1, number = 0, row = 0; };
    Pad pad[48];                     // pitch: sounding note + 1; live: recorded while playing, track -1 = not written (yet)
    struct Late { Instance::NoteEvent note; DWORD at; };
    std::vector<Late> late;          // recorded notes waiting until their step is over: else they would sound twice
    int enc_acc = 0;                 // encoder counts not yet a detent
    int repeat_button = -1;          // arrow button repeating while held
    DWORD repeat_at = 0;
    // The list while Alt (instruments) or AltGr (effects) is held, like Instr and Fx on the Tracker (CE interfacePopups.cpp)
    struct Pick { int kind = 0, sel = 0, count = 0, old_col = 0, old_mic = 0, top = 0, row_y = 0, row_h = 1; bool right = false, moved = false, done = false; RECT box{}; } pick;
    // Fill: lists side by side, one set of values for each of the four columns of a step
    struct Fill {
        bool open = false, midi = false, known[6]{};
        int place = 0, top[6]{}, rows = 1, row_y = 0, row_h = 1;
        pfill::Settings set[6];
        RECT box{}, col[8]{}, tab[6]{};
    } fill;
    HFONT font = nullptr;
    HFONT screen_font = nullptr;
    int screen_font_px = 0;
    int font_px = 0;
    int fit_w = 0, fit_n = 0;        // width and track count the font was chosen for
    double fit_scale = 0;
    int fit_zoom = -1;
    Layout L{};
    // what the last paint showed, to skip needless redraws
    uint32_t seen_rev = 0;
    int seen_row = -2, seen_playing = -1;
    double seen_tempo = -1;
    bool keep_cursor = false;        // this stop does not move the cursor to the step played last
};

// The entry chosen moves along with the song, unless the user is choosing on the song screen.
bool song_follows(const View *v) { return v->screen != kScrSong || (v->sg.follow && !v->own.inst->rec); }

bool is_sample(const View *v) { return v->screen == kScrSample || v->screen == kScrPlayback; }
bool is_tools(const View *v) { return (v->screen >= kScrEnvelopes && v->screen <= kScrConfig) || is_sample(v); }
tools::Screen tools_screen(const View *v)
{
    return v->screen == kScrSample ? tools::SampleEditScreen : v->screen == kScrPlayback ? tools::PlaybackScreen
                                                             : (tools::Screen)(v->screen - kScrEnvelopes);
}

HINSTANCE g_hinst;
ATOM g_class;
const wchar_t kClassName[] = L"PTVST_Editor";

HINSTANCE this_module()
{
    if (!g_hinst) {
        HMODULE m = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCWSTR)(void *)&this_module, &m);
        g_hinst = m;
    }
    return g_hinst;
}

int window_dpi(HWND h)
{
    typedef UINT(WINAPI * Fn)(HWND);
    static Fn fn = (Fn)(void *)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
    UINT d = fn && h ? fn(h) : 96;
    return d ? (int)d : 96;
}

// ---- model access (always under the instance lock) ----
int track_count(View *v) { return v->own.inst->project.trackCount; }
int track_len(View *v, int t) { return v->own.inst->project.pat.track[t].length + 1; }

HFONT make_font(HDC dc, int px, int *char_w)
{
    HFONT f = CreateFontW(-px, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                          CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Roboto Mono");
    HGDIOBJ old = SelectObject(dc, f);
    wchar_t face[64] = {};
    GetTextFaceW(dc, 64, face);
    SelectObject(dc, old);
    if (_wcsicmp(face, L"Roboto Mono")) {       // not installed: fall back to Consolas
        DeleteObject(f);
        f = CreateFontW(-px, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                        CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
    }
    old = SelectObject(dc, f);
    TEXTMETRICW tm;
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, old);
    *char_w = tm.tmAveCharWidth > 0 ? tm.tmAveCharWidth : 8;
    return f;
}

constexpr int kNumChars = 5;             // row number column
constexpr int kTrackChars = kCellChars + 1;

double display_scale(const View *v)          // Preferences > Display zoom
{
    const int pct = settings().display_zoom;
    return pct ? pct / 100.0 : window_dpi(v->hwnd) / 96.0;
}
int base_px(const View *v) { return v->zoom ? v->zoom : std::max(8, (int)std::lround(v->font_px / display_scale(v))); }

// Font size: the user's zoom, or automatic: the largest size from 15 down to 10 px
// (at 96 dpi) at which all tracks fit side by side. Below that the view scrolls sideways.
void ensure_font(View *v, HDC dc)
{
    const double scale = display_scale(v);
    int n = track_count(v);
    int want = (int)std::lround((v->zoom ? v->zoom : 15) * scale), lo = v->zoom ? std::min(want, v->zoom) : (int)std::lround(10 * scale);
    const int chars = v->zoom ? 100 : kNumChars + kTrackChars * n;     // a chosen size grows as long as the title bar fits
    // reuse the current font if it is still the right choice
    if (v->font && v->font_px <= want && v->font_px >= lo && v->fit_w == v->w && v->fit_n == n && v->fit_scale == scale && v->fit_zoom == v->zoom) return;
    for (int px = want; px >= lo; px--) {
        int cw = 0;
        HFONT f = make_font(dc, px, &cw);
        bool fits = chars * cw <= v->w;
        if (fits || px == lo) {
            if (v->font) DeleteObject(v->font);
            v->font = f;
            v->font_px = px;
            break;
        }
        DeleteObject(f);
    }
    v->fit_w = v->w;
    v->fit_n = n;
    v->fit_scale = scale;
    v->fit_zoom = v->zoom;
}

void compute_layout(View *v, HDC dc)
{
    ensure_font(v, dc);
    HGDIOBJ old = SelectObject(dc, v->font);
    TEXTMETRICW tm;
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, old);
    Layout &L = v->L;
    L.font_px = v->font_px;
    L.char_w = tm.tmAveCharWidth > 0 ? tm.tmAveCharWidth : 8;
    L.char_h = tm.tmHeight;
    L.row_h = L.char_h + (L.char_h / 4 > 2 ? L.char_h / 4 : 2);
    L.top_h = L.row_h + L.row_h / 2;
    L.head_h = L.row_h;
    L.status_h = L.row_h;
    L.grid_top = L.top_h + L.head_h;
    L.grid_h = v->h - L.grid_top - L.status_h;
    L.rows = L.grid_h > L.row_h ? L.grid_h / L.row_h : 1;
    L.mid = L.rows / 2;
    L.num_w = L.char_w * kNumChars;
    int avail = v->w - L.num_w;
    int min_w = L.char_w * kTrackChars;
    int n = track_count(v);
    L.vis_tracks = avail / min_w;
    if (L.vis_tracks < 1) L.vis_tracks = 1;
    if (L.vis_tracks > n) L.vis_tracks = n;
    L.track_w = L.vis_tracks == n ? avail / n : min_w;   // stretch when everything fits
    L.cell_pad = (L.track_w - L.char_w * kCellChars) / 2;
    // keep the cursor track visible
    if (v->cur_track < v->first_track) v->first_track = v->cur_track;
    if (v->cur_track >= v->first_track + L.vis_tracks) v->first_track = v->cur_track - L.vis_tracks + 1;
    if (v->first_track > n - L.vis_tracks) v->first_track = n - L.vis_tracks;
    if (v->first_track < 0) v->first_track = 0;
}


void vgradient(HDC dc, int x, int y, int w, int h, uint32_t top, uint32_t bottom)
{
    if (w <= 0 || h <= 0) return;
    TRIVERTEX vx[2] = {};
    vx[0].x = x; vx[0].y = y;
    vx[0].Red = (COLOR16)(((top >> 16) & 255) << 8); vx[0].Green = (COLOR16)(((top >> 8) & 255) << 8); vx[0].Blue = (COLOR16)((top & 255) << 8);
    vx[1].x = x + w; vx[1].y = y + h;
    vx[1].Red = (COLOR16)(((bottom >> 16) & 255) << 8); vx[1].Green = (COLOR16)(((bottom >> 8) & 255) << 8); vx[1].Blue = (COLOR16)((bottom & 255) << 8);
    GRADIENT_RECT gr = {0, 1};
    GradientFill(dc, vx, 2, &gr, 1, GRADIENT_FILL_RECT_V);
}

// The Tracker as the status bar shows it
void tracker_text(char *out, size_t size)
{
    link::Status s = link::status();
    char drive[48] = "";
    if (s.flags > 0 && (s.flags & link::kFlagStorage)) {
        if (s.drive) snprintf(drive, sizeof drive, ", drive %c: open", (char)s.drive);
        else snprintf(drive, sizeof drive, ", drive opening");
    }
    const char *base = s.port == link::Port::kNone     ? (s.control ? "Tracker: not found" : "Tracker: card mode")
                       : s.port == link::Port::kNormal ? "Tracker: normal mode"
                       : !s.control                    ? "Tracker: card mode"
                       : !s.open                       ? "Tracker: VST mode, port not open"
                                                       : "Tracker: VST mode";
    snprintf(out, size, "%s%s%s%s%s%s", base, drive,
             s.open && s.flags >= 0 && !(s.flags & link::kFlagCard) ? ", no card" : "", s.waiting ? " ..." : "",
             s.message.empty() ? "" : " - ", s.message.c_str());
}

void draw_menu(View *v, HDC dc, bool has_folder);
void draw_pick(View *v, HDC dc, const Project &pr);
void draw_fill(View *v, HDC dc, const Project &pr);
double project_tempo(const Project &p) { return p.tempo > 0 ? p.tempo : 130.0; }
bool tempo_external(const Instance &in);
song::Playing song_playing(const Instance &in);

// Instrument Parameters or Sample Loader, below the title bar (under the instance lock)
void draw_screen(View *v, HDC dc, const Project &pr)
{
    const Layout &L = v->L;
    RECT area = {0, L.top_h, v->w, v->h - L.status_h};
    // The full-width auxiliary screens can use a larger font than the pattern grid.
    int px = L.font_px * 4 / 3;
    if (px > v->w / 64) px = v->w / 64;
    if (px < L.font_px) px = L.font_px;
    if (!v->screen_font || v->screen_font_px != px) {
        if (v->screen_font) DeleteObject(v->screen_font);
        int cw = 0;
        v->screen_font = make_font(dc, px, &cw);
        v->screen_font_px = px;
    }
    HGDIOBJ old = SelectObject(dc, v->screen_font);
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    screens::Metrics m{tm.tmAveCharWidth, tm.tmHeight, tm.tmHeight + (tm.tmHeight / 4 > 2 ? tm.tmHeight / 4 : 2)};
    struct RestoreFont { HDC dc; HGDIOBJ old; ~RestoreFont() { SelectObject(dc, old); } } restore{dc, old};
    if (is_tools(v)) {
        tools::draw(dc, m, area, tools_screen(v), pr,
                    v->cur_instr, v->tool_sel, v->tool_focus, v->levels, v->sample, v->tools_layout);
        return;
    }
    if (v->screen == kScrRecorder) {
        Recorder &r = v->own.inst->recorder;
        fill(dc, 0, area.top, v->w, area.bottom - area.top, kBg);
        fill(dc, 0, area.top, v->w, m.row_h, kBarLine);
        text(dc, m.char_w, area.top, "Sample Recorder", kBarText);
        char b[96];
        snprintf(b, sizeof b, "%s  %.1f s  /  120 s", r.active() ? "Recording" : "Stopped", r.rate() > 0 ? r.frames() / r.rate() : 0);
        text(dc, m.char_w, area.top + 2 * m.row_h, b, r.active() ? kRed : kBarText);
        text(dc, m.char_w, area.top + 3 * m.row_h, "Input: route a DAW audio track or hardware input to Record input", kBarDim);
        int y = area.top + 5 * m.row_h;
        v->recorder_button = {m.char_w, y, 15 * m.char_w, y + 2 * m.row_h};
        v->recorder_save = {17 * m.char_w, y, 32 * m.char_w, y + 2 * m.row_h};
        fill(dc, v->recorder_button.left, y, 14 * m.char_w, 2 * m.row_h, r.active() ? kRed : kBarLine);
        fill(dc, v->recorder_save.left, y, 15 * m.char_w, 2 * m.row_h, kBarLine);
        text(dc, 2 * m.char_w, y + m.row_h / 2, r.active() ? "Stop" : "Record", kBarText);
        text(dc, 18 * m.char_w, y + m.row_h / 2, "Save to slot", r.active() || !r.frames() ? kBarDim : kBarText);
        return;
    }
    if (v->screen == kScrSong) {
        const Instance &in = *v->own.inst;
        const int count = (int)pr.song.size();
        v->song_row = std::clamp(v->song_row, 0, std::max(0, count - 1));
        v->sg.from_row = std::clamp(v->sg.from_row, 0, std::max(0, count - 1));
        v->sg.track = std::min(v->sg.track, pr.trackCount - 1);
        v->sg.from_track = std::min(v->sg.from_track, pr.trackCount - 1);
        const bool ext = tempo_external(in), shift = GetKeyState(VK_SHIFT) < 0 || v->held[29];
        const song::Playing now = song_playing(in);
        song::draw(dc, m, area, pr, v->sg, v->song_row, v->song_top, now, in.rec != 0, shift,
                   ext ? in.transport.tempo.load() : project_tempo(pr), ext, v->sd);
        PtvstTestInfo &ti = test_info();
        const song::Selection sel = v->sg.selection(v->song_row);
        ti.song_place = v->sg.place; ti.song_row = v->song_row; ti.song_count = count;
        ti.song_state = (int)now.mode; ti.song_slot = now.slot;
        ti.song_sel[0] = sel.track; ti.song_sel[1] = sel.row; ti.song_sel[2] = sel.tracks; ti.song_sel[3] = sel.rows;
        const RECT b = v->sd.block(0, 0);
        const RECT *const rects[] = {&b, &v->sd.list, &v->sd.bar};
        int *const to[] = {ti.song_block, ti.song_list, ti.song_bar};
        for (int i = 0; i < 3; i++) { to[i][0] = rects[i]->left; to[i][1] = rects[i]->top; to[i][2] = rects[i]->right; to[i][3] = rects[i]->bottom; }
        ti.song_gap = v->sd.gap; ti.song_top = v->song_top;
        snprintf(ti.song_hint, sizeof ti.song_hint, "%s", v->sg.hint.c_str());
        for (int i = 0; i < 8; i++) {
            const RECT &f = v->sd.footer[i];
            ti.footer_rect[i][0] = f.left; ti.footer_rect[i][1] = f.top; ti.footer_rect[i][2] = f.right; ti.footer_rect[i][3] = f.bottom;
            snprintf(ti.song_label[i], sizeof ti.song_label[i], "%s%s%s", v->sd.label[i][0], v->sd.label[i][1][0] ? " " : "", v->sd.label[i][1]);
        }
        return;
    }
    if (v->cur_instr < 0 || v->cur_instr >= kInstruments) v->cur_instr = 0;
    PtvstTestInfo &ti = test_info();
    if (v->screen == kScrParams) {
        screens::draw_params(dc, m, area, v->cur_instr, pr.instrument[v->cur_instr], v->params_page, v->params_col, v->pd);
        for (int i = 0; i < screens::kParamCols; i++) {
            const RECT &c = v->pd.col[i];
            ti.param_col[i][0] = c.left; ti.param_col[i][1] = c.top; ti.param_col[i][2] = c.right; ti.param_col[i][3] = c.bottom;
            snprintf(ti.param_name[i], sizeof ti.param_name[i], "%s", v->pd.name[i]);
            snprintf(ti.param_value[i], sizeof ti.param_value[i], "%s", v->pd.value[i]);
        }
        return;
    }
    screens::draw_loader(dc, m, area, v->br, pr, v->cur_instr, v->instr_top, v->loader_focus, v->info, v->ld);
    const screens::LoaderDrawn &d = v->ld;
    ti.files_rect[0] = d.files.left; ti.files_rect[1] = d.files.top; ti.files_rect[2] = d.files.right; ti.files_rect[3] = d.files.bottom;
    ti.instrs_rect[0] = d.instrs.left; ti.instrs_rect[1] = d.instrs.top; ti.instrs_rect[2] = d.instrs.right; ti.instrs_rect[3] = d.instrs.bottom;
    ti.list_y = d.list_y;
    ti.list_row_h = d.list_row_h;
    for (int i = 0; i < screens::kParamCols; i++) {
        ti.footer_rect[i][0] = d.footer[i].left; ti.footer_rect[i][1] = d.footer[i].top;
        ti.footer_rect[i][2] = d.footer[i].right; ti.footer_rect[i][3] = d.footer[i].bottom;
    }
    ti.browse_count = (int)v->br.items.size();
    ti.browse_sel = v->br.sel;
    snprintf(ti.browse_dir, sizeof ti.browse_dir, "%s", to_utf8(v->br.dir).c_str());
    for (int i = 0; i < 16; i++)
        snprintf(ti.browse_item[i], sizeof ti.browse_item[i], "%s",
                 i < (int)v->br.items.size() ? screens::entry_text(v->br.items[i]).c_str() : "");
    for (int i = 0; i < 6; i++)
        snprintf(ti.loader_info[i], sizeof ti.loader_info[i], "%s", i < (int)v->info.size() ? v->info[i].c_str() : "");
}

// Master level in the title bar: left above right, lying on its side. Drawn alone while only it changes.
void draw_master(View *v, HDC dc)
{
    const RECT &b = v->master_box;
    PtvstTestInfo &ti = test_info();
    for (int i = 0; i < 4; i++) ti.master_rect[i] = (&b.left)[i];
    if (b.right <= b.left) return;
    const int clip = 4, w = b.right - b.left - clip - 2, h = (b.bottom - b.top - 2) / 2;
    for (int i = 0; i < 2; i++) {
        const int p = tools::meter_percent(v->master[i]), on = w * p / 100, y = b.top + i * (h + 2);
        ti.master_level[i] = p;
        fill(dc, b.left, y, on, h, tools::meter_color(p));
        fill(dc, b.left + on, y, w - on, h, kBarLine);
        fill(dc, b.right - clip, y, clip, h, v->clip_at[i] ? kRed : kBarLine);     // too loud: stays for two seconds
    }
}

void paint(View *v, HDC target)
{    Instance &in = *v->own.inst;
    Transport &tr = in.transport;
    HDC dc = CreateCompatibleDC(target);
    HBITMAP bmp = CreateCompatibleBitmap(target, v->w, v->h);
    HGDIOBJ old_bmp = SelectObject(dc, bmp);

    std::lock_guard<std::mutex> g(in.lock);
    compute_layout(v, dc);
    const Layout &L = v->L;
    const Project &pr = in.project;
    HGDIOBJ old_font = SelectObject(dc, v->font);
    SetBkMode(dc, TRANSPARENT);
    int ty = (L.row_h - L.char_h) / 2;   // text offset inside a row

    int playing = tr.playing, play_row = tr.row;
    if (!playing && v->seen_playing == 1 && play_row >= 0 && !v->keep_cursor) {
        v->cur_row = play_row;
        if (tr.song_row.load() >= 0 && song_follows(v)) v->song_row = v->sg.from_row = tr.song_row.load();
    }
    if (!playing) v->keep_cursor = false;
    double tempo = tr.tempo;
    int n = pr.trackCount;
    if (v->cur_track > n - 1) v->cur_track = n - 1;
    int len_max = 1;
    for (int t = 0; t < n; t++) if (track_len(v, t) > len_max) len_max = track_len(v, t);
    if (v->cur_row >= len_max) v->cur_row = len_max - 1;
    int center = playing && play_row >= 0 ? play_row : v->cur_row;
    // Whole pattern fits: show it from step 1. Otherwise scroll like the Tracker,
    // with the cursor row (or the playhead) in the middle.
    int top = len_max <= L.rows ? 0 : center - L.mid;
    v->top = top;

    fill(dc, 0, 0, v->w, v->h, kBg);

    // ---- title bar ----
    fill(dc, 0, 0, v->w, L.top_h, kBarBg);
    fill(dc, 0, L.top_h - 1, v->w, 1, kBarLine);
    {
        int y = (L.top_h - L.char_h) / 2, x = L.char_w;
        char buf[160];
        // menu titles, like the menu bar of BlissDaw
        for (int i = 0; i < kMenus; i++) {
            int tw = (int)strlen(kMenuTitles[i]) * L.char_w + L.char_w * 2;
            v->mbar[i] = {x - L.char_w / 2, 0, x - L.char_w / 2 + tw, L.top_h - 1};
            if (v->menu_open == i) fill(dc, v->mbar[i].left, 0, tw, L.top_h - 1, kMenuBg);
            else if (v->bar_hover == i) fill(dc, v->mbar[i].left, 0, tw, L.top_h - 1, kBarLine);
            text(dc, v->mbar[i].left + L.char_w, y, kMenuTitles[i], kBarText);
            x += tw;
        }
        x += L.char_w;
        // title bar buttons: a dark box with the label
        auto button = [&](int bx, const char *label, RECT *r) {
            int bw = (int)strlen(label) * L.char_w + L.char_w;
            *r = {bx, 2, bx + bw, L.top_h - 3};
            fill(dc, r->left, r->top, bw, r->bottom - r->top, kBarLine);
            text(dc, bx + L.char_w / 2, y, label, kBarText);
            return bw;
        };
        v->btn_open = {};
        x += button(x, "<", &v->btn_prev) + L.char_w / 2;
        int field = 11;              // a name takes the room the rest leaves
        if (auto name = pr.pattern_name.find(pr.pattern); name != pr.pattern_name.end()) {
            field = std::clamp(v->w / L.char_w - x / L.char_w - 66, 11, std::max(11, (int)name->second.size() + 4));
            snprintf(buf, sizeof buf, "%02d %s", pr.pattern, screens::cut(name->second, field - 4).c_str());
        } else snprintf(buf, sizeof buf, "Pattern %02d", pr.pattern);
        text(dc, x, y, buf, kBarText);
        snprintf(test_info().title_pattern, sizeof test_info().title_pattern, "%s", buf);
        v->btn_name = {x, 0, x + L.char_w * (field - 1), L.top_h - 1};
        for (int i = 0; i < 4; i++) test_info().name_rect[i] = (&v->btn_name.left)[i];
        x += L.char_w * field;
        x += button(x, ">", &v->btn_next) + L.char_w * 2;
        const bool typing = v->tempo_edit && !v->edit_length, typing_length = v->tempo_edit && v->edit_length == View::kLength, typing_step = v->tempo_edit && v->edit_length == View::kStep;
        button(x, "Length 128_", &v->btn_length);
        fill(dc, v->btn_length.left, v->btn_length.top, v->btn_length.right - v->btn_length.left, v->btn_length.bottom - v->btn_length.top, kBarLine);
        if (typing_length) snprintf(buf, sizeof buf, "Length %s_", v->tempo_text.c_str());
        else snprintf(buf, sizeof buf, "Length %d", pr.pat.length());
        if (typing_length) frame(dc, v->btn_length, 1, kMenuMark);
        text(dc, x + L.char_w / 2, y, buf, kBarText);
        x += L.char_w * 13;
        button(x, "Step +16_", &v->btn_step);
        fill(dc, v->btn_step.left, v->btn_step.top, v->btn_step.right - v->btn_step.left, v->btn_step.bottom - v->btn_step.top, kBarLine);
        if (typing_step) snprintf(buf, sizeof buf, "Step +%s_", v->tempo_text.c_str());
        else snprintf(buf, sizeof buf, "Step +%d", settings().edit_step);
        if (typing_step) frame(dc, v->btn_step, 1, kMenuMark);
        text(dc, x + L.char_w / 2, y, buf, kBarText);
        for (int i = 0; i < 4; i++) test_info().btn_step[i] = (&v->btn_step.left)[i];
        x += L.char_w * 12;
        v->btn_tempo = v->btn_play = {};
        if (v->own.host) {           // PTVST.exe: tempo to click, turn or type, and a play button
            if (typing) snprintf(buf, sizeof buf, "Tempo %s_", v->tempo_text.c_str());
            else snprintf(buf, sizeof buf, "Tempo %.1f", playing && (!v->tempo_press || v->press_length) ? tempo : project_tempo(pr));   // with tempo effects
            button(x, "Tempo 000.0_", &v->btn_tempo);      // with room for the typing cursor
            fill(dc, v->btn_tempo.left, v->btn_tempo.top, v->btn_tempo.right - v->btn_tempo.left,
                 v->btn_tempo.bottom - v->btn_tempo.top, kBarLine);
            if (typing) frame(dc, v->btn_tempo, 1, kMenuMark);
            text(dc, x + L.char_w / 2, y, buf, kBarText);
            x += L.char_w * 14;
            button(x, "PLAY", &v->btn_play);
            if (playing) text(dc, x + L.char_w / 2, y, "PLAY", kGreen);
        } else {
            if (tr.tempo_valid) snprintf(buf, sizeof buf, "Tempo %.1f", tempo);
            else snprintf(buf, sizeof buf, "Tempo --");
            text(dc, x, y, buf, kBarDim);
            x += L.char_w * 13;
            text(dc, x, y, playing ? "PLAY" : "STOP", playing ? kGreen : kBarDim);
        }
        x += L.char_w * 6;
        if (playing && play_row >= 0) snprintf(buf, sizeof buf, "Row %d", play_row + 1);
        else snprintf(buf, sizeof buf, "Row %d", v->cur_row + 1);
        text(dc, x, y, buf, kBarDim);
        x += L.char_w * 10;
        const int mw = std::min(L.char_w * 14, v->w - x - L.char_w * 5), mh = std::max(10, L.char_h * 3 / 4);
        v->master_box = {};
        if (mw >= L.char_w * 5) {
            v->master_box = {x, (L.top_h - mh) / 2, x + mw, (L.top_h + mh) / 2};
            x += mw + L.char_w;
        }
        draw_master(v, dc);
        if (in.rec) text(dc, x, y, "REC", kRed);
        x += L.char_w * 4;
        v->btn_vst = {};
        v->btn_drive = {};
        int nw = (int)pr.name.size() * L.char_w;
        if (x + L.char_w * 20 + (pr.name != "New project" ? nw : 0) < v->w) {
            snprintf(buf, sizeof buf, "Oct %d  Instr %02d", v->octave, v->cur_instr + 1);
            text(dc, x, y, buf, kBarDim);
            x += L.char_w * 17;
        }
        if (pr.name != "New project" && v->w - nw - L.char_w > x)
            text(dc, v->w - nw - L.char_w, y, pr.name.c_str(), kBarText);
    }

    if (v->screen != kScrPattern) {
        draw_screen(v, dc, pr);
    } else {
        // ---- track header ----
        int hy = L.top_h;
        for (int i = 0; i < L.vis_tracks; i++) {
            int t = v->first_track + i;
            int x = L.num_w + i * L.track_w;
            bool cur = t == v->cur_track;
            fill(dc, x + 1, hy + 1, L.track_w - 2, L.head_h - 2, cur ? kCursorHead : kTrackOn);
            char buf[32];
            snprintf(buf, sizeof buf, "%d %s", t + 1, pr.track_name[t].c_str());
            int maxc = L.track_w / (L.char_w > 0 ? L.char_w : 1) - 1;
            if (maxc < 1) maxc = 1;
            if ((int)strlen(buf) > maxc) buf[maxc] = 0;
            int tw = (int)strlen(buf) * L.char_w;
            text(dc, x + (L.track_w - tw) / 2, hy + ty, buf, kTrackName);
        }

        // ---- grid ----
        int gy = L.grid_top;
        // a darker row every step_div steps (CE: stepDevider = patternDiv + 1)
        int div = pr.step_div > 0 ? pr.step_div : 4;
        for (int r = 0; r < L.rows; r++) {
            int s = top + r;
            if (s < 0 || s >= len_max) continue;
            if (s % div == 0) fill(dc, 0, gy + r * L.row_h, v->w, L.row_h, kDivider);
        }
        // steps past the end of a shorter track
        for (int i = 0; i < L.vis_tracks; i++) {
            int t = v->first_track + i;
            int x = L.num_w + i * L.track_w;
            for (int r = 0; r < L.rows; r++) {
                int s = top + r;
                if (s >= track_len(v, t) && s < len_max) fill(dc, x, gy + r * L.row_h, L.track_w, L.row_h, kTrackOff);
            }
        }
        // playhead: dark bar with soft edges, like the Tracker
        if (playing && play_row >= 0) {
            int r = play_row - top;
            if (r >= 0 && r < L.rows) {
                int y = gy + r * L.row_h, sh = L.row_h / 2;
                vgradient(dc, L.num_w, y - sh, v->w - L.num_w, sh, kBg, kPlayhead);
                fill(dc, L.num_w, y, v->w - L.num_w, L.row_h, kPlayhead);
                vgradient(dc, L.num_w, y + L.row_h, v->w - L.num_w, sh, kPlayhead, kBg);
            }
        }
        // cursor cell
        int cur_r = v->cur_row - top;
        bool cursor_vis = cur_r >= 0 && cur_r < L.rows && v->cur_track >= v->first_track &&
                          v->cur_track < v->first_track + L.vis_tracks;
        if (cursor_vis) {
            int x = L.num_w + (v->cur_track - v->first_track) * L.track_w + L.cell_pad + kColStart[v->cur_col] * L.char_w;
            fill(dc, x - L.char_w / 4, gy + cur_r * L.row_h, kColChars[v->cur_col] * L.char_w + L.char_w / 2, L.row_h, kSelect);
        }
        // row numbers and cells
        for (int r = 0; r < L.rows; r++) {
            int s = top + r;
            if (s < 0 || s >= len_max) continue;
            int y = gy + r * L.row_h + ty;
            char buf[8];
            snprintf(buf, sizeof buf, "%3d", s + 1);
            text(dc, L.char_w, y, buf, s == center ? kTextSel : kStepNum);
            for (int i = 0; i < L.vis_tracks; i++) {
                int t = v->first_track + i;
                if (s >= track_len(v, t)) continue;
                const Step &st = pr.pat.track[t].step[s];
                int x = L.num_w + i * L.track_w + L.cell_pad;
                if (v->selecting && t >= std::min(v->anchor_track, v->cur_track) &&
                    t <= std::max(v->anchor_track, v->cur_track) &&
                    s >= std::min(v->anchor_row, v->cur_row) && s <= std::max(v->anchor_row, v->cur_row))
                    fill(dc, x - L.cell_pad, gy + r * L.row_h, L.track_w - 1, L.row_h, kSelect);
                // Like the CE pattern editor: the first FX column shows fx[1], the second fx[0].
                char nt[5], it[4], f1[5], f2[5];
                ce::note_text(st, nt);
                ce::instr_text(st, it);
                ce::fx_text(st.fx[1], f1);
                ce::fx_text(st.fx[0], f2);
                bool dim1 = f1[0] == '-' && f1[1] == '-', dim2 = f2[0] == '-' && f2[1] == '-';
                if (v->mic_view) {
                    dim1 = st.micromove < 0; dim2 = st.volume == -1;
                    if (dim1) strcpy(f1, "m---"); else ce::fx_text({ce::FX_MICROMOVE, (uint8_t)st.micromove}, f1);
                    if (st.volume < 0) strcpy(f2, dim2 ? "V---" : "!OFF"); else ce::fx_text({ce::FX_VOLUME, (uint8_t)st.volume}, f2);
                }
                bool cur = cursor_vis && t == v->cur_track && s == v->cur_row;
                text(dc, x + kColStart[0] * L.char_w, y, nt, cur && v->cur_col == 0 ? kTextSel : nt[0] == '-' ? kNoteDim : kNote);
                text(dc, x + kColStart[1] * L.char_w, y, it, cur && v->cur_col == 1 ? kTextSel : it[0] == '-' ? kInstrDim : kInstr);
                text(dc, x + kColStart[2] * L.char_w, y, f1, cur && v->cur_col == 2 ? kTextSel : dim1 ? kFx1Dim : kFx1);
                text(dc, x + kColStart[3] * L.char_w, y, f2, cur && v->cur_col == 3 ? kTextSel : dim2 ? kFx2Dim : kFx2);
            }
        }
        // vertical lines between tracks
        for (int i = 0; i <= L.vis_tracks; i++) fill(dc, L.num_w + i * L.track_w, hy, 1, L.head_h + L.rows * L.row_h, kVLine);
        // more tracks to the left / right
        if (v->first_track > 0) fill(dc, L.num_w, hy, 3, L.head_h, kRed);
        if (v->first_track + L.vis_tracks < n) fill(dc, L.num_w + L.vis_tracks * L.track_w - 3, hy, 3, L.head_h, kRed);
        // the track a dragged MIDI file would go to
        if (const int i = v->dropped.track - v->first_track; v->dropped.track >= 0 && i >= 0 && i < L.vis_tracks)
            frame(dc, {L.num_w + i * L.track_w, hy, L.num_w + (i + 1) * L.track_w, hy + L.head_h + L.rows * L.row_h}, 3, kMenuMark);
        // record mode: red frame around the whole tracker field (track header + grid)
        if (in.rec) {
            int th = L.char_w / 3 > 2 ? L.char_w / 3 : 2;
            int fy = hy, fh = v->h - L.status_h - hy;
            fill(dc, 0, fy, v->w, th, kRed);
            fill(dc, 0, fy + fh - th, v->w, th, kRed);
            fill(dc, 0, fy, th, fh, kRed);
            fill(dc, v->w - th, fy, th, fh, kRed);
        }
    }

    // ---- status bar ----
    int sy = v->h - L.status_h;
    fill(dc, 0, sy, v->w, L.status_h, kBarBg);
    fill(dc, 0, sy, v->w, 1, kBarLine);
    {
        char buf[200];
        char hw[200];
        tracker_text(hw, sizeof hw);
        const bool answer = v->screen == kScrSong && !v->sg.hint.empty();      // why a key did nothing
        snprintf(buf, sizeof buf, answer ? "%s   %s" : "%s", hw, v->sg.hint.c_str());
        snprintf(test_info().tracker_text, sizeof test_info().tracker_text, "%s", hw);
        if (!v->notice.empty()) {
            snprintf(buf, sizeof buf, "%s", v->notice.c_str());
            fill(dc, 0, sy + 1, ((int)strlen(buf) + 2) * L.char_w, L.status_h - 1, v->notice_bad ? kRed : kMenuMark);
        }
        text(dc, L.char_w, sy + ty, buf, v->notice.empty() ? kBarDim : v->notice_bad ? kBarText : 0x000000);
        bool bad = false;
        const char *host = v->own.host ? v->own.host->status(v->own.host->ctx, &bad) : "";
        if (bad) {                   // no sound: more important than the hints
            int bw = ((int)strlen(host) + 2) * L.char_w;
            fill(dc, v->w - bw, sy + 1, bw, L.status_h - 1, kRed);
            text(dc, v->w - bw + L.char_w, sy + ty, host, kBarText);
        }
        const char *ver = PTVST_NAME " " PTVST_VERSION;
        int vw = (int)strlen(ver) * L.char_w;
        if (!bad && v->w - vw - L.char_w > L.char_w * (int)strlen(buf) + 2 * L.char_w) text(dc, v->w - vw - L.char_w, sy + ty, ver, kBarDim);
    }

    v->name_box = {};
    if (v->naming) {                 // CE: "Edit Pattern 1 Name"
        char head[40];
        snprintf(head, sizeof head, "Edit Pattern %d Name", v->naming);
        const int cw = L.char_w, bw = cw * (ce::kPatternName + 5), bh = L.row_h * 5, bx = (v->w - bw) / 2, by = (v->h - bh) / 2;
        v->name_box = {bx, by, bx + bw, by + bh};
        fill(dc, bx + 5, by + 6, bw, bh, 0x000000);
        fill(dc, bx, by, bw, bh, kMenuBg);
        frame(dc, v->name_box, 1, kMenuEdge);
        text(dc, bx + 2 * cw, by + L.row_h / 2 + ty, head, kBarText);
        const RECT line = {bx + 2 * cw - cw / 2, by + 2 * L.row_h - 2, bx + bw - cw, by + 3 * L.row_h + 2};
        fill(dc, line.left, line.top, line.right - line.left, line.bottom - line.top, kBg);
        frame(dc, line, 1, kMenuMark);
        text(dc, bx + 2 * cw, by + 2 * L.row_h + ty, (v->name_text + "_").c_str(), kBarText);
        text(dc, bx + 2 * cw, by + 3 * L.row_h + L.row_h / 2 + ty, "Enter: accept   Esc: cancel", kMenuDim);
    }
    test_info().naming = v->naming;
    snprintf(test_info().name_text, sizeof test_info().name_text, "%s", v->name_text.c_str());

    draw_fill(v, dc, pr);
    draw_pick(v, dc, pr);
    draw_menu(v, dc, !pr.folder.empty());   // last: over everything else
    SelectObject(dc, old_font);
    BitBlt(target, 0, 0, v->w, v->h, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old_bmp);
    DeleteObject(bmp);
    DeleteDC(dc);

    v->seen_rev = in.project_rev;
    v->seen_row = play_row;
    v->seen_playing = playing;
    v->seen_tempo = tempo;
    PtvstTestInfo &ti = test_info();
    ti.vis_rows = L.rows;
    ti.vis_tracks = L.vis_tracks;
    ti.first_track = v->first_track;
    ti.track_w = L.track_w;
    ti.font_px = L.font_px;
    ti.cursor_track = v->cur_track;
    ti.cursor_col = v->cur_col;
    ti.mic_view = v->mic_view;
    ti.cursor_row = v->cur_row;
    ti.num_w = L.num_w;
    ti.grid_top = L.grid_top;
    ti.row_h = L.row_h;
    ti.char_w = L.char_w;
    ti.cell_pad = L.cell_pad;
    ti.top = v->top;
    ti.rec = in.rec;
    ti.pattern = pr.pattern;
    ti.drop_track = v->dropped.track;
    ti.track_count = n;
    ti.btn_vst[0] = v->btn_vst.left; ti.btn_vst[1] = v->btn_vst.top;
    ti.btn_vst[2] = v->btn_vst.right; ti.btn_vst[3] = v->btn_vst.bottom;
    ti.btn_drive[0] = v->btn_drive.left; ti.btn_drive[1] = v->btn_drive.top;
    ti.btn_drive[2] = v->btn_drive.right; ti.btn_drive[3] = v->btn_drive.bottom;
    ti.screen = v->screen;
    ti.tool_count = is_tools(v) ? v->tools_layout.count : 0;
    ti.tool_focus = v->tool_focus;
    for (int i=0; i<ti.tool_count; ++i) {
        const auto &f = v->tools_layout.fields[i];
        ti.tool_kind[i] = f.kind; ti.tool_index[i] = f.index; ti.tool_value[i] = f.value;
        ti.tool_rect[i][0] = f.rect.left; ti.tool_rect[i][1] = f.rect.top;
        ti.tool_rect[i][2] = f.rect.right; ti.tool_rect[i][3] = f.rect.bottom;
    }
    ti.cur_instr = v->cur_instr;
    ti.params_page = v->params_page;
    ti.params_col = v->params_col;
    ti.loader_focus = v->loader_focus;
    ti.paints++;
}

void redraw(View *v)
{
    if (v->hwnd) InvalidateRect(v->hwnd, nullptr, FALSE);
}

// ---- input ----
// Physical key positions follow BlissDaw's tracker keyboard layout.
int key_offset(unsigned scan)
{
    static const struct { unsigned scan; int offset; } keys[] = {
        {0x2c,0},{0x1f,1},{0x2d,2},{0x20,3},{0x2e,4},{0x2f,5},{0x22,6},{0x30,7},
        {0x23,8},{0x31,9},{0x24,10},{0x32,11},{0x33,12},{0x26,13},{0x34,14},
        {0x10,12},{0x03,13},{0x11,14},{0x04,15},{0x12,16},{0x13,17},{0x06,18},
        {0x14,19},{0x07,20},{0x15,21},{0x08,22},{0x16,23},{0x17,24},{0x0a,25},
        {0x18,26},{0x0b,27},{0x19,28}};
    for (const auto &k : keys) if (k.scan == scan) return k.offset;
    return -1;
}

void release_key(View *v, unsigned scan)
{
    scan &= 255;
    int pitch = v->key_pitch[scan];
    if (pitch > 0) v->own.inst->queue_key({pitch - 1, v->key_channel[scan], (int)scan + 1, false});
    v->key_pitch[scan] = 0;
}

void release_keys(View *v)
{
    for (unsigned i = 0; i < 256; i++) release_key(v, i);
}

// The host put another project in (setState): the steps kept belong to the old one.
void drop_stale_undo(View *v)
{
    const unsigned now = v->own.inst->loaded.load();
    if (v->loaded == now) return;
    v->loaded = now;
    v->late.clear();
    v->undo.clear(); v->redo.clear(); v->sg.undo.clear(); v->sg.redo.clear();
}

// Pattern edits are stored as whole patterns so undo also restores step FX.
void remember(View *v, const Project &p)
{
    if (v->undo.size() == 32) v->undo.erase(v->undo.begin());
    v->undo.push_back({p.pattern, p.pat});
    v->redo.clear();
}

void edit_pattern(View *v, int action)
{
    if (v->screen != kScrPattern) return;
    Instance &in = *v->own.inst;
    {
        std::lock_guard<std::mutex> g(in.lock);
        Project &p = in.project;
        if (action == aUndo || action == -1) {
            auto &src = action == aUndo ? v->undo : v->redo;
            auto &dst = action == aUndo ? v->redo : v->undo;
            if (src.empty()) return;
            auto item = src.back();
            src.pop_back();
            p.select_pattern(item.pattern);
            dst.push_back({p.pattern, p.pat});
            p.pat = item.data;
            v->selecting = false;
            in.pattern_length = p.pat.length();
            in.project_rev++;
        } else {
            int t0 = v->selecting ? std::min(v->anchor_track, v->cur_track) : v->cur_track;
            int t1 = v->selecting ? std::max(v->anchor_track, v->cur_track) : v->cur_track;
            int r0 = v->selecting ? std::min(v->anchor_row, v->cur_row) : v->cur_row;
            int r1 = v->selecting ? std::max(v->anchor_row, v->cur_row) : v->cur_row;
            t0 = std::clamp(t0, 0, p.trackCount-1); t1 = std::clamp(t1, t0, p.trackCount-1);
            if (action == aCopy || action == aCut) {
                v->clip_tracks = t1-t0+1; v->clip_rows = r1-r0+1;
                v->clipboard.assign(v->clip_tracks * v->clip_rows, Step{});
                for (int t=t0; t<=t1; ++t) for (int r=r0; r<=r1; ++r)
                    if (r <= p.pat.track[t].length)
                        v->clipboard[(t-t0)*v->clip_rows+r-r0] = p.pat.track[t].step[r];
            }
            if (action == aCopy) return;
            if (action == aPaste && v->clipboard.empty()) return;
            remember(v, p);
            if (action == aPaste) {
                for (int t=0; t<v->clip_tracks && v->cur_track+t<p.trackCount; ++t)
                    for (int r=0; r<v->clip_rows && v->cur_row+r<=p.pat.track[v->cur_track+t].length; ++r)
                        p.pat.track[v->cur_track+t].step[v->cur_row+r] = v->clipboard[t*v->clip_rows+r];
            } else {
                for (int t=t0; t<=t1; ++t) for (int r=r0; r<=r1; ++r)
                    if (r <= p.pat.track[t].length) p.pat.track[t].step[r] = Step{};
            }
            v->selecting = false;
            in.project_rev++;
        }
    }
    redraw(v);
}

// Pads and keys: in the Sample Editor the selected part at the pitch of the key (CE cSampleEditor::noteOnHandle),
// everywhere else the instrument. In Sample Playback the slice played becomes the chosen one (CE modSliceSelect).
Live live_note(View *v, int note)
{
    Live live;
    live.through = true;
    if (v->screen == kScrSample) {
        live.from = (long long)v->sample.from; live.to = (long long)v->sample.to;
    } else if (v->screen == kScrPlayback) {
        std::lock_guard<std::mutex> g(v->own.inst->lock);
        Instrument &i = v->own.inst->project.instrument[v->cur_instr];
        const int slices = std::min<int>(i.slices, 48);
        if (i.active && i.play_mode == 5 && slices) {
            const int at = std::clamp(note - ce::kFirstBeatSliceNote, 0, slices-1);
            if (at != i.selected_slice) { i.selected_slice = (uint8_t)at; v->own.inst->project_rev++; }
            v->sample.follow((size_t)((double)v->sample.frames()*i.slice_points[at]/65536));
        }
    }
    if (is_sample(v)) { v->own.inst->sync_audio(); redraw(v); }
    return live;
}

bool fill_shown(const View *v);
void fill_open(View *v);
int current_length(View *v);
void set_length(View *v, int steps);
bool note_key(View *v, unsigned scan, bool ctrl, bool repeat)
{
    if (v->menu_open >= 0 || v->prefs || v->tempo_edit || v->naming || v->pick.kind || fill_shown(v) || ctrl || (GetKeyState(VK_MENU) < 0)) return false;
    scan &= 255;
    Instance &in = *v->own.inst;
    bool edit = v->screen == kScrPattern && in.rec;
    if (edit && v->cur_col != 0) return false;
    bool off = scan == 0x02 || scan == 0x29;
    int offset = key_offset(scan);
    if (offset < 0 && !(off && edit)) return false;
    if (repeat || v->key_pitch[scan]) return true;
    int note = v->octave * 12 + offset;
    {   // slices start at note 24: at octave 4, where the keyboard begins, Z is the first one
        std::lock_guard<std::mutex> g(in.lock);
        const Instrument &i = in.project.instrument[v->cur_instr];
        if (i.active && i.play_mode == 5 && v->screen != kScrSample) note += ce::kFirstBeatSliceNote - 48;
    }
    if (!off && (note < 0 || note > ce::kMaxNote)) return true;
    int channel = v->cur_track;
    if (edit) {
        {
            std::lock_guard<std::mutex> g(in.lock);
            remember(v, in.project);
            Step &s = in.project.pat.track[v->cur_track].step[v->cur_row];
            s.note = off ? kNoteOff : (int8_t)note;
            if (!off) s.instrument = (uint8_t)(v->cur_track < 8 ? v->cur_instr : 48 + v->cur_instr % 16);
            in.project_rev++;
        }
        int next = v->cur_row + settings().edit_step;
        {
            std::lock_guard<std::mutex> g(in.lock);
            if (next < track_len(v, v->cur_track)) v->cur_row = next;
        }
    }
    if (!off && note + 12 <= 127) {
        int pitch = note + 12;
        v->key_pitch[scan] = pitch + 1;
        v->key_channel[scan] = channel;
        in.queue_key({pitch, channel, (int)scan + 1, true, v->cur_instr, -1, live_note(v, note)});
    } else v->key_pitch[scan] = -1;
    redraw(v);
    return true;
}

void move_cursor(View *v, int dtrack, int dcol, int drow)
{
    Instance &in = *v->own.inst;
    {
        std::lock_guard<std::mutex> g(in.lock);
        int n = track_count(v);
        if (dcol) {
            v->cur_col += dcol;
            if (v->cur_col < 0) {
                if (v->cur_track > 0) { v->cur_track--; v->cur_col = 3; }
                else v->cur_col = 0;
            } else if (v->cur_col > 3) {
                if (v->cur_track < n - 1) { v->cur_track++; v->cur_col = 0; }
                else v->cur_col = 3;
            }
        }
        v->cur_track += dtrack;
        if (v->cur_track < 0) v->cur_track = 0;
        if (v->cur_track > n - 1) v->cur_track = n - 1;
        int len = track_len(v, v->cur_track);
        v->cur_row += drow;
        if (v->cur_row < 0) v->cur_row = 0;
        if (v->cur_row > len - 1) v->cur_row = len - 1;
    }
    redraw(v);
}

void set_zoom(View *v, int px)
{
    if (px && px < 8) px = 8;
    if (px > 48) px = 48;
    v->zoom = px;
    {
        std::lock_guard<std::mutex> g(v->own.inst->lock);
        v->own.inst->prefs.zoom = px;
    }
    if (Settings s = settings(); v->own.host && s.font_px != px) { s.font_px = px; set_settings(s); }
    redraw(v);
}

void set_edit_step(View *v, int steps)
{
    Settings s = settings();
    steps = std::clamp(steps, 0, 16);
    if (s.edit_step != steps) { s.edit_step = steps; set_settings(s); }
    redraw(v);
}

void toggle_rec(View *v)
{
    Instance &in = *v->own.inst;
    in.rec = !in.rec;
    logf("editor", "instance %d: record mode %s", in.id, in.rec ? "on" : "off");
    redraw(v);
}

// Shows the next (dir > 0) or previous pattern, also one that is still empty.
void song_change_pattern(View *v, int by);
void song_show(View *v);

void change_pattern(View *v, int dir)
{
    if (v->screen == kScrSong) {             // there it is the pattern of the entry chosen
        song_change_pattern(v, dir);
        song_show(v);
        return;
    }
    Instance &in = *v->own.inst;
    int from, to;
    {
        std::lock_guard<std::mutex> g(in.lock);
        Project &p = in.project;
        from = p.pattern;
        to = std::clamp(from + dir, 1, kMaxPattern);
        if (to != from) {
            p.select_pattern(to);
            if (in.song_mode.load() > 1) in.song_mode = 0;     // from now on the pattern shown repeats
            in.pattern_length = p.pat.length();
        }
    }
    if (to == from) return;
    in.project_rev++;
    logf("editor", "instance %d: pattern %d -> %d", in.id, from, to);
    redraw(v);
}

// ---- Tracker screens: Instrument Parameters and Sample Loader (screens.h) ----
// Facts about the file selected in the Sample Loader (read here, never while painting)
void update_info(View *v)
{
    const screens::Browser &b = v->br;
    v->info.clear();
    if (b.sel < 0 || b.sel >= (int)b.items.size()) return;
    const screens::Entry &e = b.items[b.sel];
    if (e.up || e.dir || e.drive) {
        v->info.push_back(screens::entry_text(e));
        v->info.push_back(e.up ? "One folder up" : e.drive ? "Drive" : "Folder");
        return;
    }
    v->info = screens::file_info(screens::entry_path(b, e));
}

// Where the Sample Loader starts: the Tracker's card while it is open as a drive, else the card
// (or the copy of it) the project is on (<root>\Projects\<name>), else the list of drives.
std::wstring loader_start(View *v)
{
    if (wchar_t d = link::status().drive) {
        std::wstring r = std::wstring(1, d) + L":\\";
        if (GetFileAttributesW(r.c_str()) != INVALID_FILE_ATTRIBUTES) return r;
    }
    std::wstring f;
    {
        std::lock_guard<std::mutex> g(v->own.inst->lock);
        f = from_utf8(v->own.inst->project.folder);
    }
    size_t a = f.find_last_of(L"\\/");
    if (a == std::wstring::npos) return L"";
    std::wstring p = f.substr(0, a);
    size_t b = p.find_last_of(L"\\/");
    if (b != std::wstring::npos && !_wcsicmp(p.c_str() + b + 1, L"Projects")) return p.substr(0, b);
    return p;
}

// ---- Sample Editor and Sample Playback (editor_sample.h) ----
void end_note(View *v)
{
    if (v->note_on) v->own.inst->queue_key({v->note_pitch, 0, 300, false});
    v->note_on = false; v->note_until = 0;
}

void stop_preview(View *v)
{
    end_note(v);
    if (!v->sample.playing) return;
    v->sample.playing = false; v->sample.play_at = -1;
    v->own.inst->audio.preview(nullptr);
}

// Undo is possible as long as the instrument still uses the file the last change made.
View::SampleUndo *last_change(View *v, const Project &p)
{
    for (size_t i = v->sample_undo.size(); i-- > 0;)
        if (v->sample_undo[i].slot == v->cur_instr)
            return p.instrument[v->cur_instr].source_path == v->sample_undo[i].source ? &v->sample_undo[i] : nullptr;
    return nullptr;
}

// Reads the sample of the current instrument again when it is another one.
void refresh_sample(View *v)
{
    Instance &in = *v->own.inst;
    Project p;
    std::string key;
    {
        std::lock_guard<std::mutex> g(in.lock);
        v->sample_rev = in.project_rev;
        const Instrument &i = in.project.instrument[v->cur_instr];
        v->sample.can_undo = last_change(v, in.project) != nullptr;
        key = std::to_string(v->cur_instr) + (i.active ? "+" : "-") + "|" + i.source_path + "|" + (i.source_path.empty() ? in.project.folder + "|" + i.sample : "");
        if (key == v->sample_key) return;
        p.folder = in.project.folder;
        p.instrument[v->cur_instr] = i;
    }
    stop_preview(v);
    v->sample_key = key;
    edit::Clip c;
    edit::load_clip(p, v->cur_instr, c);
    v->sample.show(std::move(c));
}

// CE: performance effects end when the screen is left. The chosen values stay.
void end_performance(View *v)
{
    std::lock_guard<std::mutex> g(v->own.inst->lock);
    bool active = v->own.inst->project.perf_tracks != 0;
    for (PerfSlot &s : v->own.inst->project.perf) if (s.fx == kPerfPatternLength && s.row) { s.row = 0; active = true; }   // acts without a track
    if (!active) return;
    v->own.inst->project.perf_tracks = 0;
    v->own.inst->project_rev++;
}

bool running(const Instance &in);
void song_enter(View *v);

// page: the instrument page to show (0/1), -1 keeps it
void set_screen(View *v, int s, int page)
{
    PtvstTestInfo &ti = test_info();
    if (s != kScrPattern) v->fill.open = false;
    if (s == kScrLoader && (!v->browser_ready || ti.loader_dir[0])) {
        std::wstring dir = ti.loader_dir[0] ? std::wstring(ti.loader_dir) : loader_start(v);
        ti.loader_dir[0] = 0;
        screens::browse(v->br, dir);
        v->browser_ready = true;
        update_info(v);
    }
    if (s == kScrParams && page >= 0) v->params_page = page;
    // Stopped, the screen decides what will play. While playing it goes on as it is, like on the Tracker.
    if ((s == kScrSong || s == kScrPattern) && !running(*v->own.inst)) v->own.inst->song_mode = s == kScrSong;
    if (s == kScrSong && v->screen != s) song_enter(v);
    if (is_sample(v) && s != v->screen) { stop_preview(v); v->sample.params = false; v->sample.confirm = tools::SeWave; }
    if (v->screen != s)
        logf("editor", "instance %d: screen %s", v->own.inst->id,
             s == kScrPattern ? "pattern" : s == kScrParams ? "instrument parameters" : s == kScrSong ? "song" :
             s == kScrRecorder ? "sample recorder" : s == kScrSample ? "sample editor" : s == kScrPlayback ? "sample playback" :
             s == kScrEnvelopes ? "instrument envelopes" : s == kScrMixer ? "mixer" :
             s == kScrPerformance ? "performance" : s == kScrConfig ? "project config" : "sample loader");
    if (v->screen == kScrPerformance && s != kScrPerformance) end_performance(v);
    if (v->screen != s) v->follow_slot = -1;     // while playing: show what the new screen shows
    if (v->screen != s) { v->tool_focus = 0; v->tool_drag = false; v->selecting = false; }
    v->screen = s;
    if (is_sample(v)) refresh_sample(v);
    redraw(v);
}

void change_instr(View *v, int d)
{
    int i = v->cur_instr + d;
    v->cur_instr = i < 0 ? 0 : i >= kInstruments ? kInstruments - 1 : i;
    if (is_sample(v)) refresh_sample(v);
    redraw(v);
}

// moves the selection of the list that has the focus
void loader_move(View *v, int d)
{
    if (v->loader_focus == 1) {
        change_instr(v, d);
        return;
    }
    screens::Browser &b = v->br;
    int n = (int)b.items.size();
    if (!n) return;
    long long s = (long long)b.sel + d;
    b.sel = s < 0 ? 0 : s >= n ? n - 1 : (int)s;
    update_info(v);
    redraw(v);
}

bool import_file(View *v, const std::wstring &path, bool *silent = nullptr);
void say(View *v, const std::string &what, bool bad);
std::wstring generated_name(const wchar_t *prefix);

void loader_enter(View *v)
{
    if (v->loader_focus != 0) return;
    if (v->br.sel >= 0 && v->br.sel < (int)v->br.items.size()) {
        const screens::Entry &e = v->br.items[v->br.sel];
        if (!e.dir && !e.up && !e.drive) { import_file(v, screens::entry_path(v->br, e)); return; }
    }
    if (screens::browse_enter(v->br)) {
        update_info(v);
        redraw(v);
    }
}

void loader_back(View *v)
{
    screens::browse_up(v->br);
    update_info(v);
    redraw(v);
}

Instrument wav_instrument()
{
    Instrument i;
    i.active = true;
    i.volume = 50;               // CE ampLogValues[50] = unity gain (0 dB)
    i.panning = 50;
    i.bit_depth = 16;
    i.cutoff = 1.0f;             // CE default: fully open filter
    i.end = 65535;
    i.sample = to_utf8(generated_name(L"Instrument"));
    return i;
}

bool read_bytes(const std::wstring &path, std::vector<uint8_t> &out)
{
    FILE *f = _wfopen(path.c_str(), L"rb");
    if (!f) return false;
    _fseeki64(f, 0, SEEK_END);
    const long long n = _ftelli64(f);
    bool ok = n >= 0 && n <= 256ll << 20;
    if (ok) {
        out.resize((size_t)n);
        rewind(f);
        ok = fread(out.data(), 1, out.size(), f) == out.size();
    }
    fclose(f);
    return ok;
}

// Add a WAV, PTI or MTI to the first unused instrument slot.
bool import_file(View *v, const std::wstring &path, bool *silent)
{
    size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    Instrument instr;
    std::wstring source = path;
    if (!_wcsicmp(path.c_str() + dot, L".wav")) {
        if (!screens::read_wav_info(path).ok) return false;
        instr = wav_instrument();
    } else if (!_wcsicmp(path.c_str() + dot, L".pti")) {
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER size{};
        uint8_t bytes[512];
        DWORD got = 0;
        bool ok = GetFileSizeEx(h, &size) && ReadFile(h, bytes, sizeof bytes, &got, nullptr);
        CloseHandle(h);
        ce::InstrumentInfo info;
        std::string err;
        if (!ok || size.QuadPart < 0 || !ce::read_instrument_file(bytes, got, (size_t)size.QuadPart, info, err)) return false;
        instr = info.in;
        instr.active = true;
        if (instr.sample.size() > 4 && !_stricmp(instr.sample.c_str() + instr.sample.size() - 4, ".wav"))
            instr.sample.resize(instr.sample.size() - 4);
    } else if (!_wcsicmp(path.c_str() + dot, L".mti")) {
        // instruments\instrument_05.mti of a project: its sample is samples\instr05.wav
        std::vector<uint8_t> bytes;
        ce::InstrumentInfo info;
        std::string err;
        size_t slash = path.find_last_of(L"\\/");
        int number = 0;
        if (!read_bytes(path, bytes) || slash == std::wstring::npos || !ce::read_instrument_file(bytes.data(), bytes.size(), bytes.size(), info, err) ||
            swscanf(path.c_str() + slash + 1, L"instrument_%d", &number) != 1) return false;
        wchar_t name[40];
        swprintf(name, 40, L"\\..\\samples\\instr%02d.wav", number);
        source = path.substr(0, slash) + name;
        if (!screens::read_wav_info(source).ok) return false;
        instr = info.in;
        instr.active = true;
    } else return false;
    instr.source_path = to_utf8(source);
    Project alone;
    std::vector<float> audio;
    alone.instrument[0] = instr;
    const bool sound = load_sample_audio(alone, 0, audio);
    Instance &in = *v->own.inst;
    {
        std::lock_guard<std::mutex> g(in.lock);
        int slot = 0;
        while (slot < kInstruments && in.project.instrument[slot].active) slot++;
        if (slot == kInstruments) return false;
        in.project.instrument[slot] = std::move(instr);
        v->cur_instr = slot;
        v->instr_top = slot;
        in.project_rev++;
    }
    set_screen(v, kScrLoader, -1);
    logf("project", "instance %d: imported %s%s", in.id, to_utf8(path).c_str(), sound ? "" : ", but its sample cannot be read");
    if (!sound) {
        say(v, to_utf8(path.substr(path.find_last_of(L"\\/") + 1)) + ": the file holds no sample that can be read, it stays silent.", true);
        if (silent) *silent = true;
    }
    return true;
}

std::wstring generated_name(const wchar_t *prefix)
{
    static thread_local std::mt19937 random((unsigned)GetTickCount64());
    wchar_t b[48];
    swprintf(b, 48, L"%ls-%08X", prefix, (unsigned)random());
    return b;
}

void save_recording(View *v)
{
    Recorder &r = v->own.inst->recorder;
    if (r.active() || !r.frames() || test_info().no_dialogs) return;
    wchar_t path[MAX_PATH] = {};
    std::wstring name = generated_name(L"Instrument") + L".wav";
    wcsncpy(path, name.c_str(), MAX_PATH - 1);
    OPENFILENAMEW dlg{};
    dlg.lStructSize = sizeof dlg;
    dlg.hwndOwner = v->hwnd;
    dlg.lpstrFilter = L"Wave audio (*.wav)\0*.wav\0\0";
    dlg.lpstrFile = path;
    dlg.nMaxFile = MAX_PATH;
    dlg.lpstrDefExt = L"wav";
    dlg.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetSaveFileNameW(&dlg)) return;
    if (!r.save(path)) {
        MessageBoxW(v->hwnd, L"Could not save the recording.", L"PTVST", MB_OK | MB_ICONWARNING);
        return;
    }
    if (!import_file(v, path))
        MessageBoxW(v->hwnd, L"The recording was saved. No free instrument slot was available.", L"PTVST", MB_OK | MB_ICONWARNING);
}

void toggle_recording(View *v)
{
    Recorder &r = v->own.inst->recorder;
    if (r.active()) r.stop();
    else if (!r.start(v->own.inst->sample_rate) && !test_info().no_dialogs)
        MessageBoxW(v->hwnd, L"Could not allocate the recording buffer.", L"PTVST", MB_OK | MB_ICONWARNING);
    redraw(v);
}

bool save_project(View *v, bool choose, bool export_only);
void end_name(View *v, bool keep);

bool project_changed(View *v)
{
    std::lock_guard<std::mutex> g(v->own.inst->lock);
    return project_image(v->own.inst->project) != v->own.inst->saved;
}

// Before the project goes away. False: the user wants to keep it, or saving did not work.
bool confirm_lost(View *v)
{
    end_name(v, true);
    if (!project_changed(v)) return true;
    release_keys(v);
    PtvstTestInfo &ti = test_info();
    ti.asked++;
    int answer = ti.ask_answer ? ti.ask_answer : IDNO;
    if (!ti.no_dialogs) {
        std::wstring name;
        { std::lock_guard<std::mutex> g(v->own.inst->lock); name = from_utf8(v->own.inst->project.name); }
        answer = MessageBoxW(v->hwnd, (L"Save the changes to \"" + name + L"\"?\n\nWithout saving they are lost.").c_str(),
                             L"PTVST", MB_YESNOCANCEL | MB_ICONWARNING);
    }
    if (answer == IDYES) return save_project(v, false, false);
    return answer == IDNO;
}

// Another project comes: it does not go on playing where the old one was. A DAW keeps its own transport.
void stop_for_project(View *v)
{
    Instance &in = *v->own.inst;
    v->keep_cursor = in.transport.playing.load() && in.local_play.load();
    in.local_play = false;
}

void new_project(View *v)
{
    if (!confirm_lost(v)) return;
    stop_for_project(v);
    Instance &in = *v->own.inst;
    {
        std::lock_guard<std::mutex> g(in.lock);
        in.project.clear();
        v->late.clear();
        v->undo.clear(); v->redo.clear(); v->selecting = false; v->sg = song::State{};
        in.project.name = to_utf8(generated_name(L"Tracker"));
        in.pattern_length = in.project.pat.length();
        in.saved = project_image(in.project);
        in.project_rev++;
    }
    v->cur_row = v->cur_track = v->first_track = v->song_row = v->song_top = 0;
    set_screen(v, kScrPattern, -1);
}

// A message in the status bar, also in the log.
void say(View *v, const std::string &what, bool bad)
{
    v->notice = what;
    for (char &c : v->notice) if (c == '\n') c = ' ';
    v->notice_bad = bad;
    v->notice_at = GetTickCount();
    snprintf(test_info().notice, sizeof test_info().notice, "%s", what.c_str());
    logf("project", "instance %d: %s%s", v->own.inst->id, bad ? "failed: " : "", v->notice.c_str());
    redraw(v);
}

// The same with a window the user has to close.
void tell(View *v, bool ok, const std::string &what)
{
    say(v, what, !ok);
    if (!test_info().no_dialogs) MessageBoxW(v->hwnd, from_utf8(what).c_str(), L"PTVST", MB_OK | (ok ? MB_ICONINFORMATION : MB_ICONWARNING));
}

// Where a save dialog starts: the Tracker's card while it is open as a drive, next to the project, else Documents
std::wstring start_folder(const std::wstring &project)
{
    if (wchar_t d = link::status().drive) {
        const std::wstring card = std::wstring(1, d) + L":\\Projects";
        if (GetFileAttributesW(card.c_str()) != INVALID_FILE_ATTRIBUTES) return card;
    }
    const size_t slash = project.find_last_of(L"\\/");
    if (slash != std::wstring::npos) return project.substr(0, slash);
    wchar_t docs[MAX_PATH];
    return SHGetFolderPathW(nullptr, CSIDL_PERSONAL, nullptr, SHGFP_TYPE_CURRENT, docs) == S_OK ? docs : L"";
}

// Asks for the name of a new project folder. Empty: cancelled.
std::wstring pick_new_project(View *v, const std::string &name, const std::wstring &folder, bool export_only)
{
    PtvstTestInfo &ti = test_info();
    if (ti.no_dialogs) {
        std::wstring to = ti.save_path;
        ti.save_path[0] = 0;
        return to;
    }
    wchar_t path[MAX_PATH] = {};
    wcsncpy(path, (from_utf8(tracker_name(name.empty() ? to_utf8(generated_name(L"Tracker")) : name)) + L".mt").c_str(), MAX_PATH - 1);
    const std::wstring initial = start_folder(folder);
    OPENFILENAMEW dlg{};
    dlg.lStructSize = sizeof dlg;
    dlg.hwndOwner = v->hwnd;
    dlg.lpstrTitle = export_only ? L"Export project as MT file" : L"Save project as MT file";
    dlg.lpstrFilter = L"Tracker project (*.mt)\0*.mt\0\0";
    dlg.lpstrDefExt = L"mt";
    dlg.lpstrFile = path;
    dlg.nMaxFile = MAX_PATH;
    dlg.lpstrInitialDir = initial.empty() ? nullptr : initial.c_str();
    dlg.Flags = OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetSaveFileNameW(&dlg)) return path;
    if (DWORD code = CommDlgExtendedError()) tell(v, false, "Windows cannot show the save dialog (error " + std::to_string(code) + ").");
    return L"";
}

// True when the files are written.
bool save_project(View *v, bool choose, bool export_only)
{
    Instance &in = *v->own.inst;
    Project p;
    { std::lock_guard<std::mutex> g(in.lock); p = in.project; }
    std::wstring target = from_utf8(p.folder);
    const std::wstring before = target;
    const bool owned = !target.empty() && GetFileAttributesW((target + L"\\.ptvst-project").c_str()) != INVALID_FILE_ATTRIBUTES;
    choose = choose || !owned;
    for (;;) {
        if (choose) {
            target = pick_new_project(v, p.name, before, export_only);
            if (target.empty()) return false;
            size_t slash = target.find_last_of(L"\\/");
            if (slash == std::wstring::npos || slash + 1 == target.size()) return false;
            // "Song.mt" becomes the folder Song with project.mt and the samples in it, as the Tracker needs it.
            // A project.mt that is there already, or in an empty folder, stands for the folder it is in.
            std::wstring name = target.substr(slash + 1), parent = target.substr(0, slash);
            const size_t up = parent.find_last_of(L"\\/");
            if (!_wcsicmp(name.c_str(), L"project.mt") && up != std::wstring::npos &&
                (GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES || PathIsDirectoryEmptyW(parent.c_str()))) {
                target = parent;
                p.name = tracker_name(to_utf8(parent.substr(up + 1)));
            } else {
                if (name.size() > 3 && !_wcsicmp(name.c_str() + name.size() - 3, L".mt")) name.resize(name.size() - 3);
                p.name = tracker_name(to_utf8(name));
                target = parent + L"\\" + from_utf8(p.name);
            }
        }
        std::string err;
        HCURSOR old = SetCursor(LoadCursorW(nullptr, (LPCWSTR)IDC_WAIT));
        bool ok = save_project_folder(target, p, err);
        SetCursor(old);
        if (ok) break;
        tell(v, false, "Not saved: " + err);
        if (!choose || test_info().no_dialogs) return false;      // else: another name
    }
    if (!export_only) {
        p.folder = to_utf8(target);
        for (Instrument &i : p.instrument) i.source_path.clear();
        std::lock_guard<std::mutex> g(in.lock);
        in.project = std::move(p);
        in.saved = project_image(in.project);
        in.project_rev++;
    }
    if (export_only) tell(v, true, "Project exported to:\n" + to_utf8(target) + "\\project.mt");
    else say(v, "Saved: " + to_utf8(target) + "\\project.mt", false);
    redraw(v);
    return true;
}

std::wstring pick_folder(View *v, bool *test, const wchar_t *title);

// Samples or stems, always into a new folder: nothing is in the way there and nothing gets mixed up.
void save_audio(View *v, const wchar_t *title, const char *kind, bool (*write)(const std::wstring &, const Project &, std::string &))
{
    bool test = false;
    std::wstring dir = pick_folder(v, &test, title);
    if (dir.empty()) return;
    Project p;
    { std::lock_guard<std::mutex> g(v->own.inst->lock); p = v->own.inst->project; }
    const std::wstring base = dir + (dir.back() == L'\\' ? L"" : L"\\") + from_utf8(tracker_name(p.name) + " " + kind);
    std::wstring to = base;
    for (int n = 2; !CreateDirectoryW(to.c_str(), nullptr); n++) {
        if (GetLastError() != ERROR_ALREADY_EXISTS || n > 999) { tell(v, false, "Cannot create a folder in:\n" + to_utf8(dir)); return; }
        to = base + L" " + std::to_wstring(n);
    }
    std::string err;
    HCURSOR old = SetCursor(LoadCursorW(nullptr, (LPCWSTR)IDC_WAIT));
    bool ok = write(to, p, err);
    SetCursor(old);
    if (!ok) RemoveDirectoryW(to.c_str());       // only when it stayed empty
    tell(v, ok, ok ? "Exported to:\n" + to_utf8(to) : "Not exported: " + err);
}

void save_samples(View *v) { save_audio(v, L"Samples as WAV: where to put the new folder", "samples", export_samples); }
void save_instruments(View *v) { save_audio(v, L"Instruments as PTI: where to put the new folder", "instruments", export_instruments); }

void save_mixdown(View *v)
{
    PtvstTestInfo &ti = test_info();
    Project p;
    { std::lock_guard<std::mutex> g(v->own.inst->lock); p = v->own.inst->project; }
    wchar_t path[MAX_PATH] = {};
    if (ti.no_dialogs) {
        wcsncpy(path, ti.save_path, MAX_PATH - 1);
        ti.save_path[0] = 0;
    } else {
        wcsncpy(path, (from_utf8(tracker_name(p.name)) + L".wav").c_str(), MAX_PATH - 1);
        const std::wstring initial = start_folder(from_utf8(p.folder));
        OPENFILENAMEW dlg{};
        dlg.lStructSize = sizeof dlg;
        dlg.hwndOwner = v->hwnd;
        dlg.lpstrTitle = L"Song mixdown as WAV file";
        dlg.lpstrFilter = L"WAV file (*.wav)\0*.wav\0\0";
        dlg.lpstrDefExt = L"wav";
        dlg.lpstrFile = path;
        dlg.nMaxFile = MAX_PATH;
        dlg.lpstrInitialDir = initial.empty() ? nullptr : initial.c_str();
        dlg.Flags = OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_OVERWRITEPROMPT;
        if (!GetSaveFileNameW(&dlg)) {
            if (DWORD code = CommDlgExtendedError()) tell(v, false, "Windows cannot show the save dialog (error " + std::to_string(code) + ").");
            return;
        }
    }
    if (!path[0]) return;
    std::string err;
    float peak = 0;
    double seconds = 0;
    HCURSOR old = SetCursor(LoadCursorW(nullptr, (LPCWSTR)IDC_WAIT));
    const bool ok = export_mixdown(path, p, err, peak, seconds);
    SetCursor(old);
    if (!ok) { tell(v, false, "No mixdown: " + err); return; }
    char b[160];
    snprintf(b, sizeof b, "Mixdown, %d:%02d minutes", (int)seconds / 60, (int)seconds % 60);
    std::string what = std::string(b) + ", saved to:\n" + to_utf8(path);
    if (peak > 1) {
        snprintf(b, sizeof b, "\n\nThe loudest parts are %.1f dB too loud and distort. Lower the tracks in the Mixer (F6).", 20 * std::log10(peak));
        what += b;
    }
    tell(v, true, what);
}
void save_stems(View *v) { save_audio(v, L"Basic WAV stems: where to put the new folder", "stems", export_stems); }
void adjust_param(View *v, int delta)
{
    if (!delta || v->screen != kScrParams || v->params_col == 7) return;
    Instance &in = *v->own.inst;
    {
        std::lock_guard<std::mutex> g(in.lock);
        Instrument &i = in.project.instrument[v->cur_instr];
        if (!i.active) return;
        auto limit = [](int x, int lo, int hi) { return x < lo ? lo : x > hi ? hi : x; };
        if (!v->params_page) {
            switch (v->params_col) {
            case 0: i.volume = (uint8_t)limit(i.volume + delta, 0, 100); break;
            case 1: i.panning = (int16_t)limit(i.panning + delta, 0, 100); break;
            case 2: i.tune = (int8_t)limit(i.tune + delta, -24, 24); break;
            case 3: i.fine_tune = (int8_t)limit(i.fine_tune + delta, -100, 100); break;
            case 4: {
                int mode = i.filter_enable ? (int)i.filter_type + 1 : 0;
                mode = limit(mode + (delta > 0 ? -1 : 1), 0, 3);
                i.filter_enable = mode != 0; i.filter_type = mode ? (uint8_t)(mode-1) : 0;
                break;
            }
            case 5: i.cutoff = limit((int)(i.cutoff * 100 + 0.5f) + delta, 0, 100) / 100.0f; break;
            case 6: i.resonance = limit((int)(i.resonance * 100 / ce::kResonanceMax + 0.5f) + delta, 0, 100) * ce::kResonanceMax / 100; break;
            }
        } else {
            switch (v->params_col) {
            case 0: i.overdrive = (uint8_t)limit(i.overdrive + delta, 0, 100); break;
            case 1: i.bit_depth = (uint8_t)limit(i.bit_depth + delta, 4, 16); break;
            case 2: i.reverb_send = (uint8_t)limit(i.reverb_send + delta, 0, 100); break;
            case 3: i.delay_send = (uint8_t)limit(i.delay_send + delta, 0, 100); break;
            default: return;
            }
        }
        i.edited = true;
        in.project_rev++;
    }
    redraw(v);
}

void select_filter_mode(View *v, int mode)
{
    if (mode < 0 || mode > 3) return;
    Instance &in = *v->own.inst;
    {
        std::lock_guard<std::mutex> g(in.lock);
        Instrument &i = in.project.instrument[v->cur_instr];
        if (!i.active) return;
        i.filter_enable = mode != 0;
        i.filter_type = mode ? (uint8_t)(mode - 1) : 0;
        i.edited = true;
        in.project_rev++;
    }
    redraw(v);
}

// Double-clicking a parameter bar puts it at the centre of its range.
void center_param(View *v)
{
    Instance &in = *v->own.inst;
    {
        std::lock_guard<std::mutex> g(in.lock);
        Instrument &i = in.project.instrument[v->cur_instr];
        if (!i.active) return;
        if (!v->params_page) {
            switch (v->params_col) {
            case 0: i.volume = 50; break;
            case 1: i.panning = 50; break;
            case 2: i.tune = 0; break;
            case 3: i.fine_tune = 0; break;
            case 5: i.cutoff = 0.5f; break;
            case 6: i.resonance = ce::kResonanceMax * 0.5f; break;
            default: return;
            }
        } else {
            switch (v->params_col) {
            case 0: i.overdrive = 50; break;
            case 1: i.bit_depth = 10; break;
            case 2: i.reverb_send = 50; break;
            case 3: i.delay_send = 50; break;
            default: return;
            }
        }
        i.edited = true;
        in.project_rev++;
    }
    redraw(v);
}

// Edited samples are new files next to the settings. The file an instrument came from is never written to.
std::wstring edited_sample_path(const std::string &name)
{
    std::wstring dir = settings_path();
    size_t slash = dir.find_last_of(L'\\');
    if (slash == std::wstring::npos) return L"";
    dir = dir.substr(0, slash) + L"\\samples";
    CreateDirectoryW(dir.c_str(), nullptr);
    std::wstring base;
    for (wchar_t c : from_utf8(name).substr(0, 24)) base += c < 32 || wcschr(L"\\/:*?\"<>|.", c) ? L'_' : c;
    return dir + L"\\" + generated_name(base.empty() ? L"Sample" : base.c_str()) + L".wav";
}

// The instrument gets another sample file. points: new start, loop, end and slice points follow from it.
template <class F> void replace_sample(View *v, const std::wstring &path, F points)
{
    Instance &in = *v->own.inst;
    std::lock_guard<std::mutex> g(in.lock);
    Instrument &i = in.project.instrument[v->cur_instr];
    if (v->sample_undo.size() == 32) v->sample_undo.erase(v->sample_undo.begin());
    v->sample_undo.push_back({v->cur_instr, i, to_utf8(path)});
    points(i);
    i.source_path = to_utf8(path);
    i.edited = i.playback_edited = true;
    in.project_rev++;
}

bool run_effect(View *v)
{
    tools::SampleView &s = v->sample;
    if (s.has_result) return true;
    HCURSOR old = SetCursor(LoadCursorW(nullptr, (LPCWSTR)IDC_WAIT));
    std::string err;
    s.has_result = edit::process(s.clip, s.from, s.to, (edit::Effect)s.effect, s.value[s.effect], s.result, err);
    SetCursor(old);
    s.note = err;
    ++s.serial;
    return s.has_result;
}

void apply_effect(View *v)
{
    tools::SampleView &s = v->sample;
    stop_preview(v);
    if (!s.frames()) return;
    const edit::Effect effect = (edit::Effect)s.effect;
    if (!run_effect(v)) return;
    std::string name;
    {
        std::lock_guard<std::mutex> g(v->own.inst->lock);
        name = v->own.inst->project.instrument[v->cur_instr].sample;
    }
    std::wstring path = edited_sample_path(name);
    if (path.empty() || !edit::write_wav(path, s.result.clip)) { s.note = "Could not write the new sample file."; return; }
    const size_t before = s.frames(), after = s.result.clip.frames();
    replace_sample(v, path, [&](Instrument &i) {
        if (before < 2 || after < 2 || (before == after && effect != edit::Crop)) return;
        auto move = [&](uint16_t &point) {
            size_t frame = point == 65535 ? before : (size_t)((double)point*(double)(before-1)/65535 + 0.5);
            frame = edit::map_frame(effect, s.from, s.to, s.result, frame);
            point = (uint16_t)std::min<uint64_t>(65535, frame >= after ? 65535 : (uint64_t)((double)frame*65535/(double)(after-1) + 0.5));
        };
        for (uint16_t *q : {&i.start, &i.loop1, &i.loop2, &i.end}) move(*q);
        if (i.end <= i.start) { i.start = 0; i.end = 65535; }
        if (i.loop2 <= i.loop1) { i.loop1 = i.start; i.loop2 = i.end; }
        int kept = 0;                              // slices that were cut away fall together
        for (int k = 0; k < std::min<int>(i.slices, 48); ++k) {
            uint16_t q = i.slice_points[k]; move(q);
            if (q == 65535 || (kept && q <= i.slice_points[kept-1])) continue;
            i.slice_points[kept++] = q;
        }
        i.slices = (uint8_t)kept;
        if (i.selected_slice >= kept) i.selected_slice = 0;
    });
    // Shown right away, with the processed part selected.
    size_t from = s.result.from, to = s.result.to;
    int chosen = s.effect;
    s.show(std::move(s.result.clip));
    s.from = from; s.to = to; s.effect = chosen; s.can_undo = true;
    s.note = std::string(edit::kEffectInfo[chosen].name) + " applied.";
    v->sample_key = std::to_string(v->cur_instr) + "+|" + to_utf8(path) + "|";
    v->tool_focus = 0;
    logf("editor", "instance %d: %s on instrument %d, %zu -> %zu frames", v->own.inst->id, edit::kEffectInfo[chosen].name, v->cur_instr+1, before, after);
}

void undo_sample(View *v)
{
    Instance &in = *v->own.inst;
    {
        std::lock_guard<std::mutex> g(in.lock);
        View::SampleUndo *u = last_change(v, in.project);
        if (!u) return;
        Instrument &i = in.project.instrument[v->cur_instr];
        const Instrument &b = u->before;
        if (!b.active || u->whole) i = b;          // Load WAV into an empty slot, or an instrument pasted

        i.source_path = b.source_path;             // volume, envelopes and so on keep later changes
        i.start = b.start; i.loop1 = b.loop1; i.loop2 = b.loop2; i.end = b.end;
        i.slices = b.slices; i.selected_slice = b.selected_slice;
        std::copy(std::begin(b.slice_points), std::end(b.slice_points), i.slice_points);
        v->sample_undo.erase(v->sample_undo.begin() + (u - v->sample_undo.data()));
        in.project_rev++;
    }
    refresh_sample(v);
    v->sample.note = "Undone.";
}

void play_sample(View *v)
{
    tools::SampleView &s = v->sample;
    if (s.playing) { stop_preview(v); return; }
    if (!s.frames() || (s.params && !run_effect(v))) return;
    const edit::Clip &c = s.params ? s.result.clip : s.clip;
    size_t from = s.params ? s.result.from : s.from, to = s.params ? s.result.to : s.to;
    v->own.inst->audio.preview(std::make_shared<const std::vector<float>>(edit::stereo(c, from, to)));
    s.playing = true; v->preview_at = GetTickCount(); v->preview_heard = false;
}

void play_note(View *v, bool mouse)
{
    end_note(v);
    int pitch = ce::kOriginalNote + 12;            // as recorded
    {
        std::lock_guard<std::mutex> g(v->own.inst->lock);
        const Instrument &i = v->own.inst->project.instrument[v->cur_instr];
        if (!i.active) return;
        if (i.play_mode == 5) pitch = 24 + 12 + i.selected_slice;
    }
    v->own.inst->sync_audio();
    v->note_pitch = pitch;
    v->own.inst->queue_key({pitch, 0, 300, true, v->cur_instr});
    v->note_on = true;
    v->note_until = mouse ? 0 : (GetTickCount() + 1000) | 1;
    if (mouse) SetCapture(v->hwnd);
}

void load_sample(View *v)
{
    if (test_info().no_dialogs) return;
    wchar_t path[MAX_PATH] = {};
    OPENFILENAMEW dlg{};
    dlg.lStructSize = sizeof dlg;
    dlg.hwndOwner = v->hwnd;
    dlg.lpstrFilter = L"Wave audio (*.wav)\0*.wav\0\0";
    dlg.lpstrFile = path;
    dlg.nMaxFile = MAX_PATH;
    dlg.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&dlg)) return;
    Project p;
    p.instrument[0].active = true; p.instrument[0].source_path = to_utf8(path);
    edit::Clip c;
    if (!edit::load_clip(p, 0, c)) { v->sample.note = "This WAV file cannot be used."; return; }
    stop_preview(v);
    replace_sample(v, path, [](Instrument &i) {
        if (!i.active) i = wav_instrument();
        i.start = i.loop1 = 0; i.loop2 = i.end = 65535; i.slices = 0; i.selected_slice = 0;
    });
    refresh_sample(v);
}

void export_sample(View *v)
{
    if (test_info().no_dialogs || !v->sample.frames()) return;
    wchar_t path[MAX_PATH] = L"sample.wav";
    OPENFILENAMEW dlg{};
    dlg.lStructSize = sizeof dlg;
    dlg.hwndOwner = v->hwnd;
    dlg.lpstrFilter = L"Wave audio (*.wav)\0*.wav\0\0";
    dlg.lpstrFile = path;
    dlg.nMaxFile = MAX_PATH;
    dlg.lpstrDefExt = L"wav";
    dlg.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetSaveFileNameW(&dlg)) return;
    v->sample.note = edit::write_wav(path, v->sample.clip) ? "Sample exported." : "Could not write the file.";
}

// A value from the mouse, the wheel or Up/Down (relative)
void sample_value(View *v, const tools::Field &f, int value, bool relative)
{
    tools::SampleView &s = v->sample;
    s.note.clear();
    const long long step = std::max<long long>(1, (long long)(s.shown()/600));
    if (f.kind == tools::SeWave || f.kind == tools::SeZoom || f.kind == tools::PbZoom || f.kind == tools::PbWave) {
        if (!relative || !s.frames()) return;
        double mid = s.left + (double)s.shown()/2;
        if (v->screen == kScrSample) mid = (double)s.from;
        s.set_zoom(s.zoom*std::pow(1.25, value), mid, 0.5);
        return;
    }
    switch (f.kind) {
    case tools::SeStart: if (relative) { tools::move_selection(s, 0, (long long)s.from + value*step); s.follow(s.from); } return;
    case tools::SeEnd: if (relative) { tools::move_selection(s, 1, (long long)s.to + value*step); s.follow(s.to); } return;
    case tools::SeSelect:
    case tools::SeEffect: s.effect = std::clamp(f.kind == tools::SeSelect || relative ? s.effect-(relative ? value : 0) : value, 0, edit::kEffects-1); return;
    case tools::SeParam: {
        const edit::Param &p = edit::kEffectInfo[s.effect].param[f.index];
        float now = edit::param_at(p, std::clamp(relative ? f.value+value : value, f.lo, f.hi));
        if (now == s.value[s.effect][f.index]) return;
        stop_preview(v);
        s.value[s.effect][f.index] = now;
        s.has_result = false; ++s.serial;
        return;
    }
    default: break;
    }
    if (f.kind < tools::PbWave || f.style == tools::Wave || f.kind == tools::PbMore || f.kind == tools::PbPreview) return;
    std::lock_guard<std::mutex> g(v->own.inst->lock);
    if (tools::playback_set(v->own.inst->project.instrument[v->cur_instr], s, f, value, relative)) v->own.inst->project_rev++;
}

// A click on a label or Enter
void sample_action(View *v, tools::Kind k, bool mouse)
{
    tools::SampleView &s = v->sample;
    switch (k) {
    case tools::SeMore:
        if (s.params) s.param_page = (s.param_page+1) % ((edit::kEffectInfo[s.effect].params+3)/4);
        else s.page ^= 1;
        break;
    case tools::SeUndo: stop_preview(v); undo_sample(v); break;
    case tools::SePreview: play_sample(v); break;
    case tools::SeSelect: {
        if (!s.frames()) break;
        if (!edit::kEffectInfo[s.effect].params) { s.has_result = false; apply_effect(v); break; }
        stop_preview(v);
        float *values = s.value[s.effect];
        float tempo;
        { std::lock_guard<std::mutex> g(v->own.inst->lock); tempo = v->own.inst->project.tempo; }
        edit::default_params((edit::Effect)s.effect, values, tempo, (double)(s.to-s.from)/44100);
        s.params = true; s.has_result = false; s.param_page = 0; s.note.clear(); ++s.serial;
        v->tool_focus = 0;
        break;
    }
    case tools::SeBack:
        stop_preview(v);
        s.params = s.has_result = false; s.result = edit::Result{}; s.note.clear(); ++s.serial;
        v->tool_focus = 0;
        break;
    case tools::SeApply: apply_effect(v); break;
    case tools::SeLoad: load_sample(v); break;
    case tools::SeExport: export_sample(v); break;
    case tools::PbPreview: s.confirm = tools::SeWave; play_note(v, mouse); break;
    case tools::PbMore: s.confirm = tools::SeWave; s.slice_page ^= 1; break;
    case tools::PbAdd: case tools::PbRemove: case tools::PbEvenly: case tools::PbAuto: case tools::PbThru: {
        tools::Field f; f.kind = k; f.style = tools::Cell;
        sample_value(v, f, 0, false);
        break;
    }
    default: break;
    }
    redraw(v);
}

const tools::Field *wave_field(View *v)
{
    for (int i = 0; i < v->tools_layout.count; ++i)
        if (v->tools_layout.fields[i].style == tools::Wave) return &v->tools_layout.fields[i];
    return nullptr;
}

void wave_move(View *v, int x)
{
    const tools::Field *f = wave_field(v);
    if (!f) return;
    tools::SampleView &s = v->sample;
    size_t frame = tools::frame_at(s, f->rect, x);
    if (v->screen == kScrSample) {
        if (v->wave_drag == 3) {                   // a new selection, in either direction
            s.from = std::min(v->drag_from, frame); s.to = std::max(v->drag_from, frame);
            if (s.to == s.from) { if (s.to < s.frames()) ++s.to; else --s.from; }
        } else tools::move_selection(s, v->wave_drag-1, (long long)frame);
    } else {
        std::lock_guard<std::mutex> g(v->own.inst->lock);
        if (tools::playback_drag(v->own.inst->project.instrument[v->cur_instr], s, v->drag_point, frame)) v->own.inst->project_rev++;
    }
    redraw(v);
}

void wave_press(View *v, const tools::Field &f, int x, bool dbl)
{
    tools::SampleView &s = v->sample;
    if (!s.frames()) return;
    stop_preview(v);
    s.note.clear();
    if (v->screen == kScrSample) {
        if (dbl) { s.from = 0; s.to = s.frames(); redraw(v); return; }
        auto near_line = [&](size_t frame) {
            double at = f.rect.left + ((double)frame-s.left)*(f.rect.right-f.rect.left)/(double)s.shown();
            return std::abs(at-x) <= 6;
        };
        v->drag_from = tools::frame_at(s, f.rect, x);
        v->wave_drag = near_line(s.from) ? 1 : near_line(s.to) ? 2 : 3;
        if (v->wave_drag < 3 && !s.page) v->tool_focus = v->wave_drag-1;
        if (v->wave_drag == 3) { redraw(v); SetCapture(v->hwnd); return; }   // a plain click changes nothing
    } else {
        {
            std::lock_guard<std::mutex> g(v->own.inst->lock);
            v->drag_point = tools::playback_point_at(v->own.inst->project.instrument[v->cur_instr], s, f.rect, x);
        }
        for (int i = 0; i < v->tools_layout.count; ++i) if (v->tools_layout.fields[i].kind == v->drag_point) v->tool_focus = i;
        v->wave_drag = 1;
    }
    SetCapture(v->hwnd);
    if (v->screen == kScrPlayback) wave_move(v, x);
    redraw(v);
}

void wave_zoom(View *v, const tools::Field &f, int notches, int x)
{
    tools::SampleView &s = v->sample;
    if (!s.frames()) return;
    double place = std::clamp((double)(x-f.rect.left)/std::max(1L, f.rect.right-f.rect.left), 0.0, 1.0);
    s.set_zoom(s.zoom*std::pow(1.25, notches), s.left + place*(double)s.shown(), place);
    redraw(v);
}

void sample_timer(View *v)
{
    if (v->note_until && (int)(GetTickCount()-v->note_until) >= 0) end_note(v);
    if (is_sample(v) && v->own.inst->project_rev != v->sample_rev) refresh_sample(v);
    v->own.inst->editor_part = v->screen == kScrSample && v->sample.frames() ? (long long)v->sample.from << 32 | (long long)v->sample.to : -1;
    if (!is_sample(v)) return;
    tools::SampleView &s = v->sample;
    if (const long long live = v->own.inst->audio.live_position(v->cur_instr); live != s.live_at) { s.live_at = live; redraw(v); }
    test_info().marker = (int)s.live_at;
    if (!s.playing) return;
    long long at = v->own.inst->audio.preview_position();
    if (at >= 0) v->preview_heard = true;
    if (at < 0 && (v->preview_heard || GetTickCount()-v->preview_at > 1000)) { s.playing = false; s.play_at = -1; }
    else s.play_at = at < 0 ? -1 : at + (long long)(s.params ? s.result.from : s.from);
    redraw(v);
}

// Keys of the screens other than the pattern. False when the key does nothing here.
void tool_apply(View *v, int n, int value, bool relative = false)
{
    if (n < 0 || n >= v->tools_layout.count) return;
    Instance &in = *v->own.inst;
    const tools::Field f = v->tools_layout.fields[n];
    if (tools::is_sample_kind(f.kind)) sample_value(v, f, value, relative);
    else {
        std::lock_guard<std::mutex> g(in.lock);
        if (relative ? tools::adjust(in.project, v->cur_instr, v->tool_sel, f, value)
                     : tools::set(in.project, v->cur_instr, v->tool_sel, f, value)) in.project_rev++;
    }
    redraw(v);
    UpdateWindow(v->hwnd);       // the next wheel notch starts from the new value
}

void tool_mouse_value(View *v, int x, int y)
{
    int value = 0;
    if (v->tool_focus >= 0 && v->tool_focus < v->tools_layout.count &&
        tools::value_at(v->tools_layout.fields[v->tool_focus], x, y, value)) tool_apply(v, v->tool_focus, value);
}
// ---- Song (song_screen.h), after fSongEdit.cpp ----
void begin_name(View *v, bool shown = false);
bool running(const Instance &in)
{
    return in.local_play.load() || (in.transport.host_playing.load() && !in.host_mute.load());
}
bool tempo_external(const Instance &in) { return in.host_tempo.load() > 0 || in.sync_tempo.load() > 0; }

song::Playing song_playing(const Instance &in)
{
    song::Playing p;
    if (!in.transport.playing.load() || !running(in)) return p;
    int mode = in.song_mode.load();
    p.mode = in.audio.only_track.load() >= 0 ? song::Playing::Track : mode == 1 ? song::Playing::Song : song::Playing::Loop;
    p.track = in.audio.only_track.load();
    p.slot = mode > 1 ? mode - 2 : in.transport.song_row.load();
    p.row = in.transport.row.load();
    return p;
}

// Plays the song from entry slot (mode 1) or that entry again and again (mode 2 + slot), or one track of it once.
void start_song(View *v, int mode, int slot, int only = -1)
{
    Instance &in = *v->own.inst;
    long long start = 0;
    int length = 1;
    {
        std::lock_guard<std::mutex> g(in.lock);
        Project &p = in.project;
        if (p.song.empty()) return;
        slot = std::clamp(slot, 0, (int)p.song.size() - 1);
        if (p.song[slot] != p.pattern) {
            p.select_pattern(p.song[slot]);
            in.pattern_length = p.pat.length();
            in.project_rev++;
        }
        length = p.pat.length();
        for (int i = 0; i < slot; i++) {
            const Pattern *q = song::find_pattern(p, p.song[i]);
            start += q ? q->length() : Pattern().length();
        }
    }
    in.sync_audio();                         // the position counts on the song as it is now
    v->sg.follow = true;
    v->follow_slot = -1;
    in.song_mode = mode;
    if (in.transport.host_playing.load()) {  // a host keeps its position
        in.audio.only_track = -1;
        in.host_mute = false;
    } else {
        in.audio.only_track = only;
        in.local_stop_step = only >= 0 ? start + length : -1;
        in.local_start_step = start;
        in.local_start_serial++;
        in.local_play = true;
    }
    redraw(v);
}

void toggle_play(View *v)
{
    Instance &in = *v->own.inst;
    if (running(in)) {
        int row = in.transport.row.load(), slot = in.transport.song_row.load();
        if (row >= 0) v->cur_row = row;
        if (slot >= 0 && song_follows(v)) v->song_row = v->sg.from_row = slot;
        if (in.transport.host_playing.load()) in.host_mute = true;
        else in.local_play = false;
    } else if (in.transport.host_playing.load()) {
        in.host_mute = false;
    } else if (v->screen == kScrSong) {
        start_song(v, 1, v->song_row);
    } else {
        if (v->screen == kScrPattern) in.song_mode = 0;
        in.audio.only_track = -1;
        in.local_stop_step = -1;
        in.local_start_step = 0;
        in.local_start_serial++;
        in.local_play = true;
    }
    redraw(v);
}

// The title bar shows the pattern of the entry chosen on the song screen; it is the one F1 opens.
void song_show(View *v)
{
    Instance &in = *v->own.inst;
    if (v->screen != kScrSong || (running(in) && !in.song_mode.load())) return;      // that would change what plays
    {
        std::lock_guard<std::mutex> g(in.lock);
        Project &p = in.project;
        if (v->song_row < (int)p.song.size() && p.song[v->song_row] != p.pattern) {
            p.select_pattern(p.song[v->song_row]);
            in.pattern_length = p.pat.length();
            in.project_rev++;
            v->selecting = false;
        }
    }
    redraw(v);
}

// The first button: plays the pattern chosen; while playing it switches between the loop and the song.
void song_play_pattern(View *v, bool shift)
{
    Instance &in = *v->own.inst;
    song::Selection sel = v->sg.selection(v->song_row);
    if (!running(in)) {
        bool track = shift && in.rec && v->sg.place == song::kGrid && sel.tracks == 1 && sel.rows == 1;
        start_song(v, 2 + v->song_row, v->song_row, track ? sel.track : -1);
    } else if (in.audio.only_track.load() >= 0) {
        toggle_play(v);
    } else if (in.song_mode.load() == 1) {
        int slot = in.transport.song_row.load();
        in.song_mode = 2 + (slot >= 0 ? slot : v->song_row);
    } else if (in.song_mode.load() > 1) {
        in.song_mode = 1;
    } else start_song(v, 1, v->song_row);    // the pattern playing is not in the song
    redraw(v);
}

// Once a timer tick: the pattern shown and the entry chosen follow the song, a stop brings back the mode of the screen.
void song_timer(View *v)
{
    Instance &in = *v->own.inst;
    if (v->sg.taps && GetTickCount() - v->sg.tap_at >= 1000u * (v->sg.taps + 1)) { v->sg.taps = 0; redraw(v); }
    if (!running(in)) {
        v->follow_slot = -1;
        if (in.transport.playing.load()) return;
        in.audio.only_track = -1;
        int mode = in.song_mode.load();
        in.song_mode = v->screen == kScrSong ? 1 : v->screen == kScrPattern ? 0 : mode ? 1 : 0;
        return;
    }
    int slot = in.transport.song_row.load();
    if (!in.transport.playing.load() || !in.song_mode.load() || slot < 0 || slot == v->follow_slot) return;
    v->follow_slot = slot;
    {
        std::lock_guard<std::mutex> g(in.lock);
        Project &p = in.project;
        if (slot >= (int)p.song.size()) return;
        if (song_follows(v)) v->song_row = v->sg.from_row = slot;
        const int show = v->screen == kScrSong ? std::min(v->song_row, (int)p.song.size() - 1) : slot;
        if (p.song[show] != p.pattern) {
            p.select_pattern(p.song[show]);
            in.pattern_length = p.pat.length();
            in.project_rev++;
            v->selecting = false;
        }
    }
    redraw(v);
}

// The song screen opens while a pattern plays: it becomes the loop of its entry.
void song_enter(View *v)
{
    Instance &in = *v->own.inst;
    std::lock_guard<std::mutex> g(in.lock);
    const Project &p = in.project;
    const int n = (int)p.song.size();
    v->sg.follow = true;
    v->sg.hint.clear();
    v->song_row = std::clamp(v->song_row, 0, std::max(0, n - 1));
    if (v->sg.place == song::kGrid) v->sg.place = song::kList;
    if (!running(in) || in.song_mode.load() == 0)   // the entry of the pattern worked on
        for (int k = 0; k < n; k++) {
            int i = (v->song_row + k) % n;
            if (p.song[i] != p.pattern) continue;
            v->song_row = i;
            if (running(in)) in.song_mode = 2 + i;
            break;
        }
    v->sg.from_row = v->song_row;
}

void set_tempo(View *v, double bpm);
double current_tempo(View *v);

void song_tempo(View *v, double by)          // whole steps also drop the digit after the point
{
    if (tempo_external(*v->own.inst)) return;
    v->sg.taps = 0;
    double bpm = current_tempo(v);
    if (by == std::floor(by)) bpm = std::floor(bpm + 0.001);
    set_tempo(v, std::clamp(bpm + by, 40.0, 800.0));
}

void song_tap(View *v)
{
    song::State &g = v->sg;
    DWORD now = GetTickCount();
    if (!g.taps) { g.taps = 1; g.tap_at = now; }
    else if (++g.taps >= 4) {
        double bpm = 180000.0 / std::max<DWORD>(1, now - g.tap_at);
        if (bpm >= 40 && bpm <= 800 && !tempo_external(*v->own.inst)) set_tempo(v, bpm);
        g.taps = 0;
    }
    redraw(v);
}

void song_move(View *v, int by)
{
    Instance &in = *v->own.inst;
    v->sg.follow = false;
    std::lock_guard<std::mutex> g(in.lock);
    v->song_row = std::clamp(v->song_row + by, 0, std::max(0, (int)in.project.song.size() - 1));
    v->sg.from_row = v->song_row;
}

void song_change_pattern(View *v, int by)
{
    Instance &in = *v->own.inst;
    v->sg.follow = false;
    std::lock_guard<std::mutex> g(in.lock);
    Project &p = in.project;
    if (v->song_row >= (int)p.song.size()) return;
    const int number = std::clamp(p.song[v->song_row] + by, 1, kMaxPattern);
    if (number == p.song[v->song_row]) return;
    song::remember(p, v->sg, v->song_row, true);
    p.song[v->song_row] = (uint8_t)number;
    if (v->follow_slot == v->song_row) v->follow_slot = -1;      // it plays: show the new one
    v->sg.place = song::kList;
    in.project_rev++;
}

void song_add(View *v, bool empty)
{
    Instance &in = *v->own.inst;
    v->sg.follow = false;
    std::lock_guard<std::mutex> g(in.lock);
    Project &p = in.project;
    const int n = (int)p.song.size(), at = v->song_row;
    int number = empty ? song::empty_pattern(p) : at < n ? p.song[at] : p.pattern;
    if (n >= song::kMaxSong || !number) return;
    song::remember(p, v->sg, at);
    p.song_off.resize(n, 0);
    p.song_off.insert(p.song_off.begin() + std::min(n, at + 1), empty ? 0u : p.mask_at(at));
    p.song.insert(p.song.begin() + std::min(n, at + 1), (uint8_t)number);
    if (n) v->song_row = at + 1;
    v->sg.from_row = v->song_row;
    v->sg.place = song::kList;
    if (in.song_mode.load() - 2 > at) in.song_mode++;            // the loop stays with its entry
    in.project_rev++;
}

void song_remove(View *v)
{
    Instance &in = *v->own.inst;
    v->sg.follow = false;
    std::lock_guard<std::mutex> g(in.lock);
    Project &p = in.project;
    const int n = (int)p.song.size(), at = v->song_row;
    if (n < 2 || at >= n) return;
    song::remember(p, v->sg, at);
    p.song.erase(p.song.begin() + at);
    if (at < (int)p.song_off.size()) p.song_off.erase(p.song_off.begin() + at);
    if (int loop = in.song_mode.load() - 2; loop > at || loop == n - 1) in.song_mode = 1 + loop;
    v->song_row = v->sg.from_row = std::max(0, at - 1);
    v->sg.place = song::kList;
    v->follow_slot = -1;
    in.project_rev++;
}

// Copy, Paste, Undo and Delete
void song_edit(View *v, int act)
{
    Instance &in = *v->own.inst;
    song::State &g = v->sg;
    if (act == aDelete) {
        if (g.place == song::kList) { song_remove(v); redraw(v); return; }
        if (g.place == song::kTempo) { if (!tempo_external(in)) set_tempo(v, 130); return; }
    }
    if (act == aUndo || act == -1) {         // back and forth, also without REC
        bool done;
        {
            std::lock_guard<std::mutex> lock(in.lock);
            Project &p = in.project;
            const std::vector<uint8_t> old = p.song;
            const int was = v->song_row;
            done = song::undo(p, g, v->song_row, act == -1);
            const int n = (int)p.song.size(), by = n - (int)old.size();
            v->song_row = std::clamp(v->song_row, 0, std::max(0, n - 1));
            if (v->song_row != was || by) g.from_row = v->song_row;          // notes back: the selection stays
            if (int loop = in.song_mode.load() - 2; loop >= 0 && by) {      // the loop stays with its entry
                int d = 0;
                while (d < n && d < (int)old.size() && p.song[d] == old[d]) d++;
                if (loop >= d) in.song_mode = 2 + std::clamp(loop + by, 0, std::max(0, n - 1));
            }
            in.pattern_length = p.pat.length();
            if (done) in.project_rev++;
        }
        if (done) { g.follow = false; v->follow_slot = -1; g.hint.clear(); }
        else g.hint = act == aUndo ? "Nothing to undo" : "Nothing to redo";
        song_show(v);
        redraw(v);
        return;
    }
    if (!in.rec && act != aCopy) {           // these change the notes of the pattern
        g.hint = "This changes the notes of the pattern: press Esc (REC) first";
        redraw(v);
        return;
    }
    {
        std::lock_guard<std::mutex> lock(in.lock);
        Project &p = in.project;
        if (g.place == song::kList) {        // the whole pattern
            g.track = p.trackCount - 1; g.from_track = 0; g.from_row = v->song_row;
        }
        if (act == aCopy && g.place != song::kTempo) { g.clip = g.selection(v->song_row); g.copied = true; }
        else if (act == aPaste && g.place != song::kTempo) song::copy_blocks(p, g, v->song_row);
        else if (act == aDelete) song::clear_blocks(p, g, v->song_row);
        in.pattern_length = p.pat.length();
        if (act != aCopy) in.project_rev++;
    }
    redraw(v);
}

void song_button(View *v, int i, bool shift)
{
    switch (i) {
    case 0: song_play_pattern(v, shift); break;
    case 1: toggle_play(v); break;
    case 2: song_edit(v, aUndo); break;
    case 3: song_add(v, shift); break;
    case 4: song_remove(v); break;
    case 5: case 6: song_change_pattern(v, (i == 5 ? -1 : 1) * (shift ? 10 : 1)); break;
    case 7: if (v->sg.place == song::kTempo) song_tap(v); else v->sg.place = song::kTempo; break;
    }
    redraw(v);
}

// Arrows in the blocks. Shift extends the selection, without it the walk goes on from its lower right corner.
void song_walk(View *v, int dt, int dr, bool shift)
{
    Instance &in = *v->own.inst;
    song::State &g = v->sg;
    g.follow = false;
    std::lock_guard<std::mutex> lock(in.lock);
    if (!shift) { g.track = std::max(g.track, g.from_track); v->song_row = std::max(v->song_row, g.from_row); }
    g.track = std::clamp(g.track + dt, 0, in.project.trackCount - 1);
    v->song_row = std::clamp(v->song_row + dr, 0, std::max(0, (int)in.project.song.size() - 1));
    if (!shift) { g.from_track = g.track; g.from_row = v->song_row; }
}

bool song_key(View *v, int vk, bool shift)
{
    Instance &in = *v->own.inst;
    song::State &g = v->sg;
    const int d = vk == VK_UP || vk == VK_LEFT ? -1 : 1;
    int tracks;
    g.hint.clear();
    { std::lock_guard<std::mutex> lock(in.lock); tracks = in.project.trackCount; }
    switch (vk) {
    case VK_UP: case VK_DOWN:
        if (g.place == song::kGrid) song_walk(v, 0, d, shift);
        else if (g.place == song::kList) song_move(v, d);
        else song_tempo(v, shift ? -d * 0.1 : -d);
        break;
    case VK_LEFT: case VK_RIGHT:
        if (g.place == song::kGrid) {
            if (vk == VK_RIGHT && !shift && std::max(g.track, g.from_track) == tracks - 1) g.place = song::kList;
            else song_walk(v, d, 0, shift);
        } else if (g.place == song::kList) {
            if (vk == VK_RIGHT) g.place = song::kTempo;
            else { g.place = song::kGrid; g.track = g.from_track = tracks - 1; g.from_row = v->song_row; }
        } else if (vk == VK_LEFT) g.place = song::kList;
        break;
    case VK_PRIOR: case VK_NEXT: song_change_pattern(v, (vk == VK_PRIOR ? -1 : 1) * (shift ? 10 : 1)); break;
    case VK_HOME: song_move(v, -song::kMaxSong); break;
    case VK_END: song_move(v, song::kMaxSong); break;
    case VK_INSERT: song_add(v, shift); break;
    case VK_DELETE: song_edit(v, aDelete); break;
    case VK_RETURN: {
        {
            std::lock_guard<std::mutex> lock(in.lock);
            Project &p = in.project;
            if (v->song_row >= (int)p.song.size()) return true;
            p.select_pattern(p.song[v->song_row]);
            in.pattern_length = p.pat.length();
            in.project_rev++;
        }
        set_screen(v, kScrPattern, -1);
        break;
    }
    default: return false;
    }
    redraw(v);
    return true;
}

void song_wheel(View *v, int notches, bool shift, POINT at)
{
    if (PtInRect(&v->sd.bar, at)) song_tempo(v, shift ? notches * 0.1 : notches);
    else if (shift && PtInRect(&v->sd.list, at)) song_change_pattern(v, notches);
    else song_move(v, -notches);
    song_show(v);
    redraw(v);
}

void song_drag(View *v, int x, int y)
{
    int track, line;
    POINT p = {std::clamp((LONG)x, v->sd.grid.left, v->sd.grid.right - 1), std::clamp((LONG)y, (LONG)v->sd.y, v->sd.grid.bottom - 1)};
    if (!v->sd.block_at(p, track, line)) return;
    std::lock_guard<std::mutex> g(v->own.inst->lock);
    if (v->song_top + line >= (int)v->own.inst->project.song.size()) return;
    if (track != v->sg.track || v->song_top + line != v->song_row) v->sg.moved = true;
    v->sg.track = track;
    v->song_row = v->song_top + line;
    redraw(v);
}

// The mouse let go of the block it pressed: the track plays at this place of the song, or no longer.
void song_toggle(View *v)
{
    Instance &in = *v->own.inst;
    song::State &g = v->sg;
    {
        std::lock_guard<std::mutex> lock(in.lock);
        Project &p = in.project;
        if (v->song_row >= (int)p.song.size()) return;
        const Pattern *q = song::find_pattern(p, p.song[v->song_row]);
        if (!g.added) song::remember(p, g, v->song_row);
        g.added = false;
        if (song::toggle_block(p, v->song_row, g.track) && !(q && song::track_used(*q, g.track))) {
            char b[96];
            snprintf(b, sizeof b, "Track %d is on, but has no notes in pattern %d yet   Enter: open the pattern", g.track + 1, (int)p.song[v->song_row]);
            g.hint = b;
        }
        in.project_rev++;
    }
    redraw(v);
}

void song_click(View *v, int x, int y, bool dbl, bool shift)
{
    Instance &in = *v->own.inst;
    song::State &g = v->sg;
    POINT pt = {x, y};
    g.hint.clear();
    g.added = false;
    for (int i = 0; i < 8; i++) if (PtInRect(&v->sd.footer[i], pt)) { song_button(v, i, shift); return; }
    if (PtInRect(&v->sd.bar, pt)) {          // dragging up or down changes the tempo
        g.place = song::kTempo;
        if (!tempo_external(in)) { v->tempo_press = v->tempo_moved = true; v->press_length = false; v->tempo_y = y; SetCapture(v->hwnd); }
        redraw(v);
        return;
    }
    int track = 0, line = (y - v->sd.y) / (v->sd.cell_h + v->sd.gap), count;
    { std::lock_guard<std::mutex> lock(in.lock); count = (int)in.project.song.size(); }
    if (y < v->sd.y || line >= v->sd.rows || x >= v->sd.list.right || v->song_top + line > count) return;
    if (v->song_top + line == count) {       // the free line: the next pattern comes into the song
        std::lock_guard<std::mutex> lock(in.lock);
        const int number = song::next_number(in.project);
        if (!number) return;
        song::remember(in.project, g, v->song_row);
        in.project.song.push_back((uint8_t)number);
        g.added = true;
        in.project_rev++;
        dbl = false;
    }
    if (v->sd.block_at(pt, track, line)) {
        bool extend = shift && g.place == song::kGrid;
        g.place = song::kGrid;
        g.track = track;
        v->song_row = v->song_top + line;
        if (!extend) { g.from_track = track; g.from_row = v->song_row; }
        g.follow = false;
        g.drag = true;
        g.moved = extend;
        SetCapture(v->hwnd);
    } else if (PtInRect(&v->sd.grid, pt) || PtInRect(&v->sd.list, pt)) {
        g.place = song::kList;
        song_move(v, v->song_top + line - v->song_row);
        if (dbl) { begin_name(v); return; }
    }
    redraw(v);
}
bool screen_key(View *v, int vk, bool shift = false)
{
    if (v->screen == kScrSong) { bool used = song_key(v, vk, shift); song_show(v); return used; }
    if (is_tools(v)) {
        int n = v->tools_layout.count;
        if (!n) return false;
        if (vk == VK_LEFT || vk == VK_RIGHT || vk == VK_TAB) {
            v->tool_focus = (v->tool_focus + (vk == VK_LEFT ? n - 1 : 1)) % n;
            redraw(v); return true;
        }
        if (vk == VK_UP || vk == VK_DOWN) { tool_apply(v, v->tool_focus, vk == VK_UP ? 1 : -1, true); return true; }
        if (vk == VK_RETURN) {
            const tools::Field f = v->tools_layout.fields[std::clamp(v->tool_focus, 0, n-1)];
            if (tools::is_sample_kind(f.kind)) sample_action(v, f.kind == tools::SeEffect ? tools::SeSelect : f.kind, false);
            else if (f.style == tools::Button) tool_apply(v, v->tool_focus, !f.value);
            else if (f.kind == tools::PerfRow) tool_apply(v, v->tool_focus, (f.value+1) % 4);
            else if (f.kind == tools::Volume || f.kind == tools::Pan)
                for (int i = 0; i < n; ++i) {
                    const tools::Field &b = v->tools_layout.fields[i];
                    if (b.kind == tools::Mute && b.index == f.index) { tool_apply(v, i, !b.value); break; }
                }
            return true;
        }
        if (vk == VK_HOME || vk == VK_END) { v->tool_focus = vk == VK_HOME ? 0 : n - 1; redraw(v); return true; }
        if (vk == VK_BACK && v->screen == kScrSample && v->sample.params) { sample_action(v, tools::SeBack, false); return true; }
        return false;
    }
    if (v->screen == kScrParams) {
        switch (vk) {
        case VK_UP: adjust_param(v, 1); return true;
        case VK_DOWN: adjust_param(v, -1); return true;
        case VK_LEFT: if (v->params_col > 0) v->params_col--; redraw(v); return true;
        case VK_RIGHT: if (v->params_col < screens::kParamCols - 1) v->params_col++; redraw(v); return true;
        case VK_HOME: v->params_col = 0; redraw(v); return true;
        case VK_END: v->params_col = screens::kParamCols - 1; redraw(v); return true;
        case VK_PRIOR: change_instr(v, -1); return true;
        case VK_NEXT: change_instr(v, 1); return true;
        case VK_RETURN:
        case VK_SPACE:
            if (v->params_col == screens::kParamCols - 1) v->params_page ^= 1;   // More / Back
            redraw(v);
            return true;
        }
        return false;
    }
    if (v->screen != kScrLoader) return false;
    int rows = v->loader_focus ? v->ld.instr_rows : v->ld.file_rows;
    switch (vk) {
    case VK_UP: loader_move(v, -1); return true;
    case VK_DOWN: loader_move(v, 1); return true;
    case VK_PRIOR: loader_move(v, -rows); return true;
    case VK_NEXT: loader_move(v, rows); return true;
    case VK_HOME: loader_move(v, -100000); return true;
    case VK_END: loader_move(v, 100000); return true;
    case VK_LEFT: v->loader_focus = 0; redraw(v); return true;
    case VK_RIGHT: v->loader_focus = 1; redraw(v); return true;
    case VK_TAB: v->loader_focus ^= 1; redraw(v); return true;
    case VK_RETURN:
    case VK_SPACE: loader_enter(v); return true;
    case VK_BACK: if (v->loader_focus == 0) loader_back(v); return true;
    }
    return false;
}

void screen_click(View *v, int x, int y, bool dbl)
{
    POINT pt = {x, y};
    if (v->screen == kScrSong) { song_click(v, x, y, dbl, GetKeyState(VK_SHIFT) < 0); song_show(v); return; }
    if (is_tools(v)) {
        for (int i = 0; i < v->tools_layout.count; ++i) {
            const tools::Field f = v->tools_layout.fields[i];
            if (!PtInRect(&f.rect, pt)) continue;
            if (f.style == tools::Wave) { wave_press(v, f, x, dbl); return; }
            v->tool_focus = i;
            if (f.style == tools::Cell) { sample_action(v, f.kind, true); return; }
            if (f.kind == tools::SeEffect && dbl) { sample_action(v, tools::SeSelect, true); return; }
            if (f.style == tools::BarV || f.style == tools::BarH) { v->tool_drag = true; SetCapture(v->hwnd); }
            tool_mouse_value(v, x, y);
            redraw(v);
            return;
        }
        return;
    }
    if (v->screen == kScrRecorder) {
        if (PtInRect(&v->recorder_button, pt)) toggle_recording(v);
        else if (PtInRect(&v->recorder_save, pt)) save_recording(v);
        return;
    }
    if (v->screen == kScrParams) {
        for (int i = 0; i < screens::kParamCols; i++) {
            if (!PtInRect(&v->pd.col[i], pt)) continue;
            v->params_col = i;
            if (!v->params_page && i == 4) {
                for (int mode = 0; mode < 4; ++mode)
                    if (PtInRect(&v->pd.filter_mode[mode], pt)) { select_filter_mode(v, mode); break; }
                redraw(v);
                return;
            }
            if (i == screens::kParamCols - 1) v->params_page ^= 1;           // More / Back
            else if (dbl && y < v->h - v->L.status_h - 2 * v->L.row_h) {
                v->param_drag = false;
                if (GetCapture() == v->hwnd) ReleaseCapture();
                center_param(v);
            }
            else if (y < v->h - v->L.status_h - 2 * v->L.row_h) {
                v->param_drag = true;
                v->param_y = y;
                SetCapture(v->hwnd);
            }
            redraw(v);
            return;
        }
        return;
    }
    const screens::LoaderDrawn &d = v->ld;
    if (PtInRect(&d.footer[0], pt)) { loader_enter(v); return; }
    if (PtInRect(&d.footer[4], pt) && v->loader_focus == 0 && v->br.sel < (int)v->br.items.size()) {
        const screens::Entry &e = v->br.items[v->br.sel];
        if (!e.dir && !e.up && !e.drive) import_file(v, screens::entry_path(v->br, e));
        return;
    }
    int row = y >= d.list_y && d.list_row_h > 0 ? (y - d.list_y) / d.list_row_h : -1;
    if (PtInRect(&d.files, pt)) {
        v->loader_focus = 0;
        int i = v->br.top + row;
        if (row >= 0 && row < d.file_rows && i < (int)v->br.items.size()) {
            v->br.sel = i;
            update_info(v);
            if (dbl) {
                const screens::Entry &e = v->br.items[i];
                if (e.dir || e.up || e.drive) loader_enter(v);
                else import_file(v, screens::entry_path(v->br, e));
            }
        }
        redraw(v);
        return;
    }
    if (PtInRect(&d.instrs, pt)) {
        v->loader_focus = 1;
        int i = v->instr_top + row;
        if (row >= 0 && row < d.instr_rows && i < kInstruments) v->cur_instr = i;
        if (dbl && row >= 0 && row < d.instr_rows && i < kInstruments) set_screen(v, kScrParams, 0);
        redraw(v);
    }
}

void focus_tool(View *v, tools::Kind kind, int index)
{
    for (int i = 0; i < v->tools_layout.count; ++i)
        if (v->tools_layout.fields[i].kind == kind && v->tools_layout.fields[i].index == index) v->tool_focus = i;
}

// Mute, Solo or PerfTrack of a track, from the Tracker's buttons
void toggle_track(View *v, tools::Kind kind, int track)
{
    Instance &in = *v->own.inst;
    {
        std::lock_guard<std::mutex> g(in.lock);
        Project &p = in.project;
        if (track < 0 || track >= p.trackCount || track >= 16) return;
        tools::Field f;
        f.kind = kind; f.index = track;
        const bool now = kind == tools::Mute ? p.mix[track].mute : kind == tools::Solo ? p.mix[track].solo : ((p.perf_tracks >> track) & 1) != 0;
        if (tools::set(p, v->cur_instr, v->tool_sel, f, !now)) in.project_rev++;
    }
    redraw(v);
}

// the 8 buttons under the Tracker's screen (CE interfaceButton0-7)
void screen_button(View *v, int i)
{
    if (v->screen == kScrPattern) { if (i == 3) fill_open(v); return; }        // Pattern, Length and Step are held, see soft_turn
    if (v->screen == kScrSong) { song_button(v, i, v->held[29]); return; }
    if (v->screen == kScrRecorder) {
        if (i == 0) toggle_recording(v); else if (i == 1) save_recording(v);
        return;
    }
    if (v->screen == kScrPerformance) {      // CE functActionButton: the track on or off, with Shift its mute
        toggle_track(v, v->held[29] ? tools::Mute : tools::PerfTrack, i + 8 * v->perf_page);
        return;
    }
    if (v->screen == kScrMixer) {            // CE functSoloMuteTrack: acts when released, see on_tracker
        v->soft_down |= 1u << i;
        v->soft_used &= ~(1u << i);
        focus_tool(v, tools::Volume, i);
        redraw(v);
        return;
    }
    if (is_tools(v) && !is_sample(v)) {      // Envelopes, Config: the column above the button
        const int x = v->w * (2*i + 1) / 16;
        for (int k = 0; k < v->tools_layout.count; ++k) {
            const RECT &r = v->tools_layout.fields[k].rect;
            if (x >= r.left && x < r.right) { v->tool_focus = k; redraw(v); return; }
        }
        return;
    }
    if (is_sample(v)) {
        POINT pt = {v->w * (2*i + 1) / 16, 0};
        for (int k = 0; k < v->tools_layout.count; ++k) {
            const tools::Field f = v->tools_layout.fields[k];
            if (f.style != tools::Cell || pt.x < f.rect.left || pt.x >= f.rect.right) continue;
            v->tool_focus = k;
            sample_action(v, f.kind, false);
            return;
        }
        return;
    }
    if (v->screen == kScrParams) {
        v->params_col = i;
        if (i == screens::kParamCols - 1) v->params_page ^= 1;
        redraw(v);
    } else if (v->screen == kScrLoader && i == 0) {
        loader_enter(v);
    } else if (v->screen == kScrLoader && i == 4) {
        loader_enter(v);
    }
}

// ---- the Tracker (tracker_link.h) ----
void toggle_vst()
{
    link::Status s = link::status();
    if (s.waiting) return;
    link::request(s.port == link::Port::kVst && s.control ? link::Request::kVstOff : link::Request::kVstOn);
}

void toggle_drive()
{
    link::Status s = link::status();
    if (s.waiting || (s.port == link::Port::kVst && !s.open)) return;
    link::request(s.flags > 0 && (s.flags & link::kFlagStorage) ? link::Request::kStorageClose
                                                                 : link::Request::kStorageOpen);
}

// CE button numbers (core/interface/core/interfaceDefs.h)
enum : int { kTrkFile = 10, kTrkNote = 18, kTrkInstr = 19, kTrkFx1 = 20, kTrkFx2 = 21, kTrkCopy = 24, kTrkInsert = 25, kTrkDelete = 27,
             kTrkParams = 8, kTrkPerformance = 9, kTrkConfig = 11, kTrkMaster = 12, kTrkSampleLoad = 13, kTrkSamplePlay = 14,
             kTrkSampleEdit = 15, kTrkSampleRec = 16, kTrkSong = 17, kTrkPattern = 22, kTrkPlay = 23, kTrkUp = 26, kTrkRec = 28, kTrkShift = 29, kTrkLeft = 30, kTrkDown = 31, kTrkRight = 32 };

// ---- File, Copy, Insert, Delete, Note, Instr, Fx1, Fx2: as in the CE (patternEditor/fPatternEdit.cpp) ----
struct Block { int t0, t1, r0, r1; bool one() const { return t0 == t1 && r0 == r1; } };
Block chosen_block(const View *v, const Project &p)
{
    Block b{v->cur_track, v->cur_track, v->cur_row, v->cur_row};
    if (v->selecting) {
        b = {std::min(v->anchor_track, v->cur_track), std::max(v->anchor_track, v->cur_track),
             std::min(v->anchor_row, v->cur_row), std::max(v->anchor_row, v->cur_row)};
    }
    b.t0 = std::clamp(b.t0, 0, p.trackCount - 1); b.t1 = std::clamp(b.t1, b.t0, p.trackCount - 1);
    b.r0 = std::clamp(b.r0, 0, kMaxSteps - 1); b.r1 = std::clamp(b.r1, b.r0, kMaxSteps - 1);
    return b;
}

// Calls f(step, track) for the steps of a block that are inside their tracks.
template <class F> void each_step(Project &p, const Block &b, F f)
{
    for (int t = b.t0; t <= b.t1; ++t)
        for (int r = b.r0; r <= b.r1 && r <= p.pat.track[t].length; ++r) f(p.pat.track[t].step[r], t);
}

bool needs_rec(View *v)
{
    if (v->own.inst->rec) return false;
    say(v, "Press Rec first: this changes the pattern.", false);
    return true;
}

enum { kTurnFx = 1, kTurnValue, kTurnInstr, kHeldDelete = 8, kHeldInsert };
// Like remember, but what follows quickly at the same place (or while Delete or Insert is held) belongs to the same undo step.
void remember_turn(View *v, const Project &p, int what)
{
    const unsigned tag = 1u + (unsigned)what + (what >= kHeldDelete ? 0u : 16u * (unsigned)v->cur_row + 16u * kMaxSteps * (unsigned)v->cur_track);
    const DWORD now = GetTickCount();
    if (v->edit_tag != tag || now - v->edit_at > 1000 || v->undo.size() != v->edit_undo || v->undo.empty() ||
        v->undo.back().pattern != p.pattern) remember(v, p);
    v->edit_tag = tag; v->edit_at = now; v->edit_undo = v->undo.size();
}

// The cursor goes on by n steps and starts again at the top (CE moveCursorByStep).
void step_on(View *v, const Project &p, int n)
{
    const int length = p.pat.track[std::clamp(v->cur_track, 0, p.trackCount - 1)].length + 1;
    v->cur_row = (v->cur_row + n) % length;
}

uint8_t step_instrument(const View *v, int track) { return (uint8_t)(track < 8 ? v->cur_instr : 48 + v->cur_instr % 16); }
int fx_slot(int col) { return col == 2 ? 1 : 0; }         // the first column shows fx[1]

int8_t &mic_value(Step &s, int col) { return col == 2 ? s.micromove : s.volume; }

// The encoder in record mode: the value under the cursor, or of all steps chosen
void change_value(View *v, int d, bool type)
{
    if (needs_rec(v)) return;
    Instance &in = *v->own.inst;
    {
        std::lock_guard<std::mutex> g(in.lock);
        Project &p = in.project;
        const Block b = chosen_block(v, p);
        const int col = v->cur_col;
        remember_turn(v, p, type ? kTurnFx : kTurnValue);
        each_step(p, b, [&](Step &s, int t) {
            if (col == 0) {
                const int by = v->held[29] ? 12 * d : d;
                if (s.note >= 0) s.note = (int8_t)std::clamp(s.note + by, b.one() ? (int)kNoteOff : 0, ce::kMaxNote);
                else if (!b.one()) return;
                else if (s.noteEmpty()) {
                    s.instrument = step_instrument(v, t);
                    s.note = (int8_t)(d > 0 ? 60 : std::max(kNoteEmpty + by, (int)kNoteOff));
                } else s.note = (int8_t)std::clamp(s.note + by, (int)kNoteOff, ce::kMaxNote);
            } else if (col == 1) {
                if (b.one() && s.noteEmpty()) { s.note = 60; s.instrument = step_instrument(v, t); return; }
                if (s.note < 0) return;
                const int lo = t < 8 && s.instrument < 48 ? 0 : 48, hi = lo ? 63 : kInstruments - 1;
                s.instrument = (uint8_t)std::clamp(s.instrument + d, lo, hi);
                if (b.one()) v->cur_instr = s.instrument - lo;
            } else if (v->mic_view) {
                int8_t &x = mic_value(s, col);
                if (x < 0 && !b.one()) return;
                x = (int8_t)(x < 0 ? (col == 2 ? 0 : 100) : std::clamp(x + d, 0, 100));
            } else {
                Fx &f = s.fx[fx_slot(col)];
                if (type) {
                    if (!f.type && !b.one()) return;
                    const uint8_t next = ce::fx_at(std::clamp(ce::fx_place(f.type) + d, 1, ce::kFxCount - 1));
                    if (next == f.type) return;
                    f.type = next;
                    f.value = (uint8_t)(b.one() ? ce::fx_default(next) : std::clamp<int>(f.value, ce::fx_min(next), ce::fx_max(next)));
                } else if (!f.type) {
                    if (!b.one()) return;
                    f = v->last_fx;
                } else f.value = (uint8_t)std::clamp(f.value + d, ce::fx_min(f.type), ce::fx_max(f.type));
                v->last_fx = f;
            }
        });
        in.project_rev++;
    }
    redraw(v);
}

// Fx held and a pad: the effect with this number
void choose_fx(View *v, int place)
{
    const uint8_t type = ce::fx_at(place);
    if (place < 0 || place >= ce::kFxCount || needs_rec(v)) return;
    Instance &in = *v->own.inst;
    {
        std::lock_guard<std::mutex> g(in.lock);
        Project &p = in.project;
        const Block b = chosen_block(v, p);
        remember(v, p);
        each_step(p, b, [&](Step &s, int) {
            Fx &f = s.fx[fx_slot(v->cur_col)];
            const bool same = f.type == type;
            f.type = type;
            if (!type) f.value = 0;
            else if (!same) f.value = (uint8_t)ce::fx_default(type);
        });
        if (type) v->last_fx = {type, (uint8_t)ce::fx_default(type)};
        in.project_rev++;
    }
    redraw(v);
}

// Instr held and a pad, an arrow or the encoder. In record mode the steps chosen get the instrument.
void choose_instrument(View *v, int i)
{
    v->instr_used = true;
    change_instr(v, std::clamp(i, 0, kInstruments - 1) - v->cur_instr);
    Instance &in = *v->own.inst;
    char text[64];
    {
        std::lock_guard<std::mutex> g(in.lock);
        Project &p = in.project;
        if (v->screen == kScrPattern && in.rec) {
            const Block b = chosen_block(v, p);
            remember_turn(v, p, kTurnInstr);
            each_step(p, b, [&](Step &s, int t) {
                if (b.one() && s.noteEmpty()) s.note = 60;
                if (s.note >= 0) s.instrument = step_instrument(v, t);
            });
            in.project_rev++;
        }
        snprintf(text, sizeof text, "Instrument %02d %.40s", v->cur_instr + 1, p.instrument[v->cur_instr].sample.c_str());
    }
    if (v->screen == kScrPattern) { v->notice = text; v->notice_bad = false; v->notice_at = GetTickCount(); }
    redraw(v);
}

// ---- Alt and AltGr held: a list to choose from with the arrows, taken over on release ----
bool pick_midi(const View *v) { return v->screen == kScrPattern && v->cur_track >= 8; }     // these tracks play MIDI channels
void pick_load(View *v)                      // the list starts at what is there now
{
    View::Pick &k = v->pick;
    k.moved = false;
    if (k.kind == 3) { k.count = pick_midi(v) ? 16 : kInstruments; k.sel = v->cur_instr % k.count; return; }
    std::lock_guard<std::mutex> g(v->own.inst->lock);
    const Project &p = v->own.inst->project;
    k.count = ce::kFxCount;
    k.sel = ce::fx_place(p.pat.track[std::clamp(v->cur_track, 0, p.trackCount - 1)].step[v->cur_row].fx[fx_slot(v->cur_col)].type);
}
void pick_open(View *v, bool right)
{
    View::Pick &k = v->pick;
    if (k.kind || k.done || fill_shown(v) || v->menu_open >= 0 || v->prefs || v->tempo_edit || v->naming || (right && v->screen != kScrPattern)) return;
    release_keys(v);                         // with Alt their release would not arrive
    k.right = right; k.old_col = v->cur_col; k.old_mic = v->mic_view;
    if (right) v->mic_view = false;          // the effects, seen while they are chosen
    if (right && v->cur_col < 2) v->cur_col = 2;
    k.kind = right ? v->cur_col - 1 : 3;
    v->instr_digit = -1;
    pick_load(v);
    redraw(v);
}
void pick_close(View *v, bool apply)
{
    View::Pick &k = v->pick;
    const int kind = std::exchange(k.kind, 0);
    if (!kind) return;
    k.box = {};
    apply = apply && k.moved && (kind == 3 || v->screen == kScrPattern);
    v->edit_tag = 0;                         // an undo step of its own
    if (kind == 3) { if (apply) choose_instrument(v, k.sel); }
    else if (!apply) { v->cur_col = k.old_col; v->mic_view = k.old_mic != 0; }
    else {
        if (const uint8_t type = ce::fx_at(k.sel); type && !v->own.inst->rec) v->last_fx = {type, (uint8_t)ce::fx_default(type)};
        choose_fx(v, k.sel);
    }
    redraw(v);
}
void pick_release(View *v, bool right)
{
    if (v->pick.right != right) return;
    v->pick.done = false;
    pick_close(v, true);
}
void pick_move(View *v, int to)
{
    View::Pick &k = v->pick;
    to = std::clamp(to, 0, k.count - 1);
    if (to == k.sel) return;
    k.sel = to; k.moved = true;
    redraw(v);
}
bool pick_key(View *v, int vk)
{
    View::Pick &k = v->pick;
    switch (vk) {
    case VK_UP: pick_move(v, k.sel - 1); return true;
    case VK_DOWN: pick_move(v, k.sel + 1); return true;
    case VK_LEFT: case VK_PRIOR: pick_move(v, k.sel - 12); return true;     // CE changeStepPopupValue
    case VK_RIGHT: case VK_NEXT: pick_move(v, k.sel + 12); return true;
    case VK_HOME: pick_move(v, 0); return true;
    case VK_END: pick_move(v, k.count - 1); return true;
    case VK_ESCAPE: k.done = true; pick_close(v, false); return true;       // stays closed until the key is up
    case '1': case '2': case VK_NUMPAD1: case VK_NUMPAD2:
        if (k.kind == 3) return false;
        k.kind = vk == '1' || vk == VK_NUMPAD1 ? 1 : 2;
        v->cur_col = k.kind + 1;
        pick_load(v);
        redraw(v);
        return true;
    }
    return false;
}
void draw_pick(View *v, HDC dc, const Project &pr)
{
    View::Pick &k = v->pick;
    const Layout &L = v->L;
    PtvstTestInfo &ti = test_info();
    ti.pick = k.kind; ti.pick_sel = k.sel; ti.pick_count = k.count;
    if (!k.kind) return;
    const int cw = L.char_w, w = std::min(cw * 32, v->w - 2 * cw), y = L.top_h, h = v->h - L.status_h - y, ty = (L.row_h - L.char_h) / 2;
    // right as on the Tracker, left when it would hide the cursor
    const int cursor = L.num_w + (v->cur_track - v->first_track + 1) * L.track_w;
    const int x = v->screen == kScrPattern && cursor > v->w - w ? 0 : v->w - w;
    const int rows = std::max(1, (h - 2 * L.row_h) / L.row_h), chars = w / cw - 3;
    k.box = {x, y, x + w, y + h};
    k.top = std::clamp(k.sel - rows / 2, 0, std::max(0, k.count - rows));
    k.row_y = y + L.row_h + L.row_h / 2; k.row_h = L.row_h;
    fill(dc, x, y, w, h, kMenuBg);
    fill(dc, x, y, w, L.row_h, kBarLine);
    text(dc, x + cw, y + ty, k.kind == 1 ? "Fx 1" : k.kind == 2 ? "Fx 2" : "Instruments", k.kind == 1 ? kFx1 : k.kind == 2 ? kFx2 : kInstr);
    for (int i = k.top; i < std::min(k.count, k.top + rows); ++i) {
        const int ry = k.row_y + (i - k.top) * L.row_h;
        bool empty = false;
        std::string name;
        if (k.kind < 3) { const char *n = ce::fx_name(ce::fx_at(i)); name = n ? n : "- - None"; }
        else if (k.count == 16) name = "MIDI Channel " + std::to_string(i + 1);
        else { name = screens::instrument_label(i, pr.instrument[i]); empty = !pr.instrument[i].active; }
        if (i == k.sel) fill(dc, x, ry, w, L.row_h, kSelect);
        text(dc, x + cw, ry + ty, screens::cut(name, chars).c_str(), i == k.sel ? kTextSel : empty ? kMenuOff : kBarText);
    }
    frame(dc, k.box, 1, kMenuEdge);
    for (int i = 0; i < 4; i++) ti.pick_box[i] = (&k.box.left)[i];
    ti.pick_top = k.top; ti.pick_row[0] = k.row_y; ti.pick_row[1] = k.row_h;
}

// ---- Fill (CE cPatternEditor::showFillPopup): columns Where, Density, Scale or Effect, Type, From, To ----
bool fill_shown(const View *v) { return v->fill.open && v->screen == kScrPattern; }
Block fill_block(const View *v, const Project &p)        // without a selection the whole track
{
    Block b = chosen_block(v, p);
    if (!v->selecting) { b.r0 = 0; b.r1 = p.pat.track[b.t0].length; }
    return b;
}
int fill_kind(const View *v) { return v->cur_col + (v->mic_view && v->cur_col >= 2 ? 2 : 0); }      // as in pfill::apply
void fill_tab(View *v, int kind)                         // the pattern shows what is being filled
{
    if (kind >= 2) v->mic_view = kind >= 4;
    v->cur_col = kind >= 4 ? kind - 2 : kind;
}
bool fill_valid(const View *v, int place)
{
    const pfill::Settings &s = v->fill.set[fill_kind(v)];
    if (place == 1) return s.where >= pfill::kRandom;
    if (place == 2) return fill_kind(v) != 1 && fill_kind(v) < 4;
    if (place == 5) return s.type != pfill::kConstant;
    return place >= 0 && place < 6;
}
// What a column offers: the first value and how many. The place in the list is value - first.
struct FillList { int first, count; int *value; };
FillList fill_list(View *v, int place)
{
    pfill::Settings &s = v->fill.set[fill_kind(v)];
    if (!fill_valid(v, place)) return {0, 0, nullptr};
    switch (place) {
    case 0: return {0, pfill::kWhereCount, &s.where};
    case 1: return {1, s.where == pfill::kRandom ? 100 : pfill::kMaxDensity, &s.density[s.where]};
    case 2: {
        int scales = 0;
        while (tools::scale_name(scales)) scales++;
        return {0, fill_kind(v) == 0 ? scales : ce::kFxCount + 1, &s.param};
    }
    case 3: return {0, pfill::kTypeCount, &s.type};
    }
    int *value = place == 4 ? &s.from : &s.to;
    if (fill_kind(v) == 0) return {0, ce::kMaxNote + 1, value};
    if (fill_kind(v) == 1) return {0, v->fill.midi ? 16 : kInstruments, value};
    if (fill_kind(v) >= 4) return {0, 101, value};
    if (s.param == 0) return {0, 128, value};
    const uint8_t type = ce::fx_at(s.param - 1);
    if (!type) return {0, 0, nullptr};
    return {ce::fx_min(type), ce::fx_max(type) - ce::fx_min(type) + 1, value};
}
std::string fill_item(View *v, const Project &p, int place, int value)
{
    char b[16];
    const pfill::Settings &s = v->fill.set[fill_kind(v)];
    switch (place) {
    case 0: return pfill::kWhereNames[value];
    case 1: return std::to_string(value) + (s.where == pfill::kRandom ? " %" : "");
    case 2:
        if (fill_kind(v) == 0) return tools::scale_name(value);
        if (value == 0) return "Random";
        if (const char *n = ce::fx_name(ce::fx_at(value - 1))) return n;
        return "- - None";
    case 3: return pfill::kTypeNames[value];
    }
    if (fill_kind(v) == 0) { Step x; x.note = (int8_t)value; ce::note_text(x, b); return b; }
    if (fill_kind(v) == 1) return v->fill.midi ? "MIDI " + std::to_string(value + 1) : screens::instrument_label(value, p.instrument[value]);
    if (fill_kind(v) >= 4) { ce::fx_text({fill_kind(v) == 4 ? ce::FX_MICROMOVE : ce::FX_VOLUME, (uint8_t)value}, b); return b; }
    if (s.param == 0) return std::to_string(value);
    ce::fx_text({ce::fx_at(s.param - 1), (uint8_t)value}, b);
    return b;
}
void fill_ready(View *v, const Project &p)               // first use of a column, and values that no longer fit
{
    View::Fill &f = v->fill;
    pfill::Settings &s = f.set[fill_kind(v)];
    const Block b = fill_block(v, p);
    f.midi = b.t0 >= 8;
    if (!f.known[fill_kind(v)]) {
        f.known[fill_kind(v)] = true;
        const Step &x = p.pat.track[b.t0].step[v->selecting ? b.r0 : v->cur_row];
        if (fill_kind(v) == 0) { s.param = p.pad_scale; s.from = x.note >= 0 ? x.note : 60; s.to = s.from + 12; }
        else if (fill_kind(v) == 1) s.from = s.to = v->cur_instr;
        else if (fill_kind(v) == 4) { s.from = std::max<int>(x.micromove, 0); s.to = 50; }
        else if (fill_kind(v) == 5) { s.from = x.volume >= 0 ? x.volume : 50; s.to = 100; }
        else {
            const Fx fx = x.fx[fx_slot(v->cur_col)].type ? x.fx[fx_slot(v->cur_col)] : v->last_fx;
            s.param = ce::fx_place(fx.type) + 1; s.from = fx.value; s.to = ce::fx_max(fx.type);
        }
    }
    for (int i = 0; i < 6; ++i)
        if (const FillList l = fill_list(v, i); l.count) *l.value = std::clamp(*l.value, l.first, l.first + l.count - 1);
    while (!fill_valid(v, f.place)) f.place--;
}
void fill_check(View *v)
{
    std::lock_guard<std::mutex> g(v->own.inst->lock);
    fill_ready(v, v->own.inst->project);
}
void fill_open(View *v)
{
    if (v->screen != kScrPattern) return;
    v->fill.open = true;
    fill_check(v);
    redraw(v);
}
void fill_close(View *v) { v->fill.open = false; redraw(v); }
void fill_choose(View *v, int place, int row)            // row of the list
{
    fill_check(v);
    if (!fill_valid(v, place)) return;
    v->fill.place = place;
    if (const FillList l = fill_list(v, place); l.count) *l.value = l.first + std::clamp(row, 0, l.count - 1);
    fill_check(v);
    redraw(v);
}
void fill_move(View *v, int d, bool over = false)        // over: the first one follows the last one
{
    fill_check(v);
    const FillList l = fill_list(v, v->fill.place);
    if (!l.count) return;
    const int row = *l.value - l.first + d;
    fill_choose(v, v->fill.place, over && row >= l.count ? 0 : row);
}
void fill_go(View *v, int d)                             // the next column that can be used
{
    fill_check(v);
    int to = v->fill.place + d;
    while (to >= 0 && to < 6 && !fill_valid(v, to)) to += d;
    if (to >= 0 && to < 6) v->fill.place = to;
    redraw(v);
}
void fill_apply(View *v)                                // also without Rec: the button says what it does
{
    static std::mt19937 random((unsigned)GetTickCount64());
    Instance &in = *v->own.inst;
    int done;
    {
        std::lock_guard<std::mutex> g(in.lock);
        Project &p = in.project;
        fill_ready(v, p);
        const Block b = fill_block(v, p);
        Pattern pat = p.pat;
        done = pfill::apply(pat, b.t0, b.t1, b.r0, b.r1, fill_kind(v), v->fill.set[fill_kind(v)], p.pad_root, v->cur_instr, random);
        if (done) { remember(v, p); p.pat = pat; in.project_rev++; }
        v->edit_tag = 0;
    }
    fill_close(v);
    if (!done) say(v, "Fill: no step fits, nothing changed.", false);
}
bool fill_key(View *v, int vk, bool ctrl, bool shift)    // false: the key does what it always does
{
    if (!fill_shown(v)) return false;
    if (ctrl) { if (vk == 'F') fill_close(v); return vk == 'F'; }
    if (shift && (vk == VK_LEFT || vk == VK_RIGHT || vk == VK_UP || vk == VK_DOWN)) return false;    // selects steps
    switch (vk) {
    case VK_LEFT: fill_go(v, -1); return true;
    case VK_RIGHT: fill_go(v, 1); return true;
    case VK_TAB: fill_go(v, shift ? -1 : 1); return true;
    case VK_UP: fill_move(v, -1); return true;
    case VK_DOWN: fill_move(v, 1); return true;
    case VK_PRIOR: fill_move(v, -12); return true;
    case VK_NEXT: fill_move(v, 12); return true;
    case VK_HOME: fill_move(v, -1000); return true;
    case VK_END: fill_move(v, 1000); return true;
    case VK_RETURN: fill_apply(v); return true;
    case VK_ESCAPE: fill_close(v); return true;
    case VK_SPACE: return false;
    }
    if (vk >= '1' && vk <= '6') { fill_tab(v, vk - '1'); fill_check(v); redraw(v); }
    return !(vk >= VK_F1 && vk <= VK_F12);
}
bool fill_click(View *v, int x, int y)
{
    View::Fill &f = v->fill;
    const POINT at = {x, y};
    if (!fill_shown(v) || !PtInRect(&f.box, at)) return false;
    for (int i = 0; i < 6; ++i) if (PtInRect(&f.tab[i], at)) { fill_tab(v, i); fill_check(v); redraw(v); return true; }
    if (PtInRect(&f.col[6], at)) fill_close(v);
    else if (PtInRect(&f.col[7], at)) fill_apply(v);
    else for (int i = 0; i < 6; ++i) {
        if (!PtInRect(&f.col[i], at) || !fill_valid(v, i)) continue;
        const int row = f.top[i] + (y - f.row_y) / f.row_h;
        if (y >= f.row_y && y < f.row_y + f.rows * f.row_h && row < fill_list(v, i).count) fill_choose(v, i, row);
        else { f.place = i; redraw(v); }
    }
    return true;
}
bool fill_wheel(View *v, POINT at, int notches)
{
    if (!fill_shown(v) || !PtInRect(&v->fill.box, at)) return false;
    for (int i = 0; i < 6; ++i) if (PtInRect(&v->fill.col[i], at) && fill_valid(v, i)) { v->fill.place = i; fill_move(v, -notches); }
    return true;
}
// A button of the Tracker: those below its screen choose a column, or the next entry when it is chosen already
bool fill_button(View *v, int button)
{
    if (!fill_shown(v)) return false;
    fill_check(v);
    if (button < 6) {
        if (button == v->fill.place) fill_move(v, 1, true);
        else if (fill_valid(v, button)) { v->fill.place = button; redraw(v); }
        return true;
    }
    if (button == 6) { fill_close(v); return true; }
    if (button == 7) { fill_apply(v); return true; }
    return button == kTrkCopy || button == kTrkInsert || button == kTrkDelete;
}
void draw_fill(View *v, HDC dc, const Project &pr)
{
    View::Fill &f = v->fill;
    const Layout &L = v->L;
    PtvstTestInfo &ti = test_info();
    ti.fill = fill_shown(v);
    if (!ti.fill) return;
    fill_ready(v, pr);
    ti.fill_place = f.place;
    const int cw = L.char_w, rh = L.row_h, ty = (rh - L.char_h) / 2, room = v->h - L.status_h - L.grid_top;
    f.rows = std::clamp(room / rh - 5, 1, 13);
    const int h = std::min(room, (f.rows + 4) * rh), low = v->h - L.status_h - h;
    const int y = v->cur_row - v->top > L.rows / 2 ? L.grid_top : low;        // not over the cursor
    f.box = {0, y, v->w, y + h};
    f.row_y = y + 3 * rh; f.row_h = rh;
    fill(dc, 0, y, v->w, h, kMenuBg);
    fill(dc, 0, y, v->w, rh, kBarLine);
    static const char *const kTabs[6] = {"Notes", "Instruments", "Fx 1", "Fx 2", "Micro-move", "Volume"};
    static const COLORREF kTabColor[6] = {kNote, kInstr, kFx1, kFx2, kFx1, kFx2};
    int x = cw;
    text(dc, x, y + ty, "Fill", kBarText);
    x += 6 * cw;
    for (int i = 0; i < 6; ++i) {
        const int tw = ((int)strlen(kTabs[i]) + 2) * cw;
        f.tab[i] = {x, y, x + tw, y + rh};
        if (i == fill_kind(v)) { fill(dc, x, y, tw, rh, kMenuHi); fill(dc, x, y + rh - 2, tw, 2, kTabColor[i]); }
        text(dc, x + cw, y + ty, kTabs[i], i == fill_kind(v) ? kTabColor[i] : kMenuDim);
        x += tw;
    }
    const Block b = fill_block(v, pr);
    char where[64];
    if (b.t0 == b.t1) snprintf(where, sizeof where, "Track %d, steps %d-%d", b.t0 + 1, b.r0 + 1, b.r1 + 1);
    else snprintf(where, sizeof where, "Tracks %d-%d, steps %d-%d", b.t0 + 1, b.t1 + 1, b.r0 + 1, b.r1 + 1);
    if (const int tw = (int)strlen(where) * cw; v->w - tw - cw > x + cw) text(dc, v->w - tw - cw, y + ty, where, kBarText);
    const pfill::Settings &s = f.set[fill_kind(v)];
    const char *heads[6] = {"Where?", s.where == pfill::kEach ? "Step" : s.where == pfill::kEuclidean ? "Events" : "Density",
                            fill_kind(v) == 0 ? "Scale" : "Effect", "Fill Type", s.type == pfill::kConstant ? "Value" : "From", "To"};
    for (int i = 0; i < 8; ++i) {
        const int x0 = v->w * i / 8, x1 = v->w * (i + 1) / 8, w = x1 - x0, chars = std::max(1, w / cw - 2);
        f.col[i] = {x0, y + rh, x1, y + h};
        if (i) fill(dc, x0, y + rh, 1, h - rh, kMenuEdge);
        if (i >= 6) {
            const char *name = i == 6 ? "Cancel" : "Fill";
            const RECT r = {x0 + cw / 2, y + h / 2 - rh, x1 - cw / 2, y + h / 2 + rh};
            fill(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, i == 7 ? kSelect : kBarLine);
            text(dc, (x0 + x1 - (int)strlen(name) * cw) / 2, y + h / 2 - L.char_h / 2, name, kBarText);
        } else {
            const FillList l = fill_list(v, i);
            const int sel = l.count ? *l.value - l.first : 0;
            f.top[i] = std::clamp(sel - f.rows / 2, 0, std::max(0, l.count - f.rows));
            ti.fill_count[i] = l.count; ti.fill_sel[i] = sel; ti.fill_top[i] = f.top[i];
            if (l.count) text(dc, x0 + cw, y + rh + rh / 2 + ty, heads[i], i == f.place ? kMenuMark : kMenuDim);
            for (int k = f.top[i]; k < std::min(l.count, f.top[i] + f.rows); ++k) {
                const int ry = f.row_y + (k - f.top[i]) * rh;
                if (k == sel) fill(dc, x0 + 1, ry, w - 1, rh, i == f.place ? kSelect : kMenuHi);
                text(dc, x0 + cw, ry + ty, screens::cut(fill_item(v, pr, i, l.first + k), chars).c_str(), k == sel ? kTextSel : kMenuDim);
            }
            if (i == f.place) frame(dc, {x0, y + rh, x1 + 1, y + h}, 2, kMenuMark);
        }
        for (int k = 0; k < 4; ++k) ti.fill_col[i][k] = (&f.col[i].left)[k];
    }
    frame(dc, f.box, 1, kMenuEdge);
    for (int k = 0; k < 4; ++k) { ti.fill_box[k] = (&f.box.left)[k]; for (int i = 0; i < 6; ++i) ti.fill_tab[i][k] = (&f.tab[i].left)[k]; }
    ti.fill_row[0] = f.row_y; ti.fill_row[1] = f.row_h;
}

void pattern_copy(View *v)
{
    if (needs_rec(v)) return;
    {
        std::lock_guard<std::mutex> g(v->own.inst->lock);
        v->clip_pattern = std::make_shared<Pattern>(v->own.inst->project.pat);
    }
    edit_pattern(v, aCopy);
    say(v, "Copied. Shift + Copy pastes.", false);
}

// column: only what this column shows, -1 the whole step
void pattern_paste(View *v, int column)
{
    if (needs_rec(v)) return;
    Instance &in = *v->own.inst;
    const bool whole = v->held[22];          // Pattern held: the whole pattern
    if (whole ? !v->clip_pattern : v->clipboard.empty()) { say(v, "Nothing copied yet.", false); return; }
    {
        std::lock_guard<std::mutex> g(in.lock);
        Project &p = in.project;
        remember(v, p);
        if (whole) {
            p.pat = *v->clip_pattern;
            in.pattern_length = p.pat.length();
            v->cur_row = std::min(v->cur_row, (int)p.pat.track[std::clamp(v->cur_track, 0, p.trackCount - 1)].length);
        } else {
            const Block b = chosen_block(v, p);
            for (int t = 0; t < v->clip_tracks && b.t0 + t < p.trackCount; ++t)
                for (int r = 0; r < v->clip_rows && b.r0 + r <= p.pat.track[b.t0 + t].length; ++r) {
                    const Step &from = v->clipboard[t * v->clip_rows + r];
                    Step &to = p.pat.track[b.t0 + t].step[b.r0 + r];
                    if (column < 0) to = from;
                    else if (column == 0) { to.note = from.note; to.instrument = step_instrument(v, b.t0 + t); }
                    else if (column == 1) to.instrument = from.instrument;
                    else if (v->mic_view) mic_value(to, column) = column == 2 ? from.micromove : from.volume;
                    else to.fx[fx_slot(column)] = from.fx[fx_slot(column)];
                }
            v->cur_track = b.t0; v->cur_row = b.r0;
            if (const int by = settings().edit_step + v->clip_rows - 1; by > 0) step_on(v, p, by);
        }
        v->selecting = false;
        in.project_rev++;
    }
    redraw(v);
}

void pattern_delete(View *v)                 // what the column shows; a note takes its whole step along
{
    if (needs_rec(v)) return;
    Instance &in = *v->own.inst;
    {
        std::lock_guard<std::mutex> g(in.lock);
        Project &p = in.project;
        const Block b = chosen_block(v, p);
        remember_turn(v, p, kHeldDelete);
        each_step(p, b, [&](Step &s, int) {
            if (v->cur_col == 0) { if (s.noteOff() || s.instrument < 48) s = Step{}; else s.note = kNoteEmpty; }
            else if (v->cur_col == 1) { s.note = kNoteEmpty; s.instrument = 0; }
            else if (v->mic_view) mic_value(s, v->cur_col) = -1;
            else s.fx[fx_slot(v->cur_col)] = Fx{};
        });
        v->selecting = false;
        step_on(v, p, settings().edit_step);
        in.project_rev++;
    }
    redraw(v);
}

void pattern_insert(View *v)                 // an empty step at the cursor, the steps below move down
{
    if (needs_rec(v)) return;
    Instance &in = *v->own.inst;
    {
        std::lock_guard<std::mutex> g(in.lock);
        Project &p = in.project;
        const Block b = chosen_block(v, p);
        remember_turn(v, p, kHeldInsert);
        for (int t = b.t0; t <= b.t1; ++t) {
            Track &k = p.pat.track[t];
            if (b.r0 > k.length) continue;
            for (int r = k.length; r > b.r0; --r) k.step[r] = k.step[r - 1];
            k.step[b.r0] = Step{};
        }
        in.project_rev++;
    }
    redraw(v);
}

void pattern_backspace(View *v)              // takes the step above out, the steps below move up
{
    if (needs_rec(v)) return;
    Instance &in = *v->own.inst;
    {
        std::lock_guard<std::mutex> g(in.lock);
        Project &p = in.project;
        const Block b = chosen_block(v, p);
        if (b.r0 < 1) return;
        remember(v, p);
        for (int t = b.t0; t <= b.t1; ++t) {
            Track &k = p.pat.track[t];
            if (b.r0 - 1 > k.length) continue;
            for (int r = b.r0 - 1; r < k.length; ++r) k.step[r] = k.step[r + 1];
            k.step[k.length] = Step{};
        }
        v->cur_row = std::max(0, v->cur_row - 1);
        v->anchor_row = std::max(0, v->anchor_row - 1);
        in.project_rev++;
    }
    redraw(v);
}

// Instrument Parameters and Effects: the CE default of the value chosen
void default_param(View *v)
{
    Instance &in = *v->own.inst;
    {
        std::lock_guard<std::mutex> g(in.lock);
        Instrument &i = in.project.instrument[v->cur_instr];
        if (!i.active) return;
        switch (v->params_col + 8 * v->params_page) {
        case 0: i.volume = 50; break;
        case 1: i.panning = 50; break;
        case 2: i.tune = 0; break;
        case 3: i.fine_tune = 0; break;
        case 4: i.filter_enable = false; i.filter_type = 0; break;
        case 5: i.cutoff = 1; break;
        case 6: i.resonance = 0; break;
        case 8: i.overdrive = 0; break;
        case 9: i.bit_depth = 16; break;
        case 10: i.reverb_send = 0; break;
        case 11: i.delay_send = 0; break;
        default: return;
        }
        i.edited = true;
        in.project_rev++;
    }
    redraw(v);
}

void default_sample(View *v)                 // Sample Editor and Sample Playback
{
    if (v->tool_focus < 0 || v->tool_focus >= v->tools_layout.count) return;
    tools::SampleView &s = v->sample;
    const tools::Field f = v->tools_layout.fields[v->tool_focus];
    if (!s.frames()) return;
    if (v->screen == kScrSample) {
        if (f.kind == tools::SeStart) tools::move_selection(s, 0, 0);
        else if (f.kind == tools::SeEnd) tools::move_selection(s, 1, (long long)s.frames());
        else if (f.kind == tools::SeZoom) s.set_zoom(1, 0, 0);
        else if (f.kind == tools::SeParam) {
            float values[edit::kMaxParams] = {}, tempo;
            { std::lock_guard<std::mutex> g(v->own.inst->lock); tempo = v->own.inst->project.tempo; }
            edit::default_params((edit::Effect)s.effect, values, tempo, (double)(s.to-s.from)/44100);
            stop_preview(v);
            s.value[s.effect][f.index] = values[f.index];
            s.has_result = false; ++s.serial;
        }
        redraw(v);
        return;
    }
    int mode;
    { std::lock_guard<std::mutex> g(v->own.inst->lock); mode = v->own.inst->project.instrument[v->cur_instr].play_mode; }
    if (mode == 4 || mode == 5) { if (!s.slice_page) sample_action(v, tools::PbRemove, false); return; }
    if (f.kind == tools::PbZoom) s.set_zoom(1, 0, 0);
    else {
        std::lock_guard<std::mutex> g(v->own.inst->lock);
        if (tools::playback_reset(v->own.inst->project.instrument[v->cur_instr], s, f.kind)) v->own.inst->project_rev++;
    }
    redraw(v);
}

// Sample Loader: the instrument chosen with its sample. The copy gets a sample file of its own.
void copy_instrument(View *v, bool paste)
{
    Instance &in = *v->own.inst;
    if (!paste) {
        Project p;
        {
            std::lock_guard<std::mutex> g(in.lock);
            p.folder = in.project.folder;
            p.instrument[v->cur_instr] = in.project.instrument[v->cur_instr];
        }
        edit::Clip c;
        if (!p.instrument[v->cur_instr].active || !edit::load_clip(p, v->cur_instr, c)) { say(v, "There is no instrument to copy here.", false); return; }
        v->clip_instr = p.instrument[v->cur_instr];
        v->clip_sample = std::move(c);
        say(v, "Instrument copied. Shift + Copy pastes it.", false);
        return;
    }
    if (!v->clip_instr.active) { say(v, "No instrument copied yet.", false); return; }
    const std::wstring path = edited_sample_path(v->clip_instr.sample);
    if (path.empty() || !edit::write_wav(path, v->clip_sample)) { say(v, "The sample could not be written.", true); return; }
    stop_preview(v);
    replace_sample(v, path, [&](Instrument &i) { i = v->clip_instr; i.env_edited = true; });
    v->sample_undo.back().whole = true;
    if (is_sample(v)) refresh_sample(v);
    say(v, "Instrument pasted. Undo in the Sample Editor takes it back.", false);
}

void copy_performance(View *v, bool paste)
{
    if (v->tool_focus < 0 || v->tool_focus >= v->tools_layout.count) return;
    const tools::Field f = v->tools_layout.fields[v->tool_focus];
    if ((f.kind != tools::PerfRow && f.kind != tools::PerfFx) || f.index < 0 || f.index >= kPerfSlots) return;
    if (paste && !v->has_clip_perf) { say(v, "No effect copied yet.", false); return; }
    {
        std::lock_guard<std::mutex> g(v->own.inst->lock);
        PerfSlot &s = v->own.inst->project.perf[f.index];
        if (paste) { s = v->clip_perf; s.row = 0; v->own.inst->project_rev++; }
        else { v->clip_perf = s; v->has_clip_perf = true; }
    }
    say(v, paste ? "Effect pasted." : "Effect copied. Shift + Copy pastes it.", false);
}

void open_menu(View *v, int which);
void close_menu(View *v);
bool menu_key(View *v, int vk);
bool prefs_key(View *v, int vk, bool ctrl);
void end_tempo(View *v, bool keep);

// An open menu, or the Preferences: arrows, encoder, Insert or the first button = Enter, Delete = back
bool menu_button(View *v, int button)
{
    if (v->menu_open < 0 && !v->prefs) return false;
    int vk = 0;
    switch (button) {
    case kTrkUp: vk = VK_UP; break;
    case kTrkDown: vk = VK_DOWN; break;
    case kTrkLeft: vk = VK_LEFT; break;
    case kTrkRight: vk = VK_RIGHT; break;
    case 0: case kTrkInsert: vk = VK_RETURN; break;
    case kTrkDelete: vk = VK_ESCAPE; break;
    case kTrkPlay: case kTrkRec: case kTrkShift: return false;
    default:                                 // another key closes the menu and does what it always does
        if (v->prefs) return true;
        close_menu(v);
        return button == kTrkFile;
    }
    if (!prefs_key(v, vk, false)) menu_key(v, vk);
    return true;
}

void open_file_menu(View *v)
{
    if (!IsWindowEnabled(GetAncestor(v->hwnd, GA_ROOT))) return;     // a dialog is open
    end_name(v, true);
    end_tempo(v, true);
    release_keys(v);
    open_menu(v, 0);
    menu_key(v, VK_DOWN);
}

void copy_button(View *v, bool shift)
{
    switch (v->screen) {
    case kScrPattern: {
        int column = -1;
        for (int i = 0; i < 4; ++i) if (v->held[kTrkNote + i]) column = i;
        if (shift) pattern_paste(v, column); else pattern_copy(v);
        break;
    }
    case kScrSong: v->sg.hint.clear(); song_edit(v, shift ? aPaste : aCopy); break;
    case kScrPerformance: copy_performance(v, shift); break;
    case kScrLoader:
        if (v->loader_focus == 1) copy_instrument(v, shift);
        else say(v, "Go to the instruments first (arrow right).", false);
        break;
    }
}

void insert_button(View *v, bool shift)
{
    switch (v->screen) {
    case kScrPattern:
        if (!shift) { pattern_insert(v); break; }
        v->selecting = false;
        move_cursor(v, 0, 0, -kMaxSteps);
        break;
    case kScrSong: if (shift) song_key(v, VK_HOME, false); break;
    case kScrLoader: loader_enter(v); break;
    case kScrPlayback: {
        int mode;
        { std::lock_guard<std::mutex> g(v->own.inst->lock); mode = v->own.inst->project.instrument[v->cur_instr].play_mode; }
        if ((mode == 4 || mode == 5) && !v->sample.slice_page) sample_action(v, tools::PbAdd, false);
        break;
    }
    }
}

void delete_button(View *v, bool shift)
{
    switch (v->screen) {
    case kScrPattern: if (shift) pattern_backspace(v); else pattern_delete(v); break;
    case kScrSong: v->sg.hint.clear(); song_edit(v, aDelete); break;
    case kScrParams: default_param(v); break;
    case kScrSample: case kScrPlayback: default_sample(v); break;
    case kScrEnvelopes: case kScrMixer: {
        bool changed = false;
        {
            std::lock_guard<std::mutex> g(v->own.inst->lock);
            Project &p = v->own.inst->project;
            if (v->screen == kScrMixer) {    // the tracks whose buttons are held
                for (int t = 0; t < 8 && t < p.trackCount; ++t)
                    if ((v->soft_down >> t) & 1) { p.mix[t].volume = TrackMix{}.volume; changed = true; }
                v->soft_used |= v->soft_down;
            } else if (v->tool_focus >= 0 && v->tool_focus < v->tools_layout.count)
                changed = tools::reset(p, v->cur_instr, v->tool_sel, v->tools_layout.fields[v->tool_focus]);
            if (changed) v->own.inst->project_rev++;
        }
        redraw(v);
        break;
    }
    case kScrLoader: say(v, "PTVST does not remove instruments: that would delete files of the project.", false); break;
    }
}

// Note, Instr, Fx1, Fx2: the column to edit. Instr held chooses the instrument, also on other screens.
void column_button(View *v, int col)
{
    if (col == 1) { v->instr_used = false; v->from_note = v->screen == kScrPattern && v->cur_col == 0; }
    if (v->screen != kScrPattern) return;
    v->note_tap = col == 0 && v->cur_col == 0 && !fill_shown(v) && !v->held[kTrkShift] && !v->held[kTrkPattern];
    v->cur_col = col;
    v->instr_digit = -1;
    redraw(v);
}

// CE functChangePattern, functChangePatternLength, functChangePatternEditStep: held below the screen, encoder or arrows change it
bool soft_turn(View *v, int d)
{
    if (v->screen != kScrPattern || fill_shown(v)) return false;
    if (v->held[0]) change_pattern(v, d);
    else if (v->held[1]) set_length(v, current_length(v) + d);
    else if (v->held[2]) set_edit_step(v, settings().edit_step + d);
    else return false;
    return true;
}

void tracker_arrow(View *v, int button)
{
    if (menu_button(v, button)) return;
    const int back = button == kTrkUp || button == kTrkLeft ? -1 : 1;
    if (fill_shown(v) && !v->held[kTrkShift]) {
        if (button == kTrkLeft || button == kTrkRight) fill_go(v, back); else fill_move(v, back);
        return;
    }
    if (button == kTrkUp || button == kTrkDown) if (soft_turn(v, -back)) return;
    if (v->held[kTrkInstr]) { choose_instrument(v, v->cur_instr + back); return; }
    if (v->screen != kScrPattern) {
        screen_key(v, button == kTrkUp ? VK_UP : button == kTrkDown ? VK_DOWN : button == kTrkLeft ? VK_LEFT : VK_RIGHT, v->held[kTrkShift]);
        return;
    }
    const bool across = button == kTrkLeft || button == kTrkRight;
    if (v->held[kTrkPattern] && !across) { change_pattern(v, -back); return; }       // CE: up is the next one
    if ((v->held[kTrkFx1] || v->held[kTrkFx2]) && v->cur_col >= 2) { change_value(v, back, true); return; }
    if (v->held[kTrkShift]) {                // selects a block, as in the CE
        if (!v->selecting) { v->selecting = true; v->anchor_track = v->cur_track; v->anchor_row = v->cur_row; }
        move_cursor(v, across ? back : 0, 0, across ? 0 : back);
        return;
    }
    v->selecting = false;
    move_cursor(v, 0, across ? back : 0, across ? 0 : back);
}

// A key held on the Tracker
void repeat_key(View *v, int button)
{
    if (button != kTrkInsert && button != kTrkDelete) { tracker_arrow(v, button); return; }
    if (v->screen != kScrPattern || v->menu_open >= 0 || v->prefs || v->held[kTrkShift] || !v->own.inst->rec) { v->repeat_button = -1; return; }
    if (button == kTrkInsert) pattern_insert(v); else pattern_delete(v);
}

// ---- the pads: play and enter notes (CE fPatternEdit.cpp functPads, mtSequencer.cpp handleNoteOn) ----
int note_of_pad(const View *v, const Project &p, int pad)
{
    const Instrument &i = p.instrument[v->cur_instr];
    return i.active && i.play_mode == 5 && v->screen != kScrSample ? ce::kFirstBeatSliceNote + pad : ce::pad_note(pad, p.pad_scale, p.pad_layout, p.pad_root);
}

void sound_pad(View *v, int pad, int note, int instrument, bool live)
{
    if (note < 0 || note > ce::kMaxNote || note + 12 > 127) return;
    View::Pad &d = v->pad[pad];
    d.pitch = note + 13; d.channel = v->cur_track; d.live = live;
    v->own.inst->queue_key({note + 12, d.channel, 400 + pad, true, instrument, live ? pad : -1, live_note(v, note)});
}

void release_pad(View *v, int pad)
{
    View::Pad &d = v->pad[pad];
    if (d.pitch) v->own.inst->queue_key({d.pitch - 1, d.channel, 400 + pad, false, 0, d.live ? pad : -1});
    d.pitch = 0;
    if (!d.chord) return;                    // the cursor goes on when the last pad of the chord is up
    d.chord = false;
    if (std::any_of(std::begin(v->pad), std::end(v->pad), [](const View::Pad &x) { return x.chord; })) return;
    {
        std::lock_guard<std::mutex> g(v->own.inst->lock);
        step_on(v, v->own.inst->project, settings().edit_step);
        v->anchor_row = v->cur_row;          // the tracks stay chosen
    }
    redraw(v);
}

void release_pads(View *v) { for (int i = 0; i < 48; ++i) release_pad(v, i); }

void press_pad(View *v, int pad)
{
    Instance &in = *v->own.inst;
    release_pad(v, pad);
    const bool pattern = v->screen == kScrPattern, playing = in.transport.playing.load() != 0;
    if (pattern && v->cur_col == 1) change_instr(v, pad - v->cur_instr);     // the pad is the instrument
    int note, instrument = v->cur_instr;
    if (!pattern || !in.rec) {               // only plays
        {
            std::lock_guard<std::mutex> g(in.lock);
            note = note_of_pad(v, in.project, pad);
            if (pattern && v->cur_col == 1) {
                const Step &s = in.project.pat.track[v->cur_track].step[v->cur_row];
                note = s.note >= 0 ? s.note : 60;
            }
        }
        sound_pad(v, pad, note, instrument, false);
        return;
    }
    if (v->cur_col == 0 && playing) {        // written where it is heard, see pad_recorded
        { std::lock_guard<std::mutex> g(in.lock); note = note_of_pad(v, in.project, pad); }
        sound_pad(v, pad, note, instrument, true);
        return;
    }
    bool sound = v->cur_col < 2;
    {
        std::lock_guard<std::mutex> g(in.lock);
        Project &p = in.project;
        const Block b = chosen_block(v, p);
        note = note_of_pad(v, p, pad);
        const bool chord = v->cur_col == 0 && b.r0 == b.r1 && b.t1 > b.t0;
        if (chord) {                         // several tracks of one step: each pad takes the next one
            int track = -1;
            for (int t = b.t0; t <= b.t1 && track < 0; ++t)
                if (std::none_of(std::begin(v->pad), std::end(v->pad), [&](const View::Pad &x) { return x.chord && x.track == t; })) track = t;
            if (track < 0 || b.r0 > p.pat.track[track].length) return;
            if (std::none_of(std::begin(v->pad), std::end(v->pad), [](const View::Pad &x) { return x.chord; })) remember(v, p);   // a chord is one undo step
            Step &s = p.pat.track[track].step[b.r0];
            s.note = (int8_t)note; s.instrument = step_instrument(v, track);
            v->pad[pad].chord = true; v->pad[pad].track = track;
        } else {
            remember(v, p);
            each_step(p, b, [&](Step &s, int t) {
                if (v->cur_col == 0) {
                    if (s.noteEmpty()) { if (!b.one()) return; s.instrument = step_instrument(v, t); }
                    s.note = (int8_t)note;
                    if (b.one() && s.instrument < 48) instrument = s.instrument;
                } else if (v->cur_col == 1) {
                    if (s.noteEmpty() && b.one()) s.note = 60;
                    if (s.note >= 0) s.instrument = step_instrument(v, t);
                    if (b.one()) note = s.note;
                } else if (v->mic_view) {
                    mic_value(s, v->cur_col) = (int8_t)((pad * 200 + 47) / 94);
                } else {
                    Fx &f = s.fx[fx_slot(v->cur_col)];
                    if (!f.type) { if (!b.one()) return; f = v->last_fx; }
                    const int lo = ce::fx_min(f.type), hi = ce::fx_max(f.type), last = std::min(47, hi - lo);
                    f.value = (uint8_t)(last ? lo + (std::min(pad, last) * (hi - lo) * 2 + last) / (2 * last) : lo);
                    v->last_fx = f;
                }
            });
            if (b.one()) step_on(v, p, settings().edit_step);
        }
        in.project_rev++;
    }
    if (sound) sound_pad(v, pad, note, instrument, false);
    redraw(v);
}

// A pad pressed or released in record mode while playing. Like the CE: a chord spreads over the next tracks, a step that
// already holds something is left alone, and the release writes OFF when no other note of the track is held.
void pad_recorded(View *v, const Instance::NoteEvent &e)
{
    Instance &in = *v->own.inst;
    View::Pad &d = v->pad[e.pad];
    if (!in.rec || e.row < 0) { d.track = -1; return; }
    bool full = false;
    {
        std::lock_guard<std::mutex> g(in.lock);
        Project &p = in.project;
        int number = p.pattern;
        if (e.slot >= 0 && e.slot < (int)p.song.size() && p.patterns.count(p.song[e.slot])) number = p.song[e.slot];
        Pattern &pat = number == p.pattern ? p.pat : p.patterns[number];
        if (e.on) {
            const int from = std::clamp(v->cur_track, 0, p.trackCount - 1), end = from < 8 ? std::min(8, p.trackCount) : p.trackCount;
            int track = -1;
            for (int t = from; t < end && track < 0; ++t) {
                if (e.row > pat.track[t].length) continue;
                const Step &s = pat.track[t].step[e.row];
                if (!s.noteEmpty() || s.fx[0].type || s.fx[1].type) continue;
                if (std::none_of(std::begin(v->pad), std::end(v->pad), [&](const View::Pad &x) { return &x != &d && !x.chord && x.track == t; })) track = t;
            }
            d.track = track; d.number = number; d.row = e.row;
            full = track < 0;
            if (!full) {
                if (v->undo.size() == 32) v->undo.erase(v->undo.begin());
                v->undo.push_back({number, pat});
                v->redo.clear();
                Step &s = pat.track[track].step[e.row];
                s.note = (int8_t)(e.pitch - 12); s.instrument = step_instrument(v, track);
                in.project_rev++;
            }
        } else if (d.track >= 0) {
            Track &t = pat.track[d.track];
            int row = e.row;
            if (number == d.number && row == d.row) row = (row + 1) % (t.length + 1);
            if (row <= t.length && t.step[row].noteEmpty()) { t.step[row].note = kNoteOff; in.project_rev++; }
            d.track = -1;
        }
    }
    if (full) say(v, "Not recorded: this step already holds something on every track from here on.", false);
    redraw(v);
}

// Writes the recorded pads whose step is over, in the order they were played.
void write_late(View *v)
{
    while (!v->late.empty() && (!v->own.inst->transport.playing || (int)(GetTickCount() - v->late.front().at) >= 0)) {
        const Instance::NoteEvent e = v->late.front().note;
        v->late.erase(v->late.begin());
        pad_recorded(v, e);
    }
    if (!v->own.inst->transport.playing) for (View::Pad &d : v->pad) if (!d.chord) d.track = -1;
}

void on_tracker(View *v, const link::Event &e)
{
    if (e.kind != link::Event::kButton || e.pressed) v->note_tap = false;     // Note is held for something else
    if (e.kind == link::Event::kEncoder) {
        v->enc_acc += e.counts;
        while (v->enc_acc >= 4 || v->enc_acc <= -4) {   // 4 counts a detent
            int d = v->enc_acc > 0 ? 1 : -1;
            v->enc_acc -= 4 * d;
            if (menu_button(v, d > 0 ? kTrkDown : kTrkUp)) continue;
            if (fill_shown(v)) { fill_move(v, d); continue; }
            if (soft_turn(v, d)) continue;
            if (v->held[kTrkInstr]) choose_instrument(v, v->cur_instr + d);
            else if (v->held[kTrkPattern]) change_pattern(v, d);
            else if (v->screen == kScrLoader) loader_move(v, d);
            else if (v->screen == kScrParams)
                adjust_param(v, !v->params_page && v->params_col == 4 ? -d : d);
            else if (v->screen == kScrSong) {          // fSongEdit.cpp functEncoder
                bool shift = v->held[kTrkShift];
                if (v->sg.place == song::kTempo) song_tempo(v, shift ? d * 0.1 : d);
                else if (v->sg.place == song::kList) { if (shift) song_change_pattern(v, d); else song_move(v, d); }
                redraw(v);
            }
            else if (v->screen == kScrMixer && v->soft_down) {      // CE: the volume of the tracks held
                Instance &in = *v->own.inst;
                {
                    std::lock_guard<std::mutex> g(in.lock);
                    for (int t = 0; t < 8 && t < in.project.trackCount; ++t) {
                        if (!((v->soft_down >> t) & 1)) continue;
                        tools::Field f;
                        f.kind = tools::Volume; f.index = t; f.hi = 100;
                        if (tools::set(in.project, v->cur_instr, v->tool_sel, f, in.project.mix[t].volume + d)) in.project_rev++;
                    }
                }
                v->soft_used |= v->soft_down;
                redraw(v);
            }
            else if (is_tools(v)) tool_apply(v, v->tool_focus, d, true);
            else if (v->cur_col >= 2 && (v->held[kTrkFx1] || v->held[kTrkFx2])) change_value(v, d, true);
            else if (v->own.inst->rec) change_value(v, d, false);
            else { v->selecting = false; move_cursor(v, 0, 0, v->held[kTrkShift] ? 16 * d : d); }
        }
        return;
    }
    if (e.kind == link::Event::kPad) {
        if (!e.pressed) link::set_pad_light(e.index, 0);
        else if (settings().pad_feedback) link::set_pad_light(e.index, 31);   // shows that the pad arrived
        if (fill_shown(v) && e.pressed && e.index >= 0 && e.index < 48) {      // CE changneFillDataByPad
            fill_check(v);
            const int count = fill_list(v, v->fill.place).count;
            int row = count > 48 ? (e.index * (count - 1) + 23) / 47 : e.index;
            if (v->cur_col == 0 && v->fill.place >= 4) {
                std::lock_guard<std::mutex> g(v->own.inst->lock);
                row = note_of_pad(v, v->own.inst->project, e.index);
            }
            if (row < count) fill_choose(v, v->fill.place, row);
            return;
        }
        if (v->held[kTrkInstr] || (v->screen == kScrPattern && v->cur_col >= 2 && !v->mic_view && (v->held[kTrkFx1] || v->held[kTrkFx2]))) {
            if (!e.pressed && e.index >= 0 && e.index < 48) release_pad(v, e.index);
            if (e.pressed && e.index >= 0 && e.index < 48) {
                if (v->held[kTrkInstr]) choose_instrument(v, e.index); else choose_fx(v, e.index);
            }
            return;
        }
        if (e.pressed && v->screen == kScrPerformance && e.index >= 0 && e.index < 4 * kPerfSlots) {
            Instance &in = *v->own.inst;         // CE functPads: column = effect, row = its value
            {
                std::lock_guard<std::mutex> g(in.lock);
                tools::Field f;
                f.kind = tools::PerfRow; f.index = e.index % kPerfSlots; f.hi = 3;
                if (tools::set(in.project, v->cur_instr, v->tool_sel, f, e.index / kPerfSlots)) in.project_rev++;
            }
            focus_tool(v, tools::PerfRow, e.index % kPerfSlots);   // the encoder changes this value now
            redraw(v);
        }
        if (e.index < 0 || e.index >= 48) return;
        if (!e.pressed) release_pad(v, e.index);
        else if (v->screen != kScrPerformance) press_pad(v, e.index);
        return;
    }
    if (e.index < 0 || e.index >= 33) return;
    v->held[e.index] = e.pressed;
    if (!e.pressed) {
        if (v->repeat_button == e.index) v->repeat_button = -1;
        if (const unsigned bit = e.index < 8 ? 1u << e.index : 0; v->soft_down & bit) {
            if (v->screen == kScrMixer && !(v->soft_used & bit)) toggle_track(v, v->held[kTrkShift] ? tools::Solo : tools::Mute, e.index);
            v->soft_down &= ~bit;
        }
        if (e.index == kTrkNote && v->note_tap) { v->note_tap = false; v->mic_view = !v->mic_view; redraw(v); }     // CE functNote
        if (e.index == kTrkInstr && v->from_note && v->instr_used && v->screen == kScrPattern) { v->cur_col = 0; redraw(v); }
        return;
    }
    if (const bool arrow = e.index == kTrkUp || e.index >= kTrkLeft; !arrow && (menu_button(v, e.index) || fill_button(v, e.index))) return;
    v->edit_tag = 0;                         // a new key press is a new undo step
    if (e.index < screens::kParamCols) { screen_button(v, e.index); return; }
    switch (e.index) {
    case kTrkPlay:                           // as Space
        if (v->screen == kScrSong && v->held[kTrkShift]) song_play_pattern(v, true); else toggle_play(v);
        break;
    case kTrkRec: if (v->screen == kScrRecorder) toggle_recording(v); else toggle_rec(v); break;
    case kTrkPattern: set_screen(v, kScrPattern, -1); break;
    case kTrkParams:                         // Parameters, Effects, Envelopes, and again
        if (v->screen == kScrParams && v->params_page) set_screen(v, kScrEnvelopes, -1);
        else set_screen(v, kScrParams, v->screen == kScrParams);
        break;
    case kTrkPerformance:                    // again: the buttons reach the other eight tracks
        if (v->screen != kScrPerformance) { v->perf_page = 0; set_screen(v, kScrPerformance, -1); break; }
        {
            std::lock_guard<std::mutex> g(v->own.inst->lock);
            v->perf_page = v->own.inst->project.trackCount > 8 ? v->perf_page ^ 1 : 0;
        }
        v->notice = v->perf_page ? "The Tracker's buttons: tracks 9-16" : "The Tracker's buttons: tracks 1-8";
        v->notice_at = GetTickCount();
        redraw(v);
        break;
    case kTrkConfig: set_screen(v, kScrConfig, -1); break;
    case kTrkMaster: set_screen(v, kScrMixer, -1); break;
    case kTrkSamplePlay: set_screen(v, kScrPlayback, -1); break;
    case kTrkSampleEdit: set_screen(v, kScrSample, -1); break;
    case kTrkSampleRec: set_screen(v, kScrRecorder, -1); break;
    case kTrkSong: set_screen(v, kScrSong, -1); break;
    case kTrkSampleLoad: set_screen(v, kScrLoader, -1); break;
    case kTrkFile: open_file_menu(v); break;
    case kTrkCopy: copy_button(v, v->held[kTrkShift]); break;
    case kTrkInsert: case kTrkDelete:
        if (e.index == kTrkInsert) insert_button(v, v->held[kTrkShift]); else delete_button(v, v->held[kTrkShift]);
        if (v->screen == kScrPattern && settings().arrow_repeat) v->repeat_button = e.index;
        v->repeat_at = GetTickCount() + 400;
        break;
    case kTrkNote: case kTrkInstr: case kTrkFx1: case kTrkFx2: column_button(v, e.index - kTrkNote); break;
    case kTrkUp: case kTrkDown: case kTrkLeft: case kTrkRight:
        tracker_arrow(v, e.index);
        if (settings().arrow_repeat) v->repeat_button = e.index;
        v->repeat_at = GetTickCount() + 400;
        break;
    }
}

// Asks for a project folder (the one holding project.mt). Empty if cancelled.
// *test is set when a test gave the folder (then no dialog or message box is shown).
std::wstring pick_folder(View *v, bool *test, const wchar_t *title)
{
    PtvstTestInfo &ti = test_info();
    *test = ti.open_dir[0] != 0 || ti.no_dialogs;
    if (*test) {
        std::wstring d = ti.open_dir;
        ti.open_dir[0] = 0;
        return d;
    }
    std::wstring result, start;
    {
        std::lock_guard<std::mutex> g(v->own.inst->lock);
        start = from_utf8(v->own.inst->project.folder);
    }
    HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IFileOpenDialog *dlg = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_IFileOpenDialog, (void **)&dlg))) {
        DWORD opt = 0;
        dlg->GetOptions(&opt);
        dlg->SetOptions(opt | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        dlg->SetTitle(title);
        // The Tracker's card while it is open as a drive, else the folder above the last project
        std::wstring parent;
        if (wchar_t d = link::status().drive) {
            std::wstring projects = std::wstring(1, d) + L":\\Projects";
            if (GetFileAttributesW(projects.c_str()) != INVALID_FILE_ATTRIBUTES) parent = projects;
        }
        if (parent.empty() && !start.empty()) {
            size_t cut = start.find_last_of(L"\\/");
            parent = cut == std::wstring::npos ? start : start.substr(0, cut);
        }
        if (!parent.empty()) {
            IShellItem *si = nullptr;
            if (SUCCEEDED(SHCreateItemFromParsingName(parent.c_str(), nullptr, IID_IShellItem, (void **)&si))) {
                dlg->SetFolder(si);
                si->Release();
            }
        }
        const HRESULT shown = dlg->Show(GetAncestor(v->hwnd, GA_ROOT));
        if (FAILED(shown) && shown != HRESULT_FROM_WIN32(ERROR_CANCELLED)) tell(v, false, "Windows cannot show the folder dialog.");
        if (SUCCEEDED(shown)) {
            IShellItem *si = nullptr;
            if (SUCCEEDED(dlg->GetResult(&si))) {
                PWSTR path = nullptr;
                if (SUCCEEDED(si->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                    result = path;
                    CoTaskMemFree(path);
                }
                si->Release();
            }
        }
        dlg->Release();
    } else {
        tell(v, false, "Windows cannot show the folder dialog.");
    }
    if (init == S_OK || init == S_FALSE) CoUninitialize();
    return result;
}

void load_folder(View *v, const std::wstring &dir, bool test);
void take_files(View *v, const std::vector<std::wstring> &files, bool asked, int track = -1);

struct FileType { const wchar_t *name, *spec; };

// Files the user chose. *test is set when a test gave the path.
std::vector<std::wstring> pick_files(View *v, const wchar_t *title, const std::vector<FileType> &types, bool several)
{
    std::vector<std::wstring> list;
    PtvstTestInfo &ti = test_info();
    if (ti.open_dir[0] || ti.no_dialogs) {
        if (ti.open_dir[0]) list.push_back(ti.open_dir);
        ti.open_dir[0] = 0;
        return list;
    }
    HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IFileOpenDialog *dlg = nullptr;
    HRESULT shown = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_IFileOpenDialog, (void **)&dlg);
    if (SUCCEEDED(shown)) {
        DWORD opt = 0;
        dlg->GetOptions(&opt);
        dlg->SetOptions(opt | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST | (several ? (DWORD)FOS_ALLOWMULTISELECT : 0));
        dlg->SetTitle(title);
        std::vector<COMDLG_FILTERSPEC> spec;
        for (const FileType &t : types) spec.push_back({t.name, t.spec});
        dlg->SetFileTypes((UINT)spec.size(), spec.data());
        if (wchar_t d = link::status().drive) {  // the Tracker's card while it is open as a drive
            IShellItem *si = nullptr;
            if (SUCCEEDED(SHCreateItemFromParsingName((std::wstring(1, d) + L":\\Projects").c_str(), nullptr, IID_IShellItem, (void **)&si))) {
                dlg->SetFolder(si);
                si->Release();
            }
        }
        shown = dlg->Show(GetAncestor(v->hwnd, GA_ROOT));
        IShellItemArray *items = nullptr;
        DWORD count = 0;
        if (SUCCEEDED(shown) && SUCCEEDED(dlg->GetResults(&items))) {
            items->GetCount(&count);
            for (DWORD i = 0; i < count; i++) {
                IShellItem *si = nullptr;
                PWSTR path = nullptr;
                if (FAILED(items->GetItemAt(i, &si))) continue;
                if (SUCCEEDED(si->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) { list.push_back(path); CoTaskMemFree(path); }
                si->Release();
            }
            items->Release();
        }
        dlg->Release();
    }
    if (FAILED(shown) && shown != HRESULT_FROM_WIN32(ERROR_CANCELLED)) tell(v, false, "Windows cannot show the file dialog.");
    if (init == S_OK || init == S_FALSE) CoUninitialize();
    return list;
}

void open_project(View *v)
{
    if (!confirm_lost(v)) return;
    take_files(v, pick_files(v, L"Open: choose the project.mt of a Tracker project, or a MOD or IT module",
                             {{L"Tracker projects and modules", L"project.mt;*.mod;mod.*;*.it"}, {L"Tracker project (project.mt)", L"project.mt"},
                              {L"Modules (*.mod, *.it)", L"*.mod;mod.*;*.it"}}, false), true);
}

void import_files(View *v, int act)
{
    static const FileType all[] = {{L"All files PTVST can import", L"*.mod;mod.*;*.it;*.mtp;*.pti;*.mti;*.wav;*.mid;*.midi"}, {L"Modules (*.mod, *.it)", L"*.mod;mod.*;*.it"},
                                   {L"Tracker patterns (*.mtp)", L"*.mtp"}, {L"Tracker instruments (*.pti, *.mti)", L"*.pti;*.mti"}, {L"Samples (*.wav)", L"*.wav"}};
    static const wchar_t *const title[] = {L"Import: module, pattern, instrument or sample", L"Import a module as a new project", L"Import patterns",
                                           L"Import instruments", L"Import samples"};
    const int kind = act == aImportModule ? 1 : act == aImportPattern ? 2 : act == aImportInstrument ? 3 : act == aImportSample ? 4 : 0;
    std::vector<FileType> types(all + kind, kind ? all + kind + 1 : std::end(all));
    take_files(v, pick_files(v, title[kind], types, kind != 1), false);
}
// Reads the folder of the project shown again (after it was changed on the Tracker, for example).
void reload_project(View *v)
{
    std::wstring dir;
    {
        std::lock_guard<std::mutex> g(v->own.inst->lock);
        dir = from_utf8(v->own.inst->project.folder);
    }
    if (dir.empty() || !confirm_lost(v)) return;
    int row = v->cur_row, track = v->cur_track, pattern;
    {
        std::lock_guard<std::mutex> g(v->own.inst->lock);
        pattern = v->own.inst->project.pattern;
    }
    load_folder(v, dir, test_info().no_dialogs != 0);
    Instance &in = *v->own.inst;
    {
        std::lock_guard<std::mutex> g(in.lock);   // stay where we were, if that pattern is still there
        if (in.project.patterns.count(pattern) && pattern != in.project.pattern) {
            in.project.select_pattern(pattern);
            in.pattern_length = in.project.pat.length();
        }
    }
    v->cur_row = row;
    v->cur_track = track;
    in.project_rev++;
    redraw(v);
}

void take_project(View *v, Project &&p)
{
    Instance &in = *v->own.inst;
    bool same;                                   // Reload: the music goes on
    { std::lock_guard<std::mutex> g(in.lock); same = !p.folder.empty() && p.folder == in.project.folder; }
    if (!same) stop_for_project(v);
    {
        std::lock_guard<std::mutex> g(in.lock);
        in.project = std::move(p);
        in.saved = project_image(in.project);
        in.pattern_length = in.project.pat.length();
    }
    v->cur_row = 0;
    v->first_track = 0;
    v->late.clear();
    v->undo.clear(); v->redo.clear(); v->selecting = false; v->sg = song::State{}; v->song_row = v->song_top = 0;
    in.project_rev++;
    redraw(v);
}

// A MOD or IT becomes a new project. Its samples are written next to the settings, like edited samples.
void import_module_file(View *v, const std::wstring &path)
{
    std::vector<uint8_t> file;
    std::wstring name = path.substr(path.find_last_of(L"\\/") + 1), stem = name;
    if (!_wcsnicmp(name.c_str(), L"mod.", 4)) stem = name.substr(4);
    else stem.resize(name.find_last_of(L'.'));
    if (!read_bytes(path, file)) { tell(v, false, "Cannot read " + to_utf8(name)); return; }
    uint32_t hash = 2166136261u;                 // the same module again uses the same files
    for (uint8_t b : file) hash = (hash ^ b) * 16777619u;
    std::wstring dir = settings_path();
    size_t slash = dir.find_last_of(L'\\');
    if (slash == std::wstring::npos) return;
    dir = dir.substr(0, slash) + L"\\samples";
    CreateDirectoryW(dir.c_str(), nullptr);
    const std::string title = tracker_name(to_utf8(stem));
    auto wav = [&](int slot) {
        wchar_t b[40];
        swprintf(b, 40, L"_%08X_q%02d.wav", (unsigned)hash, slot + 1);     // q: quieter since 0.25.1, older projects keep their files
        return dir + L"\\" + from_utf8(title) + b;
    };
    Project p;
    ModuleReport rep;
    std::string err;
    HCURSOR old = SetCursor(LoadCursorW(nullptr, (LPCWSTR)IDC_WAIT));
    bool ok = import_module(file, title, wav, p, rep, err);
    SetCursor(old);
    if (!ok) { tell(v, false, "Not imported: " + to_utf8(name) + "\n" + err); return; }
    char b[160];
    snprintf(b, sizeof b, "Imported \"%s\" (%s): %d patterns, %d sample%s, %d channels%s", p.name.c_str(), rep.kind.c_str(), rep.patterns,
             rep.samples, rep.samples == 1 ? "" : "s", rep.channels, rep.notes.empty() ? "" : ". Some effects differ, see the log");
    take_project(v, std::move(p));
    set_screen(v, kScrPattern, -1);
    test_info().opened++;
    for (const std::string &n : rep.notes) logf("project", "  %s", n.c_str());
    std::string text = b;
    for (const std::string &n : rep.lost) text += "\n" + n;
    if (rep.lost.empty()) say(v, text, false); else tell(v, true, text);
}

// A pattern file goes to the first pattern without content, which is then shown.
bool import_pattern(View *v, const std::wstring &path, std::string &err)
{
    std::vector<uint8_t> file;
    if (!read_bytes(path, file)) { err = "Cannot read the file."; return false; }
    Instance &in = *v->own.inst;
    int number = 0;
    {
        std::lock_guard<std::mutex> g(in.lock);
        Project &p = in.project;
        uint8_t play_mode[kInstruments];
        for (int i = 0; i < kInstruments; i++) play_mode[i] = p.instrument[i].active ? p.instrument[i].play_mode : ce::kPlayModeUnknown;
        Pattern pat;
        if (!ce::read_pattern(file.data(), file.size(), 24, play_mode, pat, err)) return false;
        auto blank = [&](int n) {
            const Pattern *q = &p.pat;
            if (n != p.pattern) { auto it = p.patterns.find(n); if (it == p.patterns.end()) return true; q = &it->second; }
            for (const Track &t : q->track) for (const Step &s : t.step) if (s.note != kNoteEmpty || s.fx[0].type || s.fx[1].type || s.volume != -1 || s.micromove >= 0) return false;
            return true;
        };
        for (int n = 1; n <= kMaxPattern && !number; n++) if (blank(n)) number = n;
        if (!number) { err = "All 255 patterns are in use."; return false; }
        p.select_pattern(number);
        p.pat = pat;
        p.patterns[number] = pat;
        in.pattern_length = pat.length();
        in.project_rev++;
    }
    v->undo.clear(); v->redo.clear(); v->selecting = false;
    v->cur_row = 0;
    set_screen(v, kScrPattern, -1);
    say(v, to_utf8(path.substr(path.find_last_of(L"\\/") + 1)) + " is now pattern " + std::to_string(number), false);
    return true;
}

// The track of the pattern at this place of the window, -1 = none
int track_at(const View *v, int x, int y)
{
    const Layout &L = v->L;
    if (v->screen != kScrPattern || L.track_w <= 0 || x < L.num_w || y < L.top_h || y >= L.grid_top + L.rows * L.row_h) return -1;
    const int i = (x - L.num_w) / L.track_w;
    return i < L.vis_tracks ? v->first_track + i : -1;
}

// Notes of MIDI files into the pattern shown, from this track on. No message boxes: the program the files are
// dragged from waits until this is done.
void take_midi(View *v, const std::vector<MidiBytes> &files, int track)
{
    if (files.empty()) return;
    if (track < 0) { say(v, "Drop MIDI files on a track of the pattern", true); return; }
    drop_stale_undo(v);
    std::vector<MidiPart> parts;
    std::string failed;
    for (const MidiBytes &f : files) {
        std::vector<MidiPart> more;
        std::string err;
        if (f.second.empty()) err = "Cannot read the file.";
        else if (read_midi(f.second.data(), f.second.size(), more, err)) for (MidiPart &p : more) parts.push_back(std::move(p));
        if (!err.empty()) failed += (failed.empty() ? "" : ", ") + to_utf8(f.first) + ": " + err;
    }
    if (parts.empty()) { say(v, "Not imported: " + failed, true); return; }
    Instance &in = *v->own.inst;
    MidiReport rep;
    {
        std::lock_guard<std::mutex> g(in.lock);
        Project &p = in.project;
        track = std::min(track, p.trackCount - 1);
        remember(v, p);
        rep = place_midi(parts, p, track, v->cur_instr);
        in.pattern_length = p.pat.length();
        in.project_rev++;
    }
    v->late.clear();
    v->selecting = false;
    v->cur_track = track; v->cur_col = 0; v->cur_row = 0;
    set_screen(v, kScrPattern, -1);
    std::string s = std::to_string(rep.notes) + (rep.notes == 1 ? " note" : " notes") + " on track " + std::to_string(track + 1);
    if (rep.tracks > 1) s += "-" + std::to_string(track + rep.tracks);
    if (rep.length) s += ", pattern now " + std::to_string(rep.length) + " steps";
    std::string lost;
    auto left = [&](int n, const char *why) { if (n) lost += (lost.empty() ? "" : ", ") + std::to_string(n) + " " + why; };
    left(rep.chords, "of chords");
    left(rep.close, "in the same step");
    left(rep.late, "after step 128");
    left(rep.range, "out of range");
    left(rep.missing, rep.missing == 1 ? "part without a track" : "parts without a track");
    if (!lost.empty()) s += ". Left out: " + lost;
    if (!failed.empty()) s += ". Not imported: " + failed;
    say(v, s, !failed.empty() || !rep.notes);
}

bool Dropped::over(POINT at, bool midi)
{
    const int now = midi ? track_at(v, at.x, at.y) : -1;
    if (now != track) { track = now; redraw(v); }
    return !midi || now >= 0;
}
void Dropped::leave() { if (track >= 0) { track = -1; redraw(v); } }
void Dropped::drop(POINT at, std::vector<std::wstring> files, std::vector<MidiBytes> midi)
{
    take_midi(v, midi, track_at(v, at.x, at.y));
    if (files.empty()) return;           // these may ask something: only after the drop is over
    auto *list = new std::vector<std::wstring>(std::move(files));
    if (!PostMessageW(v->hwnd, kMsgFiles, (WPARAM)list, 0)) delete list;
}

// Files from a dialog or dropped on the window. track: for MIDI files, -1 = the one of the cursor. asked: the user already agreed that the project shown goes away.
void take_files(View *v, const std::vector<std::wstring> &files, bool asked, int track)
{
    std::string failed;
    std::vector<MidiBytes> midi;
    int done = 0;
    bool silent = false;
    for (const std::wstring &path : files) {
        const std::wstring name = path.substr(path.find_last_of(L"\\/") + 1);
        const DWORD attr = GetFileAttributesW(path.c_str());
        const bool folder = attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
        if (folder || !_wcsicmp(name.c_str(), L"project.mt") || is_module_name(path)) {      // takes the place of the project
            if (!asked && !confirm_lost(v)) return;
            if (folder) load_folder(v, path, test_info().no_dialogs != 0);
            else if (is_module_name(path)) import_module_file(v, path);
            else load_folder(v, path.substr(0, path.size() - name.size() - 1), test_info().no_dialogs != 0);
            return;
        }
        if (is_midi_name(path)) {
            midi.push_back({name, {}});
            read_bytes(path, midi.back().second);
            continue;
        }
        std::string err;
        const size_t dot = name.find_last_of(L'.');
        if (dot != std::wstring::npos && !_wcsicmp(name.c_str() + dot, L".mtp")) {
            if (import_pattern(v, path, err)) continue;
        } else if (import_file(v, path, &silent)) { done++; continue; }
        failed += "\n" + to_utf8(name) + (err.empty() ? "" : ": " + err);
    }
    if (done && !silent) say(v, std::to_string(done) + (done == 1 ? " instrument" : " instruments") + " imported", false);
    take_midi(v, midi, track < 0 ? v->cur_track : track);
    if (!failed.empty()) tell(v, false, "Not imported:" + failed);
}
void load_folder(View *v, const std::wstring &dir, bool test)
{
    Instance &in = *v->own.inst;
    Project p;
    LoadReport rep;
    std::string err;
    std::string dir8 = to_utf8(dir);
    if (!load_project_folder(dir, p, rep, err)) {
        logf("project", "instance %d: open \"%s\" failed: %s", in.id, dir8.c_str(), err.c_str());
        test_info().open_failed++;
        std::wstring msg = L"This folder is not a Tracker project:\n" + dir + L"\n\n" + from_utf8(err);
        if (!test) MessageBoxW(v->hwnd, msg.c_str(), L"PTVST", MB_OK | MB_ICONWARNING);
        return;
    }
    logf("project", "instance %d: opened \"%s\": project v%d, %d tracks, %d patterns, %d instruments, song %zu, tempo %.1f",
         in.id, dir8.c_str(), rep.project_version, p.trackCount, rep.patterns, rep.instruments, p.song.size(), p.tempo);
    for (const std::string &s : rep.problems) logf("project", "  skipped %s", s.c_str());
    say(v, "Opened: " + dir8, false);
    take_project(v, std::move(p));
    test_info().opened++;
    redraw(v);
}

// ---- menus ----
// Entries of the standalone program: menu 0 = AUDIO, others = its submenus. May run under in.lock.
void host_entries(View *v, int menu, std::vector<MenuEntry> &out)
{
    out.clear();
    if (!v->own.host) return;
    std::vector<HostEntry> list;
    v->own.host->build(v->own.host->ctx, menu, list);
    for (HostEntry &e : list)
        out.push_back({(MenuKind)e.kind, e.kind == HostEntry::Sub ? e.id : aHost + e.id, e.text, e.keys, e.check, e.radio, e.dis, {}});
}

constexpr int kSubImport = 900, kSubExport = 901, kSubZoom = 902, kSubFont = 903, kSubSteps = 904, kSubEditStep = 905;      // submenus of the editor itself; those of the standalone program have small numbers
void sub_entries(View *v, int sub, std::vector<MenuEntry> &out)
{
    if (sub < kSubImport) { host_entries(v, sub, out); return; }
    out.clear();
    auto choice = [&](int act, const std::string &t, bool on) { out.push_back({kMenuItem, act, t, "", on, true, false, {}}); };
    if (sub == kSubZoom) {
        const int now = settings().display_zoom;
        for (int pct : {0, 100, 125, 150, 175, 200})
            choice(aZoom + pct, pct ? std::to_string(pct) + " %" : "Automatic (" + std::to_string(window_dpi(v->hwnd) * 100 / 96) + " %)", now == pct);
        return;
    }
    if (sub == kSubFont) {
        choice(aFontAuto, "Automatic", v->zoom == 0);
        for (int px : {10, 12, 14, 16, 18, 20, 24}) choice(aFont + px, std::to_string(px) + " px", v->zoom == px);
        return;
    }
    if (sub == kSubSteps) {
        for (int n : {16, 32, 48, 64, 96, 128}) choice(aSteps + n, std::to_string(n), v->own.inst->pattern_length.load() == n);
        out.push_back({kMenuInfo, 0, "Any other: Length in the title bar", "", false, false, false, {}});
        return;
    }
    if (sub == kSubEditStep) {
        for (int n : {0, 1, 2, 3, 4, 6, 8, 12, 16}) choice(aEditStep + n, n ? std::to_string(n) : "0 (stay)", settings().edit_step == n);
        out.push_back({kMenuInfo, 0, "Also Shift + and Shift -", "", false, false, false, {}});
        return;
    }
    auto add = [&](int act, const char *t, const char *files) { out.push_back({kMenuItem, act, t, files, false, false, false, {}}); };
    if (sub == kSubExport) {
        add(aExportProject, "Project...", "MT");
        add(aExportInstruments, "Instruments...", "PTI");
        add(aExportSamples, "Samples...", "WAV");
        add(aExportStems, "Stems...", "WAV");
        out.push_back({kMenuSep, 0, "", "", false, false, false, {}});
        out.push_back({kMenuInfo, 0, "Stems omit Tracker FX and envelopes", "", false, false, false, {}});
        return;
    }
    add(aImportModule, "Module...", "MOD, IT");
    add(aImportPattern, "Pattern...", "MTP");
    add(aImportInstrument, "Instrument...", "PTI, MTI");
    add(aImportSample, "Sample...", "WAV");
    out.push_back({kMenuSep, 0, "", "", false, false, false, {}});
    add(aImport, "All files...", "");
}

void build_menu(View *v, int which, bool has_folder)
{
    std::vector<MenuEntry> &m = v->menu;
    m.clear();
    auto add = [&](MenuKind k, int act, const char *t, const char *keys = nullptr, bool check = false, bool radio = false,
                   bool dis = false) { m.push_back({k, act, t ? t : "", keys ? keys : "", check, radio, dis, {}}); };
    link::Status ls = link::status();
    switch (which) {
    case kMenuFile:
        add(kMenuItem, aNew, "New project");
        add(kMenuItem, aOpen, "Open project...", "Ctrl+O");
        add(kMenuItem, aSave, "Save", "Ctrl+S");
        add(kMenuItem, aSaveAs, "Save as...");
        add(kMenuItem, aReload, "Reload project", "Ctrl+R", false, false, !has_folder);
        add(kMenuItem, aShowFolder, "Show project folder", nullptr, false, false, !has_folder);
        add(kMenuSep, 0, nullptr);
        add(kMenuSub, kSubImport, "Import");
        add(kMenuSub, kSubExport, "Export");
        if (v->own.host) {
            add(kMenuSep, 0, nullptr);
            add(kMenuItem, aHost + kHostQuit, "Quit", "Alt+F4");
        }
        break;
    case kMenuEdit: {
        const bool pat = v->screen == kScrPattern, on_song = v->screen == kScrSong, sng = on_song && v->own.inst->rec;
        add(kMenuItem, aRec, "Record mode", "Esc", v->own.inst->rec != 0);
        add(kMenuSep, 0, nullptr);
        add(kMenuItem, aPrevPattern, "Previous pattern", "Ctrl+PgUp");
        add(kMenuItem, aNextPattern, "Next pattern", "Ctrl+PgDn");
        add(kMenuItem, aNamePattern, "Name pattern...", "Double click");
        add(kMenuItem, aFirstStep, "First step", "Home");
        add(kMenuItem, aLastStep, "Last step", "End");
        add(kMenuSep, 0, nullptr);
        add(kMenuItem, aUndo, "Undo", "Ctrl+Z", false, false, !(pat && !v->undo.empty()) && !(on_song && !v->sg.undo.empty()));
        add(kMenuItem, aCut, "Cut", "Ctrl+X", false, false, !pat);
        add(kMenuItem, aCopy, "Copy", "Ctrl+C", false, false, !pat && !on_song);
        add(kMenuItem, aPaste, "Paste", "Ctrl+V", false, false, !(pat && !v->clipboard.empty()) && !(sng && v->sg.copied));
        add(kMenuItem, aDelete, "Delete", "Del", false, false, !pat && !sng && !(on_song && v->sg.place == song::kList));
        add(kMenuInfo, 0, "Shift+arrows selects steps");
        add(kMenuSep, 0, nullptr);
        add(kMenuItem, aPrefs, "Preferences...");
        break;
    }
    case kMenuView:
        add(kMenuItem, aFill, "Fill...", "Ctrl+F");
        add(kMenuSep, 0, nullptr);
        add(kMenuItem, aScrPattern, "Pattern", "F1", v->screen == kScrPattern, true);
        add(kMenuItem, aScrParams, "Instrument Parameters", "F2", v->screen == kScrParams && v->params_page == 0, true);
        add(kMenuItem, aScrEffects, "Instrument Effects", "F2 F2", v->screen == kScrParams && v->params_page == 1, true);
        add(kMenuItem, aScrLoader, "Sample Loader", "F3", v->screen == kScrLoader, true);
        add(kMenuItem, aScrSample, "Sample Editor", "F4", v->screen == kScrSample, true);
        add(kMenuItem, aScrPlayback, "Sample Playback", "F4 F4", v->screen == kScrPlayback, true);
        add(kMenuItem, aScrRecorder, "Sample Recorder", nullptr, v->screen == kScrRecorder, true);
        add(kMenuItem, aScrEnvelopes, "Instrument Envelopes", "F5", v->screen == kScrEnvelopes, true);
        add(kMenuItem, aScrMixer, "Mixer", "F6", v->screen == kScrMixer, true);
        add(kMenuItem, aScrPerformance, "Performance", "F7", v->screen == kScrPerformance, true);
        add(kMenuItem, aScrConfig, "Project Config", "F8", v->screen == kScrConfig, true);
        add(kMenuItem, aScrSong, "Song mode", "F9", v->screen == kScrSong, true);
        add(kMenuSep, 0, nullptr);
        add(kMenuItem, aMicView, "Micro-move and Volume", "Ctrl+M", v->mic_view, false, v->screen != kScrPattern);
        add(kMenuItem, aPrevInstr, "Previous instrument", "Ctrl+Up", false, false, v->cur_instr == 0);
        add(kMenuItem, aNextInstr, "Next instrument", "Ctrl+Down", false, false, v->cur_instr == kInstruments - 1);
        break;
    case kMenuTrack:
        add(kMenuSub, kSubSteps, "Steps per pattern");
        add(kMenuSub, kSubEditStep, "Steps after a note", std::to_string(settings().edit_step).c_str());
        add(kMenuSep, 0, nullptr);
        add(kMenuItem, aMixdown, "Song mixdown...", "WAV");
        break;
    case kMenuHardware:
        add(kMenuItem, aVst, "VST mode", nullptr, ls.port == link::Port::kVst && ls.control, false,
            ls.port == link::Port::kNone || ls.waiting);
        add(kMenuItem, aDrive, "Card as drive", nullptr, ls.flags > 0 && (ls.flags & link::kFlagStorage), false,
            ls.port == link::Port::kNone || (ls.port == link::Port::kVst && !ls.open) || ls.waiting);
        break;
    }
}

// One level of a menu at x, y. When it does not fit to the right it opens to the left of left_of (0 = moves in).
void draw_menu_level(View *v, HDC dc, std::vector<MenuEntry> &menu, int x, int y, int left_of, int hover, RECT &box)
{
    const Layout &L = v->L;
    int item_h = L.row_h + 4, sep_h = 7, head_h = L.row_h + 2, info_h = L.row_h + 2;
    int tw = 14, kw = 0, h = 6, arrow = 0, info = 0;
    for (const MenuEntry &m : menu) {
        int &widest = m.kind == kMenuInfo ? info : tw;           // a note may run below the key column
        if ((int)m.text.size() > widest) widest = (int)m.text.size();
        if ((int)m.keys.size() > kw) kw = (int)m.keys.size();
        if (m.kind == kMenuSub) arrow = 2;
        h += m.kind == kMenuSep ? sep_h : m.kind == kMenuHead ? head_h : m.kind == kMenuInfo ? info_h : item_h;
    }
    int w = L.char_w * (4 + tw + (kw ? kw + 4 : 2) + arrow);
    w = std::max(w, L.char_w * (4 + info));
    if (x + w > v->w - 2) x = left_of ? left_of - w : v->w - 2 - w;
    if (x < 2) x = 2;
    if (left_of && y + h > v->h - 2) y = v->h - 2 - h;            // a submenu may move up
    if (y < 2) y = 2;
    fill(dc, x + 5, y + 6, w, h, 0x000000);                       // shadow
    fill(dc, x, y, w, h, kMenuBg);
    frame(dc, {x, y, x + w, y + h}, 1, kMenuEdge);
    box = {x, y, x + w, y + h};
    int yy = y + 3;
    for (size_t i = 0; i < menu.size(); i++) {
        MenuEntry &m = menu[i];
        m.r = {0, 0, 0, 0};
        if (m.kind == kMenuSep) {
            fill(dc, x + L.char_w, yy + sep_h / 2, w - 2 * L.char_w, 1, kMenuEdge);
            yy += sep_h;
            continue;
        }
        if (m.kind == kMenuHead) {
            text(dc, x + L.char_w, yy + (head_h - L.char_h) / 2, m.text.c_str(), kMenuMark);
            yy += head_h;
            continue;
        }
        if (m.kind == kMenuInfo) {
            text(dc, x + 2 * L.char_w, yy + (info_h - L.char_h) / 2, m.text.c_str(), kMenuDim);
            yy += info_h;
            continue;
        }
        m.r = {x + 3, yy, x + w - 3, yy + item_h};
        bool open = m.kind == kMenuSub && m.act == v->sub_open;
        if (((int)i == hover || open) && !m.dis) fill(dc, m.r.left, m.r.top, w - 6, item_h, kMenuHi);
        if (m.check) {
            int cx = x + L.char_w + 1, cy = yy + item_h / 2, s = L.char_h / 4 + 1;
            HPEN pen = CreatePen(PS_SOLID, s > 2 ? 2 : 1, rgb(kMenuMark));
            HGDIOBJ op = SelectObject(dc, pen);
            if (m.radio) {
                HBRUSH br = CreateSolidBrush(rgb(kMenuMark));
                HGDIOBJ ob = SelectObject(dc, br);
                Ellipse(dc, cx - s + 1, cy - s + 1, cx + s, cy + s);
                SelectObject(dc, ob);
                DeleteObject(br);
            } else {
                POINT p[3] = {{cx - s - 1, cy}, {cx - 1, cy + s}, {cx + s + 2, cy - s - 1}};
                Polyline(dc, p, 3);
            }
            SelectObject(dc, op);
            DeleteObject(pen);
        }
        int ty = yy + (item_h - L.char_h) / 2;
        text(dc, x + 3 * L.char_w + L.char_w / 2, ty, m.text.c_str(), m.dis ? kMenuOff : kBarText);
        if (!m.keys.empty())
            text(dc, x + w - L.char_w * (2 + arrow + (int)m.keys.size()), ty, m.keys.c_str(), m.dis ? kMenuOff : kMenuDim);
        if (m.kind == kMenuSub) {                                 // arrow to the right
            int s = L.char_h / 4, ax = x + w - 2 * L.char_w, ay = yy + item_h / 2;
            POINT p[3] = {{ax, ay - s}, {ax + s, ay}, {ax, ay + s}};
            uint32_t c = m.dis ? kMenuOff : kBarText;
            HGDIOBJ op = SelectObject(dc, GetStockObject(DC_PEN)), ob = SelectObject(dc, GetStockObject(DC_BRUSH));
            SetDCPenColor(dc, rgb(c));
            SetDCBrushColor(dc, rgb(c));
            Polygon(dc, p, 3);
            SelectObject(dc, op);
            SelectObject(dc, ob);
        }
        yy += item_h;
    }
}

// What the last paint showed, for the tests
int menu_test_info(const std::vector<MenuEntry> &menu, int max, int (*rect)[4], int *flags, char (*label)[40])
{
    int k = 0;
    for (const MenuEntry &m : menu) {
        if ((m.kind != kMenuItem && m.kind != kMenuSub) || k >= max) continue;
        rect[k][0] = m.r.left; rect[k][1] = m.r.top; rect[k][2] = m.r.right; rect[k][3] = m.r.bottom;
        flags[k] = (m.dis ? 0 : 1) | (m.check ? 2 : 0);
        snprintf(label[k], sizeof label[k], "%s", m.text.c_str());
        k++;
    }
    return k;
}

// ---- EDIT > Preferences: a window of its own above the editor, like the settings of BlissDaw ----
// One line per entry: kMenuSub is a field that opens a list, kMenuItem a switch, or a button when it ends in "...".
bool is_button(const MenuEntry &m) { return m.text.size() > 3 && !m.text.compare(m.text.size() - 3, 3, "..."); }

void build_prefs(View *v)
{
    std::vector<MenuEntry> &m = v->prefs_rows;
    m.clear();
    auto add = [&](MenuKind k, int act, const std::string &t, const std::string &value = "", bool check = false, bool dis = false) {
        m.push_back({k, act, t, value, check, false, dis, {}});
    };
    if (v->prefs_tab == kPrefAudio && v->own.host) { host_entries(v, 0, m); return; }
    const Settings s = settings();
    if (v->prefs_tab == kPrefDisplay) {
        add(kMenuSub, kSubZoom, "Display zoom", s.display_zoom ? std::to_string(s.display_zoom) + " %" : "Automatic (" + std::to_string(window_dpi(v->hwnd) * 100 / 96) + " %)");
        add(kMenuSub, kSubFont, "Font size", v->zoom ? std::to_string(v->zoom) + " px" : "Automatic");
        add(kMenuSep, 0, "");
        add(kMenuInfo, 0, "The zoom enlarges everything, as far as it fits the window.");
        add(kMenuInfo, 0, "Font size also: Ctrl+Wheel, Ctrl+ +/-, Ctrl+0");
        return;
    }
    add(kMenuHead, 0, "Tracker");
    add(kMenuItem, aPadFeedback, "Light pads when pressed", "", s.pad_feedback);
    add(kMenuItem, aArrowRepeat, "Repeat held arrow buttons", "", s.arrow_repeat);
    add(kMenuSep, 0, "");
    add(kMenuItem, aOpenLog, "Open log file...", "", false, !log_path()[0]);
    add(kMenuInfo, 0, PTVST_NAME " " PTVST_VERSION ", free software");
}

void draw_prefs(View *v, HDC dc)
{
    const Layout &L = v->L;
    PtvstTestInfo &ti = test_info();
    build_prefs(v);
    const int cw = L.char_w, w = std::min(cw * 80, v->w - 2 * cw), space = v->h - L.top_h - 8;
    const int line = std::min(L.row_h + 8, space / 14), h = line * 14, x = (v->w - w) / 2, y = L.top_h + 4 + std::max(0, (space - h) / 3);
    const int ty = (line - L.char_h) / 2, chars = w / cw, value_x = x + cw * std::min(26, chars / 2);
    fill(dc, x + 6, y + 7, w, h, 0x000000);
    fill(dc, x, y, w, h, kMenuBg);
    fill(dc, x, y, w, line, kBarLine);
    text(dc, x + cw, y + ty, "PREFERENCES", kMenuMark);
    frame(dc, {x, y, x + w, y + h}, 1, kMenuEdge);
    v->prefs_box = {x, y, x + w, y + h};
    v->prefs_close = {x + w - 3 * cw, y, x + w, y + line};
    text(dc, x + w - 2 * cw, y + ty, "x", kBarText);
    int tx = x + cw, yy = y + line + line / 3;
    for (int i = 0; i < kPrefTabs; i++) {
        v->prefs_tabs[i] = {};
        if (i == kPrefAudio && !v->own.host) continue;       // in a DAW the audio device is the DAW's
        const RECT r = {tx, yy, tx + cw * 12, yy + line};
        v->prefs_tabs[i] = r;
        fill(dc, r.left, r.top, cw * 12, line, i == v->prefs_tab ? kMenuHi : kBarLine);
        if (i == v->prefs_tab) fill(dc, r.left, r.bottom - 2, cw * 12, 2, kMenuMark);
        text(dc, r.left + (cw * 12 - (int)strlen(kPrefTitles[i]) * cw) / 2, yy + ty, kPrefTitles[i], i == v->prefs_tab ? kBarText : kMenuDim);
        tx += cw * 13;
    }
    yy += line + line / 3;
    RECT value{};
    for (size_t i = 0; i < v->prefs_rows.size(); i++) {
        MenuEntry &m = v->prefs_rows[i];
        m.r = {};
        auto cut = [&](const std::string &t, int from) { return screens::cut(t, std::max(4, (x + w - from) / cw - 1)); };
        if (m.kind == kMenuSep) { fill(dc, x + cw, yy + line / 4, w - 2 * cw, 1, kMenuEdge); yy += line / 2; continue; }
        if (m.kind == kMenuHead || m.kind == kMenuInfo) {
            text(dc, x + cw, yy + ty, cut(m.text, x + cw).c_str(), m.kind == kMenuHead ? kMenuMark : kMenuDim);
            yy += line;
            continue;
        }
        m.r = {x + 3, yy, x + w - 3, yy + line};
        if ((int)i == v->prefs_hover && !m.dis) fill(dc, m.r.left, m.r.top, w - 6, line, kMenuHi);
        const uint32_t color = m.dis ? kMenuOff : kBarText;
        const RECT box = {value_x, yy + 2, x + w - cw, yy + line - 2};
        if (m.kind == kMenuSub) {
            text(dc, x + cw, yy + ty, m.text.c_str(), color);
            fill(dc, box.left, box.top, box.right - box.left, box.bottom - box.top, kBarLine);
            const bool open = v->sub_open == m.act;
            frame(dc, box, 1, open ? kMenuMark : kMenuEdge);
            text(dc, box.left + cw / 2, yy + ty, cut(m.keys, box.left + 3 * cw).c_str(), color);
            text(dc, box.right - 2 * cw, yy + ty, "v", m.dis ? kMenuOff : kMenuDim);
            if (open) value = box;
        } else if (is_button(m)) {
            const int bw = ((int)m.text.size() + 2) * cw;
            fill(dc, value_x, box.top, bw, box.bottom - box.top, kBarLine);
            frame(dc, {value_x, box.top, value_x + bw, box.bottom}, 1, kMenuEdge);
            text(dc, value_x + cw, yy + ty, m.text.c_str(), color);
        } else {
            const int side = L.char_h * 3 / 4, by = yy + (line - side) / 2;
            fill(dc, value_x, by, side, side, kBarLine);
            frame(dc, {value_x, by, value_x + side, by + side}, 1, kMenuEdge);
            if (m.check) fill(dc, value_x + 3, by + 3, side - 6, side - 6, kMenuMark);
            text(dc, value_x + side + cw, yy + ty, m.text.c_str(), color);
        }
        if (ti.prefs_count < 16) {
            const int k = ti.prefs_count++;
            for (int c = 0; c < 4; c++) ti.prefs_item[k][c] = (&m.r.left)[c];
            ti.prefs_flags[k] = (m.dis ? 0 : 1) | (m.check ? 2 : 0);
            snprintf(ti.prefs_text[k], sizeof ti.prefs_text[k], "%s", m.text.c_str());
            snprintf(ti.prefs_value[k], sizeof ti.prefs_value[k], "%s", m.keys.c_str());
        }
        yy += line;
    }
    for (int i = 0; i < kPrefTabs; i++) for (int c = 0; c < 4; c++) ti.prefs_tab_rect[i][c] = (&v->prefs_tabs[i].left)[c];
    for (int c = 0; c < 4; c++) ti.prefs_box[c] = (&v->prefs_box.left)[c];
    if (v->sub_open < 0) return;
    sub_entries(v, v->sub_open, v->sub);
    draw_menu_level(v, dc, v->sub, value.left, value.bottom, v->w - 2, v->sub_hover, v->sub_box);
    ti.sub_count = menu_test_info(v->sub, 48, ti.sub_item, ti.sub_item_flags, ti.sub_item_text);
}

void draw_menu(View *v, HDC dc, bool has_folder)
{
    PtvstTestInfo &ti = test_info();
    ti.menu_open = v->menu_open;
    ti.sub_open = v->sub_open;
    ti.btn_play[0] = v->btn_play.left; ti.btn_play[1] = v->btn_play.top;
    ti.btn_play[2] = v->btn_play.right; ti.btn_play[3] = v->btn_play.bottom;
    ti.btn_tempo[0] = v->btn_tempo.left; ti.btn_tempo[1] = v->btn_tempo.top;
    ti.btn_tempo[2] = v->btn_tempo.right; ti.btn_tempo[3] = v->btn_tempo.bottom;
    for (int i = 0; i < kMenus; i++) {
        int *bar = i == kMenuHardware ? ti.hardware_menu : ti.mbar[i];
        bar[0] = v->mbar[i].left; bar[1] = v->mbar[i].top;
        bar[2] = v->mbar[i].right; bar[3] = v->mbar[i].bottom;
    }
    for (int i = 0; i < 4; i++) ti.btn_length[i] = (&v->btn_length.left)[i];
    ti.menu_count = ti.sub_count = ti.prefs_count = 0;
    ti.prefs = v->prefs; ti.prefs_tab = v->prefs_tab;
    if (v->prefs) { draw_prefs(v, dc); return; }
    if (v->menu_open < 0) return;
    build_menu(v, v->menu_open, has_folder);
    const RECT &title = v->mbar[v->menu_open];
    draw_menu_level(v, dc, v->menu, title.left, title.bottom, 0, v->menu_hover, v->menu_box);
    ti.menu_count = menu_test_info(v->menu, 48, ti.menu_item, ti.menu_item_flags, ti.menu_item_text);
    if (v->sub_open < 0) return;
    sub_entries(v, v->sub_open, v->sub);
    for (const MenuEntry &m : v->menu)
        if (m.kind == kMenuSub && m.act == v->sub_open)
            draw_menu_level(v, dc, v->sub, v->menu_box.right - 4, m.r.top - 3, v->menu_box.left + 4, v->sub_hover, v->sub_box);
    ti.sub_count = menu_test_info(v->sub, 48, ti.sub_item, ti.sub_item_flags, ti.sub_item_text);
}
void set_sub(View *v, int sub)                // opens a submenu, -1 closes it
{
    v->sub_keys = false;
    if (v->sub_open == sub) return;
    v->sub_open = sub;
    v->sub_hover = -1;
    v->sub_box = {0, 0, 0, 0};
    if (sub >= 0) sub_entries(v, sub, v->sub);
    else v->sub.clear();
    redraw(v);
}

void open_menu(View *v, int which)
{
    set_sub(v, -1);
    v->prefs = false;
    bool has_folder;
    {
        std::lock_guard<std::mutex> g(v->own.inst->lock);
        has_folder = !v->own.inst->project.folder.empty();
    }
    v->menu_open = which;
    v->menu_hover = -1;
    v->menu_box = {0, 0, 0, 0};           // set again by the next paint
    build_menu(v, which, has_folder);     // for the keys before the next paint
    if (v->hwnd && GetCapture() != v->hwnd) SetCapture(v->hwnd);   // a click anywhere closes it
    redraw(v);
}

void close_menu(View *v)
{
    if (v->menu_open < 0) return;
    set_sub(v, -1);
    v->menu_open = -1;
    v->menu_hover = -1;
    if (v->hwnd && GetCapture() == v->hwnd) ReleaseCapture();
    redraw(v);
}

void open_in_shell(const wchar_t *path)
{
    if (test_info().no_dialogs) return;      // tests: no Explorer or editor windows
    ShellExecuteW(nullptr, L"open", path, nullptr, nullptr, SW_SHOWNORMAL);
}

void set_length(View *v, int steps);

void show_prefs(View *v, int tab)
{
    set_sub(v, -1);
    v->prefs = true;
    v->prefs_tab = tab;
    v->prefs_hover = -1;
    if (tab == kPrefAudio && v->own.host) v->own.host->refresh(v->own.host->ctx);      // devices may have changed
    redraw(v);
}
void close_prefs(View *v)
{
    set_sub(v, -1);
    v->prefs = false;
    redraw(v);
}

void menu_action(View *v, int act)
{
    Instance &in = *v->own.inst;
    logf("editor", "instance %d: menu action %d", in.id, act);
    switch (act) {
    case aNew: new_project(v); break;
    case aNamePattern: begin_name(v); break;
    case aSave: save_project(v, false, false); break;
    case aSaveAs: save_project(v, true, false); break;
    case aExportProject: save_project(v, true, true); break;
    case aExportSamples: save_samples(v); break;
    case aExportStems: save_stems(v); break;
    case aExportInstruments: save_instruments(v); break;
    case aMixdown: save_mixdown(v); break;
    case aPrefs: end_name(v, true); release_keys(v); show_prefs(v, kPrefDisplay); break;
    case aOpen: open_project(v); break;
    case aImport: case aImportModule: case aImportPattern: case aImportInstrument: case aImportSample: import_files(v, act); break;
    case aReload: reload_project(v); break;
    case aShowFolder: {
        std::wstring dir;
        {
            std::lock_guard<std::mutex> g(in.lock);
            dir = from_utf8(in.project.folder);
        }
        if (!dir.empty()) open_in_shell(dir.c_str());
        break;
    }
    case aVst: toggle_vst(); break;
    case aDrive: toggle_drive(); break;
    case aRec: toggle_rec(v); break;
    case aUndo: case aCut: case aCopy: case aPaste: case aDelete:
        if (v->screen == kScrSong) song_edit(v, act); else edit_pattern(v, act);
        break;
    case aPrevPattern: change_pattern(v, -1); break;
    case aNextPattern: change_pattern(v, 1); break;
    case aFirstStep: move_cursor(v, 0, 0, -kMaxSteps); break;
    case aLastStep: move_cursor(v, 0, 0, kMaxSteps); break;
    case aFill: set_screen(v, kScrPattern, -1); fill_open(v); break;
    case aMicView: v->mic_view = !v->mic_view; break;
    case aFontAuto: set_zoom(v, 0); break;
    case aPadFeedback: {
        Settings s = settings();
        s.pad_feedback = !s.pad_feedback;
        set_settings(s);
        break;
    }
    case aArrowRepeat: {
        Settings s = settings();
        s.arrow_repeat = !s.arrow_repeat;
        set_settings(s);
        break;
    }
    case aOpenLog: if (log_path()[0]) open_in_shell(log_path()); break;
    case aScrPattern: set_screen(v, kScrPattern, -1); break;
    case aScrParams: set_screen(v, kScrParams, 0); break;
    case aScrEffects: set_screen(v, kScrParams, 1); break;
    case aScrLoader: set_screen(v, kScrLoader, -1); break;
    case aScrSample: set_screen(v, kScrSample, -1); break;
    case aScrPlayback: set_screen(v, kScrPlayback, -1); break;
    case aScrSong: set_screen(v, kScrSong, -1); break;
    case aScrRecorder: set_screen(v, kScrRecorder, -1); break;
    case aScrEnvelopes: set_screen(v, kScrEnvelopes, -1); break;
    case aScrMixer: set_screen(v, kScrMixer, -1); break;
    case aScrPerformance: set_screen(v, kScrPerformance, -1); break;
    case aScrConfig: set_screen(v, kScrConfig, -1); break;
    case aPrevInstr: change_instr(v, -1); break;
    case aNextInstr: change_instr(v, 1); break;
    default:
        if (act >= aHost && v->own.host) v->own.host->action(v->own.host->ctx, act - aHost);
        else if (act > aFont && act < aFont + 100) set_zoom(v, act - aFont);
        else if (act >= aZoom && act <= aZoom + 200) {
            Settings s = settings();
            s.display_zoom = act - aZoom;
            set_settings(s);
        } else if (act >= aEditStep && act <= aEditStep + 16) set_edit_step(v, act - aEditStep);
        else if (act > aSteps && act <= aSteps + kMaxSteps) set_length(v, act - aSteps);
        break;
    }
    redraw(v);
}

int menu_bar_at(View *v, POINT pt)
{
    for (int i = 0; i < kMenus; i++)
        if (PtInRect(&v->mbar[i], pt)) return i;
    return -1;
}

bool usable(const MenuEntry &m) { return (m.kind == kMenuItem || m.kind == kMenuSub) && !m.dis; }

int menu_entry_at(const std::vector<MenuEntry> &menu, POINT pt)
{
    for (size_t i = 0; i < menu.size(); i++)
        if (usable(menu[i]) && PtInRect(&menu[i].r, pt)) return (int)i;
    return -1;
}

void prefs_use(View *v, int i)               // a line of the Preferences was clicked or Enter pressed on it
{
    const MenuEntry m = v->prefs_rows[i];
    if (m.kind != kMenuSub) { menu_action(v, m.act); return; }
    set_sub(v, m.act);
    v->sub_keys = true;
    for (size_t k = v->sub.size(); k-- > 0;)              // starts on the current choice, else on the first entry
        if (usable(v->sub[k]) && (v->sub[k].check || v->sub_hover < 0 || !v->sub[v->sub_hover].check)) v->sub_hover = (int)k;
}
void prefs_choose(View *v)                   // the entry of the open list
{
    if (v->sub_hover < 0 || v->sub_hover >= (int)v->sub.size() || !usable(v->sub[v->sub_hover])) return;
    const int act = v->sub[v->sub_hover].act;
    set_sub(v, -1);
    menu_action(v, act);
}

// True when the Preferences used the click. One beside them closes them.
bool prefs_click(View *v, int x, int y)
{
    if (!v->prefs) return false;
    const POINT pt = {x, y};
    if (v->sub_open >= 0) {
        if (PtInRect(&v->sub_box, pt)) {
            const int k = menu_entry_at(v->sub, pt);
            if (k >= 0) { v->sub_hover = k; prefs_choose(v); }
        } else set_sub(v, -1);
        return true;
    }
    if (!PtInRect(&v->prefs_box, pt)) { close_prefs(v); return menu_bar_at(v, pt) < 0; }
    if (PtInRect(&v->prefs_close, pt)) { close_prefs(v); return true; }
    for (int i = 0; i < kPrefTabs; i++) if (PtInRect(&v->prefs_tabs[i], pt)) { show_prefs(v, i); return true; }
    const int i = menu_entry_at(v->prefs_rows, pt);
    if (i >= 0) { v->prefs_hover = i; prefs_use(v, i); }
    return true;
}

void prefs_mouse_move(View *v, int x, int y)
{
    const POINT pt = {x, y};
    const bool list = v->sub_open >= 0;
    if (list && !PtInRect(&v->sub_box, pt)) return;
    int &hover = list ? v->sub_hover : v->prefs_hover;
    const int i = menu_entry_at(list ? v->sub : v->prefs_rows, pt);
    if (i != hover) { hover = i; redraw(v); }
}

// Up/Down go through the lines or the open list, Left/Right through the pages.
bool prefs_key(View *v, int vk, bool ctrl)
{
    if (!v->prefs) return false;
    if (ctrl) return vk != VK_OEM_PLUS && vk != VK_ADD && vk != VK_OEM_MINUS && vk != VK_SUBTRACT && vk != '0' && vk != VK_NUMPAD0;
    const bool list = v->sub_open >= 0;
    const std::vector<MenuEntry> &rows = list ? v->sub : v->prefs_rows;
    int &hover = list ? v->sub_hover : v->prefs_hover;
    const int n = (int)rows.size();
    switch (vk) {
    case VK_ESCAPE: if (list) set_sub(v, -1); else close_prefs(v); break;
    case VK_LEFT: case VK_RIGHT: case VK_TAB: {
        if (list) { if (vk == VK_LEFT) set_sub(v, -1); break; }
        int tab = v->prefs_tab;
        do tab = (tab + (vk == VK_LEFT ? kPrefTabs - 1 : 1)) % kPrefTabs; while (tab == kPrefAudio && !v->own.host);
        show_prefs(v, tab);
        break;
    }
    case VK_UP: case VK_DOWN: {
        const int d = vk == VK_DOWN ? 1 : -1;
        int i = hover;
        for (int k = 0; k < n; k++) {
            i = i < 0 ? (d > 0 ? 0 : n - 1) : (i + d + n) % n;
            if (usable(rows[i])) { hover = i; break; }
        }
        redraw(v);
        break;
    }
    case VK_RETURN: case VK_SPACE:
        if (list) prefs_choose(v);
        else if (hover >= 0 && hover < n && usable(rows[hover])) prefs_use(v, hover);
        break;
    }
    return true;
}

// A click while a menu is open, or on a menu title. True when the menu used it.
bool menu_click(View *v, int x, int y)
{
    POINT pt = {x, y};
    int bar = menu_bar_at(v, pt);
    if (v->menu_open >= 0) {
        if (v->sub_open >= 0 && PtInRect(&v->sub_box, pt)) {      // the submenu lies above the menu
            int k = menu_entry_at(v->sub, pt);
            if (k < 0) return true;
            int act = v->sub[k].act;
            close_menu(v);
            menu_action(v, act);
            return true;
        }
        int i = menu_entry_at(v->menu, pt);
        if (i >= 0) {
            int act = v->menu[i].act;
            if (v->menu[i].kind == kMenuSub) { set_sub(v, act); return true; }
            close_menu(v);
            menu_action(v, act);
            return true;
        }
        if (bar >= 0 && bar != v->menu_open) { open_menu(v, bar); return true; }
        if (bar < 0 && PtInRect(&v->menu_box, pt)) return true;   // heading, line, greyed entry: stays open
        close_menu(v);                                            // its title again, or anywhere else
        return true;
    }
    if (bar >= 0) {
        open_menu(v, bar);
        return true;
    }
    return false;
}

void menu_mouse_move(View *v, int x, int y)
{
    POINT pt = {x, y};
    int bar = menu_bar_at(v, pt);
    bool changed = bar != v->bar_hover;
    v->bar_hover = bar;
    if (v->menu_open >= 0) {
        if (bar >= 0 && bar != v->menu_open) {           // sliding along the titles switches menus
            open_menu(v, bar);
            return;
        }
        bool in_sub = v->sub_open >= 0 && PtInRect(&v->sub_box, pt);
        int k = in_sub ? menu_entry_at(v->sub, pt) : -1;
        if (k != v->sub_hover && (in_sub || !v->sub_keys)) {
            v->sub_hover = k;
            changed = true;
        }
        int i = in_sub ? v->menu_hover : menu_entry_at(v->menu, pt);
        if (i != v->menu_hover && (i >= 0 || PtInRect(&v->menu_box, pt))) {
            v->menu_hover = i;
            if (i >= 0) set_sub(v, v->menu[i].kind == kMenuSub ? v->menu[i].act : -1);
            changed = true;
        }
    }
    if (changed) redraw(v);
}

// Keys while a menu is open: arrows, Enter, Esc. All keys go to the menu meanwhile.
bool menu_key(View *v, int vk)
{
    if (v->menu_open < 0) return false;
    bool in_sub = v->sub_open >= 0 && v->sub_keys;
    const std::vector<MenuEntry> &menu = in_sub ? v->sub : v->menu;
    int &hover = in_sub ? v->sub_hover : v->menu_hover;
    const int n = (int)menu.size(), titles = kMenus;
    bool chosen = hover >= 0 && hover < n && usable(menu[hover]);
    auto enter_sub = [&]() {
        set_sub(v, v->menu[v->menu_hover].act);
        v->sub_keys = true;
        for (size_t i = v->sub.size(); i-- > 0;)          // starts on the current choice, else on the first entry
            if (usable(v->sub[i]) && (v->sub[i].check || v->sub_hover < 0 || !v->sub[v->sub_hover].check)) v->sub_hover = (int)i;
        redraw(v);
    };
    switch (vk) {
    case VK_ESCAPE: if (in_sub) set_sub(v, -1); else close_menu(v); break;
    case VK_LEFT: if (in_sub) set_sub(v, -1); else open_menu(v, (v->menu_open + titles - 1) % titles); break;
    case VK_RIGHT:
        if (in_sub) break;
        if (chosen && menu[hover].kind == kMenuSub) enter_sub();
        else open_menu(v, (v->menu_open + 1) % titles);
        break;
    case VK_UP:
    case VK_DOWN: {
        int d = vk == VK_DOWN ? 1 : -1, i = hover;
        for (int k = 0; k < n; k++) {
            i = i < 0 ? (d > 0 ? 0 : n - 1) : (i + d + n) % n;
            if (usable(menu[i])) break;
        }
        hover = i;
        if (!in_sub) set_sub(v, -1);
        redraw(v);
        break;
    }
    case VK_RETURN:
    case VK_SPACE:
        if (!chosen) break;
        if (menu[hover].kind == kMenuSub) enter_sub();
        else {
            int act = menu[hover].act;
            close_menu(v);
            menu_action(v, act);
        }
        break;
    }
    return true;
}

// ---- the name of a pattern ----
// On the song screen the pattern of the entry chosen, else (or with shown) the one in the title bar.
void begin_name(View *v, bool shown)
{
    Instance &in = *v->own.inst;
    {
        std::lock_guard<std::mutex> g(in.lock);
        const Project &p = in.project;
        v->naming = !shown && v->screen == kScrSong && v->song_row < (int)p.song.size() ? p.song[v->song_row] : p.pattern;
        auto it = p.pattern_name.find(v->naming);
        v->name_text = it == p.pattern_name.end() ? std::string() : it->second;
    }
    release_keys(v);
    redraw(v);
}

void end_name(View *v, bool keep)
{
    if (!v->naming) return;
    Instance &in = *v->own.inst;
    std::string &s = v->name_text;
    s.erase(0, std::min(s.size(), s.find_first_not_of(' ')));
    while (!s.empty() && s.back() == ' ') s.pop_back();
    if (keep) {
        std::lock_guard<std::mutex> g(in.lock);
        if (s.empty()) in.project.pattern_name.erase(v->naming);
        else in.project.pattern_name[v->naming] = s;
        in.project_rev++;
    }
    v->naming = 0;
    redraw(v);
}

void name_char(View *v, unsigned c)
{
    if (c >= 32 && c < 127 && v->name_text.size() < ce::kPatternName) v->name_text += (char)c;
    redraw(v);
}

// All keys go to the name while it is being typed; the characters themselves come as WM_CHAR.
bool name_key(View *v, int vk)
{
    if (!v->naming) return false;
    if (vk == VK_RETURN || vk == VK_ESCAPE) end_name(v, vk == VK_RETURN);
    else if (vk == VK_BACK && !v->name_text.empty()) v->name_text.pop_back();
    else if (vk == VK_DELETE) v->name_text.clear();
    redraw(v);
    return true;
}

// ---- tempo in the title bar (PTVST.exe; in a DAW the tempo comes from the host) ----
void set_tempo(View *v, double bpm)
{
    Instance &in = *v->own.inst;
    bpm = std::clamp(bpm, 20.0, 999.0);
    {
        std::lock_guard<std::mutex> g(in.lock);
        in.project.tempo = (float)bpm;
        in.local_tempo = bpm;
        in.project_rev++;
    }
    redraw(v);
}

double current_tempo(View *v)
{
    std::lock_guard<std::mutex> g(v->own.inst->lock);
    return project_tempo(v->own.inst->project);
}

int current_length(View *v)
{
    std::lock_guard<std::mutex> g(v->own.inst->lock);
    return v->own.inst->project.pat.length();
}

// Steps of the pattern shown, for all its tracks. Steps behind the end are kept and come back when it gets longer.
void set_length(View *v, int steps)
{
    Instance &in = *v->own.inst;
    steps = std::clamp(steps, 1, kMaxSteps);
    {
        std::lock_guard<std::mutex> g(in.lock);
        Project &p = in.project;
        if (std::all_of(std::begin(p.pat.track), std::end(p.pat.track), [&](const Track &t) { return t.length + 1 == steps; })) return;
        const bool more = (int)(GetTickCount() - v->length_at) < 1500 && !v->undo.empty() && v->undo.size() == v->length_undo &&
                          v->undo.back().pattern == p.pattern;
        if (!more) remember(v, p);
        for (Track &t : p.pat.track) t.length = (uint8_t)(steps - 1);
        in.pattern_length = steps;
        in.project_rev++;
        v->cur_row = std::min(v->cur_row, steps - 1);
        v->selecting = false;
        v->length_at = GetTickCount();
        v->length_undo = v->undo.size();
    }
    redraw(v);
}

void begin_tempo(View *v, int length)        // typing the tempo, the length or the steps after a note
{
    char b[32];
    v->edit_length = length;
    if (length) snprintf(b, sizeof b, "%d", length == View::kStep ? settings().edit_step : current_length(v));
    else snprintf(b, sizeof b, "%.1f", current_tempo(v));
    v->tempo_text = b;
    v->tempo_edit = v->tempo_fresh = true;
    redraw(v);
}

void end_tempo(View *v, bool keep)
{
    if (!v->tempo_edit) return;
    v->tempo_edit = false;
    double bpm = atof(v->tempo_text.c_str());
    if (v->edit_length == View::kStep) { if (keep && !v->tempo_fresh && !v->tempo_text.empty()) set_edit_step(v, (int)bpm); }
    else if (v->edit_length) { if (keep && !v->tempo_fresh && bpm >= 1) set_length(v, (int)bpm); }
    else if (keep && !v->tempo_fresh && bpm >= 20 && bpm <= 999) set_tempo(v, bpm);
    redraw(v);
}

// True when the key belonged to the tempo field. Any other key accepts the tempo and then works as usual.
bool tempo_key(View *v, int vk)
{
    if (!v->tempo_edit) return false;
    char c = vk >= '0' && vk <= '9' ? (char)vk : vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9 ? (char)('0' + vk - VK_NUMPAD0)
             : vk == VK_OEM_PERIOD || vk == VK_OEM_COMMA || vk == VK_DECIMAL ? '.' : 0;
    if (v->edit_length && c == '.') return true;
    if (c || vk == VK_BACK) {
        if (v->tempo_fresh) v->tempo_text.clear();
        v->tempo_fresh = false;
        if (!c) { if (!v->tempo_text.empty()) v->tempo_text.pop_back(); }
        else if (v->tempo_text.size() < (v->edit_length ? 3u : 5u) && (c != '.' || v->tempo_text.find('.') == std::string::npos)) v->tempo_text += c;
        redraw(v);
        return true;
    }
    end_tempo(v, vk != VK_ESCAPE);
    return vk == VK_ESCAPE || vk == VK_RETURN;
}

// The last two columns from the keyboard: digits type the value as it is shown, Enter goes on, Delete and Backspace take
// it away. All of it counts for the steps selected. A minus right before the digits belongs to the number.
bool value_column(const View *v) { return v->screen == kScrPattern && v->cur_col >= 2; }
bool value_key(View *v, int vk)
{
    Instance &in = *v->own.inst;
    const bool erase = vk == VK_DELETE || vk == VK_BACK, on = vk == VK_RETURN, letter = vk >= 'A' && vk <= 'F' && !v->mic_view;
    const int c = vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9 ? '0' + vk - VK_NUMPAD0 : (vk >= '0' && vk <= '9') || letter ? vk : 0;
    if ((!c && !erase && !on) || ((on || letter) && !in.rec)) return false;
    if (needs_rec(v)) return true;
    {
        std::lock_guard<std::mutex> g(in.lock);
        Project &p = in.project;
        const Block b = chosen_block(v, p);
        const int col = v->cur_col, slot = fx_slot(col);
        if (erase) {
            remember(v, p);
            each_step(p, b, [&](Step &s, int) { if (v->mic_view) mic_value(s, col) = -1; else s.fx[slot] = Fx{}; });
        } else if (c) {
            const Step &here = p.pat.track[std::clamp(v->cur_track, 0, p.trackCount - 1)].step[v->cur_row];
            Fx first = v->mic_view ? Fx{ce::FX_VOLUME, 0} : here.fx[slot];      // decides how the digits are read
            if (!first.type) each_step(p, b, [&](Step &s, int) { if (!first.type) first = s.fx[slot]; });
            if (!first.type) first = v->last_fx;
            if (letter && !ce::fx_letters(first.type)) return false;
            const bool start = v->instr_digit < 0;
            if (start) { v->typed = v->instr_digit == -2 ? "-" : ""; remember(v, p); }
            bool more = false;
            const std::string one(1, (char)c);
            if (v->typed += one; ce::fx_typed(first.type, v->typed, first.value, more) < 0 && !more) v->typed = one;    // a new number
            each_step(p, b, [&](Step &s, int) {
                Fx f = v->mic_view ? first : s.fx[slot];
                if (!f.type) { if (!b.one()) return; f = first; }
                const int value = ce::fx_typed(f.type, v->typed, f.value, more);
                if (value < 0) return;
                f.value = (uint8_t)value;
                if (v->mic_view) mic_value(s, col) = (int8_t)value; else v->last_fx = s.fx[slot] = f;
            });
        }
        v->instr_digit = c ? 0 : -1;         // 0: the number goes on
        if (!on) in.project_rev++;
        if (on || vk == VK_DELETE) {
            if (b.one()) step_on(v, p, std::max(1, settings().edit_step));
            v->selecting = false;
        }
        v->edit_tag = 0;
    }
    redraw(v);
    return true;
}
bool on_key(View *v, int vk, bool ctrl, bool shift)
{
    if (v->pick.kind) { pick_key(v, vk); return true; }     // the list has all keys
    drop_stale_undo(v);
    if (prefs_key(v, vk, ctrl) || name_key(v, vk) || menu_key(v, vk) || tempo_key(v, vk) || fill_key(v, vk, ctrl, shift)) return true;
    if (v->screen == kScrSong) {
        int act = !ctrl ? aNone : vk == 'Z' ? (shift ? -1 : aUndo) : vk == 'Y' ? -1 : vk == 'C' ? aCopy : vk == 'V' ? aPaste : aNone;
        if (act != aNone) { song_edit(v, act); return true; }
        if (vk == VK_SPACE && shift && !ctrl) {
            if (!v->space_down) { v->space_down = true; song_play_pattern(v, true); }
            return true;
        }
        if (vk == VK_SHIFT) redraw(v);       // the buttons show what they do with Shift
    }
    if (v->screen == kScrPattern) {
        if (ctrl) {
            int act = vk == 'Z' ? (shift ? -1 : aUndo) : vk == 'Y' ? -1 :
                      vk == 'X' ? aCut : vk == 'C' ? aCopy : vk == 'V' ? aPaste : aNone;
            if (act != aNone) { edit_pattern(v, act); return true; }
            if (vk == 'F') { fill_open(v); return true; }
            if (vk == 'M') { v->mic_view = !v->mic_view; redraw(v); return true; }
        }
        if (shift && !ctrl && (vk == VK_LEFT || vk == VK_RIGHT || vk == VK_UP || vk == VK_DOWN)) {
            if (!v->selecting) {
                v->selecting = true; v->anchor_track = v->cur_track; v->anchor_row = v->cur_row;
            }
            move_cursor(v, vk == VK_LEFT ? -1 : vk == VK_RIGHT ? 1 : 0, 0,
                        vk == VK_UP ? -1 : vk == VK_DOWN ? 1 : 0);
            return true;
        }
        if (vk == VK_DELETE && v->selecting && !value_column(v)) { edit_pattern(v, aDelete); return true; }
        if (vk == VK_LEFT || vk == VK_RIGHT || vk == VK_UP || vk == VK_DOWN ||
            vk == VK_HOME || vk == VK_END || vk == VK_TAB || vk == VK_PRIOR || vk == VK_NEXT)
            v->selecting = false;
    }
    switch (vk) {   // on every screen
    case VK_SPACE:
        if (!ctrl && !v->space_down) { v->space_down = true; toggle_play(v); }
        return true;
    case VK_ESCAPE: toggle_rec(v); return true;
    case 'O': if (ctrl) { open_project(v); return true; } break;
    case 'S': if (ctrl) { save_project(v, false, false); return true; } break;
    case 'R': if (ctrl) { reload_project(v); return true; } break;
    case VK_F1: set_screen(v, kScrPattern, -1); return true;
    case VK_F2: set_screen(v, kScrParams, v->screen == kScrParams ? v->params_page ^ 1 : 0); return true;
    case VK_F3: set_screen(v, kScrLoader, -1); return true;
    case VK_F4: set_screen(v, v->screen == kScrSample ? kScrPlayback : kScrSample, -1); return true;
    case VK_F5: set_screen(v, kScrEnvelopes, -1); return true;
    case VK_F6: set_screen(v, kScrMixer, -1); return true;
    case VK_F7: set_screen(v, kScrPerformance, -1); return true;
    case VK_F8: set_screen(v, kScrConfig, -1); return true;
    case VK_F9: set_screen(v, kScrSong, -1); return true;
    case VK_OEM_PLUS: case VK_ADD: if (ctrl) { set_zoom(v, base_px(v) + 1); return true; } break;
    case VK_OEM_MINUS: case VK_SUBTRACT: if (ctrl) { set_zoom(v, base_px(v) - 1); return true; } break;
    case '0': case VK_NUMPAD0: if (ctrl) { set_zoom(v, 0); return true; } break;
    case VK_UP: case VK_DOWN: if (ctrl) { change_instr(v, vk == VK_UP ? -1 : 1); return true; } break;
    }
    if (!ctrl && (vk == VK_OEM_PLUS || vk == VK_ADD || vk == VK_OEM_MINUS || vk == VK_SUBTRACT)) {
        int d = vk == VK_OEM_PLUS || vk == VK_ADD ? 1 : -1;
        if (shift) { set_edit_step(v, settings().edit_step + d); return true; }
        if (value_column(v) && v->own.inst->rec) { change_value(v, d, false); v->instr_digit = d < 0 ? -2 : -1; return true; }
        v->octave = (std::max)(0, (std::min)(8, v->octave + d));
        redraw(v);
        return true;
    }
    if (v->screen != kScrPattern) return screen_key(v, vk, shift);
    if (!ctrl && value_column(v) && value_key(v, vk)) return true;
    if (!ctrl && v->own.inst->rec && v->cur_col == 1 && vk >= '0' && vk <= '9') {
        int digit = vk - '0';
        if (v->instr_digit < 0) v->instr_digit = digit;
        else {
            int n = 10 * v->instr_digit + digit;
            v->instr_digit = -1;
            int max = v->cur_track < 8 ? kInstruments : 16;
            if (n >= 1 && n <= max) {
                Instance &in = *v->own.inst;
                {
                    std::lock_guard<std::mutex> g(in.lock);
                    remember(v, in.project);
                    in.project.pat.track[v->cur_track].step[v->cur_row].instrument = (uint8_t)(n - 1 + (v->cur_track < 8 ? 0 : 48));
                    v->cur_instr = n - 1;
                    in.project_rev++;
                }
                move_cursor(v, 0, 0, 1);
            }
        }
        redraw(v);
        return true;
    }
    if (!ctrl && v->own.inst->rec && (vk == VK_DELETE || vk == VK_BACK) && v->cur_col == 0) {
        Instance &in = *v->own.inst;
        {
            std::lock_guard<std::mutex> g(in.lock);
            remember(v, in.project);
            in.project.pat.track[v->cur_track].step[v->cur_row].note = kNoteEmpty;
            in.project_rev++;
        }
        if (vk == VK_DELETE) move_cursor(v, 0, 0, 1);
        redraw(v);
        return true;
    }
    if (vk != VK_SHIFT) v->instr_digit = -1;
    switch (vk) {
    case VK_LEFT: move_cursor(v, 0, -1, 0); return true;
    case VK_RIGHT: move_cursor(v, 0, 1, 0); return true;
    case VK_UP: move_cursor(v, 0, 0, -1); return true;
    case VK_DOWN: move_cursor(v, 0, 0, 1); return true;
    case VK_PRIOR: if (ctrl) change_pattern(v, -1); else move_cursor(v, 0, 0, -16); return true;
    case VK_NEXT: if (ctrl) change_pattern(v, 1); else move_cursor(v, 0, 0, 16); return true;
    case VK_HOME: move_cursor(v, 0, 0, -kMaxSteps); return true;
    case VK_END: move_cursor(v, 0, 0, kMaxSteps); return true;
    case VK_TAB: move_cursor(v, shift ? -1 : 1, 0, 0); return true;
    }

    return false;
}

void on_click(View *v, int x, int y, bool dbl = false)
{
    if (const View::Pick &k = v->pick; k.kind) {
        if (const POINT at = {x, y}; PtInRect(&k.box, at) && y >= k.row_y && k.top + (y - k.row_y) / k.row_h < k.count) pick_move(v, k.top + (y - k.row_y) / k.row_h);
        return;
    }
    drop_stale_undo(v);
    const Layout &L = v->L;
    POINT pt = {x, y};
    if (prefs_click(v, x, y)) return;
    if (v->naming) {
        if (PtInRect(&v->name_box, pt)) return;
        end_name(v, true);
    }
    const int on_length = PtInRect(&v->btn_length, pt) ? View::kLength : PtInRect(&v->btn_step, pt) ? View::kStep : View::kTempo;
    if ((on_length || PtInRect(&v->btn_tempo, pt)) && v->menu_open < 0) {   // a click types, dragging up or down changes it
        if (v->tempo_edit && v->edit_length != on_length) end_tempo(v, true);
        v->press_length = on_length;
        v->tempo_press = true; v->tempo_moved = false; v->tempo_y = y;      // also while it is open for typing
        SetCapture(v->hwnd);
        return;
    }
    end_tempo(v, true);
    v->instr_digit = -1;
    if (menu_click(v, x, y) || fill_click(v, x, y)) return;
    if (PtInRect(&v->btn_name, pt)) { if (dbl) begin_name(v, true); return; }
    if (PtInRect(&v->btn_play, pt)) { toggle_play(v); return; }
    if (PtInRect(&v->btn_open, pt)) { open_project(v); return; }
    if (PtInRect(&v->btn_prev, pt)) { change_pattern(v, -1); return; }
    if (PtInRect(&v->btn_next, pt)) { change_pattern(v, 1); return; }
    if (PtInRect(&v->btn_vst, pt)) { toggle_vst(); redraw(v); return; }
    if (PtInRect(&v->btn_drive, pt)) { toggle_drive(); redraw(v); return; }
    if (v->screen != kScrPattern) { screen_click(v, x, y, dbl); return; }
    if (x < L.num_w || y < L.grid_top || y >= L.grid_top + L.rows * L.row_h || L.track_w <= 0) return;
    int i = (x - L.num_w) / L.track_w;
    if (i >= L.vis_tracks) return;
    int t = v->first_track + i;
    int cx = (x - L.num_w - i * L.track_w - L.cell_pad) / (L.char_w > 0 ? L.char_w : 1);
    int col = cx < kColStart[1] ? 0 : cx < kColStart[2] ? 1 : cx < kColStart[3] ? 2 : 3;
    int r = (y - L.grid_top) / L.row_h;
    Instance &in = *v->own.inst;
    {
        std::lock_guard<std::mutex> g(in.lock);
        int s = v->top + r;     // rows as the last paint showed them
        if (s < 0 || s >= track_len(v, t)) return;
        v->cur_track = t;
        v->selecting = false;
        v->cur_col = col;
        v->cur_row = s;
    }
    redraw(v);
}

// Hosts like BlissDaw put the editor alone into a bare frame window that never passes
// keys on. When that frame holds the keyboard focus, take it, so the arrow keys work
// without clicking first. Never taken from a frame with other children (a docked editor).
void take_focus_from_frame(HWND hwnd)
{
    HWND parent = GetParent(hwnd);
    if (!parent || GetFocus() != parent) return;
    if (GetWindow(parent, GW_CHILD) != hwnd || GetWindow(hwnd, GW_HWNDNEXT)) return;
    SetFocus(hwnd);
}

// Hosts like Studio One put the editor into a window with controls of their own and leave the focus on an outer
// window. For a moment after opening, or when the host says the view has the focus, take it from any window
// around the editor. Not later and never from a window beside it: the host's own text fields keep their keys.
void ask_focus(View *v, DWORD ms) { v->focus_until = (GetTickCount() + ms) | 1; }
void want_focus(View *v)
{
    if (!v->focus_until || !IsWindowVisible(v->hwnd)) return;
    HWND f = GetFocus();
    const bool over = (int)(GetTickCount() - v->focus_until) >= 0;
    if (!over && (!f || !IsChild(f, v->hwnd))) return;        // the host may still be busy opening its window
    wchar_t has[64] = L"none", root[64] = L"";
    if (f) GetClassNameW(f, has, 64);
    GetClassNameW(GetAncestor(v->hwnd, GA_ROOT), root, 64);
    if (over) {
        v->focus_until = 0;
        if (f != v->hwnd) logf("editor", "instance %d: keyboard focus not taken, it is on \"%ls\", host window \"%ls\"", v->own.inst->id, has, root);
        return;
    }
    SetFocus(v->hwnd);
    logf("editor", "instance %d: keyboard focus taken from \"%ls\", host window \"%ls\": %s", v->own.inst->id, has, root, GetFocus() == v->hwnd ? "ok" : "refused");
}
void log_first_key(View *v, const char *from)
{
    if (!v->key_seen) logf("editor", "instance %d: first key, from the %s", v->own.inst->id, from);
    v->key_seen = true;
}

// A note played on a MIDI keyboard or by the DAW. row: step it was played at, -1 when stopped (goes to the
// cursor); slot: entry of the song it was played in, or -1.
void record_note(View *v, int pitch, int row, int slot)
{
    Instance &in = *v->own.inst;
    const int note = pitch - 12;                      // as in AudioEngine::key
    if (v->screen != kScrPattern || !in.rec || note < 0 || note > ce::kMaxNote) return;
    {
        std::lock_guard<std::mutex> g(in.lock);
        Project &p = in.project;
        int number = p.pattern;                       // the song may already be in the next pattern
        if (slot >= 0 && slot < (int)p.song.size() && p.patterns.count(p.song[slot])) number = p.song[slot];
        Pattern &pat = number == p.pattern ? p.pat : p.patterns[number];
        const int at = row < 0 ? v->cur_row : row;
        const int length = pat.track[v->cur_track].length + 1;
        if (at < 0 || at >= length) return;
        if (v->undo.size() == 32) v->undo.erase(v->undo.begin());
        v->undo.push_back({number, pat});
        v->redo.clear();
        Step &s = pat.track[v->cur_track].step[at];
        s.note = (int8_t)note;
        s.instrument = (uint8_t)(v->cur_track < 8 ? v->cur_instr : 48 + v->cur_instr % 16);
        in.project_rev++;
        const int next = at + settings().edit_step;
        if (row < 0 && next < length) v->cur_row = next;
    }
    redraw(v);
}

// A DAW takes the function keys for itself before its plugin windows see them (Studio One: F1 = help). While the
// keyboard is in the editor F1 to F9 choose its screens. Alone, with Ctrl, Shift or Alt they stay with the DAW.
struct KeyHooks { HHOOK keyboard = nullptr, message = nullptr; std::vector<HWND> windows; } g_hooks;     // window thread only

View *function_key_view()
{
    const HWND f = GetFocus();
    if (!f || GetKeyState(VK_CONTROL) < 0 || GetKeyState(VK_SHIFT) < 0 || GetKeyState(VK_MENU) < 0) return nullptr;
    for (HWND w : g_hooks.windows) {
        bool ours = f == w;
        if (!ours && IsChild(f, w) && IsWindowVisible(w)) {      // the focus is on the DAW's frame around the editor, not on its main window
            RECT a, b;
            GetWindowRect(GetAncestor(w, GA_ROOT), &a); GetWindowRect(w, &b);
            ours = (a.right-a.left) - (b.right-b.left) < 120 && (a.bottom-a.top) - (b.bottom-b.top) < 240;
        }
        if (ours) return (View *)GetWindowLongPtrW(w, GWLP_USERDATA);
    }
    return nullptr;
}
bool take_function_key(WPARAM vk, bool down, bool act)
{
    if (vk < VK_F1 || vk > VK_F9) return false;
    View *v = function_key_view();
    if (!v) return false;
    if (down && act) { log_first_key(v, "hook"); on_key(v, (int)vk, false, false); }
    return true;
}
LRESULT CALLBACK keyboard_hook(int code, WPARAM wp, LPARAM lp)
{
    if (code >= 0 && take_function_key(wp, !(lp & (1LL << 31)), code == HC_ACTION)) return 1;
    return CallNextHookEx(nullptr, code, wp, lp);
}
LRESULT CALLBACK message_hook(int code, WPARAM wp, LPARAM lp)       // keys that were posted
{
    MSG *m = (MSG *)lp;
    if (code == HC_ACTION && wp == PM_REMOVE && (m->message == WM_KEYDOWN || m->message == WM_KEYUP) && take_function_key(m->wParam, m->message == WM_KEYDOWN, true)) m->message = WM_NULL;
    return CallNextHookEx(nullptr, code, wp, lp);
}
void hook_keys(HWND w)
{
    if (g_hooks.windows.empty()) {
        g_hooks.keyboard = SetWindowsHookExW(WH_KEYBOARD, keyboard_hook, nullptr, GetCurrentThreadId());
        g_hooks.message = SetWindowsHookExW(WH_GETMESSAGE, message_hook, nullptr, GetCurrentThreadId());
    }
    g_hooks.windows.push_back(w);
}
void unhook_keys(HWND w)
{
    auto &l = g_hooks.windows;
    const auto at = std::find(l.begin(), l.end(), w);
    if (at == l.end()) return;
    l.erase(at);
    if (!l.empty()) return;
    if (g_hooks.keyboard) UnhookWindowsHookEx(g_hooks.keyboard);
    if (g_hooks.message) UnhookWindowsHookEx(g_hooks.message);
    g_hooks.keyboard = g_hooks.message = nullptr;
}

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    View *v = (View *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
    case WM_NCCREATE: {
        v = (View *)((CREATESTRUCTW *)lp)->lpCreateParams;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)v);
        break;
    }
    case WM_CREATE:
        DragAcceptFiles(hwnd, TRUE);             // when the drop target below cannot be had
        if (v) { v->dropped.v = v; v->dropped.added = drop_target_add(hwnd, &v->dropped); }
        if (v && !v->own.host) hook_keys(hwnd);      // not in PTVST.exe, it gets its keys
        for (Instance::NoteEvent old; v && v->own.inst->pop_note(old);) {}     // played while no window was open
        SetTimer(hwnd, 1, 30, nullptr);
        test_info().windows_alive++;
        return 0;
    case WM_DESTROY:
        if (v) { v->own.inst->editor_part = -1; release_keys(v); release_pads(v); stop_preview(v); if (v->screen == kScrPerformance) end_performance(v); }
        DragAcceptFiles(hwnd, FALSE);
        unhook_keys(hwnd);
        if (v && v->dropped.added) { drop_target_remove(hwnd); v->dropped.added = false; }
        KillTimer(hwnd, 1);
        test_info().windows_alive--;
        return 0;
    case WM_DROPFILES: {
        HDROP drop = (HDROP)wp;
        UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
        std::vector<std::wstring> files;
        for (UINT i = 0; v && i < count; i++) {
            UINT n = DragQueryFileW(drop, i, nullptr, 0);
            std::vector<wchar_t> path((size_t)n + 1);
            if (DragQueryFileW(drop, i, path.data(), n + 1)) files.push_back(path.data());
        }
        POINT at{};
        DragQueryPoint(drop, &at);
        DragFinish(drop);
        const int track = v ? track_at(v, at.x, at.y) : -1;
        const bool midi = std::any_of(files.begin(), files.end(), is_midi_name);
        if (v && midi && track < 0) say(v, "Drop MIDI files on a track of the pattern", true);
        else if (v) take_files(v, files, false, track);
        return 0;
    }
    case kMsgFiles: {
        std::vector<std::wstring> *files = (std::vector<std::wstring> *)wp;
        if (v && files) take_files(v, *files, false);
        delete files;
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        const RECT &p = ps.rcPaint;
        if (v && p.right > p.left && p.left >= v->master_box.left && p.right <= v->master_box.right && p.top >= v->master_box.top && p.bottom <= v->master_box.bottom) draw_master(v, dc);
        else if (v) paint(v, dc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_PRINTCLIENT:
        if (v) paint(v, (HDC)wp);
        return 0;
    case WM_SIZE:
        if (v) {
            v->w = LOWORD(lp);
            v->h = HIWORD(lp);
            redraw(v);
        }
        return 0;
    case WM_TIMER:
        if (v) {
            take_focus_from_frame(hwnd);
            want_focus(v);
            drop_stale_undo(v);
            v->own.inst->preview_instrument = v->cur_instr;
            v->own.inst->sync_audio();
            sample_timer(v);
            song_timer(v);
            if (!v->notice.empty() && GetTickCount() - v->notice_at > 10000) { v->notice.clear(); redraw(v); }
            Instance::NoteEvent played;
            for (int i = 0; i < 128 && v->own.inst->pop_note(played); i++) {
                if (played.pad >= 0) v->late.push_back({played, GetTickCount() + (DWORD)played.wait});
                else record_note(v, played.pitch, played.row, played.slot);
            }
            write_late(v);
            if (const link::Status ls = link::status(); (!ls.open || !ls.control) && !test_info().tracker_hold) {      // its buttons cannot be released any more
                std::fill(std::begin(v->held), std::end(v->held), false);
                v->soft_down = 0;
                v->repeat_button = -1;
                release_pads(v);
            }
            link::Event e;
            for (int i = 0; i < 64 && link::next_event(e); i++) on_tracker(v, e);
            if (int &b = test_info().tracker_button) {
                e.kind = link::Event::kButton; e.index = b - 1; b = 0;
                for (bool down : {true, false}) { e.pressed = down; on_tracker(v, e); }
            }
            for (int i = 0, n = std::exchange(test_info().tracker_events, 0); i < n && i < 16; i++) {
                const int *t = test_info().tracker_event[i];
                e.kind = (link::Event::Kind)t[0]; e.index = t[1]; e.pressed = t[2] != 0; e.counts = t[2];
                on_tracker(v, e);
            }
            if (v->repeat_button >= 0 && (int)(GetTickCount() - v->repeat_at) >= 0) {
                repeat_key(v, v->repeat_button);
                v->repeat_at = GetTickCount() + 80;
            }
            // the release of Alt did not arrive, a host kept it
            if ((v->pick.kind || v->pick.done) && !test_info().tracker_hold && GetAsyncKeyState(v->pick.right ? VK_RMENU : VK_LMENU) >= 0) pick_release(v, v->pick.right);
            bool recording = v->own.inst->recorder.active();
            if (v->screen == kScrRecorder && (recording || v->recording_was_active)) redraw(v);
            v->recording_was_active = recording;
            uint32_t link_rev = link::status().rev;
            if (link_rev != v->seen_link_rev) {
                v->seen_link_rev = link_rev;
                redraw(v);
            }
            for (int i = 0; i < 2; i++) {
                const float old = v->master[i], peak = v->own.inst->audio.take_master(i);
                const DWORD clip = v->clip_at[i];
                v->master[i] = std::max(peak, old < 0.001f ? 0.0f : old * 0.85f);
                if (peak > 1) v->clip_at[i] = GetTickCount() | 1;
                else if (clip && GetTickCount() - clip > 2000) v->clip_at[i] = 0;
                if ((v->master[i] != old || v->clip_at[i] != clip) && v->master_box.right > v->master_box.left) InvalidateRect(hwnd, &v->master_box, FALSE);
            }
            if (v->screen == kScrMixer) {
                bool moving = false;
                for (int i = 0; i < 8; i++) {
                    float old = v->levels[i], peak = v->own.inst->audio.take_level(i);
                    v->levels[i] = std::max(peak, old < 0.001f ? 0.0f : old * 0.85f);
                    moving |= v->levels[i] != old;
                }
                if (moving) redraw(v);
            }
            Transport &tr = v->own.inst->transport;
            if (tr.row != v->seen_row || tr.playing != v->seen_playing || tr.tempo != v->seen_tempo ||
                v->own.inst->project_rev != v->seen_rev)
                redraw(v);
        }
        return 0;
    case WM_SETCURSOR:
        if (v && LOWORD(lp) == HTCLIENT) {           // the tempo can be dragged up and down
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(hwnd, &pt);
            if (v->menu_open < 0 && !v->prefs && (PtInRect(&v->btn_tempo, pt) || PtInRect(&v->btn_length, pt) || PtInRect(&v->btn_step, pt))) { SetCursor(LoadCursorW(nullptr, (LPCWSTR)IDC_SIZENS)); return TRUE; }
        }
        break;
    case WM_GETDLGCODE:
        return DLGC_WANTALLKEYS | DLGC_WANTARROWS | DLGC_WANTCHARS | DLGC_WANTTAB;
    case WM_SYSKEYDOWN:                      // with Alt; AltGr (= Ctrl + Alt) comes as WM_KEYDOWN on some keyboards
        if (v && wp == VK_MENU) { pick_open(v, (lp & (1 << 24)) != 0); return 0; }
        if (v && v->pick.kind && pick_key(v, (int)wp)) return 0;
        break;
    case WM_SYSKEYUP:
        if (v && wp == VK_MENU) { pick_release(v, (lp & (1 << 24)) != 0); return 0; }      // else Windows opens the window menu
        if (v) release_key(v, ((unsigned long long)lp >> 16) & 255);
        break;
    case WM_KEYDOWN:
        if (v) log_first_key(v, "window");
        if (v && wp == VK_MENU) { pick_open(v, (lp & (1 << 24)) != 0); return 0; }
        if (v && note_key(v, ((unsigned long long)lp >> 16) & 255, GetKeyState(VK_CONTROL) < 0, (lp & (1LL << 30)) != 0)) return 0;
        if (v && on_key(v, (int)wp, GetKeyState(VK_CONTROL) < 0, GetKeyState(VK_SHIFT) < 0)) return 0;
        break;
    case WM_CHAR:
        if (v && v->naming) { name_char(v, (unsigned)wp); return 0; }
        break;
    case WM_KEYUP:
        if (v && wp == VK_MENU) { pick_release(v, (lp & (1 << 24)) != 0); return 0; }
        if (v && wp == VK_SPACE) v->space_down = false;
        if (v && wp == VK_SHIFT && v->screen == kScrSong) redraw(v);
        if (v) release_key(v, ((unsigned long long)lp >> 16) & 255);
        break;
    case WM_KILLFOCUS:
        if (v) { v->pick.done = false; pick_close(v, false); v->space_down = false; release_keys(v); end_note(v); end_tempo(v, true); end_name(v, true); }
        break;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
        SetFocus(hwnd);
        if (v) on_click(v, GET_X_LPARAM(lp), GET_Y_LPARAM(lp), msg == WM_LBUTTONDBLCLK);
        return 0;
    case WM_LBUTTONUP:
        if (v && v->tempo_press) {
            bool click = !v->tempo_moved;
            v->tempo_press = false;
            if (GetCapture() == hwnd) ReleaseCapture();
            if (click && !v->tempo_edit) begin_tempo(v, v->press_length);
        }
        if (v && v->sg.drag) {
            v->sg.drag = false;
            if (GetCapture() == hwnd) ReleaseCapture();
            if (!v->sg.moved) song_toggle(v);
            song_show(v);
        }
        if (v && v->tool_drag) {
            v->tool_drag = false;
            if (GetCapture() == hwnd) ReleaseCapture();
        }
        if (v && v->wave_drag) {
            v->wave_drag = 0;
            if (GetCapture() == hwnd) ReleaseCapture();
        }
        if (v && v->note_on && !v->note_until) {
            end_note(v);
            if (GetCapture() == hwnd) ReleaseCapture();
        }
        if (v && v->param_drag) {
            v->param_drag = false;
            if (GetCapture() == hwnd) ReleaseCapture();
        }
        return 0;
    case WM_MOUSEMOVE:
        if (v) {
            if (v->tempo_press) {            // 4 px = 1 BPM or step, with Shift 0.1 BPM or 8 steps; 12 px = 1 step after a note
                const int px = v->press_length == View::kStep ? 12 : 4;
                int steps = (v->tempo_y - GET_Y_LPARAM(lp)) / px;
                if (steps) {
                    v->tempo_y -= steps * px;
                    v->tempo_moved = true;
                    end_tempo(v, true);
                    if (v->press_length == View::kStep) set_edit_step(v, settings().edit_step + steps);
                    else if (v->press_length) set_length(v, current_length(v) + steps * (wp & MK_SHIFT ? 8 : 1));
                    else set_tempo(v, current_tempo(v) + steps * (wp & MK_SHIFT ? 0.1 : 1.0));
                }
                return 0;
            }
            if (v->sg.drag) { song_drag(v, GET_X_LPARAM(lp), GET_Y_LPARAM(lp)); return 0; }
            if (v->tool_drag) { tool_mouse_value(v, GET_X_LPARAM(lp), GET_Y_LPARAM(lp)); return 0; }
            if (v->wave_drag) { wave_move(v, GET_X_LPARAM(lp)); return 0; }
            if (v->param_drag) {
                int y = GET_Y_LPARAM(lp), delta = (v->param_y - y) / 4;
                if (delta) { v->param_y -= delta * 4; adjust_param(v, delta); }
                return 0;
            }
            if (!v->tracking_leave) {
                TRACKMOUSEEVENT t = {sizeof t, TME_LEAVE, hwnd, 0};
                v->tracking_leave = TrackMouseEvent(&t) != 0;
            }
            if (v->prefs) prefs_mouse_move(v, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            else menu_mouse_move(v, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        }
        return 0;
    case WM_MOUSELEAVE:
        if (v) {
            v->tracking_leave = false;
            if (v->bar_hover >= 0) {
                v->bar_hover = -1;
                redraw(v);
            }
        }
        return 0;
    case WM_CAPTURECHANGED:
        if (v && (HWND)lp != hwnd) { v->param_drag = false; v->wave_drag = 0; v->tool_drag = v->sg.drag = v->tempo_press = false; if (!v->note_until) end_note(v); }
        if (v && (HWND)lp != hwnd && v->menu_open >= 0) {   // another window took the mouse
            set_sub(v, -1);
            v->menu_open = -1;
            v->menu_hover = -1;
            redraw(v);
        }
        return 0;
    case WM_MOUSEWHEEL:
        if (v) {
            int notches = GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA;
            POINT at = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(hwnd, &at);
            if (v->pick.kind) pick_move(v, v->pick.sel - notches);
            else if (GET_KEYSTATE_WPARAM(wp) & MK_CONTROL) set_zoom(v, base_px(v) + notches);
            else if (v->prefs) {}
            else if (fill_wheel(v, at, notches)) {}
            else if (PtInRect(&v->btn_step, at)) { end_tempo(v, true); set_edit_step(v, settings().edit_step + notches); }
            else if (PtInRect(&v->btn_length, at)) { end_tempo(v, true); set_length(v, current_length(v) + notches); }
            else if (PtInRect(&v->btn_tempo, at)) { end_tempo(v, true); set_tempo(v, current_tempo(v) + notches); }
            else if (is_tools(v)) {
                POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                ScreenToClient(hwnd, &pt);
                for (int i = 0; i < v->tools_layout.count; ++i)
                    if (PtInRect(&v->tools_layout.fields[i].rect, pt)) {
                        if (v->tools_layout.fields[i].style == tools::Wave) { wave_zoom(v, v->tools_layout.fields[i], notches, pt.x); break; }
                        v->tool_focus = i; tool_apply(v, i, notches, true); break;
                    }
            }
            else if (v->screen == kScrParams) {
                POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                ScreenToClient(hwnd, &pt);
                for (int i = 0; i < screens::kParamCols; i++)
                    if (PtInRect(&v->pd.col[i], pt)) { v->params_col = i; adjust_param(v, notches); break; }
            }
            else if (v->screen == kScrSong) {
                song_wheel(v, notches, (GET_KEYSTATE_WPARAM(wp) & MK_SHIFT) != 0, at);
            }
            else if (v->screen == kScrLoader) {
                POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};   // screen coordinates
                ScreenToClient(hwnd, &pt);
                if (PtInRect(&v->ld.files, pt)) v->loader_focus = 0;
                else if (PtInRect(&v->ld.instrs, pt)) v->loader_focus = 1;
                loader_move(v, -notches);
            } else if (v->screen == kScrPattern) move_cursor(v, 0, 0, -notches);
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool register_class()
{
    if (g_class) return true;
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof wc;
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = this_module();
    wc.hCursor = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW);
    wc.lpszClassName = kClassName;
    g_class = RegisterClassExW(&wc);
    if (!g_class) logf("editor", "RegisterClassEx failed, error %lu", GetLastError());
    return g_class != 0;
}

void destroy_window(View *v)
{
    if (v->hwnd) {
        DestroyWindow(v->hwnd);
        v->hwnd = nullptr;
    }
}

// ---- IPlugView ----
View *V(void *t) { return (View *)t; }
bool iid_eq(const void *a, const void *b) { return !memcmp(a, b, 16); }

tres CALL v_qi(void *t, const Steinberg_TUID iid, void **o)
{
    if (iid_eq(iid, Steinberg_FUnknown_iid) || iid_eq(iid, Steinberg_IPlugView_iid)) {
        V(t)->refs++;
        *o = t;
        return Steinberg_kResultOk;
    }
    *o = nullptr;
    return Steinberg_kNoInterface;
}
Steinberg_uint32 CALL v_addref(void *t) { return (Steinberg_uint32)++V(t)->refs; }
Steinberg_uint32 CALL v_release(void *t)
{
    View *v = V(t);
    int r = --v->refs;
    if (r == 0) {
        destroy_window(v);
        if (v->font) DeleteObject(v->font);
        if (v->screen_font) DeleteObject(v->screen_font);
        EditorOwner o = v->own;
        delete v;
        test_info().views_alive--;
        o.release(o.obj);
    }
    return (Steinberg_uint32)r;
}
tres CALL v_supported(void *t, Steinberg_FIDString type)
{
    (void)t;
    return type && !strcmp(type, Steinberg_kPlatformTypeHWND) ? Steinberg_kResultTrue : Steinberg_kResultFalse;
}
tres CALL v_attached(void *t, void *parent, Steinberg_FIDString type)
{
    View *v = V(t);
    if (!parent || !type || strcmp(type, Steinberg_kPlatformTypeHWND)) return Steinberg_kResultFalse;
    if (!register_class()) return Steinberg_kResultFalse;
    destroy_window(v);
    v->hwnd = CreateWindowExW(0, kClassName, L"PTVST", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 0, 0, v->w, v->h,
                              (HWND)parent, nullptr, this_module(), v);
    if (!v->hwnd) {
        logf("editor", "CreateWindowEx failed, error %lu", GetLastError());
        return Steinberg_kResultFalse;
    }
    take_focus_from_frame(v->hwnd);
    ask_focus(v, 1000);
    logf("editor", "instance %d: window attached, %d x %d, dpi %d", v->own.inst->id, v->w, v->h, window_dpi(v->hwnd));
    return Steinberg_kResultOk;
}
tres CALL v_removed(void *t)
{
    View *v = V(t);
    logf("editor", "instance %d: window removed", v->own.inst->id);
    destroy_window(v);
    return Steinberg_kResultOk;
}
tres CALL v_wheel(void *t, float) { (void)t; return Steinberg_kResultFalse; }
unsigned char_scan(Steinberg_char16 ch)
{
    SHORT k = VkKeyScanW((wchar_t)ch);
    if (k == -1) return 0;
    return MapVirtualKeyW((unsigned)k & 255, MAPVK_VK_TO_VSC) & 255;
}
// Keys the host sends through IPlugView (VST3 VirtualKeyCodes from pluginterfaces/base/keycodes.h).
tres CALL v_key_down(void *t, Steinberg_char16 ch, Steinberg_int16 code, Steinberg_int16 mods)
{
    View *v = V(t);
    log_first_key(v, "host");
    int vk = 0;
    if (code == 56) { pick_open(v, GetKeyState(VK_RMENU) < 0); return Steinberg_kResultTrue; }     // KEY_ALT
    switch (code) {
    case 2: vk = VK_TAB; break;
    case 4: vk = VK_RETURN; break;
    case 7: vk = VK_SPACE; break;
    case 6: vk = VK_ESCAPE; break;
    case 9: vk = VK_END; break;
    case 10: vk = VK_HOME; break;
    case 11: vk = VK_LEFT; break;
    case 12: vk = VK_UP; break;
    case 13: vk = VK_RIGHT; break;
    case 14: vk = VK_DOWN; break;
    case 15: vk = VK_PRIOR; break;
    case 16: vk = VK_NEXT; break;
    case 1: vk = VK_BACK; break;
    case 19: vk = VK_RETURN; break;     // Enter on the number pad
    case 0:
        if (ch == '+') vk = VK_OEM_PLUS;
        else if (ch == '-') vk = VK_OEM_MINUS;
        else {
            SHORT k = VkKeyScanW((wchar_t)ch);
            if (k != -1) vk = k & 255;
        }
        break;
    default:
        if (code >= 40 && code <= 51) vk = VK_F1 + (code - 40);   // KEY_F1 ... KEY_F12
        break;
    }
    bool shift = (mods & 1) != 0, ctrl = (mods & (4 | 8)) != 0;   // kShiftKey, kCommandKey (Ctrl on Windows), kControlKey
    if (v->naming && !ctrl && (code == 7 || (code == 0 && ch))) {   // a host that keeps WM_CHAR to itself
        name_char(v, code == 7 ? ' ' : shift && ch >= 'a' && ch <= 'z' ? ch - 32u : ch);
        return Steinberg_kResultTrue;
    }
    if (code == 0 && ch && note_key(v, char_scan(ch), ctrl, false)) return Steinberg_kResultTrue;
    return vk && on_key(v, vk, ctrl, shift) ? Steinberg_kResultTrue : Steinberg_kResultFalse;
}
tres CALL v_key_up(void *t, Steinberg_char16 ch, Steinberg_int16 code, Steinberg_int16)
{
    if (code == 56) { pick_release(V(t), V(t)->pick.right); return Steinberg_kResultTrue; }
    if (code == 7 || (code == 0 && ch == ' ')) {
        V(t)->space_down = false;
        return Steinberg_kResultTrue;
    }
    if (code != 0 || !ch) return Steinberg_kResultFalse;
    View *v = V(t);
    unsigned scan = char_scan(ch);
    if (!scan || !v->key_pitch[scan]) return Steinberg_kResultFalse;
    release_key(v, scan);
    return Steinberg_kResultTrue;
}
tres CALL v_get_size(void *t, Steinberg_ViewRect *r)
{
    if (!r) return Steinberg_kInvalidArgument;
    r->left = r->top = 0;
    r->right = V(t)->w;
    r->bottom = V(t)->h;
    return Steinberg_kResultOk;
}
tres CALL v_on_size(void *t, Steinberg_ViewRect *r)
{
    View *v = V(t);
    if (!r) return Steinberg_kInvalidArgument;
    v->w = r->right - r->left;
    v->h = r->bottom - r->top;
    if (v->w < 1) v->w = 1;
    if (v->h < 1) v->h = 1;
    {
        std::lock_guard<std::mutex> g(v->own.inst->lock);
        v->own.inst->prefs.width = v->w;
        v->own.inst->prefs.height = v->h;
    }
    if (v->hwnd) SetWindowPos(v->hwnd, nullptr, 0, 0, v->w, v->h, SWP_NOZORDER | SWP_NOMOVE | SWP_NOACTIVATE);
    return Steinberg_kResultOk;
}
tres CALL v_focus(void *t, Steinberg_TBool on)
{
    if (on) ask_focus(V(t), 300);        // the next timer tick takes it: not inside the host's call
    else V(t)->focus_until = 0;
    return Steinberg_kResultOk;
}
tres CALL v_set_frame(void *t, Steinberg_IPlugFrame *f)
{
    V(t)->frame = f;
    return Steinberg_kResultOk;
}
tres CALL v_can_resize(void *t) { (void)t; return Steinberg_kResultTrue; }
tres CALL v_check_size(void *t, Steinberg_ViewRect *r)
{
    (void)t;
    if (!r) return Steinberg_kInvalidArgument;
    if (r->right - r->left < kMinW) r->right = r->left + kMinW;
    if (r->bottom - r->top < kMinH) r->bottom = r->top + kMinH;
    return Steinberg_kResultTrue;
}
const Steinberg_IPlugViewVtbl g_view_vt = {v_qi, v_addref, v_release, v_supported, v_attached, v_removed, v_wheel,
                                           v_key_down, v_key_up, v_get_size, v_on_size, v_focus, v_set_frame, v_can_resize,
                                           v_check_size};

} // namespace

Steinberg_IPlugView *editor_create(const EditorOwner &owner)
{
    View *v = new (std::nothrow) View;
    if (!v) return nullptr;
    v->vtbl = &g_view_vt;
    v->own = owner;
    {
        std::lock_guard<std::mutex> g(owner.inst->lock);
        v->w = owner.inst->prefs.width < kMinW ? kMinW : owner.inst->prefs.width;
        v->h = owner.inst->prefs.height < kMinH ? kMinH : owner.inst->prefs.height;
        v->zoom = owner.inst->prefs.zoom;
    }
    v->loaded = owner.inst->loaded;
    {
        std::lock_guard<std::mutex> g(owner.inst->lock);
        if (owner.inst->saved.empty()) owner.inst->saved = project_image(owner.inst->project);
    }
    owner.addref(owner.obj);
    test_info().views_alive++;
    logf("editor", "instance %d: view created, %d x %d", owner.inst->id, v->w, v->h);
    return (Steinberg_IPlugView *)v;
}

void editor_midi_note(Steinberg_IPlugView *view, int pitch)
{
    View *v = (View *)view;
    const Transport &t = v->own.inst->transport;
    record_note(v, pitch, t.playing ? std::max(0, t.row.load()) : -1, t.playing ? t.song_row.load() : -1);
}

bool editor_changed(Steinberg_IPlugView *view) { return project_changed((View *)view); }
bool editor_confirm_close(Steinberg_IPlugView *view) { return confirm_lost((View *)view); }

void editor_shutdown()
{
    if (g_class) {
        UnregisterClassW(kClassName, this_module());
        g_class = 0;
    }
}

} // namespace ptv

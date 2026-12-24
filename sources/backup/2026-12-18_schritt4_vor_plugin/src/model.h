// model.h - project data, laid out like the Tracker CE pattern (mtSequencer.h strPattern)
//
// A project holds every pattern of a Tracker project folder plus the song order,
// tempo and track names (read by project_io). The editor shows one pattern at a time.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace ptv {

constexpr int kMaxTracks = 16;   // CE: kAllTracks
constexpr int kMaxSteps = 128;   // CE: MAXSTEP + 1
constexpr int kFxSlots = 2;      // CE: kStepFxSlots
constexpr int kDefaultLength = 32;
constexpr int kMaxPattern = 255; // CE: PATTERN_INDEX_MAX, patterns are numbered from 1
constexpr int kInstruments = 48; // CE: kSampleInstrumentsCount

enum : int8_t {                  // CE: STEP_NOTE_*
    kNoteEmpty = -1,
    kNoteOffFade = -2,
    kNoteOffCut = -3,
    kNoteOff = -4,
};

struct Fx {
    uint8_t type = 0;            // CE: strFxConsts::enFxType, 0 = none
    uint8_t value = 0;
};

struct Step {
    int8_t note = kNoteEmpty;
    uint8_t instrument = 0;
    Fx fx[kFxSlots];
    int8_t volume = -1;          // CE: STEP_VELO_DEFAULT
    int8_t micromove = -1;

    bool noteEmpty() const { return note == kNoteEmpty || note < kNoteOff; }
    bool noteOff() const { return note == kNoteOffFade || note == kNoteOffCut || note == kNoteOff; }
};

struct Track {
    uint8_t length = kDefaultLength - 1;   // counts from 0 like the CE
    Step step[kMaxSteps];
};

struct Pattern {
    Track track[kMaxTracks];
    int length() const { return track[0].length + 1; }
};

struct Instrument {
    bool active = false;
    uint8_t play_mode = 0;       // CE: playMode (0 single shot ... 7 granular)
    std::string sample;          // sample file name
};

struct Project {
    std::string name = "New project";
    std::string folder;          // folder it was read from (UTF-8), empty for a new project
    int trackCount = 16;         // tracks shown: 4, 8, 12 or 16 (CE: maxTracksMode)
    int pattern = 1;             // pattern shown, 1-255
    Pattern pat;                 // the pattern shown (kept in step with patterns[pattern])
    std::map<int, Pattern> patterns;   // all patterns of the project, by number
    std::vector<uint8_t> song;   // song order: pattern numbers (CE: strSong.playlist)
    float tempo = 130.0f;        // CE: globalTempo
    int step_div = 4;            // a darker row every N steps (CE: patternDiv + 1)
    std::string track_name[kMaxTracks];
    Instrument instrument[kInstruments];

    Project();
    void clear();
    // Shows pattern n (1-255). A number with no pattern shows an empty one.
    void select_pattern(int n);
    // Next / previous pattern number that exists, or n itself.
    int next_pattern(int n, int dir) const;
};

// Plugin state saved in the DAW project.
struct EditorPrefs {
    int width = 1520, height = 820;   // fits 16 tracks at 96 dpi
    int zoom = 0;                // font height in pixels, 0 = automatic
};
std::vector<uint8_t> save_state(const Project &p, const EditorPrefs &e);
bool load_state(Project &p, EditorPrefs &e, const uint8_t *d, size_t n);

} // namespace ptv

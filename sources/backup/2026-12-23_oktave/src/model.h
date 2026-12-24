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

// A sample instrument as the .pti / .mti file holds it (CE: strInstrument). An empty slot is
// all zero, like the CE shows it (volume -inf dB, panning -50).
struct Envelope {
    float amount = 1;
    uint16_t delay = 0, attack = 0, hold = 0, decay = 0;
    float sustain = 1;
    uint16_t release = 0;
    uint8_t loop = 0, enable = 0;
};
struct Lfo {
    uint8_t shape = 0, speed = 0, bend = 0, sustain = 0;
    float amount = 1;
};
static_assert(sizeof(Envelope) == 20 && sizeof(Lfo) == 8);
struct Instrument {
    bool active = false;
    uint8_t play_mode = 0;       // CE: playMode (0 single shot ... 7 granular)
    std::string sample;          // sample file name
    std::string source_path;     // original WAV or PTI path for files added in the editor
    bool edited = false;
    bool env_edited = false;     // envelopes or LFOs changed in PTVST
    bool playback_edited = false; // play mode, slices, grain or wavetable changed in PTVST
    uint8_t volume = 0;          // 0-100 (CE: ampLogValues index)
    int16_t panning = 0;         // 0-100, 50 = centre
    int8_t tune = 0;             // -24..24 semitones
    int8_t fine_tune = 0;        // -100..100
    bool filter_enable = false;
    uint8_t filter_type = 0;     // 0 low-pass, 1 high-pass, 2 band-pass
    float cutoff = 0.0f;         // 0-1
    float resonance = 0.0f;      // 0-4.3
    uint8_t overdrive = 0;       // 0-100
    uint8_t bit_depth = 0;       // 4-16
    uint8_t reverb_send = 0;     // 0-100
    uint8_t delay_send = 0;      // 0-100
    uint16_t glide = 0;
    uint16_t start = 0, loop1 = 0, loop2 = 0, end = 0;   // 0-65535 of the sample length
    uint8_t slices = 0;
    uint16_t slice_points[48]{};
    uint8_t selected_slice = 0;
    bool slice_play_through = false;
    uint16_t wavetable_size = 2048;
    uint32_t wavetable_window = 0;
    uint16_t grain_length = 44, grain_position = 32768;
    uint8_t grain_shape = 1, grain_type = 0;
    Envelope envelope[6];       // CE: amp, pan, cutoff, wavetable/granular, granular position, fine tune
    Lfo lfo[6];
};

struct TrackMix {
    uint8_t volume = 80, pan = 50;    // volume as on the Tracker: 86 = 0 dB (ce_gain.h mixAmpLogValues)
    bool mute = false, solo = false;
};

// Performance FX (CE: performanceFx.cpp). Only the effects the PTVST engine can play.
enum : uint8_t {
    kPerfNone, kPerfVolume, kPerfPanning, kPerfTune, kPerfLowPass, kPerfHighPass, kPerfBandPass, kPerfDelay,
    kPerfReverb, kPerfBitDepth, kPerfOverdrive, kPerfVolumeLfo, kPerfPanningLfo, kPerfFinetuneLfo,
    kPerfFilterLfo, kPerfTableLfo, kPerfPosition, kPerfEnd, kPerfDirection, kPerfRepeat, kPerfPlayMode,
    kPerfPatternLength, kPerfFxCount       // saved by number: new ones go before kPerfFxCount
};
struct PerfInfo { const char *name; int lo, hi; int16_t preset[3]; };
extern const PerfInfo kPerfInfo[kPerfFxCount];
constexpr int kPerfSlots = 12;
struct PerfSlot {
    uint8_t fx = 0, row = 0;     // row 0 = no effect, 1-3 = value in use
    int16_t value[4]{};          // offsets added to what the instrument or step sets
};
PerfSlot perf_preset(int fx);
std::string perf_text(int fx, int value);   // as the CE shows it: "-25", "1/4", "Back"

struct Project {
    std::string name = "New project";
    std::string folder;          // folder it was read from (UTF-8), empty for a new project
    int trackCount = 16;         // tracks shown: 4, 8, 12 or 16 (CE: maxTracksMode)
    int pattern = 1;             // pattern shown, 1-255
    Pattern pat;                 // the pattern shown (kept in step with patterns[pattern])
    std::map<int, Pattern> patterns;   // all patterns of the project, by number
    std::map<int, std::string> pattern_name;   // only the named ones, up to 30 ASCII characters
    std::vector<uint8_t> song;   // song order: pattern numbers (CE: strSong.playlist)
    // Per entry of the song, may be shorter than song. Low 16 bits: tracks that do not play there. High 16 bits: tracks
    // the user switched on, shown also without notes.
    std::vector<uint32_t> song_off;
    uint32_t mask_at(int entry) const { return entry >= 0 && entry < (int)song_off.size() ? song_off[entry] : 0; }
    uint16_t off_at(int entry) const { return (uint16_t)mask_at(entry); }
    float tempo = 130.0f;        // CE: globalTempo
    int step_div = 4;            // a darker row every N steps (CE: patternDiv + 1)
    std::string track_name[kMaxTracks];
    Instrument instrument[kInstruments];
    TrackMix mix[kMaxTracks];
    int transpose = 0;           // semitones
    PerfSlot perf[kPerfSlots];
    uint8_t pad_scale = 0, pad_layout = 11, pad_root = 24;   // CE: padBoardScale, padBoardNoteOffset, padBoardRootNote
    bool pads_edited = false;    // set in PTVST: saving writes them into project.mt
    uint16_t perf_tracks = 0;    // tracks the performance effects act on; like the chosen rows not saved

    Project();
    void clear();
    // Shows pattern n (1-255). A number with no pattern shows an empty one.
    void select_pattern(int n);
};

// Plugin state saved in the DAW project.
struct EditorPrefs {
    int width = 1520, height = 820;   // fits 16 tracks at 96 dpi
    int zoom = 18;               // font height in pixels, 0 = automatic
};
std::vector<uint8_t> save_state(const Project &p, const EditorPrefs &e);
// The project as bytes, the same whichever pattern is shown: to see whether anything changed.
std::vector<uint8_t> project_image(Project p);
bool load_state(Project &p, EditorPrefs &e, const uint8_t *d, size_t n);

} // namespace ptv

// ce_format.cpp - see ce_format.h. Logic ported from the Polyend Tracker CE (MIT).
#include "ce_format.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace ptv {
namespace ce {

// ================= pattern files =================

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

// PatternFileValidation::resolveLayout
static bool known_size(uint8_t version, uint16_t size)
{
    if (version <= 5) return size == k8TracksV5 || size == k12TracksV5 || size == k16TracksV5;
    return size == k8Tracks || size == k12Tracks || size == k16Tracks;
}
static bool layout_ok(uint8_t version, uint16_t declared, size_t file_size)
{
    if (!known_size(version, declared)) return false;
    if (file_size == declared) return true;
    return version <= 5 && file_size + 4 == declared;     // legacy files without CRC
}

static void clear_step(Step &s)                         // Sequencer::clearStep, ELEMENTS_ALL
{
    s.note = kNoteEmpty;
    s.instrument = 0;
    s.fx[0].type = 0;
    s.fx[1].type = 0;
    s.volume = -1;
    s.micromove = -1;
}
static void clear_track(Track &t)
{
    for (Step &s : t.step) clear_step(s);
}

// util_math.h map() and clamp() on floats
static float mapf(float x, float in_min, float in_max, float out_min, float out_max)
{
    return (x - in_min) * (out_max - out_min) / (in_max - in_min) + out_min;
}
static uint8_t convert_volume(uint8_t v, float old_min, float old_max, float new_min, float new_max)
{
    if (!v) return v;
    float db = mapf((float)v, 1.0f, 100.0f, old_min, old_max);
    float r = mapf(db, new_min, new_max, 1.0f, 100.0f);
    if (r > 0.0f) r += 0.5f;
    if (r < 1.0f) r = 1.0f;
    if (r > 100.0f) r = 100.0f;
    return (uint8_t)r;
}
uint8_t volume_1117_to_1118(uint8_t v) { return convert_volume(v, -19.8f, 0.0f, -24.0f, 24.0f); }
uint8_t volume_1300_to_1302(uint8_t v) { return convert_volume(v, -24.0f, 24.0f, -12.0f, 12.0f); }

uint8_t mixer_volume(int version, uint8_t v)
{
    if (version <= 4) v = 100;
    if (version <= 6) v = convert_volume(v, -19.8f, 0.0f, -36.0f, 6.0f);
    if (version <= 11) v = convert_volume(v, -36.0f, 6.0f, -18.0f, 3.0f);
    return v > 100 ? 100 : v;
}

static void convert_volume_fx(Pattern &p, uint8_t (*conv)(uint8_t))
{
    for (int t = 0; t < 8; t++) {
        int len = p.track[t].length + 1;
        for (int s = 0; s < len; s++) {
            Step &st = p.track[t].step[s];
            if (st.instrument > kSampleInstruments - 1) continue;    // MIDI instrument
            for (Fx &f : st.fx)
                if (f.type == FX_VOLUME) f.value = conv(f.value);
        }
    }
}

bool read_pattern(const uint8_t *d, size_t n, int root_note, const uint8_t play_mode[kSampleInstruments],
                  Pattern &out, std::string &err)
{
    if (n < kTracksOffset) {
        err = "file too short";
        return false;
    }
    if (n > k16Tracks) {
        err = "file too long";
        return false;
    }
    uint8_t version = d[8];
    uint16_t declared = rd16(d + 12);
    if (!layout_ok(version, declared, n)) {
        char b[80];
        snprintf(b, sizeof b, "invalid size (version %u, header %u, file %zu)", version, declared, n);
        err = b;
        return false;
    }
    // The CE reads the file over a zeroed 16 track buffer and translates in place.
    static thread_local uint8_t raw[k16Tracks];
    memset(raw, 0, sizeof raw);
    memcpy(raw, d, n);
    const uint8_t *tr = raw + kTracksOffset;
    Pattern p;
    bool legacy = version <= 5;
    size_t track_bytes = legacy ? 1 + 128 * 6 : 1 + 128 * 8;
    for (int t = 0; t < kMaxTracks; t++) {
        const uint8_t *src = tr + t * track_bytes;
        if (src + track_bytes > raw + sizeof raw) break;           // cannot happen for valid sizes
        Track &dst = p.track[t];
        dst.length = src[0];
        for (int s = 0; s < kMaxSteps; s++) {
            const uint8_t *b = src + 1 + s * (legacy ? 6 : 8);
            Step &st = dst.step[s];
            st.note = (int8_t)b[0];
            st.instrument = b[1];
            st.fx[0] = {b[2], b[3]};
            st.fx[1] = {b[4], b[5]};
            st.volume = legacy ? (int8_t)-1 : (int8_t)b[6];        // translatePatternFromFileVersion5ToFileVersion6
            st.micromove = legacy ? (int8_t)-1 : (int8_t)b[7];
        }
    }
    for (Track &t : p.track)                                       // limitTrackLengths
        if (t.length > kMaxSteps - 1) t.length = kMaxSteps - 1;
    if (version < kPatternVersion) {
        if (version <= 1) convert_volume_fx(p, volume_1117_to_1118);
        if (version <= 2) {                                        // translateBeatSliceNote...LessThan3
            int shift = kFirstBeatSliceNote - (root_note + 12);
            for (int t = 0; t < 8; t++) {
                int len = p.track[t].length + 1;
                for (int s = 0; s < len; s++) {
                    Step &st = p.track[t].step[s];
                    if (st.instrument > kSampleInstruments - 1) continue;
                    if (play_mode[st.instrument] != kPlayModeBeatSlice || st.note <= kNoteEmpty) continue;
                    int v = st.note + shift;
                    st.note = (int8_t)(v < kMinNote ? kMinNote : v > kMaxNote ? kMaxNote : v);
                }
            }
        }
        if (version <= 3) convert_volume_fx(p, volume_1300_to_1302);
        if (version <= 4) {                                        // translatePatternFromFileVersion4ToFileVersion5
            for (int t = kSampleTracks; t < kMaxTracks; t++) {
                clear_track(p.track[t]);
                p.track[t].length = p.track[0].length;
            }
        }
    }
    // translatePatternWithDifferentTrackCount
    if (!(declared == k16Tracks || declared == k16TracksV5)) {
        int from = (declared == k12TracksV5 || declared == k12Tracks) ? 12 : 8;
        for (int t = from; t < kMaxTracks; t++) {
            p.track[t].length = p.track[0].length;
            clear_track(p.track[t]);
        }
    }
    out = p;
    return true;
}

std::vector<uint8_t> write_pattern(const Pattern &p)
{
    std::vector<uint8_t> d(k16Tracks, 0);
    d[0] = 'K';
    d[1] = 'S';
    d[2] = 2;                    // fileTypePattern
    for (int i = 0; i < 4; i++) d[8 + i] = kPatternVersion;
    d[12] = (uint8_t)(k16Tracks & 255);
    d[13] = (uint8_t)(k16Tracks >> 8);
    uint8_t *tr = d.data() + kTracksOffset;
    for (int t = 0; t < kMaxTracks; t++) {
        uint8_t *dst = tr + t * (1 + 128 * 8);
        dst[0] = p.track[t].length;
        for (int s = 0; s < kMaxSteps; s++) {
            const Step &st = p.track[t].step[s];
            uint8_t *b = dst + 1 + s * 8;
            b[0] = (uint8_t)st.note;
            b[1] = st.instrument;
            b[2] = st.fx[0].type;
            b[3] = st.fx[0].value;
            b[4] = st.fx[1].type;
            b[5] = st.fx[1].value;
            b[6] = (uint8_t)st.volume;
            b[7] = (uint8_t)st.micromove;
        }
    }
    // CRC is added in step 6 (the CE checks it only when it exists).
    return d;
}

// ================= pads =================
static const uint16_t kScales[] = {          // scales.h: bit n = n semitones above the root
    0xFFF, 0x5AD, 0xAB5, 0x6AD, 0xAD5, 0x5D5, 0x56B, 0x5AB, 0x5B3, 0x6B5, 0xAAD, 0x9AD, 0xBB5, 0x6BD, 0xEB5, 0x4E9, 0x29D,
    0x4A9, 0x295, 0x9CD, 0x6CD, 0xAD3, 0x5AB, 0x555, 0xB6D, 0x55B, 0x18D, 0x4A3, 0x2A5, 0x463, 0xB6D, 0x28D, 0x6D5, 0x9B3,
    0x5B1, 0x9CD, 0xAAB, 0x9AB, 0xD53};
double micromove_delay(const Step &s)       // mtSequencer.cpp: 48 ticks a step, the effect counts more than the value of the step
{
    if (s.noteEmpty()) return 0;
    int value = s.micromove;
    for (int i : {1, 0}) if (s.fx[i].type == FX_MICROMOVE) value = s.fx[i].value;
    return value < 0 ? 0 : std::min(47, (std::min(value, 100) + 1) * 47 / 100 + 1) / 48.0;
}
bool in_scale(int note, int scale, int root)
{
    scale = std::clamp(scale, 0, (int)(sizeof kScales / sizeof kScales[0]) - 1);
    return kScales[scale] >> (((note - root) % 12 + 12) % 12) & 1;
}
int pad_note(int pad, int scale, int layout, int root)
{
    if (pad < 0 || pad > 47) return -1;
    scale = std::clamp(scale, 0, (int)(sizeof kScales / sizeof kScales[0]) - 1);
    layout = std::clamp(layout, 0, 12) + 1;
    root = std::clamp(root, 0, 96) + 12;
    int notes[48], next = root;
    for (int i = 0; i < 48; i++) {           // from the bottom left
        if (i && i % 12 == 0) next = layout < 12 ? notes[i - (12 - layout)] : layout == 12 ? notes[i - 1] + 1 : notes[i - 7];
        while (!(kScales[scale] >> ((next - root) % 12) & 1)) next++;
        notes[i] = std::min(next, kMaxNote);
        if (next < kMaxNote) next++;
    }
    return notes[(3 - pad / 12) * 12 + pad % 12];
}

// ================= project.mt =================
// Offsets in the file, measured with the CE headers (arm-none-eabi-g++, offsetof):
// header 16 bytes, then strMtProjectRemote { strSong song (256); strMtValues values (1792); name[33]; path[222] }.
namespace po {
constexpr size_t kSong = 16;                  // playlist[255], playlistPos
constexpr size_t kValues = 16 + 256;
constexpr size_t kActualPattern = kValues + 4;
constexpr size_t kRootNote = kValues + 7;
constexpr size_t kLimiterAttack = kValues + 16;   // version 1 files lack 4 bytes before this
constexpr size_t kTrackMute = kValues + 28, kTrackVolume = kValues + 960;   // [8]
constexpr size_t kTempo = kValues + 176;
constexpr size_t kPatternLength = kValues + 180;
constexpr size_t kTrackNames = kValues + 792; // [8][21]
constexpr size_t kPatternDiv = kValues + 1000;
constexpr size_t kMidiTrackNames = kValues + 1267;   // [8][8]
constexpr size_t kMaxTracksMode = kValues + 1789;
constexpr size_t kName = kValues + 1792;
constexpr size_t kFileSize = 16 + 2304 + 4;   // sizeof(strProjectFile)
} // namespace po

static std::string cstr(const uint8_t *p, size_t max)
{
    size_t k = 0;
    while (k < max && p[k]) k++;
    std::string s((const char *)p, k);
    for (char &c : s)
        if ((unsigned char)c < 32 || (unsigned char)c > 126) c = '?';
    return s;
}

bool read_project_file(const uint8_t *d, size_t n, ProjectInfo &out, std::string &err)
{
    if (n < 20 || d[0] != 'M' || d[1] != 'T' || rd16(d + 2) != 0) {
        err = "not a Tracker project file";
        return false;
    }
    ProjectInfo r;
    r.version = d[8];
    uint16_t declared = rd16(d + 12);
    if (r.version == 0 || declared < 20 || declared > po::kFileSize) {
        err = "invalid project file header";
        return false;
    }
    // The CE reads the file into a full size buffer; parts it does not have stay zero here.
    static thread_local uint8_t b[po::kFileSize];
    memset(b, 0, sizeof b);
    memcpy(b, d, n < sizeof b ? n : sizeof b);
    // version 1: everything from limiterAttack on sits 4 bytes earlier (recoveryProjectVersion1)
    auto at = [&](size_t off) { return r.version <= 1 && off >= po::kLimiterAttack ? off - 4 : off; };
    float tempo;
    memcpy(&tempo, b + at(po::kTempo), 4);
    r.tempo = tempo > 0.0f && tempo <= 1000.0f ? tempo : 130.0f;   // DEFAULT_TEMPO
    r.pattern_length = rd16(b + at(po::kPatternLength));
    r.actual_pattern = b[po::kActualPattern] ? b[po::kActualPattern] : 1;
    for (int i = 0; i < 255 && b[po::kSong + i]; i++) r.song.push_back(b[po::kSong + i]);
    // recoveryProjectVersion9 resets padBoardRootNote and patternDiv
    r.root_note = r.version <= 9 ? 24 : b[po::kRootNote];
    if (r.version > 9) { r.pad_scale = b[po::kRootNote - 2]; r.pad_layout = b[po::kRootNote - 1]; }
    int div = r.version <= 9 ? 3 : b[at(po::kPatternDiv)];
    r.step_div = (div > 15 ? 3 : div) + 1;
    // recoveryProjectVersion17: maxTracksMode = kMaxTracks16
    int mode = r.version <= 17 ? 3 : b[po::kMaxTracksMode];
    if (mode > 3) mode = 3;
    r.track_count = 4 * (mode + 1);
    for (int t = 0; t < kMaxTracks; t++) {
        char def[16];
        snprintf(def, sizeof def, t < kSampleTracks ? "Track %d" : "Midi %d", t + 1);
        std::string s;
        if (t < kSampleTracks && r.version > 3) s = cstr(b + at(po::kTrackNames) + t * 21, 20);   // recoveryProjectVersion3
        if (t >= kSampleTracks && r.version > 15) s = cstr(b + po::kMidiTrackNames + (t - kSampleTracks) * 8, 7);
        r.track_name[t] = s.empty() ? def : s;
    }
    for (int t = 0; t < kSampleTracks; t++) {
        r.track_volume[t] = mixer_volume(r.version, b[at(po::kTrackVolume) + t]);
        r.track_mute[t] = b[at(po::kTrackMute) + t] != 0;
    }
    if (declared == po::kFileSize) r.name = cstr(b + po::kName, 32);
    out = r;
    return true;
}

// ================= instruments =================
// strInstrument offsets on the Tracker (computed with the toolchain's arm-none-eabi-g++ from mtStructs.h)
namespace io {
constexpr size_t kActive = 0, kFileName = 5, kPlayMode = 60, kStart = 62, kLoop1 = 64, kLoop2 = 66, kEnd = 68;
constexpr size_t kCutoff = 244, kResonance = 248, kFilterType = 252, kFilterEnable = 253, kTune = 254, kFineTune = 255;
constexpr size_t kVolume = 256, kGlide = 258, kPanning = 260, kDelaySend = 262, kSliceNumber = 360;
constexpr size_t kReverbSend = 368, kOverdrive = 369, kBitDepth = 370;
} // namespace io

static float rdf(const uint8_t *p)
{
    uint32_t u = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    float f;
    memcpy(&f, &u, 4);
    return f;
}

bool read_instrument_file(const uint8_t *d, size_t n, size_t file_size, InstrumentInfo &out, std::string &err)
{
    // InstrumentFileValidation::validate
    constexpr size_t kHeader = 16, kCrc = 4;
    err = "not a Tracker instrument file";
    if (n < kHeader || file_size < kHeader || d[0] != 'T' || d[1] != 'I' || rd16(d + 2) != 1) return false;
    int version = d[8];
    if (version < 1 || version > kInstrumentVersion || d[9] != version || d[10] != version || d[11] != version) {
        err = "unknown instrument file version";
        return false;
    }
    size_t size = rd16(d + 12);
    bool legacy = version < 8 && size == (size_t)kInstrumentSize - kCrc;
    if (size != (size_t)kInstrumentSize && !legacy) {
        err = "wrong instrument size";
        return false;
    }
    size_t meta = kHeader + size;
    if (meta > n || meta > file_size) {
        err = "instrument file too short";
        return false;
    }
    uint32_t data_offset = (uint32_t)meta;
    if (file_size != meta) {
        if (meta + kCrc > file_size) { err = "instrument file too short"; return false; }
        data_offset = (uint32_t)(meta + kCrc);
    }
    // the instrument, zero past the size the file has
    uint8_t b[kInstrumentSize] = {};
    memcpy(b, d + kHeader, size);
    InstrumentInfo r;
    r.version = version;
    r.data_offset = data_offset;
    Instrument &in = r.in;
    in.active = b[io::kActive] != 0;
    in.sample = cstr(b + io::kFileName, 31);
    in.play_mode = b[io::kPlayMode];
    in.start = rd16(b + io::kStart);
    in.loop1 = rd16(b + io::kLoop1);
    in.loop2 = rd16(b + io::kLoop2);
    in.end = rd16(b + io::kEnd);
    in.cutoff = rdf(b + io::kCutoff);
    in.resonance = rdf(b + io::kResonance);
    in.filter_type = b[io::kFilterType];
    in.filter_enable = b[io::kFilterEnable] != 0;
    in.tune = (int8_t)b[io::kTune];
    in.fine_tune = (int8_t)b[io::kFineTune];
    in.volume = b[io::kVolume];
    in.glide = rd16(b + io::kGlide);
    in.panning = (int16_t)rd16(b + io::kPanning);
    in.delay_send = b[io::kDelaySend];
    in.slices = b[io::kSliceNumber];
    in.wavetable_size = rd16(b + 48);
    in.wavetable_window = (uint32_t)b[72] | ((uint32_t)b[73] << 8) | ((uint32_t)b[74] << 16) | ((uint32_t)b[75] << 24);
    in.slice_play_through = b[263] != 0;
    for (int j = 0; j < 48; ++j) in.slice_points[j] = rd16(b + 264 + j*2);
    in.selected_slice = b[361];
    in.grain_length = rd16(b + 362);
    in.grain_position = rd16(b + 364);
    in.grain_shape = b[366]; in.grain_type = b[367];
    in.reverb_send = b[io::kReverbSend];
    in.overdrive = b[io::kOverdrive];
    in.bit_depth = b[io::kBitDepth];
    memcpy(in.envelope, b + 76, sizeof in.envelope);
    memcpy(in.lfo, b + 196, sizeof in.lfo);
    // mtVersionRecovery::translateinstrument
    if (version <= 2) {                                       // no fine tune envelope yet
        in.envelope[5] = Envelope{};
        in.envelope[5].attack = 3000; in.envelope[5].release = 1000;
    }
    if (version <= 1 && in.play_mode > 4) in.play_mode++;
    if (version <= 3) in.reverb_send = 0;
    if (version <= 4) in.volume = volume_1117_to_1118(in.volume);
    if (version <= 5) in.overdrive = 0;
    if (version <= 6) in.bit_depth = 16;
    if (version <= 8) in.volume = volume_1300_to_1302(in.volume);
    if (in.slices > 48) in.slices = 48;                       // MAX_SLICE_NUMBER
    out = r;
    err.clear();
    return true;
}

// ================= step text =================

double tempo_effect(const Step &s)
{
    double t = 0;
    for (const Fx &fx : s.fx) if (fx.type == FX_TEMPO) t = fx.value <= 4 ? -1 : fx.value > 200 ? 400 : fx.value * 2;
    return t;
}

void note_text(const Step &s, char out[5])
{
    static const char *names[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    if (s.note >= 0) snprintf(out, 5, "%s%d", names[s.note % 12], s.note / 12);   // mtNotes
    else if (s.note == kNoteOff) strcpy(out, "OFF");
    else if (s.note == kNoteOffCut) strcpy(out, "CUT");
    else if (s.note == kNoteOffFade) strcpy(out, "FAD");
    else strcpy(out, "---");
}

void instr_text(const Step &s, char out[4])
{
    // A note shows its instrument, OFF/CUT/FAD hide it, an empty note shows only a MIDI/synth one.
    bool show = s.note >= 0 || (s.noteEmpty() && s.instrument >= kSampleInstruments);
    if (!show) strcpy(out, "--");
    else if (s.instrument >= kSynthStart) snprintf(out, 4, "S%c", '1' + (s.instrument - kSynthStart) % 10);
    else if (s.instrument >= kSampleInstruments) snprintf(out, 4, "M%02d", (s.instrument - kSampleInstruments + 1) % 100);
    else snprintf(out, 4, "%02d", (s.instrument + 1) % 100);
}

// InterfaceGlobals::fxIDs and fxNames (same order)
static const uint8_t kFxIds[] = {
    FX_NONE, FX_OFF, FX_VOLUME, FX_PANNING, FX_MICROTUNING, FX_GLIDE, FX_TEMPO, FX_SWING, FX_MICROMOVE,
    FX_GATE_LENGTH, FX_CHANCE, FX_ROLL, FX_ARP, FX_RANDOM_NOTE, FX_RANDOM_INSTRUMENT, FX_RANDOM_VALUE,
    FX_RANDOM_VOLUME, FX_REVERSE_PLAYBACK, FX_POSITION, FX_SAMPLE_SLICE, FX_VOLUME_LFO, FX_PANNING_LFO,
    FX_FILTER_LFO, FX_POSITION_LFO, FX_FINETUNE_LFO, FX_OVERDRIVE, FX_FILTER_LOWPASS, FX_FILTER_BANDPASS,
    FX_FILTER_HIGHPASS, FX_DELAY_SEND, FX_REVERB_SEND, FX_BIT_DEPTH, FX_TUNE, FX_SLIDE_UP, FX_SLIDE_DOWN,
    FX_AMP_ENV, FX_FILTER_ENV, FX_GRANULAR_LENGTH, FX_SEND_CC_A, FX_SEND_CC_B, FX_SEND_CC_C, FX_SEND_CC_D,
    FX_SEND_CC_E, FX_SEND_CC_F, FX_MIDI_CHORD, FX_BREAK_PATTERN};
static const char *const kFxNames[] = {
    "- - None", "! - Off", "V - Volume/Velocity", "P - Panning", "M - Micro-tune/Pitchbend", "G - Glide",
    "T - Tempo", "I - Swing", "m - Micro-move", "q - Gate Length", "C - Chance", "R - Roll", "A - Arp",
    "n - Random Note", "i - Random Instrument", "x - Random FX value", "v - Random Volume",
    "r - Reverse Sample Playback", "p - Position", "S - Slice", "g - Volume LFO", "h - Panning LFO",
    "j - Filter LFO", "k - Position LFO", "l - Finetune LFO", "D - Overdrive", "L - Low-pass", "B - Band-pass",
    "H - High-pass", "s - Delay Send", "t - Reverb Send", "E - Bit Depth", "U - Tune", "F - Slide up",
    "J - Slide down", "w - WT Volume Env", "y - WT Filter Env", "z - Granular Length", "a - CC A / MACRO 1",
    "b - CC B / MACRO 2", "c - CC C / MACRO 3", "d - CC D / MACRO 4", "e - CC E / MACRO 5", "f - CC F / MACRO 6",
    "0 - MIDI Chord", "x - Break pattern"};
static_assert(sizeof kFxIds == sizeof kFxNames / sizeof kFxNames[0], "fx tables differ");

static int fx_index(uint8_t type)          // fxIdToName
{
    for (size_t i = 0; i < sizeof kFxIds; i++)
        if (kFxIds[i] == type) return (int)i;
    return 0;
}
static_assert(sizeof kFxIds == kFxCount, "kFxCount");
uint8_t fx_at(int place) { return place >= 0 && place < kFxCount ? kFxIds[place] : (uint8_t)FX_NONE; }
int fx_place(uint8_t type) { return fx_index(type); }
int fx_min(uint8_t type)
{
    switch (type) {
    case FX_TEMPO: return 4;                 // TEMPO_FX_STP
    case FX_SWING: return 25;
    case FX_BREAK_PATTERN: return 1;
    case FX_BIT_DEPTH: return kBitDepthMin;
    default: return 0;
    }
}
int fx_max(uint8_t type)
{
    switch (type) {
    case FX_OFF: return 0;
    case FX_BREAK_PATTERN: case FX_REVERSE_PLAYBACK: return 1;
    case FX_MICROTUNING: return 198;
    case FX_CHANCE: return 174;              // CHANCE_SKIP_PLAY_END
    case FX_TEMPO: return 200;
    case FX_SWING: return 75;
    case FX_RANDOM_INSTRUMENT: case FX_SAMPLE_SLICE: return 47;
    case FX_ROLL: return 53;                 // 9 periods * 6 types - 1
    case FX_SEND_CC_A: case FX_SEND_CC_B: case FX_SEND_CC_C: case FX_SEND_CC_D: case FX_SEND_CC_E: case FX_SEND_CC_F: return 127;
    case FX_VOLUME_LFO: return 23;           // ENVELOPE_SPEED_AMP_COUNT - 1
    case FX_FILTER_LFO: case FX_PANNING_LFO: case FX_FINETUNE_LFO: case FX_POSITION_LFO: return 28;
    case FX_ARP: return 33;
    case FX_MIDI_CHORD: return 67;
    case FX_BIT_DEPTH: return kBitDepthMax;
    case FX_TUNE: return 48;
    case FX_RANDOM_VALUE: case FX_SLIDE_UP: case FX_SLIDE_DOWN: case FX_AMP_ENV: case FX_FILTER_ENV: return 255;
    default: return 100;
    }
}
int fx_default(uint8_t type)
{
    switch (type) {
    case FX_TEMPO: return 60;
    case FX_SWING: case FX_PANNING: return 50;
    case FX_ROLL: case FX_BREAK_PATTERN: return 1;
    case FX_MICROTUNING: return 99;
    default: return fx_min(type);
    }
}
char fx_letter(uint8_t type)
{
    int i = type ? fx_index(type) : 0;
    return i > 0 ? kFxNames[i][0] : 0;
}
const char *fx_name(uint8_t type)
{
    int i = type ? fx_index(type) : 0;
    return i > 0 ? kFxNames[i] : nullptr;
}

// Sequencer::getFxValueCorrection
static int fx_correction(uint8_t type, uint8_t v)
{
    switch (type) {
    case FX_TEMPO: return v * 2;
    case FX_PANNING: return v - 50;
    case FX_MICROTUNING: return v - 99;
    case FX_TUNE: return v - 24;
    case FX_SAMPLE_SLICE: return v + 1;
    default: return v;
    }
}
static int roll_period(int v)               // Sequencer::rollValueToPeriod
{
    static const int p[] = {0, 1, 2, 3, 4, 6, 8, 12, 16};
    return v >= 0 && v <= 8 ? p[v] : 0;
}
static char roll_type_char(uint8_t v)       // Sequencer::getRollTypeChar
{
    switch (v / 9) {
    case 0: return ' ';
    case 4: return 'N';
    case 3: return 'n';
    case 5: return 'R';
    case 1: return 'v';
    case 2: return 'V';
    default: return '?';
    }
}
static const char kLfoAmp[25][4] = {" 24", " 16", " 12", "  8", "  6", "  4", "  3", "  2", "3/2", "  1", "3/4", "1/2", "3/8",
                                    "1/3", "1/4", "316", "1/6", "1/8", "/12", "/16", "/24", "/32", "/48", "/64", "???"};
static const char kLfo[30][4] = {"128", " 96", " 64", " 48", " 32", " 24", " 16", " 12", "  8", "  6",
                                 "  4", "  3", "  2", "3/2", "  1", "3/4", "1/2", "3/8", "1/3", "1/4",
                                 "316", "1/6", "1/8", "/12", "/16", "/24", "/32", "/48", "/64", "???"};
static const char kArp[34][4] = {"  0", "/ 8", "/ 6", "/ 4", "/ 3", "/ 2", "/ 1", "/.2", "/.3", "/.4", "/.6", "/.8",
                                 "\\ 8", "\\ 6", "\\ 4", "\\ 3", "\\ 2", "\\ 1", "\\.2", "\\.3", "\\.4", "\\.6", "\\.8", "R 8",
                                 "R 6", "R 4", "R 3", "R 2", "R 1", "R.2", "R.3", "R.4", "R.6", "R.8"};
static const char kChord[68][4] = {
    "---", " 27", " 28", " 36", " 37", " 47", " 48", " 57", " 5A", " 5C", " 67", " 7C", " 7E", "279", "27A", "27B", "369",
    "36A", "378", "379", "37A", "37B", "479", "47A", "47B", "489", "48A", "48B", "57A", "57B", " 38", " 59", " 49", " 58",
    "459", "158", "358", "259", "368", "359", "269", " 39", " 69", " 6A", " 46", " 16", " 5B", "469", "258", "458", "148",
    "468", "248", "26A", "478", "348", "159", "257", "35A", "58A", "357", "249", "59A", "457", "138", "267", "45A", "168"};
static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

// Sequencer::makeFxValLabelWithAlgin, right aligned, 3 chars + 0
static void fx_value(uint8_t type, uint8_t v, char out[4])
{
    int c = fx_correction(type, v);
    switch (type) {
    case FX_ROLL: snprintf(out, 4, "%c%2u", roll_type_char(v), (unsigned)roll_period(v % 9)); break;
    case FX_FILTER_LFO: case FX_PANNING_LFO: case FX_POSITION_LFO: case FX_FINETUNE_LFO:
        memcpy(out, kLfo[clampi(c, 0, 29)], 4);
        break;
    case FX_VOLUME_LFO: memcpy(out, kLfoAmp[clampi(c, 0, 24)], 4); break;
    case FX_ARP: memcpy(out, kArp[clampi(c, 0, 33)], 4); break;     // the CE clamps to 34 (one past the end)
    case FX_OFF: strcpy(out, "OFF"); break;
    case FX_REVERSE_PLAYBACK: strcpy(out, c > 0 ? "<<<" : ">>>"); break;
    case FX_AMP_ENV: case FX_FILTER_ENV: snprintf(out, 4, " %02X", v); break;
    case FX_BREAK_PATTERN: strcpy(out, c > 0 ? "BRK" : "---"); break;
    case FX_CHANCE:
        out[0] = 0;
        if (v <= 100) snprintf(out, 4, "%3i", c);
        else if (v == 101) strcpy(out, " GL");
        else if (v == 102) strcpy(out, " !L");
        else if (v >= 103 && v <= 103 + 35) snprintf(out, 4, "%u:%u", 1 + (v - 103) / 6, 1 + (v - 103) % 6);
        else if (v >= 139 && v <= 139 + 35) snprintf(out, 4, "S%u%u", 1 + (v - 139) / 6, 1 + (v - 139) % 6);
        break;
    case FX_MIDI_CHORD: memcpy(out, kChord[clampi(c, 0, 67)], 4); break;
    case FX_TEMPO:
        if (v == 4) strcpy(out, "STP");     // TEMPO_FX_STP
        else snprintf(out, 4, "%3i", c);
        break;
    default: snprintf(out, 4, "%3i", c); break;
    }
    out[3] = 0;
}

bool fx_letters(uint8_t type) { return type == FX_AMP_ENV || type == FX_FILTER_ENV || type == FX_MIDI_CHORD; }
int fx_typed(uint8_t type, const std::string &typed, uint8_t now, bool &more)
{
    more = false;
    int found = -1, rank = 0;
    const int group = type == FX_ROLL ? now / 9 : type == FX_ARP ? (now + 10) / 11 : 0;
    const auto offer = [&](int v, const std::string &shown, int value) {       // value: how good a match is
        if (shown == typed) { if (value > rank) { found = v; rank = value; } }
        else if (shown.compare(0, typed.size(), typed) == 0) more = true;
    };
    for (int v = fx_min(type); v <= fx_max(type); v++) {
        char text[4], hex[4];
        fx_value(type, (uint8_t)v, text);
        std::string shown, digits;
        for (const char *c = text; *c; c++) {
            if (*c != ' ') shown += *c;
            if (isdigit((unsigned char)*c)) digits += *c;
        }
        const bool same = type == FX_ROLL ? v / 9 == group : type == FX_ARP && (v + 10) / 11 == group;
        if (type == FX_AMP_ENV || type == FX_FILTER_ENV) { snprintf(hex, sizeof hex, "%X", v & 255); offer(v, hex, 2); }
        else if (type == FX_TEMPO) {
            if (v == 4) offer(v, "0", 2);    // STP
            else { offer(v, std::to_string(2 * v), 2); offer(v, std::to_string(2 * v + 1), 2); }
        } else if (digits.empty()) offer(v, std::to_string(v - fx_min(type)), 1);        // >>>, <<<, GL, ---
        else { offer(v, shown, 4); offer(v, digits, shown[0] == '-' ? 0 : same ? 5 : 2); }
    }
    return found;
}

void fx_text(const Fx &f, char out[5])
{
    char letter = f.type ? fx_letter(f.type) : 0;
    if (!letter) {
        strcpy(out, "----");
        return;
    }
    out[0] = letter;
    fx_value(f.type, f.value, out + 1);
    if (!out[1]) strcpy(out + 1, "   ");
}

// ---- patternsMetadata ----
// Header 16 bytes ("PAMD", u16 version 1, u32 size at 8, u32 0), then 256 records of 50 bytes; record 0 is unused.
namespace {
constexpr size_t kNamesHead = 16, kNameRecord = 50, kNamesSize = kNamesHead + 256 * kNameRecord;

std::string pattern_name(const std::vector<uint8_t> &d, int n)
{
    const uint8_t *p = d.data() + kNamesHead + (size_t)n * kNameRecord;
    std::string s;
    for (int i = 0; i <= kPatternName; i++) {
        if (!p[i]) return s;
        s += p[i] >= 32 && p[i] < 127 ? (char)p[i] : '?';
    }
    return std::string();                        // no end: not a name, as in the CE
}
} // namespace

std::map<int, std::string> read_pattern_names(const std::vector<uint8_t> &file)
{
    std::map<int, std::string> names;
    if (file.size() < kNamesHead || memcmp(file.data(), "PAMD", 4)) return names;
    std::vector<uint8_t> d = file;
    d.resize(std::max(d.size(), kNamesSize));
    for (int n = 1; n <= kMaxPattern; n++) {
        std::string s = pattern_name(d, n);
        if (!s.empty()) names[n] = s;
    }
    return names;
}

void write_pattern_names(std::vector<uint8_t> &file, const std::map<int, std::string> &names)
{
    if (file.size() < kNamesHead || memcmp(file.data(), "PAMD", 4)) {
        file.assign(kNamesSize, 0);
        memcpy(file.data(), "PAMD", 4);
        file[4] = 1;
    }
    if (file.size() < kNamesSize) file.resize(kNamesSize);
    for (int i = 0; i < 4; i++) file[8 + i] = (uint8_t)(kNamesSize >> (8 * i));
    for (int n = 1; n <= kMaxPattern; n++) {
        auto it = names.find(n);
        const std::string s = it == names.end() ? std::string() : it->second.substr(0, kPatternName);
        if (s == pattern_name(file, n)) continue;
        uint8_t *p = file.data() + kNamesHead + (size_t)n * kNameRecord;
        memset(p, 0, kPatternName + 1);
        memcpy(p, s.data(), s.size());
    }
}
} // namespace ce
} // namespace ptv

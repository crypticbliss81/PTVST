// ce_format.h - Tracker CE file formats and pattern text, ported from the Polyend Tracker CE
// (MIT, see licenses/LICENSE-TRACKER-CE.txt):
//   pattern files     core/FileManager/fileManagerPattern.cpp, core/include/patternFileValidation.h
//   volume conversion core/AudioEngine/ConstantValues/convertOldFileVersionVolume.cpp
//   step text         core/interface/patternEditor/fPatternEdit.cpp (showPattern),
//                     core/source/mtSequencer_patternEdit.cpp (makeFxValLabelWithAlgin)
//   fx ids and names  core/source/mtSequencer.h, core/interface/core/interfaceDefs.h
#pragma once

#include "model.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace ptv {
namespace ce {

// ---- constants (mtStructs.h, mtSequencer.h) ----
constexpr int kSampleTracks = 8;            // tracks 1-8 play samples, 9-16 are MIDI tracks
constexpr int kSampleInstruments = 48;
constexpr int kMidiInstruments = 16;
constexpr int kSynthStart = kSampleInstruments + kMidiInstruments;
constexpr int kPatternVersion = 6;          // PATTERN_FILE_VERSION
constexpr int kPlayModeBeatSlice = 5;
constexpr int kFirstBeatSliceNote = 24;
constexpr int kOriginalNote = 60;            // C5: a sample plays as recorded (play_memory.cpp kMiddleNoteIdx)
constexpr int kMinNote = 0, kMaxNote = 120;
constexpr uint8_t kPlayModeUnknown = 0xFF;

// pattern file sizes (patternFileValidation.h)
constexpr uint16_t k8TracksV5 = 6184, k12TracksV5 = 9260, k16TracksV5 = 12336;
constexpr uint16_t k8Tracks = 8232, k12Tracks = 12332, k16Tracks = 16432;
constexpr size_t kHeaderSize = 16;          // strFileHeader incl. padding
constexpr size_t kTracksOffset = 28;        // header + tempo + swing + 4 reserved bytes

enum FxType : uint8_t {                     // Sequencer::strFxConsts::enFxType
    FX_NONE, FX_OFF, FX_MICROMOVE, FX_ROLL, FX_CHANCE, FX_RANDOM_NOTE, FX_RANDOM_INSTRUMENT,
    FX_RANDOM_VOLUME, FX_SEND_CC_A, FX_SEND_CC_B, FX_SEND_CC_C, FX_SEND_CC_D, FX_SEND_CC_E,
    FX_BREAK_PATTERN, FX_MIDI_CHORD, FX_TEMPO, FX_RANDOM_VALUE, FX_SWING, FX_VOLUME, FX_GLIDE,
    FX_GATE_LENGTH, FX_ARP, FX_POSITION, FX_VOLUME_LFO, FX_PANNING_LFO, FX_SAMPLE_SLICE,
    FX_REVERSE_PLAYBACK, FX_FILTER_LOWPASS, FX_FILTER_HIGHPASS, FX_FILTER_BANDPASS, FX_DELAY_SEND,
    FX_PANNING, FX_REVERB_SEND, FX_FINETUNE_LFO, FX_MICROTUNING, FX_FILTER_LFO, FX_POSITION_LFO,
    FX_SEND_CC_F, FX_OVERDRIVE, FX_BIT_DEPTH, FX_TUNE, FX_SLIDE_UP, FX_SLIDE_DOWN,
    FX_AMP_ENV, FX_FILTER_ENV, FX_GRANULAR_LENGTH,
};

// ---- project.mt (strProjectFile, fileManagerProject.cpp + mtFileManagerOldVersionRecovery.cpp) ----
constexpr int kProjectVersion = 18;          // PROJECT_FILE_VERSION
struct ProjectInfo {
    int version = 0;
    float tempo = 130.0f;
    int pattern_length = 32;
    int actual_pattern = 1;
    int root_note = 24;                       // padBoardRootNote
    uint8_t pad_scale = 0, pad_layout = 11;   // padBoardScale, padBoardNoteOffset
    int step_div = 4;                         // patternDiv + 1
    int track_count = 16;                     // from maxTracksMode
    std::vector<uint8_t> song;                // playlist up to the first 0
    std::string track_name[kMaxTracks];
    uint8_t track_volume[kSampleTracks]{};    // 86 = 0 dB
    bool track_mute[kSampleTracks]{};
    std::string name;                         // projectName stored in the file (may be empty)
};
bool read_project_file(const uint8_t *d, size_t n, ProjectInfo &out, std::string &err);

// ---- instruments (strInstrumentFile, .mti / .pti) ----
constexpr int kInstrumentVersion = 9;        // INSTRUMENT_FILE_VERSION
constexpr int kInstrumentSize = 372;         // sizeof(strInstrument) on the Tracker (arm-none-eabi-g++)
constexpr int kBitDepthMin = 4, kBitDepthMax = 16;
constexpr float kResonanceMin = 0.0f, kResonanceMax = 4.3f;
struct InstrumentInfo {
    int version = 0;
    Instrument in;
    uint32_t data_offset = 0;                // where the sample data starts in a .pti
};
// d/n: the start of the file (at least 392 bytes if it has them), file_size: the whole file.
// Checks and translates it like cFileManager::loadInstrumentFormFileStruct.
bool read_instrument_file(const uint8_t *d, size_t n, size_t file_size, InstrumentInfo &out, std::string &err);

// Reads a .mtp file (any version 1-6, 8/12/16 tracks) like cFileManager::readPatternFile
// including all old-version translations. root_note = padBoardRootNote of the project,
// play_mode[i] = playMode of sample instrument i (kPlayModeUnknown if not known).
bool read_pattern(const uint8_t *d, size_t n, int root_note, const uint8_t play_mode[kSampleInstruments],
                  Pattern &out, std::string &err);
// Writes a version 6, 16 track pattern file like cFileManager::writePatternFile (for step 6 and tests).
std::vector<uint8_t> write_pattern(const Pattern &p);

// The note of a Tracker pad (0-47, from the top left), as in a step. CE: mtPadBoard.cpp
int pad_note(int pad, int scale, int layout, int root);
double micromove_delay(const Step &s);           // how much later the note comes, 0 to 47/48 of a step
bool in_scale(int note, int scale, int root);   // CE isInScale

// Volume conversion of old files (ConvertOldFileVersionVolume).
uint8_t volume_1117_to_1118(uint8_t v);
uint8_t volume_1300_to_1302(uint8_t v);
uint8_t mixer_volume(int project_version, uint8_t v);   // trackVolume of a project.mt in today's scale

// ---- text of a step as the CE pattern editor shows it ----
void note_text(const Step &s, char out[5]);     // "C4", "C#4", "OFF", "CUT", "FAD", "---"
void instr_text(const Step &s, char out[4]);    // "01", "M01", "S1", "--"
// The value that shows what was typed ("120" for tempo, "-20" for panning, "1F" for an envelope, "13" for 1/3), or -1.
// more: with further digits it can become one. now: the value so far, a roll or arp keeps its kind.
int fx_typed(uint8_t type, const std::string &typed, uint8_t now, bool &more);
bool fx_letters(uint8_t type);                  // A-F count as digits
void fx_text(const Fx &f, char out[5]);         // "V100", "P-50", "----" (letter + 3 chars)
char fx_letter(uint8_t type);                   // 0 if unknown
const char *fx_name(uint8_t type);              // "V - Volume/Velocity", nullptr if unknown
constexpr int kFxCount = 46;                    // effects in the order of the CE, as on its pads; 0 = none
uint8_t fx_at(int place);                       // InterfaceGlobals::fxIDs
int fx_place(uint8_t type);                     // fxIdToName
int fx_min(uint8_t type);                       // Sequencer::getFxMin, getFxMax, getFxDefault
int fx_max(uint8_t type);
int fx_default(uint8_t type);

// What a step does to the tempo: 0 nothing, -1 stop after this step, else BPM (CE: strTempoFx, TEMPO_FX_STP).
double tempo_effect(const Step &s);

// patterns/patternsMetadata (CE: PatternsMetadata.cpp): the names of the patterns, by number
constexpr int kPatternName = 30;                // characters, CE: PATTERN_NAME_LENGTH
std::map<int, std::string> read_pattern_names(const std::vector<uint8_t> &file);
// Puts the names into file (empty: a new one). Records whose name stays the same are left as they are.
void write_pattern_names(std::vector<uint8_t> &file, const std::map<int, std::string> &names);

} // namespace ce
} // namespace ptv

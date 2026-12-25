// midi_import.h - Standard MIDI files (.mid) as the notes of a track, for files dropped on the pattern
#pragma once

#include "model.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ptv {

struct MidiNote {
    double start = 0, end = 0;   // quarter notes
    int pitch = 60, velocity = 100, channel = 0;
};
using MidiPart = std::vector<MidiNote>;     // sorted by start

bool is_midi_name(const std::wstring &path);     // .mid, .midi, .smf

// The parts with notes: one for each track of the file, a track with several channels gives one for each channel.
// On failure parts is unchanged.
bool read_midi(const uint8_t *d, size_t n, std::vector<MidiPart> &parts, std::string &err);

struct MidiReport {
    int notes = 0;               // written
    int chords = 0;              // left out: a track plays one note at a time, the highest stays
    int close = 0;               // left out: a second note in the same step
    int range = 0;               // left out: pitches the Tracker does not have
    int late = 0;                // left out: behind step 128
    int tracks = 0;
    int missing = 0;             // parts without a track
    int length = 0;              // the pattern got this long, 0 = its length stays
};

// Writes the parts into the tracks from first_track on. Each of these tracks is replaced from step 1 on, a pattern that
// is too short gets longer. Whole empty bars (4/4) before the first note go away: a clip from the middle of a song.
// instrument: 0-47, for tracks without notes; the others keep theirs. MIDI tracks (from 8 on) use channels.
MidiReport place_midi(const std::vector<MidiPart> &parts, Project &p, int first_track, int instrument);

} // namespace ptv

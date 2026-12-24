// Shared transport for the VST processor and the standalone audio device.
#pragma once
#include "instance.h"
#include <cmath>

namespace ptv {
struct AudioTime {
    bool playing, local;
    double tempo, ppq, rate;
};

// Who starts decides: the host's transport is followed at the host's own position; a start in the
// PTVST window (space) runs on its own from step 1. A host start always takes over from a local one.
inline AudioTime begin_transport(Instance &inst, bool host, bool have_pos, double host_ppq,
                                 bool have_tempo, double host_bpm, int frames)
{
    Transport &tr = inst.transport;
    if (have_tempo && std::isfinite(host_bpm) && host_bpm > 0) inst.host_tempo = host_bpm;
    if (host != inst.was_host_playing) {
        inst.host_mute = false;
        if (host) inst.local_play = false;
        inst.was_host_playing = host;
    }
    tr.host_playing = host;
    unsigned serial = inst.local_start_serial.load();
    if (serial != inst.seen_local_start) {
        inst.local_ppq = inst.local_start_step.load() / 4.0;
        inst.seen_local_start = serial;
    }
    bool local = !host && inst.local_play.load();
    bool playing = host ? have_pos && !inst.host_mute.load() : local;
    double bpm = inst.host_tempo.load();
    if (!(bpm > 0)) bpm = inst.sync_tempo.load();
    if (!(bpm > 0)) bpm = inst.local_tempo.load();
    if (!(bpm > 0) || !std::isfinite(bpm)) bpm = 120;
    double ppq = host && have_pos ? host_ppq : inst.local_ppq;
    double rate = inst.sample_rate > 0 ? inst.sample_rate : 44100;
    tr.tempo = bpm; tr.tempo_valid = 1; tr.ppq = ppq;
    int row = tr.row.load();
    if (playing && std::isfinite(ppq)) {
        double last = ppq + (frames > 0 ? (frames-1)*bpm/(60*rate) : 0);
        long long step = (long long)std::floor(last*4 + 1e-9);
        bool song = inst.song_mode.load();
        inst.held_row = inst.audio.display_row(step, song);
        inst.held_song_row = song ? inst.audio.display_song_row(step) : -1;
        row = inst.audio.display_row((long long)std::floor(ppq*4 + 1e-9), song);
    } else row = inst.held_row;
    tr.row = row; tr.song_row = inst.held_song_row; tr.playing = playing;
    return {playing, local, bpm, ppq, rate};
}

inline void end_transport(Instance &inst, const AudioTime &t, int frames)
{
    if (t.local && frames > 0) inst.local_ppq += frames*t.tempo/(60*t.rate);
}
} // namespace ptv

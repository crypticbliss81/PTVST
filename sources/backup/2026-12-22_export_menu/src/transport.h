// Shared transport for the VST processor and the standalone audio device.
#pragma once
#include "instance.h"
#include <cmath>

namespace ptv {
struct AudioTime {
    bool playing, local;
    double tempo, ppq, rate;
    int song;
    bool fx;                    // tempo effects may change the tempo: AudioEngine::position tells where it got to
};

// Changing between song and loop, or editing the song, keeps the pattern and step that are playing.
// The own position moves to match; a host's cannot, there the song continues at the host's position.
inline void keep_place(Instance &inst, bool local, int song, double &ppq)
{
    AudioEngine &a = inst.audio;
    const bool mode = song != inst.placed_song;
    if (inst.placed_song < 0 || (!mode && (!local || !song || a.serial() == inst.placed_serial))) return;
    const SongPlace was = inst.placed;
    SongPlace want = was;
    if (song > 1) want.slot = song - 2;
    long long step = (long long)std::floor(ppq*4 + 1e-8);
    if (local && song && want.slot >= 0) {
        long long by = a.step_of(want) - step;
        inst.local_ppq += by / 4.0; inst.local_shift = by / 4.0; ppq = inst.local_ppq;
        a.shift(by); step += by;
    }
    SongPlace now = a.place(step, song);
    if (mode && now.row == was.row && (now.slot == was.slot || (was.slot < 0 && song > 1))) a.keep(song);
}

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
        inst.placed_song = -1;
    }
    tr.host_playing = host;
    unsigned serial = inst.local_start_serial.load();
    const bool fresh = serial != inst.seen_local_start;
    if (fresh) {
        inst.local_ppq = inst.local_start_step.load() / 4.0;
        inst.seen_local_start = serial;
        inst.placed_song = -1;
    }
    bool local = !host && inst.local_play.load();
    bool playing = host ? have_pos && !inst.host_mute.load() : local;
    double bpm = inst.host_tempo.load();
    if (!(bpm > 0)) bpm = inst.sync_tempo.load();
    if (!(bpm > 0)) bpm = inst.local_tempo.load();
    if (!(bpm > 0) || !std::isfinite(bpm)) bpm = 120;
    // Tempo effects stay until the playback ends. A DAW or MIDI clock keeps its tempo, and one set by hand counts at once.
    const bool fx = local && !(inst.host_tempo.load() > 0) && !(inst.sync_tempo.load() > 0);
    if (!fx || fresh || bpm != inst.base_tempo) inst.audio.drop_tempo();
    inst.audio.follow_tempo(fx);
    inst.base_tempo = bpm;
    if (inst.audio.fx_tempo() > 0) bpm = inst.audio.fx_tempo();
    double ppq = host && have_pos ? host_ppq : inst.local_ppq;
    double rate = inst.sample_rate > 0 ? inst.sample_rate : 44100;
    long long stop = inst.local_stop_step.load();
    if (local && stop >= 0 && (ppq + frames*bpm/(60*rate))*4 > (double)stop) { inst.local_play = local = playing = false; }
    int song = inst.song_mode.load();
    inst.local_shift = 0;
    if (!playing || !std::isfinite(ppq)) inst.placed_song = -1;
    else keep_place(inst, local, song, ppq);
    tr.tempo = bpm; tr.tempo_valid = 1; tr.ppq = ppq;
    int row = tr.row.load();
    if (playing && std::isfinite(ppq)) {
        double last = ppq + (frames > 0 ? (frames-1)*bpm/(60*rate) : 0);
        long long step = (long long)std::floor(last*4 + 1e-9);
        inst.held_row = inst.audio.display_row(step, song);
        inst.held_song_row = inst.audio.place(step, song).slot;
        row = inst.audio.display_row((long long)std::floor(ppq*4 + 1e-9), song);
    } else row = inst.held_row;
    tr.row = row; tr.song_row = inst.held_song_row; tr.playing = playing;
    return {playing, local, bpm, ppq, rate, song, fx};
}

inline void end_transport(Instance &inst, const AudioTime &t, int frames)
{
    const double end = t.fx && t.playing && frames > 0 ? inst.audio.position() : t.ppq + frames*t.tempo/(60*t.rate);
    if (t.playing && std::isfinite(t.ppq)) {
        inst.placed = inst.audio.place((long long)std::floor(end*4 + 1e-8), t.song);
        inst.placed_song = t.song; inst.placed_serial = inst.audio.serial();
    }
    if (t.local && frames > 0) inst.local_ppq = end;
    if (t.fx && inst.audio.stopped() && inst.local_start_serial.load() == inst.seen_local_start) inst.local_play = false;
}
} // namespace ptv

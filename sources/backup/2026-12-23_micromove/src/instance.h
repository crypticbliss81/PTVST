// instance.h - one plugin instance, shared by the VST3 glue (plugin.cpp) and the editor
#pragma once

#include "model.h"
#include "audio_engine.h"
#include "recorder.h"

#include <atomic>
#include <cmath>
#include <mutex>
#include <array>

namespace ptv {

// Written by the audio thread, read by the editor timer.
struct Transport {
    std::atomic<int> playing{0};
    std::atomic<int> host_playing{0};
    std::atomic<double> tempo{120.0};
    std::atomic<double> ppq{0.0};        // host position in quarter notes
    std::atomic<int> row{-1};            // last displayed step, retained on stop
    std::atomic<int> song_row{-1};       // corresponding playlist entry, if any
    std::atomic<int> tempo_valid{0};
    std::atomic<uint32_t> blocks{0};     // process calls, for the editor and tests
};

struct Instance {
    struct KeyEvent { int pitch, channel, id; bool on; int instrument = 0; int pad = -1; Live live{}; };   // pad: to be recorded while playing
    // The editor writes key events and the audio callback reads them.
    std::array<KeyEvent, 256> key_events{};
    std::atomic<unsigned> key_write{0}, key_read{0};
    std::atomic<bool> key_panic{false};
    bool key_active[16][128] = {}; // audio thread only
    void queue_key(KeyEvent e)
    {
        unsigned w = key_write.load(std::memory_order_relaxed);
        unsigned next = (w + 1) % key_events.size();
        if (next == key_read.load(std::memory_order_acquire)) { key_panic = true; return; }
        key_events[w] = e;
        key_write.store(next, std::memory_order_release);
    }
    bool pop_key(KeyEvent &e)
    {
        unsigned r = key_read.load(std::memory_order_relaxed);
        if (r == key_write.load(std::memory_order_acquire)) return false;
        e = key_events[r];
        key_read.store((r + 1) % key_events.size(), std::memory_order_release);
        return true;
    }
    // Notes from the host while recording: the audio callback writes, the editor puts them into the pattern.
    // row -1: stopped; slot: entry of the song or -1. A pad of the Tracker (0-47) also reports its release; wait: ms until
    // the step is over when it was rounded up to the next one.
    struct NoteEvent { int pitch, row, slot, pad = -1; bool on = true; int wait = 0; };
    std::array<NoteEvent, 128> note_events{};
    std::atomic<unsigned> note_write{0}, note_read{0};
    void queue_note(NoteEvent e)
    {
        unsigned w = note_write.load(std::memory_order_relaxed), next = (w + 1) % note_events.size();
        if (next == note_read.load(std::memory_order_acquire)) return;
        note_events[w] = e;
        note_write.store(next, std::memory_order_release);
    }
    bool pop_note(NoteEvent &e)
    {
        unsigned r = note_read.load(std::memory_order_relaxed);
        if (r == note_write.load(std::memory_order_acquire)) return false;
        e = note_events[r];
        note_read.store((r + 1) % note_events.size(), std::memory_order_release);
        return true;
    }
    // Audio thread. The plugin and PTVST.exe have their own callbacks: what a key does belongs here, so that both do the same.
    void play_key(const KeyEvent &e, double rate) { audio.key(e.instrument, e.pitch, e.on, 4096 + e.id, rate, 1, e.live); }
    void play_midi(int pitch, bool on, int key, double rate, float velocity, bool playing)
    {
        Live live;
        if (!playing) {                      // played by hand, like the pads and the PC keyboard
            live.through = true;
            if (const long long part = editor_part; part >= 0) { live.from = part >> 32; live.to = part & 0xffffffffLL; }
        }
        audio.key(preview_instrument.load(), pitch, on, key, rate, velocity, live);
    }
    // A pad in record mode: the editor writes it at the nearest step (CE getDestRecordingStep).
    void record_pad(const KeyEvent &e, bool playing, double ppq, double tempo, int song)
    {
        const double steps = ppq*4;
        const long long step = (long long)std::floor(steps + 0.5);
        const double wait = playing && (double)step > steps && tempo > 0 ? ((double)step - steps)*15000/tempo : 0;
        queue_note({e.pitch, playing ? audio.display_row(step, song) : -1,
                    playing ? audio.place(step, song).slot : -1, e.pad, e.on, wait > 0 ? (int)wait + 40 : 0});
    }
    Recorder recorder;
    Transport transport;
    std::mutex lock;                     // guards project and prefs (editor and state calls)
    Project project;
    std::vector<uint8_t> saved;          // project_image when it was last opened, saved or new (under lock)
    std::atomic<unsigned> loaded{0};     // counts the projects the host put in: undo steps of the old one are void
    AudioEngine audio;
    std::mutex audio_sync_lock;
    uint32_t audio_revision = 0;
    std::atomic<int> preview_instrument{0};
    std::atomic<long long> editor_part{-1};  // the Sample Editor is open: first << 32 | last frame chosen, for MIDI notes; else -1
    std::atomic<int> song_mode{0};        // as AudioEngine::place: 0 pattern, 1 song, 2 + n loops entry n
    std::atomic<bool> local_play{false}, host_mute{false};
    std::atomic<long long> local_start_step{0};
    std::atomic<long long> local_stop_step{-1};   // a start in the window ends there, -1 = never
    std::atomic<unsigned> local_start_serial{0};
    std::atomic<double> local_tempo{130.0};
    std::atomic<double> sync_tempo{0};   // from an external MIDI clock (PTVST.exe), 0 = none
    std::atomic<double> host_tempo{0}; // last valid host tempo, including while stopped
    // Audio-thread-only local transport state.
    double local_ppq = 0;
    unsigned seen_local_start = 0;
    bool was_host_playing = false;
    int held_row = -1, held_song_row = -1; // audio thread only
    SongPlace placed;                      // where the last block ended, valid while placed_song >= 0
    int placed_song = -1;
    uint64_t placed_serial = 0;
    double base_tempo = 0;                 // tempo without the tempo effects at the last block
    double local_shift = 0;                // quarter notes the own position jumped at this block
    // Called outside the audio callback. File I/O and snapshot destruction stay here.
    void sync_audio()
    {
        std::lock_guard<std::mutex> sync(audio_sync_lock);
        uint32_t rev = project_rev.load();
        if (rev == audio_revision) return;
        Project copy;
        {
            std::lock_guard<std::mutex> g(lock);
            copy = project;
        }
        audio.publish(copy);
        local_tempo = copy.tempo > 0 ? copy.tempo : 130.0;
        audio_revision = rev;
    }
    EditorPrefs prefs;
    std::atomic<uint32_t> project_rev{1}; // bumped on every change, the editor redraws
    std::atomic<int> pattern_length{kDefaultLength}; // copy for the audio thread
    std::atomic<int> rec{0};             // record (edit) mode, toggled with Esc
    double sample_rate = 44100.0;
    int rows_per_beat = 4;               // Tracker default: one step = 1/16 note
    int id = 0;                          // instance number for the log
};

} // namespace ptv

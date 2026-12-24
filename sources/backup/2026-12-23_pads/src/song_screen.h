// song_screen.h - the Song screen, rebuilt after the CE (MIT, see licenses/LICENSE-TRACKER-CE.txt):
//   core/interface/songEditor/fSongEdit.cpp, gSongEdit.cpp   places, keys, copy and delete
//   core/libs/NewDisplay/songPlayer.cpp                      blocks, list, play line
//   core/FileManager/fileManagerSong.cpp                     copying and clearing tracks
#pragma once

#include "model.h"
#include "screens.h"

#include <windows.h>
#include <string>
#include <utility>
#include <vector>

namespace ptv {
namespace song {

constexpr int kMaxSong = 255;                    // CE: SONG_MAX
enum Place { kGrid, kList, kTempo };             // CE: selectedPlace

struct Selection { int track = 0, tracks = 1, row = 0, rows = 1; };

// One step back or forward: a pattern, or the list of the song with the tracks switched off
struct Undo {
    int number = 0;                              // of the pattern, 0 = the list
    Pattern pattern;
    std::vector<uint8_t> song;
    std::vector<uint32_t> off;
    int row = 0;                                 // entry chosen then
    bool number_change = false;                  // going on through the numbers of an entry is one step
};

struct State {
    int place = kList;
    int track = 0, from_track = 0, from_row = 0; // grid: cursor (its row is the song position) and where Shift started
    bool drag = false, moved = false;            // the mouse is down on a block; it left it, which selects
    bool follow = true;                          // the entry chosen follows the song, until the user chooses one
    std::string hint;                            // shown in the status line until the next key or click
    bool copied = false;
    Selection clip;                              // like the CE: the place copied, its patterns are read when pasting
    std::vector<Undo> undo, redo;
    bool added = false;                          // the click that switches a block has added its entry: one step
    int taps = 0;                                // tap tempo
    DWORD tap_at = 0;
    Selection selection(int row) const;
};

// What plays, for the buttons, the icon and the play line
struct Playing {
    enum Mode { Stopped, Song, Loop, Track } mode = Stopped;
    int slot = -1, row = 0, track = -1;
};

struct Drawn {
    RECT grid{}, list{}, bar{}, footer[8] = {};
    int x = 0, y = 0, cell_w = 1, cell_h = 1, gap = 0, rows = 1, tracks = 1;   // first block and the size of all
    char label[8][2][16] = {};                                                 // texts of the buttons (for the tests)
    RECT block(int track, int line) const;
    bool block_at(POINT p, int &track, int &line) const;                       // line: counted from the first shown
};

// top: first entry shown, kept in view of row. external: the tempo comes from the host or a MIDI clock.
void draw(HDC dc, const screens::Metrics &m, RECT area, const Project &p, const State &s, int row, int &top,
          const Playing &now, bool rec, bool shift, double bpm, bool external, Drawn &out);

bool track_used(const Pattern &p, int track);
const Pattern *find_pattern(const Project &p, int number);   // nullptr when it does not exist
int empty_pattern(const Project &p);                         // the first one, 0 if all are used
void copy_blocks(Project &p, State &s, int row);             // the copied place to the selection
void clear_blocks(Project &p, State &s, int row);
// Call before the list changes. number_change: only the pattern of entry row.
void remember(const Project &p, State &s, int row, bool number_change = false);
// Takes back the last step, or with again does it once more. row: the entry chosen, changed with the list.
bool undo(Project &p, State &s, int &row, bool again = false);
// Track on or off at one entry of the song; the notes stay, and it needs none. True: it is on now.
bool toggle_block(Project &p, int entry, int track);
int next_number(const Project &p);                           // pattern a click below the list adds, 0 = the song is full

} // namespace song
} // namespace ptv

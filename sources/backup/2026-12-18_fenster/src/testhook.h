// testhook.h - counters the test host reads through the exported ptvst_test_info()
#pragma once

struct PtvstTestInfo {
    int plugins_alive;      // plugin objects not yet released
    int views_alive;        // editor views not yet released
    int windows_alive;      // editor HWNDs not yet destroyed
    int last_row;           // step from the last process call, -1 when stopped
    int last_playing;
    double last_tempo;
    int vis_rows;           // editor layout after the last paint
    int vis_tracks;
    int first_track;
    int track_w;
    int font_px;
    int paints;
    int cursor_track, cursor_col, cursor_row;
    int num_w, grid_top, row_h, char_w, cell_pad;
    int top;                // step in the first grid row
    int rec;                // record mode shown
    int pattern;            // pattern number shown
    int track_count;        // tracks of the project shown
    int opened;             // projects opened (ok) / failed through the editor
    int open_failed;
    wchar_t open_dir[260];  // set by a test: the next "open project" uses this folder, no dialog
    int btn_vst[4];         // title bar buttons "VST mode" and "Drive" (left, top, right, bottom)
    int btn_drive[4];
    char tracker_text[200]; // the Tracker part of the status bar
    int no_dialogs;         // set by a test: no message boxes, no Explorer or editor windows
    int menu_open;          // menu shown (0 FILE, 1 EDIT, 2 PREFERENCES), -1 none
    int mbar[3][4];         // menu titles
    int menu_count;         // entries that can be chosen or are greyed, in order
    int menu_item[48][4];
    int menu_item_flags[48]; // 1 usable, 2 checked
    char menu_item_text[48][40];
};

namespace ptv {
PtvstTestInfo &test_info();
}

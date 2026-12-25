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
    int menu_open;          // menu shown, -1 none
    int mbar[4][4];         // FILE, EDIT, VIEW, TRACK
    int menu_count;         // entries that can be chosen or are greyed, in order
    int menu_item[48][4];
    int menu_item_flags[48]; // 1 usable, 2 checked
    char menu_item_text[48][40];
    // Tracker screens
    int screen;             // 0 pattern, 1 instrument parameters, 2 sample loader
    int cur_instr, params_page, params_col, loader_focus;
    int param_col[8][4];    // columns of the instrument screen
    char param_name[8][32], param_value[8][32];
    int browse_count, browse_sel;
    char browse_dir[260];   // UTF-8, empty = the drive list
    char browse_item[16][48]; // the first 16 entries as shown
    int files_rect[4], instrs_rect[4], list_y, list_row_h;
    int footer_rect[8][4];
    char loader_info[6][48];
    wchar_t loader_dir[260]; // set by a test: the Sample Loader shows this folder when it opens next
    int hardware_menu[4];   // HARDWARE title
    int tool_count, tool_focus;
    int tool_kind[80], tool_rect[80][4];
    int tool_index[80];
    int btn_play[4], btn_tempo[4], btn_length[4];   // title bar; play and tempo in PTVST.exe only
    // EDIT > Preferences; its open list is sub_...
    int prefs, prefs_tab, prefs_tab_rect[3][4];     // Display, Audio, General
    int prefs_box[4], prefs_count, prefs_item[16][4], prefs_flags[16];
    char prefs_text[16][40], prefs_value[16][64];
    int sub_open, sub_count;
    int sub_item[48][4];
    int sub_item_flags[48];
    char sub_item_text[48][40];
    // Song (footer_rect holds its buttons)
    int song_place, song_row, song_count, song_top, song_state, song_slot;   // state: 0 stopped, 1 song, 2 loop, 3 track
    int song_sel[4];        // track, row, tracks, rows
    int song_block[4], song_gap, song_list[4], song_bar[4];
    char song_label[8][32];
    int naming;             // pattern whose name is being typed
    char name_text[32], title_pattern[48];
    int name_rect[4];       // the pattern in the title bar
    char song_hint[96];
    int master_rect[4], master_level[2];   // the meter in the title bar, percent
    char notice[200];       // the last message about opening, saving, importing or exporting
    wchar_t save_path[260]; // set by a test: the next "save as" or project export goes here, no dialog
    int asked, ask_answer;  // questions about unsaved changes; the answer with no_dialogs (IDYES, IDNO, IDCANCEL), 0 = no
    int tracker_button;     // set by a test: number + 1 of a Tracker button, pressed and released at the next timer tick
    int tracker_events, tracker_event[16][3];   // set by a test, taken at the next tick: kind (0 button, 1 pad, 2 encoder), index, pressed or counts
    int tool_value[80];     // values of the fields in tool_kind
    int tracker_hold;       // set by a test: buttons stay held between ticks without a Tracker
    int marker;             // Sample Editor and Playback: frame of the note played by hand, -1 none
    int mic_view;           // the effect columns show Micro-move and Volume
    int btn_step[4];        // title bar: steps after a note
    int fill, fill_place, fill_box[4], fill_col[8][4], fill_tab[6][4], fill_sel[6], fill_count[6], fill_top[6], fill_row[2];   // Fill; first row: y, height
    int pick, pick_sel, pick_count, pick_top, pick_box[4], pick_row[2];   // list of Alt / AltGr: 0 none, 1 Fx1, 2 Fx2, 3 instruments; first row: y, height
    int drop_track;         // track a dragged MIDI file would go to, -1 none
};

namespace ptv {
PtvstTestInfo &test_info();
}

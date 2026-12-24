// settings.h - preferences that hold for every PTVST instance and DAW project
//
// Stored as plain "key=value" lines in settings.ini, in %LOCALAPPDATA%\PTVST (the environment
// variable PTVST_SETTINGS_DIR overrides the folder; used by the tests). Read once on first use,
// written on every change. Things that belong to one DAW project (window size, zoom) stay in
// the plugin state instead.
#pragma once

namespace ptv {

struct Settings {
    bool pad_feedback = true;   // a pressed Tracker pad lights up
    bool arrow_repeat = true;   // held arrow buttons of the Tracker repeat
    int display_zoom = 0;       // percent, 0 = as Windows is set
    int edit_step = 1;          // steps the cursor goes on after a note, 0-16
    int font_px = 18;           // PTVST.exe starts with it, 0 = automatic; a DAW project keeps its own
};

Settings settings();            // a copy
void set_settings(const Settings &s);
const wchar_t *settings_path(); // the file

} // namespace ptv

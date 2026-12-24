// editor.h - the plugin window (Win32 + GDI), pattern editor with all tracks side by side
#pragma once

#include "instance.h"

#include <string>
#include <vector>

struct Steinberg_IPlugView;

namespace ptv {

// One line of a menu that the standalone program adds.
struct HostEntry {
    enum Kind { Item, Sep, Head, Info, Sub };
    Kind kind;
    int id = 0;                 // Item: passed to action, Sub: passed to build
    std::string text = {}, keys = {};   // keys: dim text at the right
    bool check = false, radio = false, dis = false;
};
enum { kHostQuit = 0 };         // action id of FILE > Quit

// PTVST.exe only (a DAW has its own): EDIT > Preferences > Audio, Quit, and tempo and play in the title bar.
// Window thread; build and status run while painting under Instance::lock, so they must be quick and not take it.
struct EditorHost {
    void *ctx;
    void (*refresh)(void *ctx);                                              // the Audio page is about to open
    void (*build)(void *ctx, int menu, std::vector<HostEntry> &out);         // 0 = the Audio page, else the list of a Sub
    // Items of the Audio page are switches, or buttons when they end in "..."
    void (*action)(void *ctx, int id);
    const char *(*status)(void *ctx, bool *bad);                             // bad: shown in the status bar
};

// The view keeps its owner (the plugin object) alive through addref/release.
struct EditorOwner {
    Instance *inst;
    void *obj;
    void (*addref)(void *obj);
    void (*release)(void *obj);
    const EditorHost *host = nullptr;   // must outlive the view
};

Steinberg_IPlugView *editor_create(const EditorOwner &owner);
// Window thread: a note played on a MIDI keyboard. Writes it into the pattern in record mode, at the
// playhead while playing, else at the cursor. The sound is up to the caller.
void editor_midi_note(Steinberg_IPlugView *view, int pitch);
// Window thread, for PTVST.exe: anything not saved? / asks to save it; false = do not close.
bool editor_changed(Steinberg_IPlugView *view);
bool editor_confirm_close(Steinberg_IPlugView *view);
void editor_shutdown();     // unregisters the window class, called from ExitDll

} // namespace ptv

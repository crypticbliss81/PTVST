// editor.h - the plugin window (Win32 + GDI), pattern editor with all tracks side by side
#pragma once

#include "instance.h"

struct Steinberg_IPlugView;

namespace ptv {

// The view keeps its owner (the plugin object) alive through addref/release.
struct EditorOwner {
    Instance *inst;
    void *obj;
    void (*addref)(void *obj);
    void (*release)(void *obj);
};

Steinberg_IPlugView *editor_create(const EditorOwner &owner);
void editor_shutdown();     // unregisters the window class, called from ExitDll

} // namespace ptv

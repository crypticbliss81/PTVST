// drop_target.h - files dragged onto the editor window (OLE): from Explorer or straight out of the DAW
#pragma once

#include <windows.h>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace ptv {

using MidiBytes = std::pair<std::wstring, std::vector<uint8_t>>;     // name and content

struct DropHandler {
    virtual bool over(POINT at, bool midi) = 0;      // client coordinates; false: not here
    virtual void leave() = 0;
    // files: everything that is no MIDI file. The content of MIDI files is read here, the source may delete them after the drop.
    virtual void drop(POINT at, std::vector<std::wstring> files, std::vector<MidiBytes> midi) = 0;
protected:
    ~DropHandler() = default;
};

// Both from the thread of the window. handler has to live until drop_target_remove.
bool drop_target_add(HWND hwnd, DropHandler *handler);
void drop_target_remove(HWND hwnd);

} // namespace ptv

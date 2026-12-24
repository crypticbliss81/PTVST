// tracker_link.h - the connection to a Tracker with the PTVST firmware, over USB MIDI
//
// The firmware's VST mode (sources/firmware/tracker-ce, core/interface/core/interfaceVst.cpp)
// turns the Tracker into a controller: in that mode it is the USB MIDI device "Tracker VST".
// One link for the whole process, shared by all plugin instances (a MIDI port can be open only
// once). It opens the "Tracker VST" port whenever it is there; the normal "Tracker" port is
// opened only for a moment, to send "VST mode on", so the DAW can use it otherwise.
// While a drive of the Tracker is open here, Windows AutoPlay is held back for it (no Explorer
// window), through IQueryCancelAutoPlay in the Running Object Table; settings stay unchanged.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ptv {
namespace link {

// State bits the Tracker reports (answer value & 7)
enum : int { kFlagVst = 1, kFlagStorage = 2, kFlagCard = 4 };

enum class Port { kNone, kNormal, kVst };   // what the computer lists of the Tracker

struct Status {
    Port port = Port::kNone;
    bool open = false;          // the "Tracker VST" port is open here
    int flags = -1;             // last state from the Tracker, -1 unknown
    bool control = true;        // the Tracker's controls work here. False: only its card is wanted (card mode); the
                                // firmware has no such mode, so the Tracker is in VST mode and its controls are ignored
    bool waiting = false;       // a command is under way (the Tracker signs on anew)
    wchar_t drive = 0;          // drive letter of the card while it is open as a drive
    std::string message;        // last problem, for the status bar; empty when none
    uint32_t rev = 0;           // changes with every change of the above
};

struct Event {
    enum Kind : uint8_t { kButton, kPad, kEncoder };
    Kind kind = kButton;
    int index = 0;              // button 0-32 (CE interfaceDefs.h), pad 0-47
    bool pressed = false;
    int counts = 0;             // encoder, 4 a detent
};

// VST mode and the card are switched independently of each other; the Tracker goes back to normal when both are off.
// kLeave switches both off, for the end of the program.
enum class Request { kVstOn, kVstOff, kStorageOpen, kStorageClose, kLeave };

// The MIDI ports and the drive; a test puts a simulated Tracker in its place.
class Backend {
public:
    virtual ~Backend() = default;
    virtual std::vector<std::string> inputs() = 0;
    virtual std::vector<std::string> outputs() = 0;
    // Short messages of input `index` go to recv (any thread).
    virtual bool open_input(int index, void (*recv)(uint32_t msg), std::string &err) = 0;
    virtual void close_input() = 0;
    virtual bool open_output(int index, std::string &err) = 0;
    virtual void close_output() = 0;
    virtual bool send_short(uint32_t msg) = 0;
    virtual bool send_sysex(const uint8_t *data, size_t n) = 0;
    // Drive letter of the Tracker's card (SCSI product "Tracker SD"), 0 when none is mounted.
    virtual wchar_t find_drive() = 0;
    // Before the card goes back to the Tracker: write everything out, lock and dismount the
    // volume. It stays locked until release_drive (after the Tracker has taken the card back).
    virtual bool lock_drive(wchar_t drive, std::string &err) = 0;
    virtual void release_drive() = 0;
    virtual uint32_t now_ms() = 0;
    // AutoPlay: true while it is held back (Windows only).
    virtual void hold_autoplay(bool hold) { (void)hold; }
};

// Plugin instances: the first starts the link, the last stops it.
void acquire();
void release();

Status status();
void request(Request r);
// After kLeave: is the Tracker out of VST mode? kFailed: status().message says why.
enum class Leaving { kBusy, kDone, kFailed };
Leaving leaving();
bool next_event(Event &e);
// Pad light 0-47, brightness 0 (off) to 31; sent while the VST port is open, again after
// every new sign-on of the Tracker.
void set_pad_light(int pad, int brightness);
void pads_off();

// Tests: a backend instead of Windows (null for Windows again), set only while no instance holds
// the link. With a test backend there is no thread: step() runs the link once.
void set_backend(Backend *b);
void step();

// Protocol, also for tests
constexpr uint8_t kSysExHeader[4] = {0xF0, 0x7D, 0x50, 0x56};
enum Command : uint8_t { kCmdState = 0x00, kCmdVstOn = 0x01, kCmdVstOff = 0x02, kCmdStorageOpen = 0x03,
                         kCmdStorageClose = 0x04, kCmdQuery = 0x05 };
constexpr uint8_t kAnswerCc = 0x60, kVersionCc = 0x6F, kProtocolVersion = 1;

} // namespace link
} // namespace ptv

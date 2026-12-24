// tracker_link.cpp - see tracker_link.h
//
// Protocol (firmware: core/interface/core/interfaceVst.cpp):
//   computer -> Tracker  F0 7D 50 56 <command> F7; channel 2 note = pad light, CC 123 = all off
//   Tracker -> computer  channel 1 notes = buttons, channel 2 notes = pads, channel 3 CC 1 = encoder,
//                        channel 16 CC 0x60 + command = status * 8 + flags, CC 0x6F = protocol version
// Every change of mode or drive makes the Tracker sign on to the computer anew: its MIDI port
// goes away for about two seconds and comes back. The link closes the port right after such a
// command, opens it again when it is listed again, and asks for the state.
#include "tracker_link.h"
#include "log.h"

#include <windows.h>
#include <mmsystem.h>
#include <objbase.h>
#include <shobjidl.h>
#include <winioctl.h>

#include <atomic>
#include <cstdio>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>

namespace ptv {
namespace link {
namespace {

constexpr uint32_t kStepMs = 20;
constexpr uint32_t kScanMs = 500;               // look for the Tracker's ports
constexpr uint32_t kCloseAfterCommandMs = 300;  // the Tracker answers, then signs on anew
constexpr uint32_t kReopenDelayMs = 1000;       // not before it has really gone
constexpr uint32_t kWaitLimitMs = 10000;
constexpr uint32_t kRetryOpenMs = 3000;
constexpr uint32_t kDriveScanMs = 500;
constexpr uint32_t kPingMs = 1000;              // ask for the state this often: an open port can be dead
constexpr uint32_t kPingLimitMs = 1500;         // no answer for this long: open the port anew
constexpr uint32_t kPowerLimitMs = 4000;        // back as a normal Tracker within this time: Power, not the cable
constexpr uint32_t kCardBackDelayMs = 1000;     // Windows sets the normal Tracker up first
constexpr size_t kMaxEvents = 256;
constexpr int kPads = 48;

bool contains(const std::string &s, const char *part) { return s.find(part) != std::string::npos; }
bool is_vst_name(const std::string &s) { return contains(s, "Tracker VST"); }
bool is_normal_name(const std::string &s)
{
    return contains(s, "Tracker") && !contains(s, "VST") && !contains(s, "Panel");
}
int find_port(const std::vector<std::string> &v, bool (*match)(const std::string &))
{
    for (size_t i = 0; i < v.size(); i++)
        if (match(v[i])) return (int)i;
    return -1;
}
bool due(uint32_t now, uint32_t t) { return (int32_t)(now - t) >= 0; }

const char *status_text(int status)
{
    switch (status) {
    case 1: return "The Tracker is busy (recording or saving); try again";
    case 4: return "There is no card in the Tracker";
    case 5: return "The Tracker is not in VST mode";
    default: return "The Tracker refused the command";
    }
}

enum class Wait { kNone, kAnswer, kNormalPort };

struct Link {
    std::mutex m;                       // guards the part the editor uses
    Status st;
    std::deque<Request> requests;
    std::deque<Event> events;
    int light[kPads] = {};
    bool light_dirty[kPads] = {};
    bool all_off = false;

    std::mutex in_m;                    // messages from the MIDI driver's thread
    std::deque<uint32_t> incoming;

    // worker only
    Backend *be = nullptr;
    bool port_open = false;
    int normal_out = -1;
    uint32_t next_scan = 0, reopen_after = 0, retry_open_at = 0, close_at = 0, wait_until = 0, next_drive_scan = 0;
    bool close_pending = false, reopen_delay = false, retry_delay = false;
    Wait wait = Wait::kNone;
    bool drive_locked = false;
    bool storage_opening = false;
    bool card_next = false;             // VST mode was asked for only to open the card
    bool autoplay_held = false;
    bool ping_out = false;              // asked for the state, no answer yet. The Tracker holds only one command.
    uint32_t ping_at = 0, next_ping = 0;
    bool answered = false, control_seen = false;    // since the port was opened
    bool retried = false;               // the request at the front was tried on a dead port already
    bool power_card = false;            // the drive was open when the Tracker went away by itself
    uint32_t left_at = 0;
    bool card_back = false;             // open the card again after Power
    uint32_t card_back_at = 0;
};

Link g;
std::mutex g_users_m;
int g_users = 0;
Backend *g_test_backend = nullptr;
std::unique_ptr<Backend> g_windows;
std::thread g_thread;
std::atomic<bool> g_stop{false};

std::unique_ptr<Backend> make_windows_backend();

// ---- status helpers (worker) ----
bool controls()
{
    std::lock_guard<std::mutex> l(g.m);
    return g.st.control;
}

void set_control(bool on)
{
    std::lock_guard<std::mutex> l(g.m);
    if (g.st.control == on) return;
    g.st.control = on;
    g.st.rev++;
    g.events.clear();
    for (int p = 0; p < kPads; p++) {
        g.light[p] = 0;
        g.light_dirty[p] = false;
    }
    g.all_off = true;
}
void set_message(const std::string &text)
{
    std::lock_guard<std::mutex> l(g.m);
    if (g.st.message == text) return;
    g.st.message = text;
    g.st.rev++;
    if (!text.empty()) logf("link", "%s", text.c_str());
}

void on_midi(uint32_t msg)
{
    std::lock_guard<std::mutex> l(g.in_m);
    if (g.incoming.size() < 1024) g.incoming.push_back(msg);
}

bool send_command(uint8_t command)
{
    uint8_t m[6] = {kSysExHeader[0], kSysExHeader[1], kSysExHeader[2], kSysExHeader[3], command, 0xF7};
    if (g.be->send_sysex(m, sizeof m)) return true;
    logf("link", "sending command %02X failed", command);
    return false;
}

void ask_state(uint32_t now)
{
    g.ping_out = true;
    g.ping_at = now;
    g.next_ping = now + kPingMs;
    send_command(kCmdQuery);            // a failure shows as a missing answer
}

void release_drive_lock()
{
    if (!g.drive_locked) return;
    g.be->release_drive();
    g.drive_locked = false;
}

void end_wait()
{
    g.wait = Wait::kNone;
    g.storage_opening = false;
    release_drive_lock();
    std::lock_guard<std::mutex> l(g.m);
    if (g.st.waiting) {
        g.st.waiting = false;
        g.st.rev++;
    }
}

void start_wait(Wait w, uint32_t now)
{
    g.wait = w;
    g.wait_until = now + kWaitLimitMs;
    std::lock_guard<std::mutex> l(g.m);
    g.st.waiting = true;
    g.st.rev++;
}

void close_port()
{
    if (!g.port_open) return;
    g.be->close_input();
    g.be->close_output();
    g.port_open = g.ping_out = g.answered = g.control_seen = false;
    {
        std::lock_guard<std::mutex> l(g.in_m);
        g.incoming.clear();
    }
    std::lock_guard<std::mutex> l(g.m);
    g.st.open = false;
    g.st.rev++;
}

// The port is open but dead: Windows restarts its driver after the Tracker signed on in another
// form (MIDI alone or with the card), and the handles opened before that stay silent.
void reopen_port(const char *why, uint32_t now)
{
    logf("link", "%s: opening the port anew", why);
    close_port();
    g.reopen_delay = g.retry_delay = false;
    g.next_scan = now;
}

void open_port(int in, int out, uint32_t now)
{
    std::string err;
    bool ok = g.be->open_input(in, on_midi, err);
    if (ok && !g.be->open_output(out, err)) {
        g.be->close_input();
        ok = false;
    }
    if (!ok) {
        set_message("The Tracker VST port is in use (by the DAW?): " + err);
        g.retry_open_at = now + kRetryOpenMs;
        g.retry_delay = true;
        return;
    }
    g.port_open = true;
    logf("link", "Tracker VST port open");
    {
        std::lock_guard<std::mutex> l(g.m);
        g.st.open = true;
        if (g.st.message.find("in use") != std::string::npos) g.st.message.clear();
        g.st.rev++;
        for (int p = 0; p < kPads; p++) g.light_dirty[p] = g.light[p] != 0;   // the Tracker starts dark
    }
    ask_state(now);
}

void scan(uint32_t now)
{
    std::vector<std::string> ins = g.be->inputs(), outs = g.be->outputs();
    int vi = find_port(ins, is_vst_name), vo = find_port(outs, is_vst_name);
    g.normal_out = find_port(outs, is_normal_name);
    Port port = vi >= 0 && vo >= 0 ? Port::kVst : g.normal_out >= 0 ? Port::kNormal : Port::kNone;
    if (g.port_open && port != Port::kVst) {
        logf("link", "Tracker VST port gone");
        close_port();
    }
    if (!g.port_open && port == Port::kVst && (!g.reopen_delay || due(now, g.reopen_after)) &&
        (!g.retry_delay || due(now, g.retry_open_at))) {
        g.reopen_delay = g.retry_delay = false;
        open_port(vi, vo, now);
    }
    if (g.wait == Wait::kNormalPort && port != Port::kVst) end_wait();
    if (port == Port::kNormal && g.wait == Wait::kNone) {      // left with Power, for example
        g.card_next = false;
        if (g.power_card && now - g.left_at <= kPowerLimitMs) {
            logf("link", "left with Power while the card was open: opening the card again");
            g.card_back = true;
            g.card_back_at = now + kCardBackDelayMs;
        }
        g.power_card = false;
        set_control(true);
    }
    std::lock_guard<std::mutex> l(g.m);
    if (g.st.port != port) {
        if (g.st.port == Port::kVst) {
            if (g.retried) g.requests.clear();      // it waited for this port
            g.retried = false;
            g.power_card = g.wait == Wait::kNone && !g.close_pending && g.st.control && g.st.flags > 0 &&
                           (g.st.flags & kFlagStorage);
            g.left_at = now;
        } else if (port == Port::kVst) {
            g.power_card = g.card_back = false;
        }
        g.st.port = port;
        if (port != Port::kVst) {
            g.st.flags = -1;
            g.st.drive = 0;
        }
        g.st.rev++;
        logf("link", "Tracker on USB: %s", port == Port::kVst ? "VST mode" : port == Port::kNormal ? "normal" : "none");
    }
}

void answer(int command, int status, int flags)
{
    const bool known = command == kCmdQuery && g.answered && !status && link::status().flags == flags;
    if (command == kCmdQuery) {
        g.ping_out = false;
        g.answered = true;
    }
    if (!known) {
        logf("link", "answer to %02X: status %d, flags %d", command, status, flags);
        std::lock_guard<std::mutex> l(g.m);
        g.st.flags = flags;
        if (!(flags & kFlagStorage)) g.st.drive = 0;
        g.st.rev++;
    }
    if (status) set_message(status_text(status));
    if (command == kCmdQuery && g.wait == Wait::kAnswer) end_wait();
}

void push_event(const Event &e)
{
    if (!g.control_seen) {
        g.control_seen = true;
        logf("link", "the Tracker's controls arrive (%s %d)%s",
             e.kind == Event::kButton ? "button" : e.kind == Event::kPad ? "pad" : "encoder", e.index,
             controls() ? "" : ", ignored in card mode");
    }
    std::lock_guard<std::mutex> l(g.m);
    if (g.st.control && g.events.size() < kMaxEvents) g.events.push_back(e);
}

void take_incoming()
{
    std::deque<uint32_t> msgs;
    {
        std::lock_guard<std::mutex> l(g.in_m);
        msgs.swap(g.incoming);
    }
    for (uint32_t msg : msgs) {
        uint8_t s = msg & 0xFF, d1 = (msg >> 8) & 0x7F, d2 = (msg >> 16) & 0x7F;
        uint8_t type = s & 0xF0, ch = s & 0x0F;
        if (type == 0xB0 && ch == 15) {
            if (d1 >= kAnswerCc && d1 <= kAnswerCc + kCmdQuery) answer(d1 - kAnswerCc, d2 >> 3, d2 & 7);
            else if (d1 == kVersionCc && d2 != kProtocolVersion)
                set_message("The Tracker firmware speaks protocol " + std::to_string(d2) + ", this plugin " +
                            std::to_string(kProtocolVersion) + ": update both");
            continue;
        }
        Event e;
        if ((type == 0x90 || type == 0x80) && ch <= 1) {
            e.kind = ch == 0 ? Event::kButton : Event::kPad;
            e.index = d1;
            e.pressed = type == 0x90 && d2 > 0;
            push_event(e);
        } else if (type == 0xB0 && ch == 2 && d1 == 1) {
            e.kind = Event::kEncoder;
            e.counts = (int)d2 - 64;
            push_event(e);
        }
    }
}

// Before the card goes back to the Tracker, Windows lets go of it.
bool lock_card()
{
    wchar_t drive;
    {
        std::lock_guard<std::mutex> l(g.m);
        drive = g.st.drive;
    }
    if (!drive) drive = g.be->find_drive();
    if (!drive) return true;        // not mounted here: nothing to write out
    std::string err;
    if (!g.be->lock_drive(drive, err)) {
        char d[3] = {(char)drive, ':', 0};
        set_message(std::string("Drive ") + d + " is in use: close the files and windows on it, then try again (" +
                    err + ")");
        return false;
    }
    g.drive_locked = true;
    logf("link", "drive %c: written out and dismounted", (char)drive);
    return true;
}

void close_soon(uint32_t now)
{
    g.close_pending = true;
    g.close_at = now + kCloseAfterCommandMs;
}

// Asks through the normal port. False: not possible, a message says why.
bool enter_vst(uint32_t now)
{
    if (g.normal_out < 0) {
        set_message("No Tracker found on USB");
        return false;
    }
    std::string err;
    if (!g.be->open_output(g.normal_out, err)) {
        set_message("The Tracker's MIDI port is in use (by the DAW?). Close it there, or choose Config > USB > "
                    "VST mode on the Tracker");
        return false;
    }
    const bool sent = send_command(kCmdVstOn);
    g.be->close_output();
    if (!sent) {
        set_message("The Tracker could not be reached; try again");
        return false;
    }
    set_message("");
    logf("link", "asked the Tracker for VST mode");
    start_wait(Wait::kAnswer, now);
    return true;
}

// Sends the command of a request. On a dead port the request waits for the port opened anew, once.
bool deliver(uint8_t command, Request r, uint32_t now)
{
    if (send_command(command)) {
        g.retried = false;
        return true;
    }
    release_drive_lock();
    reopen_port("the Tracker does not take commands", now);
    if (g.retried) {
        g.retried = false;
        set_message("The Tracker does not answer; try again");
        return false;
    }
    g.retried = true;
    std::lock_guard<std::mutex> l(g.m);
    g.requests.push_front(r);
    return false;
}

void leave_vst(Request r, uint32_t now)
{
    if (!deliver(kCmdVstOff, r, now)) return;
    logf("link", "asked the Tracker to leave VST mode");
    close_soon(now);
    start_wait(Wait::kNormalPort, now);
}

void do_request(Request r, uint32_t now)
{
    int flags;
    {
        std::lock_guard<std::mutex> l(g.m);
        flags = g.st.flags;
    }
    switch (r) {
    case Request::kVstOn: {
        if (g.port_open) {              // in VST mode already, perhaps only for its card
            if (!controls()) logf("link", "controls on, the card stays");
            set_control(true);
            ask_state(now);
            break;
        }
        Port port;
        {
            std::lock_guard<std::mutex> l(g.m);
            port = g.st.port;
        }
        if (port == Port::kVst) break;   // already in VST mode; its port is in use (message shown)
        enter_vst(now);
        break;
    }
    case Request::kVstOff:
        if (!g.port_open) break;
        set_message("");
        if (flags > 0 && (flags & kFlagStorage)) {
            set_control(false);
            logf("link", "controls off, the card stays open");
            break;
        }
        leave_vst(r, now);
        break;
    case Request::kLeave:
        if (!g.port_open) {
            set_message("The Tracker VST port is not open");
            break;
        }
        if (flags > 0 && (flags & kFlagStorage) && !lock_card()) break;
        leave_vst(r, now);
        break;
    case Request::kStorageOpen:
        if (!g.port_open) {
            if (status().port == Port::kVst) {
                set_message("The Tracker VST port is in use (by the DAW?)");
            } else if (enter_vst(now)) {        // the card alone: the drive follows once the Tracker is back
                set_control(false);
                g.card_next = g.storage_opening = true;
            }
            break;
        }
        set_message("");
        if (!deliver(kCmdStorageOpen, r, now)) break;
        g.storage_opening = true;
        logf("link", "asked the Tracker to open its card as a drive");
        close_soon(now);
        start_wait(Wait::kAnswer, now);
        break;
    case Request::kStorageClose:
        if (!g.port_open) break;
        if (!lock_card()) break;
        set_message("");
        if (!controls()) {              // nothing else wanted: the normal Tracker comes back
            leave_vst(r, now);
            break;
        }
        if (!deliver(kCmdStorageClose, r, now)) break;
        logf("link", "asked the Tracker to take its card back");
        close_soon(now);
        start_wait(Wait::kAnswer, now);
        break;
    }
}

void send_lights()
{
    int light[kPads];
    bool dirty[kPads], all_off;
    {
        std::lock_guard<std::mutex> l(g.m);
        all_off = g.all_off;
        g.all_off = false;
        for (int p = 0; p < kPads; p++) {
            light[p] = g.light[p];
            dirty[p] = g.light_dirty[p];
            g.light_dirty[p] = false;
        }
    }
    if (all_off) g.be->send_short(0xB1 | (123u << 8));        // a dead port is found by ask_state()
    for (int p = 0; p < kPads; p++)
        if (dirty[p])
            g.be->send_short(light[p] ? 0x91u | ((uint32_t)p << 8) | ((uint32_t)light[p] << 16)
                                      : 0x81u | ((uint32_t)p << 8));
}

void shutdown_worker()
{
    close_port();
    release_drive_lock();
    if (g.autoplay_held) g.be->hold_autoplay(false);
    g.autoplay_held = false;
    g.wait = Wait::kNone;
    g.storage_opening = g.card_next = g.retried = g.power_card = g.card_back = false;
    g.close_pending = g.reopen_delay = g.retry_delay = false;
    g.normal_out = -1;
    std::lock_guard<std::mutex> l(g.m);
    uint32_t rev = g.st.rev;
    g.st = Status();
    g.st.rev = rev + 1;
    g.requests.clear();
    g.events.clear();
}

void run()
{
    HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);   // AutoPlay object lives here
    while (!g_stop) {
        step();
        Sleep(kStepMs);
    }
    shutdown_worker();
    if (SUCCEEDED(com)) CoUninitialize();
}

} // namespace

void step()
{
    if (!g.be) return;
    uint32_t now = g.be->now_ms();

    if (g.close_pending && due(now, g.close_at)) {
        g.close_pending = false;
        close_port();
        g.reopen_delay = true;
        g.reopen_after = now + kReopenDelayMs;
        g.next_scan = now;
    }
    if (due(now, g.next_scan)) {
        g.next_scan = now + kScanMs;
        scan(now);
    }
    take_incoming();
    if (g.port_open && g.ping_out && !g.close_pending && due(now, g.ping_at + kPingLimitMs))
        reopen_port("no answer from the Tracker", now);
    if (g.wait != Wait::kNone && due(now, g.wait_until)) {
        end_wait();
        g.card_next = false;
        set_control(true);                      // whatever it does now, the switches show it
        set_message("The Tracker did not come back on USB");
    }
    if (g.wait == Wait::kNone && !g.close_pending && g.port_open && !g.ping_out && !controls()) {      // card mode
        const int now_flags = status().flags;
        if (now_flags >= 0 && g.card_next) {
            g.card_next = false;
            do_request(Request::kStorageOpen, now);
        } else if (now_flags >= 0 && !(now_flags & kFlagStorage)) {
            leave_vst(Request::kVstOff, now);   // no card, or the Tracker is busy: the message stays
        }
    }
    if (g.card_back && g.wait == Wait::kNone && due(now, g.card_back_at)) {
        g.card_back = false;
        do_request(Request::kStorageOpen, now);
    }
    if (g.wait == Wait::kNone && !g.close_pending && !g.ping_out && !(g.retried && !g.port_open)) {
        Request r = Request::kVstOn;
        bool have = false;
        {
            std::lock_guard<std::mutex> l(g.m);
            if (!g.requests.empty()) {
                r = g.requests.front();
                g.requests.pop_front();
                have = true;
            }
        }
        if (have) {
            g.card_back = false;                // the user decides anew
            do_request(r, now);
        }
    }
    if (g.port_open && !g.close_pending && !g.ping_out && due(now, g.next_ping)) ask_state(now);

    int flags;
    wchar_t drive;
    {
        std::lock_guard<std::mutex> l(g.m);
        flags = g.st.flags;
        drive = g.st.drive;
    }
    bool storage = flags > 0 && (flags & kFlagStorage);
    if (storage && !drive && g.port_open && due(now, g.next_drive_scan)) {
        g.next_drive_scan = now + kDriveScanMs;
        if (wchar_t d = g.be->find_drive()) {
            logf("link", "the Tracker's card is drive %c:", (char)d);
            std::lock_guard<std::mutex> l(g.m);
            g.st.drive = d;
            g.st.rev++;
        }
    }
    bool hold = g.storage_opening || storage || g.card_back;
    if (hold != g.autoplay_held) {
        g.be->hold_autoplay(hold);
        g.autoplay_held = hold;
    }
    if (g.port_open && !g.close_pending) send_lights();
}

void acquire()
{
    std::lock_guard<std::mutex> l(g_users_m);
    if (g_users++ > 0) return;
    if (g_test_backend) {
        g.be = g_test_backend;
    } else {
        g_windows = make_windows_backend();
        g.be = g_windows.get();
    }
    g.next_scan = g.be->now_ms();
    if (!g_test_backend) {
        g_stop = false;
        g_thread = std::thread(run);
    }
    logf("link", "started%s", g_test_backend ? " (test backend)" : "");
}

void release()
{
    std::lock_guard<std::mutex> l(g_users_m);
    if (g_users == 0 || --g_users > 0) return;
    if (g_thread.joinable()) {
        g_stop = true;
        g_thread.join();
    } else {
        shutdown_worker();
    }
    g.be = nullptr;
    g_windows.reset();
    logf("link", "stopped");
}

Status status()
{
    std::lock_guard<std::mutex> l(g.m);
    return g.st;
}

void request(Request r)
{
    std::lock_guard<std::mutex> l(g.m);
    if (r == Request::kLeave) g.st.message.clear();     // a message from now on is the reason why it failed
    if (g.requests.size() < 8) g.requests.push_back(r);
}

Leaving leaving()
{
    std::lock_guard<std::mutex> l(g.m);
    return g.st.port != Port::kVst ? Leaving::kDone : g.st.message.empty() ? Leaving::kBusy : Leaving::kFailed;
}

bool next_event(Event &e)
{
    std::lock_guard<std::mutex> l(g.m);
    if (g.events.empty()) return false;
    e = g.events.front();
    g.events.pop_front();
    return true;
}

void set_pad_light(int pad, int brightness)
{
    if (pad < 0 || pad >= kPads) return;
    if (brightness < 0) brightness = 0;
    if (brightness > 31) brightness = 31;
    std::lock_guard<std::mutex> l(g.m);
    if (g.light[pad] == brightness) return;
    g.light[pad] = brightness;
    g.light_dirty[pad] = true;
}

void pads_off()
{
    std::lock_guard<std::mutex> l(g.m);
    for (int p = 0; p < kPads; p++) {
        g.light[p] = 0;
        g.light_dirty[p] = false;
    }
    g.all_off = true;
}

void set_backend(Backend *b)
{
    std::lock_guard<std::mutex> l(g_users_m);
    if (g_users == 0) g_test_backend = b;
}

// ======================================= Windows =======================================
namespace {

std::string narrow(const wchar_t *w)
{
    char buf[256];
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, buf, sizeof buf, nullptr, nullptr);
    return n > 0 ? std::string(buf) : std::string();
}

std::string error_text(DWORD e)
{
    char buf[64];
    snprintf(buf, sizeof buf, "error %lu", e);
    return buf;
}

std::wstring volume_path(wchar_t drive) { return std::wstring(L"\\\\.\\") + drive + L":"; }

// SCSI product of the volume's disk: "Tracker SD" for the Tracker's card.
bool is_tracker_volume(wchar_t drive)
{
    HANDLE h = CreateFileW(volume_path(drive).c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    STORAGE_PROPERTY_QUERY q = {};
    q.PropertyId = StorageDeviceProperty;
    q.QueryType = PropertyStandardQuery;
    alignas(8) BYTE buf[1024] = {};
    DWORD got = 0;
    bool ok = DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, buf, sizeof buf - 1, &got, nullptr);
    CloseHandle(h);
    if (!ok || got < sizeof(STORAGE_DEVICE_DESCRIPTOR)) return false;
    const STORAGE_DEVICE_DESCRIPTOR *d = (const STORAGE_DEVICE_DESCRIPTOR *)buf;
    if (!d->ProductIdOffset || d->ProductIdOffset >= got) return false;
    return strncmp((const char *)buf + d->ProductIdOffset, "Tracker SD", 10) == 0;
}

// {DDEFE873-6997-4E68-BE26-39B633ADBE12}
const IID kIidQueryCancelAutoPlay = {0xDDEFE873, 0x6997, 0x4E68, {0xBE, 0x26, 0x39, 0xB6, 0x33, 0xAD, 0xBE, 0x12}};

// Asked by the Shell before AutoPlay for a new volume: "no" for the Tracker's card.
class CancelAutoPlay final : public IQueryCancelAutoPlay {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **out) override
    {
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, kIidQueryCancelAutoPlay)) {
            *out = static_cast<IQueryCancelAutoPlay *>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)++refs; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        long r = --refs;
        if (r == 0) delete this;
        return (ULONG)r;
    }
    HRESULT STDMETHODCALLTYPE AllowAutoPlay(LPCWSTR path, DWORD, LPCWSTR, DWORD) override
    {
        bool tracker = path && path[0] && path[1] == L':' && is_tracker_volume(path[0]);
        if (tracker) logf("link", "AutoPlay held back for %c:", (char)path[0]);
        return tracker ? S_FALSE : S_OK;
    }

private:
    std::atomic<long> refs{1};
};

// {331F1768-05A9-4DDD-B86E-DAE34DDC998A}
const CLSID kClsidQueryCancelAutoPlay = {0x331F1768, 0x05A9, 0x4DDD, {0xB8, 0x6E, 0xDA, 0xE3, 0x4D, 0xDC, 0x99, 0x8A}};

class WindowsBackend final : public Backend {
public:
    ~WindowsBackend() override
    {
        close_input();
        close_output();
        release_drive();
        hold_autoplay(false);
    }
    std::vector<std::string> inputs() override
    {
        std::vector<std::string> v;
        UINT n = midiInGetNumDevs();
        for (UINT i = 0; i < n; i++) {
            MIDIINCAPSW c = {};
            v.push_back(midiInGetDevCapsW(i, &c, sizeof c) == MMSYSERR_NOERROR ? narrow(c.szPname) : std::string());
        }
        return v;
    }
    std::vector<std::string> outputs() override
    {
        std::vector<std::string> v;
        UINT n = midiOutGetNumDevs();
        for (UINT i = 0; i < n; i++) {
            MIDIOUTCAPSW c = {};
            v.push_back(midiOutGetDevCapsW(i, &c, sizeof c) == MMSYSERR_NOERROR ? narrow(c.szPname) : std::string());
        }
        return v;
    }
    bool open_input(int index, void (*recv_fn)(uint32_t), std::string &err) override
    {
        close_input();
        recv = recv_fn;
        MMRESULT r = midiInOpen(&in, (UINT)index, (DWORD_PTR)&in_proc, (DWORD_PTR)this, CALLBACK_FUNCTION);
        if (r != MMSYSERR_NOERROR) {
            in = nullptr;
            err = mm_error(r);
            return false;
        }
        midiInStart(in);
        return true;
    }
    void close_input() override
    {
        if (!in) return;
        midiInStop(in);
        midiInReset(in);
        midiInClose(in);
        in = nullptr;
    }
    bool open_output(int index, std::string &err) override
    {
        close_output();
        MMRESULT r = midiOutOpen(&out, (UINT)index, 0, 0, CALLBACK_NULL);
        if (r != MMSYSERR_NOERROR) {
            out = nullptr;
            err = mm_error(r);
            return false;
        }
        return true;
    }
    void close_output() override
    {
        if (!out) return;
        midiOutClose(out);   // no midiOutReset: it would send "all notes off" on every channel
        out = nullptr;
    }
    bool send_short(uint32_t msg) override { return out && midiOutShortMsg(out, msg) == MMSYSERR_NOERROR; }
    bool send_sysex(const uint8_t *data, size_t n) override
    {
        if (!out) return false;
        std::vector<char> buf(data, data + n);
        MIDIHDR h = {};
        h.lpData = buf.data();
        h.dwBufferLength = h.dwBytesRecorded = (DWORD)n;
        if (midiOutPrepareHeader(out, &h, sizeof h) != MMSYSERR_NOERROR) return false;
        bool ok = midiOutLongMsg(out, &h, sizeof h) == MMSYSERR_NOERROR;
        for (int i = 0; ok && i < 500 && !(h.dwFlags & MHDR_DONE); i++) Sleep(1);
        if (!(h.dwFlags & MHDR_DONE)) {
            ok = false;
            midiOutReset(out);   // gives the buffer back
        }
        midiOutUnprepareHeader(out, &h, sizeof h);
        return ok;
    }
    wchar_t find_drive() override
    {
        DWORD old = 0;
        SetThreadErrorMode(SEM_FAILCRITICALERRORS, &old);   // no "insert a disk" boxes
        wchar_t found = 0;
        DWORD mask = GetLogicalDrives();
        for (int i = 2; i < 26 && !found; i++) {
            if (!(mask & (1u << i))) continue;
            wchar_t root[4] = {(wchar_t)(L'A' + i), L':', L'\\', 0};
            UINT type = GetDriveTypeW(root);
            if ((type == DRIVE_REMOVABLE || type == DRIVE_FIXED) && is_tracker_volume(root[0])) found = root[0];
        }
        SetThreadErrorMode(old, nullptr);
        return found;
    }
    bool lock_drive(wchar_t drive, std::string &err) override
    {
        release_drive();
        HANDLE h = CreateFileW(volume_path(drive).c_str(), GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            err = "cannot open the drive, " + error_text(GetLastError());
            return false;
        }
        FlushFileBuffers(h);
        DWORD got = 0;
        bool locked = false;
        for (int i = 0; i < 20 && !locked; i++) {
            locked = DeviceIoControl(h, FSCTL_LOCK_VOLUME, nullptr, 0, nullptr, 0, &got, nullptr);
            if (!locked) Sleep(100);
        }
        if (!locked) {
            err = "an Explorer window or a virus scanner, for example";
            CloseHandle(h);
            return false;
        }
        if (!DeviceIoControl(h, FSCTL_DISMOUNT_VOLUME, nullptr, 0, nullptr, 0, &got, nullptr)) {
            err = "cannot unmount it, " + error_text(GetLastError());
            CloseHandle(h);
            return false;
        }
        volume = h;
        return true;
    }
    void release_drive() override
    {
        if (volume == INVALID_HANDLE_VALUE) return;
        CloseHandle(volume);
        volume = INVALID_HANDLE_VALUE;
    }
    uint32_t now_ms() override { return (uint32_t)GetTickCount64(); }
    void hold_autoplay(bool hold) override
    {
        if (hold && !rot_cookie) {
            IRunningObjectTable *rot = nullptr;
            IMoniker *mk = nullptr;
            if (SUCCEEDED(GetRunningObjectTable(0, &rot)) && SUCCEEDED(CreateClassMoniker(kClsidQueryCancelAutoPlay, &mk))) {
                CancelAutoPlay *obj = new CancelAutoPlay;
                if (FAILED(rot->Register(ROTFLAGS_REGISTRATIONKEEPSALIVE, obj, mk, &rot_cookie))) rot_cookie = 0;
                obj->Release();
            }
            if (mk) mk->Release();
            if (rot) rot->Release();
            logf("link", "AutoPlay hold %s", rot_cookie ? "registered" : "could not be registered");
        } else if (!hold && rot_cookie) {
            IRunningObjectTable *rot = nullptr;
            if (SUCCEEDED(GetRunningObjectTable(0, &rot))) {
                rot->Revoke(rot_cookie);
                rot->Release();
            }
            rot_cookie = 0;
            logf("link", "AutoPlay hold ended");
        }
    }

private:
    static void CALLBACK in_proc(HMIDIIN, UINT msg, DWORD_PTR self, DWORD_PTR p1, DWORD_PTR)
    {
        WindowsBackend *b = (WindowsBackend *)self;
        if (msg == MIM_DATA && b->recv) b->recv((uint32_t)p1);
    }
    static std::string mm_error(MMRESULT r)
    {
        if (r == MMSYSERR_ALLOCATED) return "already open in another program";
        return "MIDI error " + std::to_string((unsigned)r);
    }

    HMIDIIN in = nullptr;
    HMIDIOUT out = nullptr;
    void (*recv)(uint32_t) = nullptr;
    HANDLE volume = INVALID_HANDLE_VALUE;
    DWORD rot_cookie = 0;
};

std::unique_ptr<Backend> make_windows_backend() { return std::unique_ptr<Backend>(new WindowsBackend); }

} // namespace

} // namespace link
} // namespace ptv

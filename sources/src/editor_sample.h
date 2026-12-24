// editor_sample.h - Sample Editor and Sample Playback, laid out like the Tracker CE
// (core/interface/sampleEditor/gSampleEdit.cpp, samplePlayback/gSamplePlay.cpp):
// waveform in the left six columns, list in the right two, labels below.
#pragma once
#include "editor_tools.h"
#include "sample_edit.h"

namespace ptv::tools {
struct SampleView {
    edit::Clip clip;                 // the sample of the instrument shown, empty if there is none
    edit::Result result;             // what the effect made of it, while its parameters are shown
    bool has_result = false;
    size_t from = 0, to = 0;         // selection in frames
    double zoom = 1, left = 0;       // left: first frame shown
    int effect = 0, page = 0, param_page = 0;
    bool params = false;             // the parameter page of the effect
    float value[edit::kEffects][edit::kMaxParams] = {};
    bool playing = false, can_undo = false;
    long long play_at = -1;          // frame of the preview, -1 none
    long long live_at = -1;          // frame of the newest note played by hand, -1 none
    int slice_count = 8, slice_page = 0;
    Kind confirm = SeWave;           // PbAuto or PbEvenly: chosen once, replaces the slices when chosen again
    std::string note;                // a line below the waveform
    uint32_t serial = 1;             // changes with clip and result
    struct Peaks { uint32_t serial = 0; size_t from = 0, count = 0; int w = 0, channels = 1; std::vector<int16_t> lo[2], hi[2]; } peaks;

    size_t frames() const { return clip.frames(); }
    size_t shown() const { return std::max<size_t>(1, (size_t)((double)frames()/zoom)); }
    double max_zoom() const { return std::max(1.0, (double)frames()/600); }   // one frame per pixel on the Tracker
    void show(edit::Clip c);         // another sample: everything selected, no zoom
    void set_zoom(double z, double frame, double place);   // frame stays at place (0-1) of the picture
    void follow(size_t frame);       // scrolls when the frame is outside
};
bool is_sample_kind(Kind k);
size_t frame_at(const SampleView &s, const RECT &wave, int x);
// Selection: moves the start (which 0) or the end (1); the start stays before the end.
void move_selection(SampleView &s, int which, long long frame);

// Sample Playback. Both return true when the instrument changed.
bool playback_set(Instrument &in, SampleView &s, const Field &f, int value, bool relative);
bool playback_reset(Instrument &in, SampleView &s, Kind point);    // CE setDefault
bool playback_drag(Instrument &in, SampleView &s, Kind point, size_t frame);
Kind playback_point_at(Instrument &in, const SampleView &s, const RECT &wave, int x);   // nearest point; chooses a slice
void playback_mode(Instrument &in, const SampleView &s, int mode);
} // namespace ptv::tools

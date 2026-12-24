// sample_edit.h - the effects of the Tracker CE Sample Editor (core/effector/mtEffect*.cpp, MIT, see
// licenses/LICENSE-TRACKER-CE.txt) on 16-bit samples at 44.1 kHz. No window, no audio thread.
// Not here: "Modular", which loads ARM code from the card.
#pragma once
#include "model.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ptv::edit {
struct Clip {
    int channels = 1;                    // 1 or 2
    std::vector<int16_t> ch[2];
    size_t frames() const { return ch[0].size(); }
};

enum Effect {
    Normalizer, Crop, Reverse, Amplifier, Overdrive, Delay, Bitcrusher, Chorus, Flanger, Equalizer, Limiter,
    Compressor, WtSmoother, StretchBeat, StretchNote, FadeIn, FadeOut, kEffects
};
constexpr int kMaxParams = 9;
struct Param {
    const char *name;
    float lo, hi, step, def;             // def 0 below lo: taken from the project or the selection
    float shown;                         // factor for display
    const char *unit;
    bool whole;                          // shown without decimals
};
struct EffectInfo { const char *name; int params; Param param[kMaxParams]; };
extern const EffectInfo kEffectInfo[kEffects];

int param_steps(const Param &p);                    // positions of the bar: 0..param_steps
float param_at(const Param &p, int position);
int param_position(const Param &p, float value);
std::string param_text(const Param &p, float value);
void default_params(Effect e, float *values, float tempo, double seconds);   // seconds: length of the selection

struct Result {
    Clip clip;                           // the whole sample
    size_t from = 0, to = 0;             // the processed part in it
};
// Works on frames from..to. False with a text in err when nothing can be done.
bool process(const Clip &in, size_t from, size_t to, Effect e, const float *values, Result &out, std::string &err);
// Where a frame of the old sample is in the new one, for start, loop and slice points.
size_t map_frame(Effect e, size_t from, size_t to, const Result &r, size_t frame);

// Slice points (0-65535) where the sound gets louder, as "Slice Auto" of the CE finds them. At least one, at most 48.
std::vector<uint16_t> find_slices(const Clip &c);

bool load_clip(const Project &p, int slot, Clip &out);
bool write_wav(const std::wstring &path, const Clip &c);
std::vector<float> stereo(const Clip &c, size_t from, size_t to);   // interleaved, for AudioEngine::preview
} // namespace ptv::edit

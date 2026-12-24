// Fill of the pattern editor (CE mtSequencer_patternEdit.cpp fill*, isStepToFillNote, isStepToFillFx).
#pragma once
#include <algorithm>
#include <cmath>
#include <random>
#include "ce_format.h"

namespace ptv::pfill {
enum Where { kNote, kNoNote, kFx, kNoFx, kRandom, kEach, kEuclidean, kWhereCount };
enum Type { kConstant, kFromTo, kAnyBetween, kTypeCount };
constexpr const char *kWhereNames[kWhereCount] = {"Note", "No Note", "Fx", "No Fx", "Random", "Each", "Euclidean"};
constexpr const char *kTypeNames[kTypeCount] = {"Constant", "From-To", "Random"};
constexpr int kMaxDensity = 128;

struct Settings {
    int where = kEach, type = kConstant;
    int density[kWhereCount] = {1, 1, 1, 1, 50, 1, 3};   // Random: percent, Each: every nth step, Euclidean: number of steps
    int param = 0;                                       // notes: the scale; effects: 0 random, else place in the list + 1
    int from = 0, to = 0;
};

// column: 0 notes, 1 instruments, 2 Fx 1, 3 Fx 2 as shown, 4 micro-move, 5 volume. instrument: for steps that get a new note. Returns the steps filled.
inline int apply(Pattern &pat, int t0, int t1, int r0, int r1, int column, const Settings &s, int scale_root, int instrument, std::mt19937 &random)
{
    const auto any = [&](int lo, int hi) { return std::uniform_int_distribution<int>(std::min(lo, hi), std::max(lo, hi))(random); };
    const auto number = [](int t, int i) { return (uint8_t)(t < 8 ? i : 48 + i % 16); };      // tracks 9-16 play MIDI channels
    const int slot = column == 2 ? 1 : 0, length = r1 - r0 + 1;
    int done = 0;
    for (int t = t0; t <= t1; ++t) {
        for (int r = r0; r <= r1 && r <= pat.track[t].length; ++r) {
            Step &x = pat.track[t].step[r];
            const int at = r - r0;
            const bool fx = column == 4 ? x.micromove >= 0 : column == 5 ? x.volume != -1 : column < 2 ? x.fx[0].type || x.fx[1].type : x.fx[slot].type != 0;
            const int density = std::max(1, s.density[s.where]);
            bool hit = false;
            switch (s.where) {
            case kNote: hit = x.note >= 0; break;
            case kNoNote: hit = x.note < 0; break;
            case kFx: hit = fx; break;
            case kNoFx: hit = !fx; break;
            case kRandom: hit = any(0, 99) < density; break;
            case kEach: hit = at % density == 0; break;
            case kEuclidean: {
                const float size = (float)length / density, diff = std::round(at / size) * size - at;
                hit = diff <= 0.5f && diff > -0.5f;
                break;
            }
            }
            if (!hit) continue;
            const int to = s.type == kConstant ? s.from : s.to;
            int value = s.type == kAnyBetween ? any(s.from, to)
                        : length < 2 ? s.from : (int)std::lround(s.from + (double)(to - s.from) * at / (length - 1));
            if (column == 0) {
                if (s.type == kAnyBetween) for (int i = 0; i < 200 && !ce::in_scale(value, s.param, scale_root); ++i) value = any(s.from, to);
                for (int i = 0; i < 12 && !ce::in_scale(value, s.param, scale_root); ++i) value++;
                if (value > ce::kMaxNote) continue;
                if (x.noteEmpty()) x.instrument = number(t, instrument);
                x.note = (int8_t)value;
            } else if (column == 1) {
                x.instrument = number(t, value);
                if (x.noteEmpty()) x.note = 60;
            } else if (column >= 4) {
                (column == 4 ? x.micromove : x.volume) = (int8_t)std::clamp(value, 0, 100);
            } else {
                uint8_t type = ce::fx_at(s.param - 1);
                if (s.param == 0) do type = ce::fx_at(any(2, ce::kFxCount - 1)); while (type == ce::FX_TEMPO || type == ce::FX_BREAK_PATTERN);
                x.fx[slot].type = type;
                x.fx[slot].value = (uint8_t)(type ? std::clamp(value, ce::fx_min(type), ce::fx_max(type)) : 0);
            }
            done++;
        }
    }
    return done;
}
}
// Additional project editor screens shared by the plugin and standalone editor.
#pragma once
#include "model.h"
#include "screens.h"

namespace ptv::tools {
enum Screen { EnvelopeScreen, MixerScreen, PerformanceScreen, ConfigScreen };
enum Kind {
    EnvSelect, EnvEnable, EnvAmount, EnvDelay, EnvAttack, EnvHold, EnvDecay, EnvSustain,
    EnvRelease, EnvLoop, LfoShape, LfoSpeed, LfoAmount,
    Volume, Pan, Mute, Solo, Transpose, TrackCount, GridDivision, Tempo
};
struct Field {
    RECT rect{};
    Kind kind = EnvSelect;
    int index = 0, value = 0, lo = 0, hi = 1;
    bool button = false;
};
struct Layout {
    Field fields[80]{};
    int count = 0;
};
void draw(HDC dc, const screens::Metrics &m, RECT area, Screen screen, const Project &p,
          int instrument, int env, int focus, Layout &out);
// Sets a field to an integer in its displayed range. EnvSelect changes only the view.
bool set(Project &p, int instrument, int &env, const Field &f, int value);
}

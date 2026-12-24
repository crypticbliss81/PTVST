// editor_tools.h - Instrument Envelopes, Mixer, Performance and Config, laid out like the Tracker CE:
// lists and bars in eight columns, labels below (CE: gInstrEdit, gMasterParams, gPerformance, gConfigEdit).
#pragma once
#include "model.h"
#include "screens.h"

namespace ptv::tools {
enum Screen { EnvelopeScreen, MixerScreen, PerformanceScreen, ConfigScreen, SampleEditScreen, PlaybackScreen };
enum Kind {
    EnvDest, EnvType, EnvAttack, EnvDecay, EnvSustain, EnvRelease, EnvAmount,
    LfoShape, LfoSpeed, LfoAmount, WtWave, WtWarpX, WtWarpY, WtSustain,
    Volume, Pan, Mute, Solo,
    PerfRow, PerfFx, PerfTrack,
    CfgGroup, CfgItem, TrackCount, GridDivision, Tempo, Transpose, PadScale, PadRoot, PadLayout, PadFeedback, ArrowRepeat,
    // Sample Editor and Sample Playback (editor_sample.h); the editor carries out what they ask for
    SeWave, SeStart, SeEnd, SeZoom, SeUndo, SeMore, SePreview, SeSelect, SeEffect, SeLoad, SeExport, SeParam, SeBack, SeApply,
    PbWave, PbMode, PbPreview, PbStart, PbLoop1, PbLoop2, PbEnd, PbZoom, PbSlice, PbAdjust, PbAdd, PbRemove, PbMore,
    PbEvenly, PbCount, PbThru, PbPosition, PbLength, PbShape, PbLoopType, PbWindow, PbAuto
};
enum Style { Button, List, BarV, BarH, Name, Cell, Wave };
struct Field {
    RECT rect{};
    Kind kind = EnvDest;
    Style style = Button;
    int index = 0, value = 0, lo = 0, hi = 1;
    RECT track{};              // the part of a bar or list that the mouse maps to values
    int first = 0, row_h = 1;  // lists: first row shown
};
constexpr int kMaxFields = 80;
struct Layout {
    Field fields[kMaxFields]{};
    int count = 0;
};
struct Selection { int dest = 0, group = 0, item = 0; };   // what the lists on the left show

struct SampleView;
void draw(HDC dc, const screens::Metrics &m, RECT area, Screen screen, const Project &p,
          int instrument, const Selection &sel, int focus, const float *levels, SampleView &sample, Layout &out);
// The value under the mouse. False where a click changes nothing.
bool value_at(const Field &f, int x, int y, int &value);
// Both return true when the project changed.
bool set(Project &p, int instrument, Selection &sel, const Field &f, int value);
bool adjust(Project &p, int instrument, Selection &sel, const Field &f, int delta);   // wheel, Up/Down
bool reset(Project &p, int instrument, Selection &sel, const Field &f);               // CE: Delete, the default value
const char *scale_name(int i);              // nullptr behind the last one
// Level meters: 60 dB range, green, yellow from 60, red from 95
int meter_percent(float peak);
uint32_t meter_color(int percent);
}

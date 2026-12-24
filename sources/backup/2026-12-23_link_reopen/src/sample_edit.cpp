// sample_edit.cpp - see sample_edit.h
#include "sample_edit.h"
#include "project_io.h"

#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace ptv::edit {
namespace {
using Samples = std::vector<int16_t>;
constexpr double kRate = 44100, kPi = 3.14159265358979;
constexpr size_t kMaxFrames = 44100 * 300;          // a growing result stops here (5 minutes)
constexpr Param kBand(const char *name, float def) { return {name, -12, 12, .05f, def, 1, " dB", false}; }
constexpr Param kWidth(const char *name) { return {name, .5f, 5, .05f, 1, 1, "", false}; }

int16_t clip16(float v) { return (int16_t)std::clamp(v, -32768.0f, 32767.0f); }
float follow(float ms) { return 1 - std::exp(-2.2f * 1000 / ((float)kRate * std::max(ms, 0.01f))); }

template <class F> void each(Samples &x, F f) { for (int16_t &s : x) s = clip16(f((float)s)); }

void delay(Samples &x, float feedback, float ms)
{
    size_t gap = std::max<size_t>(1, (size_t)(ms * 44.1f)), last = 0;
    for (float g = feedback; g > 0.01f && last < 98; g *= feedback) ++last;      // echoes until -40 dB
    std::vector<float> y(std::max(x.size(), std::min(kMaxFrames, x.size() + last*gap)));
    for (size_t i = 0; i < y.size(); ++i) y[i] = (i < x.size() ? x[i] : 0.0f) + (i >= gap ? feedback*y[i-gap] : 0.0f);
    x.resize(y.size());
    for (size_t i = 0; i < y.size(); ++i) x[i] = clip16(y[i]);
}

void crush(Samples &x, int bits, float rate)
{
    int hold = std::clamp((int)(44117.64706 / rate + 0.5), 1, 64), shift = 16 - std::clamp(bits, 1, 16);
    for (size_t i = 0; i < x.size(); i += hold) {
        int16_t v = (int16_t)((x[i] >> shift) * (1 << shift));
        for (size_t j = i; j < std::min(x.size(), i+hold); ++j) x[j] = v;
    }
}

void chorus(Samples &x, int length, int voices)
{
    if (voices <= 1) return;
    length /= 2;
    std::vector<int16_t> line(length, 0);
    int at = 0, gap = length/(voices-1) - 1;
    for (int16_t &s : x) {
        if (++at >= length) at = 0;
        line[at] = s;
        int sum = 0, i = at;
        for (int k = 0; k < voices; ++k) {
            sum += line[i];
            i -= gap;
            if (i < 0) i += length;
        }
        s = (int16_t)(sum/voices);
    }
}

void flanger(Samples &x, int length, int offset, int depth, float rate)
{
    length /= 2;
    std::vector<int16_t> line(length, 0);
    int at = 0, base = std::min(length-1, offset*length/100);
    uint32_t phase = 0, increment = (uint32_t)(rate * 2147483648.0 / 44117.64706);
    if (!base) return;
    for (int16_t &s : x) {
        if (++at >= length) at = 0;
        line[at] = s;
        int swing = (int)(std::sin(2*kPi*((phase >> 16) & 0x7fff)/32768) * 32767);
        int i = at - (base + ((swing*depth) >> 15));
        i = ((i % length) + length) % length;
        int j = (i + (swing < 0 ? -1 : 1) + length) % length;
        int between = (line[j]-line[i]) * (int)((phase >> 1) & 0x7fff) >> 15;
        s = clip16((line[at] + line[i] + between) / 2.0f);
        phase = (phase + increment) & 0x7fffffff;
    }
}

// Regalia/Mitra peak filter, as in Soundpipe's eqfil
void equalize(Samples &x, const float *v)
{
    struct Band { float gain, d, a, z1 = 0, z2 = 0; } bands[3];
    for (int b = 0; b < 3; ++b) {
        float level = v[3*b], freq = v[3*b+1], width = v[3*b+2];
        float bw = std::clamp(freq / (width + 3*freq/20000), 0.0f, 20000.0f);
        float c = (float)std::tan(kPi*bw/kRate);
        bands[b].gain = level >= 0 ? 1 + level*3/12 : 1 + level*0.8f/12;
        bands[b].d = (float)std::cos(2*kPi*freq/kRate);
        bands[b].a = (1-c)/(1+c);
    }
    for (int16_t &s : x) {
        float out = s/32767.0f;
        for (Band &b : bands) {
            float w = out + b.d*(1+b.a)*b.z1 - b.a*b.z2;
            float y = w*b.a - b.d*(1+b.a)*b.z1 + b.z2;
            b.z2 = b.z1; b.z1 = w;
            out = 0.5f*(y + out + b.gain*(out-y));
        }
        s = clip16(out*32767);
    }
}

void limiter(Samples &x, float db, float attack_ms, float release_ms)
{
    float threshold = std::pow(10.0f, db/20)*32767, attack = follow(attack_ms), release = follow(release_ms);
    float level = 0, peak = 0, gain = 1;
    each(x, [&](float s) {
        level += 0.002f*(std::fabs(s)-level);
        peak += (level > peak ? attack : release)*(level-peak);
        float want = peak > threshold ? threshold/peak : 1;
        gain += (want < gain ? attack : release)*(want-gain);
        return s*gain;
    });
}

void compressor(Samples &x, float db, float ratio, float attack_ms, float release_ms)
{
    float slope = 1 - 1/ratio, attack = follow(attack_ms), release = follow(release_ms), power = 0, gain = 1;
    each(x, [&](float s) {
        float in = s/32768;
        power += 0.002f*(in*in-power);
        float cut = std::min(0.0f, slope*(db - 10*std::log10(std::max(power, 1e-12f))));
        float want = std::pow(10.0f, cut/20);
        gain += (want < gain ? attack : release)*(want-gain);
        return s*gain;
    });
}

void overdrive(Samples &x, float gain, int type)
{
    each(x, [&](float s) {
        float in = std::fabs(s)/32767, sign = s < 0 ? -1.0f : 1.0f, y;
        if (type == 1) y = 1 - std::exp(-4*gain*in);
        else if (type == 2) y = 1 - 1/(10*gain*in + 1);
        else {
            in *= gain;
            y = in > 2.0f/3 ? 1 : in > 1.0f/3 ? (3 - (2-3*in)*(2-3*in))/3 : 2*in;
        }
        return sign*y*32767;
    });
}

// Crossfades the windows of a wavetable so that it has "count" of them.
bool smooth(Samples &x, int count, int size)
{
    if (x.size() < (size_t)size || size < 2) return false;
    int last = std::max(1, std::min((int)(x.size()/size) - 1, count-1));
    float step = (float)last/count, window = 0, fade = 1;
    auto steps = [&]() { int n = 1; float w = window+step; while ((int)w == (int)window) { w += step; ++n; } return n; };
    float fade_step = 1.0f/steps();
    int seen = 0;
    Samples y((size_t)count*size);
    for (size_t i = 0; i < y.size(); ++i) {
        auto at = [&](int w) { size_t k = (size_t)w*(size-1) + i%size; return k < x.size() ? (float)x[k] : 0.0f; };
        y[i] = clip16(fade*at((int)window) + ((int)window == last ? 0 : (1-fade)*at((int)window+1)));
        if (i % (size-1) == 0) {
            window += step; fade -= fade_step;
            if ((int)window != seen) { fade = 1; fade_step = 1.0f/steps(); }
            seen = (int)window;
        }
    }
    x.swap(y);
    return true;
}

// Overlap-add with a search for the best joint. Grain, overlap and search range as in the CE; there the found
// offset is lost (it is compared before it is stored), here it is used.
bool stretch(Samples *x, int channels, double target_d, double grain_d)
{
    size_t length = x[0].size();
    if (!(target_d >= 64) || target_d > (double)kMaxFrames || length < 64) return false;
    size_t target = (size_t)target_d, grain = (size_t)std::clamp(grain_d, 32.0, (double)std::max<size_t>(32, target/4));
    size_t fade = grain/5, range = grain/6, hop = grain-fade, di = std::max<size_t>(1, range/128), dj = std::max<size_t>(1, fade/128);
    Samples in[2], out[2];
    for (int c = 0; c < channels; ++c) {
        in[c] = x[c]; in[c].resize(length + grain + range + di + 1, 0);       // silence behind the end
        out[c].assign(target + grain, 0);
        std::copy_n(in[c].begin(), std::min(grain, in[c].size()), out[c].begin());
    }
    size_t before = 0;
    for (size_t o = hop; o < target; o += hop) {
        size_t base = (size_t)((double)o*length/target), tail = before+hop, best = 0;
        double top = -1e300;
        auto rate = [&](size_t i) {
            double sum = 0, power = 1;
            for (int c = 0; c < channels; ++c) for (size_t j = 0; j < fade; j += dj) {
                double a = in[c][tail+j], b = in[c][base+i+j];
                sum += a*b; power += b*b;
            }
            sum /= std::sqrt(power);
            if (sum > top) { top = sum; best = i; }
        };
        for (size_t i = 0; i <= range; i += di) rate(i);
        for (size_t mid = best, i = mid > di ? mid-di : 0; di > 1 && i <= std::min(range, mid+di); ++i) rate(i);
        before = base+best;
        for (int c = 0; c < channels; ++c) for (size_t j = 0; j < grain; ++j) {
            int16_t fresh = in[c][before+j], &to = out[c][o+j];
            to = j < fade ? (int16_t)((to*(int64_t)(fade-j) + fresh*(int64_t)j)/(int64_t)fade) : fresh;
        }
    }
    for (int c = 0; c < channels; ++c) { out[c].resize(target); x[c].swap(out[c]); }
    return true;
}
} // namespace

const EffectInfo kEffectInfo[kEffects] = {
    {"Normalizer", 1, {{"Level", 0, 100, 1, 100, 1, "%", true}}},
    {"Crop", 0, {}},
    {"Reverse", 0, {}},
    {"Amplifier", 1, {{"Amp", .01f, 5, .01f, 1, 1, "", false}}},
    {"Overdrive", 2, {{"Gain", .01f, 5, .01f, 1, 1, "", false}, {"Type", 0, 2, 1, 0, 1, "", true}}},
    {"Delay", 2, {{"Feedback", .01f, .95f, .01f, .95f, 100, "%", true}, {"Time", 1, 5000, 5, 50, 1, " ms", true}}},
    {"Bitcrusher", 2, {{"Bits", 1, 16, 1, 4, 1, "", true}, {"Rate", 500, 44100, 100, 44100, 1, " Hz", true}}},
    {"Chorus", 2, {{"Length", 128, 4096, 128, 128, 1/44.1f, " ms", true}, {"Voices", 1, 8, 1, 1, 1, "", true}}},
    {"Flanger", 4, {{"Length", 128, 4096, 128, 128, 1/44.1f, " ms", true}, {"Offset", 1, 100, 1, 50, 1, "%", true},
                    {"Depth", 1, 8, 1, 1, 1, "", true}, {"Rate", .1f, 5, .1f, 1, 1, " Hz", false}}},
    {"Equalizer", 9, {kBand("Low", 0), {"Low freq", 10, 200, 1, 80, 1, " Hz", true}, kWidth("Low width"),
                      kBand("Mid", 0), {"Mid freq", 100, 8000, 10, 800, 1, " Hz", true}, kWidth("Mid width"),
                      kBand("High", 0), {"High freq", 8000, 20000, 100, 12000, 1, " Hz", true}, kWidth("High width")}},
    {"Limiter", 3, {{"Threshold", -60, 0, 1, -6, 1, " dB", true}, {"Attack", .3f, 10, .1f, 3, 1, " ms", false},
                    {"Release", 1, 2000, 1, 300, 1, " ms", true}}},
    {"Compressor", 4, {{"Threshold", -60, 0, 1, -12, 1, " dB", true}, {"Ratio", 1, 50, .5f, 4, 1, "", false},
                       {"Attack", .3f, 100, .1f, 10, 1, " ms", false}, {"Release", 1, 2000, 1, 50, 1, " ms", true}}},
    {"WT Smoother", 2, {{"Window Num", 1, 256, 1, 256, 1, "", true}, {"Window Len", 1, 2048, 1, 2048, 1, "", true}}},
    {"Timestretch Beat", 4, {{"Tempo", 40, 800, 1, 0, 1, " BPM", true}, {"Steps", 1, 64, 1, 16, 1, "", true},
                             {"Micro-step", 0, 1, .01f, 0, 1, "", false}, {"Granule", 1, 10, 1, 4, .25f, "", false}}},
    {"Timestretch Note", 2, {{"Length", .1f, 8, .01f, 0, 1, " s", false}, {"Granule", 10, 1000, 1, 100, 1, " ms", true}}},
    {"Fade In", 0, {}},
    {"Fade Out", 0, {}},
};

int param_steps(const Param &p) { return (int)std::ceil((p.hi-p.lo)/p.step - 0.001f); }
float param_at(const Param &p, int position) { return std::clamp(p.lo + position*p.step, p.lo, p.hi); }
int param_position(const Param &p, float value)
{
    return value >= p.hi ? param_steps(p) : std::clamp((int)std::lround((value-p.lo)/p.step), 0, param_steps(p));
}
std::string param_text(const Param &p, float value)
{
    char b[32];
    if (p.whole) snprintf(b, sizeof b, "%d%s", (int)std::lround(value*p.shown), p.unit);
    else snprintf(b, sizeof b, "%.2f%s", value*p.shown, p.unit);
    return b;
}
void default_params(Effect e, float *values, float tempo, double seconds)
{
    const EffectInfo &i = kEffectInfo[e];
    for (int k = 0; k < i.params; ++k) {
        const Param &p = i.param[k];
        values[k] = p.def;
        if (p.def < p.lo && !k) values[k] = std::clamp(e == StretchBeat ? tempo : (float)seconds, p.lo, p.hi);
    }
}

bool process(const Clip &in, size_t from, size_t to, Effect e, const float *v, Result &out, std::string &err)
{
    to = std::min(to, in.frames());
    if (from >= to || e < 0 || e >= kEffects) { err = "Nothing is selected."; return false; }
    const int channels = in.channels == 2 ? 2 : 1;
    Samples x[2];
    for (int c = 0; c < channels; ++c) x[c].assign(in.ch[c].begin()+from, in.ch[c].begin()+to);
    const size_t n = to-from;
    bool ok = true;
    if (e == StretchBeat || e == StretchNote) {
        double beat = e == StretchBeat ? v[1]+v[2] : 0;
        ok = e == StretchBeat ? stretch(x, channels, kRate*beat*60/(v[0]*4), v[3]*n/4/beat)
                              : stretch(x, channels, kRate*v[0], v[1]*kRate/1000);
        if (!ok) err = "The selection is too short to stretch.";
    }
    float amp = v ? v[0] : 1;
    if (e == Normalizer) {                          // one gain for both channels keeps the stereo picture
        int peak = 0;
        for (int c = 0; c < channels; ++c) for (int16_t s : x[c]) peak = std::max(peak, std::abs((int)s));
        amp = peak ? v[0]/100*32767/peak : 1;
    }
    for (int c = 0; ok && c < channels; ++c) {
        Samples &s = x[c];
        switch (e) {
        case Normalizer: case Amplifier: each(s, [&](float a) { return a*amp; }); break;
        case Reverse: std::reverse(s.begin(), s.end()); break;
        case Overdrive: overdrive(s, v[0], (int)v[1]); break;
        case Delay: delay(s, v[0], v[1]); break;
        case Bitcrusher: crush(s, (int)v[0], v[1]); break;
        case Chorus: chorus(s, (int)v[0], (int)v[1]); break;
        case Flanger: flanger(s, (int)v[0], (int)v[1], (int)v[2], v[3]); break;
        case Equalizer: equalize(s, v); break;
        case Limiter: limiter(s, v[0], v[1], v[2]); break;
        case Compressor: compressor(s, v[0], v[1], v[2], v[3]); break;
        case WtSmoother:
            ok = smooth(s, (int)v[0], (int)v[1]);
            if (!ok) err = "The selection is shorter than one window.";
            break;
        case FadeIn: for (size_t i = 0; i < n; ++i) s[i] = (int16_t)(s[i]*((double)i/n)); break;
        case FadeOut: for (size_t i = 0; i < n; ++i) s[i] = (int16_t)(s[i]*(1-(double)i/n)); break;
        default: break;
        }
    }
    if (!ok) return false;
    Result r;
    r.clip.channels = channels;
    r.from = e == Crop ? 0 : from;
    r.to = r.from + x[0].size();
    for (int c = 0; c < channels; ++c) {
        if (e == Crop) { r.clip.ch[c].swap(x[c]); continue; }
        Samples &o = r.clip.ch[c];
        o.reserve(in.frames()-n+x[c].size());
        o.assign(in.ch[c].begin(), in.ch[c].begin()+from);
        o.insert(o.end(), x[c].begin(), x[c].end());
        o.insert(o.end(), in.ch[c].begin()+to, in.ch[c].end());
    }
    out = std::move(r);
    return true;
}

size_t map_frame(Effect e, size_t from, size_t to, const Result &r, size_t frame)
{
    if (e == Crop) return frame <= from ? 0 : std::min(frame, to)-from;
    if (frame <= from) return frame;
    if (frame >= to) return r.to + (frame-to);
    size_t n = to-from, now = r.to-r.from;
    return e == Delay ? frame : from + (size_t)((double)(frame-from)*now/n);
}

bool load_clip(const Project &p, int slot, Clip &out)
{
    out = Clip{};
    std::vector<float> s;
    if (!load_sample_audio(p, slot, s) || s.size() < 2) return false;
    size_t n = s.size()/2;
    for (size_t i = 0; i < n && out.channels == 1; ++i) if (s[2*i] != s[2*i+1]) out.channels = 2;
    for (int c = 0; c < out.channels; ++c) {
        out.ch[c].resize(n);
        for (size_t i = 0; i < n; ++i) out.ch[c][i] = (int16_t)std::lround(s[2*i+c]*32768);
    }
    return true;
}

bool write_wav(const std::wstring &path, const Clip &c)
{
    const uint32_t channels = (uint32_t)c.channels, bytes = (uint32_t)(c.frames()*2*channels);
    if (!bytes) return false;
    uint8_t h[44] = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16};
    auto put = [&](int at, uint32_t v, int n) { for (int i = 0; i < n; ++i) h[at+i] = (uint8_t)(v >> (8*i)); };
    put(4, bytes+36, 4); put(20, 1, 2); put(22, channels, 2); put(24, 44100, 4); put(28, 88200*channels, 4);
    put(32, 2*channels, 2); put(34, 16, 2); memcpy(h+36, "data", 4); put(40, bytes, 4);
    std::vector<int16_t> d(c.frames()*channels);
    for (size_t i = 0; i < c.frames(); ++i) for (uint32_t k = 0; k < channels; ++k) d[i*channels+k] = c.ch[k][i];
    FILE *f = _wfopen(path.c_str(), L"wb");
    if (!f) return false;
    bool ok = fwrite(h, 1, sizeof h, f) == sizeof h && fwrite(d.data(), 2, d.size(), f) == d.size();
    ok = !fclose(f) && ok;
    if (!ok) DeleteFileW(path.c_str());             // our own half-written file
    return ok;
}

std::vector<float> stereo(const Clip &c, size_t from, size_t to)
{
    to = std::min(to, c.frames());
    std::vector<float> out;
    if (from >= to) return out;
    out.resize((to-from)*2);
    for (size_t i = from; i < to; ++i) for (int k = 0; k < 2; ++k)
        out[(i-from)*2+k] = c.ch[c.channels == 2 ? k : 0][i]/32768.0f;
    return out;
}
// core/source/mtSliceDetector.cpp. A block of 2048 frames starts a slice when its energy stands out from the
// 5 blocks before it; then the place is looked for in steps of 128 frames. The arithmetic keeps the 32-bit
// overflow of the CE, so mono samples get the slices the Tracker finds. Different: nothing is read past the end of
// the sample, and a sample too short to look at gets one slice (the CE leaves the old number with empty points).
namespace {
constexpr uint32_t kSliceBlock = 2048, kSliceBack = 5*kSliceBlock, kSliceFine = 128, kSliceRange = 6*kSliceBlock;

uint32_t mean(const uint32_t *v, uint32_t n)
{
    uint64_t sum = 0;
    for (uint32_t i = 0; i < n; ++i) sum += v[i];
    return (uint32_t)(sum/n);
}
float slice_threshold(const uint32_t *v, uint32_t n, uint32_t average)
{
    uint64_t sum = 0;
    for (uint32_t i = 0; i < n; ++i) { uint32_t d = v[i]-average; sum += (uint64_t)(int64_t)(int32_t)(d*d); }
    float k = (float)(-0.00000000015625*(uint32_t)(sum/n) + 1.62951);
    return (k < 1.2f ? 1.2f : k)*(float)average;
}
} // namespace

std::vector<uint16_t> find_slices(const Clip &c)
{
    const uint32_t length = (uint32_t)c.frames();
    if (length <= kSliceBack) return {0};
    auto energy = [&](uint32_t from, uint32_t n) {
        uint64_t sum = 0;
        for (uint32_t i = from; i < from+n; ++i)
            for (int k = 0; k < c.channels; ++k) sum += (uint64_t)((int)c.ch[k][i]*c.ch[k][i]);
        return (uint32_t)(sum/n/(uint32_t)c.channels);
    };
    std::vector<uint16_t> out;
    uint32_t last = 0;
    auto exact = [&](uint32_t at) {
        uint32_t size = kSliceRange;
        if (at < kSliceRange/2) { size -= at; at = 0; }
        else { if (at+kSliceRange/2 > length) size -= length-at; at -= kSliceRange/2; }
        uint32_t v[kSliceRange/kSliceFine], n = std::min(size, length-at)/kSliceFine;
        for (uint32_t i = 0; i < n; ++i) v[i] = energy(at+i*kSliceFine, kSliceFine);
        const float limit = slice_threshold(v, n, mean(v, n));
        for (uint32_t i = 5; i < n; ++i)
            if ((float)v[i] > limit && (out.empty() || at+i*kSliceFine > last+kSliceBack)) return at+(i-5)*kSliceFine;
        return at;
    };
    auto add = [&](uint32_t at) { out.push_back((uint16_t)((float)at*(65535/(float)length))); };

    uint32_t back[5];
    for (uint32_t i = 0; i < 5; ++i) back[i] = energy(i*kSliceBlock, kSliceBlock);
    add((float)back[0] > slice_threshold(back, 5, mean(back, 5)) ? exact(0) : 0);
    back[0] = energy(kSliceBack, std::min(kSliceBlock, length-kSliceBack));
    uint32_t head = 1;
    for (uint32_t at = kSliceBack+kSliceBlock; at+kSliceBlock <= length && out.size() < 48; at += kSliceBlock) {
        const uint32_t now = energy(at, kSliceBlock);
        if ((float)now > slice_threshold(back, 5, mean(back, 5)) && at > last+kSliceBack) { last = exact(at); add(last); }
        back[head] = now; head = (head+1) % 5;
    }
    return out;
}
} // namespace ptv::edit

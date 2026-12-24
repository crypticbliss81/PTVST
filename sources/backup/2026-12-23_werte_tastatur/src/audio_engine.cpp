#include "audio_engine.h"
#include "ce_format.h"
#include "ce_gain.h"
#include "ce_chords.h"
#include "ce_playorder.h"
#include "ce_wavetable_env.h"
#include "project_io.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace ptv {
struct AudioEngine::Data {
    Project project;
    uint64_t serial = 0;
    std::shared_ptr<const std::vector<float>> samples[kInstruments], preview;
    uint64_t preview_serial = 0;
};

AudioEngine::AudioEngine() { WavetableEnvelopes::get(); }
AudioEngine::~AudioEngine() = default;

void AudioEngine::prepare(double rate)
{
    if (!std::isfinite(rate) || rate < 8000 || rate > 384000) rate = 44100;
    delay_.assign((size_t)(rate * 2.0) + 1, Stereo{});
    reverb_.assign((size_t)(rate * 0.15) + 1, Stereo{});
    delay_pos_ = reverb_pos_ = 0;
    for (Voice &v : voices_) v = Voice{};
    running_ = false;
}

void AudioEngine::publish(const Project &project)
{
    std::lock_guard<std::mutex> guard(publish_lock_);
    auto next = std::make_unique<Data>();
    next->serial = ++publish_serial_;
    next->project = project;
    for (int i = 0; i < kInstruments; ++i) {
        const Instrument &in = project.instrument[i];
        if (!in.active) continue;
        if (owner_) {
            const Instrument &old = owner_->project.instrument[i];
            if (old.active && project.folder == owner_->project.folder &&
                in.source_path == old.source_path && in.sample == old.sample) {
                next->samples[i] = owner_->samples[i];
                continue;
            }
        }
        auto sample = std::make_shared<std::vector<float>>();
        if (load_sample_audio(project, i, *sample)) next->samples[i] = sample;
    }
    if (owner_) { next->preview = owner_->preview; next->preview_serial = owner_->preview_serial; }
    swap(std::move(next));
}

void AudioEngine::preview(std::shared_ptr<const std::vector<float>> audio)
{
    std::lock_guard<std::mutex> guard(publish_lock_);
    auto next = owner_ ? std::make_unique<Data>(*owner_) : std::make_unique<Data>();
    next->preview = std::move(audio);
    ++next->preview_serial;
    swap(std::move(next));
}

void AudioEngine::swap(std::unique_ptr<Data> next)
{
    // Sequential consistency pairs the reader count with the pointer exchange.
    // Old snapshots are reclaimed only by this non-audio thread.
    current_.exchange(next.get());
    if (owner_) retired_.push_back(std::move(owner_));
    owner_ = std::move(next);
    if (readers_.load() == 0) retired_.clear();
}

void AudioEngine::begin()
{
    readers_.fetch_add(1);
    block_ = current_.load();
}
void AudioEngine::end()
{
    block_ = nullptr;
    readers_.fetch_sub(1);
}

unsigned AudioEngine::random()
{
    random_ ^= random_ << 13; random_ ^= random_ >> 17; random_ ^= random_ << 5;
    return random_;
}

// Start, end and loop of the plain play modes. The performance effects move start and end; a loop keeps its
// length and is pushed along (CE: changePositionPerformanceMode). False when nothing is left to play.
bool AudioEngine::place(Voice &v, const Instrument &in, double last)
{
    int s = in.start, e = in.end;
    if (e <= s) e = 65535;
    int a = std::clamp((int)in.loop1, s, e), b = std::clamp((int)in.loop2, a, e);
    if (b <= a) { a = s; b = e; }
    if (v.mode <= 3 && (v.perf_start || v.perf_end)) {
        const int size = b-a;
        s = std::clamp(s + v.perf_start*65535/100, 0, 65535);
        e = std::clamp(e + v.perf_end*65535/100, 0, 65535);
        if (v.mode) {
            if (e > b) {
                if (s > a) {
                    if (s+1+size > e) { b = e-1; a = b-size; s = a-1; }
                    else { a = s+1; b = a+size; }
                }
            } else if (s > a) { s = a-1; e = b+1; }
            else if (e-1-size < s) { a = s+1; b = s+size; e = b+1; }
            else { b = e-1; a = b-size; }
            s = std::clamp(s, 0, 65535); e = std::clamp(e, 0, 65535);
            a = std::clamp(a, s, e); b = std::clamp(b, a, e);
        }
        if (e <= s || (v.mode && b <= a)) return false;
    }
    v.start = last*s/65535; v.end = last*e/65535; v.loop1 = last*a/65535; v.loop2 = last*b/65535;
    return true;
}

// Sample position, end and direction on a sounding note
void AudioEngine::apply_position(Voice &v, const Perf &pf)
{
    if (!v.active || v.slot < 0 || !block_ || block_->samples[v.slot].get() != v.sample_id) return;
    if (pf.reverse != v.perf_reverse) { v.perf_reverse = pf.reverse; v.direction = -v.direction; }
    if (pf.start == v.perf_start && pf.end == v.perf_end) return;
    v.perf_start = pf.start; v.perf_end = pf.end;
    const Instrument &in = block_->project.instrument[v.slot];
    double last = (double)(block_->samples[v.slot]->size()/2 - 1);
    if (v.mode <= 3) { if (!place(v, in, last)) v.active = false; }
    else if (v.mode == 6) v.table_window = std::clamp((int)in.wavetable_window + pf.start*v.table_count/100, 0, v.table_count-1);
    else if (v.mode == 7) {
        v.grain_position = std::clamp(in.grain_position + pf.start*65535/100, 0, 65535);
        update_grain(v, last);
    }
}

void AudioEngine::start(Voice &v, int slot, int note, float velocity, int key_id, double rate, const Perf *pf, const Live &live)
{
    v = Voice{};
    if (!block_ || slot < 0 || slot >= kInstruments || !block_->samples[slot]) return;
    const auto &s = *block_->samples[slot];
    if (s.size() < 4 || !(rate > 0)) return;
    Instrument plain;
    const bool raw = live.from >= 0;
    if (raw) {                               // CE startNoteWithoutInstrument: only pitch and volume
        plain.volume = block_->project.instrument[slot].volume;
        if (!plain.volume) plain.volume = 50;
        plain.panning = 50; plain.bit_depth = 16; plain.end = 65535;
    }
    const Instrument &in = raw ? plain : block_->project.instrument[slot];
    double last = (double)(s.size()/2 - 1);
    v.raw = raw;
    v.active = true; v.slot = slot; v.note = note; v.key_id = key_id;
    v.sample_id = &s; v.mode = in.play_mode;
    if (pf) { v.perf_start = pf->start; v.perf_end = pf->end; }
    if (!place(v, in, last) && v.mode <= 3) { v.active = false; return; }
    if (raw) {
        v.start = std::min(last, (double)live.from);
        v.end = std::clamp((double)live.to, v.start, last);
        if (v.end <= v.start) { v.active = false; return; }
    }
    v.direction = v.mode == 2 ? -1 : 1;
    v.pos = v.direction < 0 ? v.end : v.start;
    v.speed = 44100.0 / rate * std::pow(2.0, (note - ce::kOriginalNote + in.tune + in.fine_tune / 100.0) / 12.0);
    if ((v.mode == 4 || v.mode == 5) && in.slices > 0) {
        int count = std::min(48, (int)in.slices);
        int slice = v.mode == 5 ? std::clamp(note - 24, 0, count - 1)
                                : std::clamp((int)in.selected_slice, 0, count - 1);
        v.start = last * in.slice_points[slice] / 65535.0;
        v.end = !in.slice_play_through && !(live.through && v.mode == 5) && slice + 1 < count
              ? last * in.slice_points[slice + 1] / 65535.0 : last;
        if (v.end <= v.start) { v.active = false; return; }
        v.pos = v.start;
        if (v.mode == 5)
            v.speed = 44100.0 / rate * std::pow(2.0, (in.tune + in.fine_tune / 100.0) / 12.0);
    }
    if (v.mode == 6) {
        int size = in.wavetable_size;
        if (size < 32 || size > 2048 || (size & (size - 1)) || size > (int)(s.size()/2)) {
            v.active = false; return;
        }
        v.table_size = size; v.table_count = (int)(s.size()/2) / size;
        v.table_window = (int)std::min((uint32_t)(v.table_count - 1), in.wavetable_window);
        v.table_window = std::clamp(v.table_window + v.perf_start*v.table_count/100, 0, v.table_count-1);
        // Wavetables have a pitch of their own: A4 (57) is 440 Hz, C4 (48) is middle C.
        v.table_increment = size * 261.625565 / rate *
            std::pow(2.0, (note - 48 + in.tune + in.fine_tune / 100.0) / 12.0);
    }
    if (v.mode == 7) {
        v.grain_length = in.grain_length;
        v.grain_position = std::clamp(in.grain_position + v.perf_start*65535/100, 0, 65535);
        for (int i = 3; i < 5; ++i) { v.envelopes[i] = in.envelope[i]; v.lfos[i] = in.lfo[i]; }
        update_grain(v, last);
        v.grain_shape = in.grain_shape; v.grain_type = in.grain_type;
        v.direction = in.grain_type == 1 ? -1 : 1;
        v.pos = v.direction < 0 ? v.end : v.start;
    }
    if (pf && pf->reverse) {
        v.perf_reverse = true; v.direction = -v.direction;
        v.pos = v.direction < 0 ? v.end : v.start;
    }
    v.base_speed = v.speed;
    v.fine = in.fine_tune;
    float gain = ampLogValues[std::min(100, (int)in.volume)] * velocity;
    float pan = std::clamp(in.panning / 100.0f, 0.0f, 1.0f);
    v.gain = gain; v.pan = pan;
    v.left = gain * std::min(1.0f, 2 * (1 - pan));
    v.right = gain * std::min(1.0f, 2 * pan);
    // Short ramps prevent discontinuities at note boundaries.
    v.attack = (float)std::min(1.0, 1.0/(rate * 0.001));
    v.release = (float)std::min(1.0, 1.0/(rate * 0.005));
    v.drive = in.overdrive / 100.0f;
    v.delay_send = std::clamp(in.delay_send / 100.0f, 0.0f, 1.0f);
    v.reverb_send = std::clamp(in.reverb_send / 100.0f, 0.0f, 1.0f);
    v.drive_target = v.drive; v.delay_target = v.delay_send; v.reverb_target = v.reverb_send;
    v.source_drive = in.overdrive; v.source_bits = in.bit_depth;
    v.source_delay = in.delay_send; v.source_reverb = in.reverb_send;
    for (int i = 0; i < 6; ++i) { v.envelopes[i] = in.envelope[i]; v.lfos[i] = in.lfo[i]; }
    v.dt = 1.0 / rate;
    if (v.envelopes[0].enable && v.envelopes[0].loop == 0)
        v.release = (float)std::min(1.0, 1.0 / (rate * std::max(0.005, v.envelopes[0].release / 1000.0)));
    v.bits = std::clamp((int)in.bit_depth, 4, 16);
    update_filter(v, in, rate);
}

static float filter_value(double cutoff, double rate)
{
    double hz = 20.0 * std::pow(1000.0, cutoff);
    return (float)std::tan(3.14159265359 * std::min(hz, rate * 0.45) / rate);
}

// CE strInstrument::isEnvEnabled: slot 3 has one bit for wavetable position and one for grain length.
bool AudioEngine::envelope_on(const Voice &v, int index)
{
    uint8_t on = v.envelopes[index].enable;
    return index == 3 ? (on & (v.mode == 7 ? 2 : 1)) != 0 : on != 0;
}

// An LFO has its own amount (CE calcLfoBasedEnvelope).
float AudioEngine::amount(const Voice &v, int index)
{
    float a = is_lfo(v, index) ? v.lfos[index].amount : v.envelopes[index].amount;
    return std::isfinite(a) ? std::clamp(a, -1.0f, 1.0f) : index ? 0.0f : 1.0f;
}

// What the CE adds to a parameter: envelopes go one way, LFOs swing around the set value.
float AudioEngine::offset(const Voice &v, int index) const
{
    float m = modulation(v, index);
    return (is_lfo(v, index) ? 2*m-1 : m) * amount(v, index);
}

// Grain zone from length (sample frames) and position, both with their modulation.
void AudioEngine::update_grain(Voice &v, double last)
{
    double length = v.grain_length, position = v.grain_position;
    if (envelope_on(v, 3)) {
        double longest = std::clamp(last+1, 44.0, 44100.0);
        length = std::clamp(length + offset(v, 3)*(longest-44), 44.0, longest);
    }
    if (envelope_on(v, 4)) position = std::clamp(position + offset(v, 4)*65535.0, 0.0, 65535.0);
    double span = std::min(last, std::max(4.0, length));
    v.start = std::clamp(last*position/65535.0 - span/2, 0.0, std::max(0.0, last-span));
    v.end = std::min(last, v.start + span);
    v.loop1 = v.start; v.loop2 = v.end;
}

// Modulation that needs pow/tan runs every 32 samples.
void AudioEngine::update_control(Voice &v) const
{
    const Perf *pf = v.perf;
    const bool perf_filter = pf && pf->filter;
    const bool swing = envelope_on(v, 2) && v.envelopes[2].loop >= 1 && v.envelopes[2].loop <= 3;
    if (perf_filter || (v.filter > 0 && swing)) {
        float cutoff = perf_filter ? std::clamp(v.cutoff + pf->cutoff, 0.0f, 1.0f) : v.cutoff;
        v.mod_filter = filter_value(std::clamp(cutoff + (swing ? offset(v, 2) : 0), 0.0f, 1.0f), 1/v.dt);
    }
    v.fine_ratio = 1;
    if (envelope_on(v, 5)) {
        double fine = std::clamp(v.fine + offset(v, 5)*100.0, -100.0, 100.0);
        v.fine_ratio = std::pow(2.0, (fine-v.fine)/1200.0);
    }
    if (!pf) return;
    if (pf->tune) {               // CE: instrument tune and effect together stay within two octaves
        int tune = block_->project.instrument[v.slot].tune;
        v.fine_ratio *= std::pow(2.0, (std::clamp(tune+pf->tune, -24, 24)-tune)/12.0);
    }
    v.perf_gain_to = 1; v.perf_pan_to = pf->pan;
    if (pf->volume) {             // the effect moves the volume value (0-100), not the gain
        float gain = std::max(v.left, v.right);
        int at = std::min(100, (int)(std::lower_bound(ampLogValues, ampLogValues+101, gain*0.9999f)-ampLogValues));
        if (at > 0) v.perf_gain_to = ampLogValues[std::clamp(at+pf->volume, 0, 100)]/ampLogValues[at];
    }
    if (v.age == 0) { v.perf_gain = v.perf_gain_to; v.perf_pan = v.perf_pan_to; }
}

// Performance effects of the armed tracks, once per block.
void AudioEngine::update_perf()
{
    for (Perf &x : perf_) x = Perf{};
    pattern_length_ = 0;
    if (!block_) return;
    const Project &p = block_->project;
    for (const PerfSlot &s : p.perf)          // acts on every track, armed or not
        if (s.fx == kPerfPatternLength && s.row && s.row < 4 && s.value[s.row] > 0) pattern_length_ = 1 << (std::min<int>(s.value[s.row], 8)-1);
    for (int t = 0; t < p.trackCount && t < kMaxTracks; ++t) {
        if (!(p.perf_tracks & (1u << t))) continue;
        Perf &x = perf_[t];
        for (const PerfSlot &s : p.perf) {
            if (!s.row || s.row > 3) continue;
            int n = s.value[s.row];
            switch (n ? s.fx : (uint8_t)kPerfNone) {
            case kPerfVolume: x.volume = n; break;
            case kPerfPanning: x.pan = n/100.0f; break;
            case kPerfTune: x.tune = n; break;
            case kPerfLowPass: case kPerfHighPass: case kPerfBandPass:
                x.filter = s.fx-kPerfLowPass+1; x.cutoff = n/100.0f; break;
            case kPerfDelay: x.delay = n/100.0f; break;
            case kPerfReverb: x.reverb = n/100.0f; break;
            case kPerfBitDepth: x.bits = n; break;
            case kPerfOverdrive: x.drive = n/100.0f; break;
            case kPerfVolumeLfo: x.lfo[0] = n; break;
            case kPerfPanningLfo: x.lfo[1] = n; break;
            case kPerfFinetuneLfo: x.lfo[5] = n; break;
            case kPerfFilterLfo: x.lfo[2] = n; break;
            case kPerfTableLfo: x.lfo[3] = x.lfo[4] = n; break;
            case kPerfPosition: x.start = n; break;
            case kPerfEnd: x.end = n; break;
            case kPerfDirection: x.reverse = true; break;
            case kPerfRepeat: x.repeat = std::clamp(n, 0, 15); break;
            case kPerfPlayMode: x.play_mode = std::clamp(n, 0, 2+kPlayOrders); break;
            default: break;
            }
        }
    }
}

void AudioEngine::update_filter(Voice &v, const Instrument &in, double rate)
{
    v.source_filter_enabled = in.filter_enable;
    v.source_filter_type = in.filter_type;
    v.source_cutoff = in.cutoff;
    v.source_resonance = in.resonance;
    v.cutoff = std::isfinite(in.cutoff) ? std::clamp(in.cutoff, 0.0f, 1.0f) : 1;
    v.filter_type = in.filter_type;
    v.filter = 0;
    if (in.filter_enable) {
        // State-variable filter with low-, high- and band-pass outputs.
        v.filter = filter_value(v.cutoff, rate);
        float resonance = std::isfinite(in.resonance) ? std::clamp(in.resonance, 0.0f, 4.3f) : 0;
        v.damping = 2.0f / (1 + 2 * resonance);
    } else for (int c = 0; c < 2; ++c) v.fl[c] = v.fb[c] = 0;
}

float AudioEngine::modulation(const Voice &v, int index) const
{
    const Envelope &e = v.envelopes[index];
    if (!envelope_on(v, index)) return 1;
    const Lfo &lf = v.lfos[index];
    if (is_lfo(v, index)) {
        // Periods in steps (CE tempoSyncRatesOthers). The amp list is the same from 24 steps on.
        static constexpr double periods[] = {
            128,96,64,48,32,24,16,12,8,6,4,3,2,1.5,1,.75,.5,.375,1.0/3,.25,
            .1875,1.0/6,.125,1.0/12,1.0/16,1.0/24,1.0/32,1.0/48,1.0/64
        };
        int rate = lf.speed + (v.perf ? v.perf->lfo[index] : 0);
        int speed = index ? std::clamp(rate, 0, 28) : 5 + std::clamp(rate, 0, 23);
        double phase = v.beats*4 / periods[speed];
        double cycle = std::floor(phase), f = phase-cycle;
        if (e.loop == 3) return WavetableEnvelopes::get().eval((float)f, lf.shape, lf.bend);
        switch (lf.shape) {
        case 0: return (float)(1-f);
        case 1: return (float)f;
        case 2: return (float)(1-std::abs(2*f-1));
        case 3: return f < .5 ? 1.0f : 0.0f;
        default: {
            // Repeatable sample-and-hold per cycle.
            unsigned x = (unsigned)std::fmod(cycle, 4294967295.0) + 1u;
            x ^= x << 13; x ^= x >> 17; x ^= x << 5;
            return (x & 65535u) / 65535.0f;
        }
        }
    }
    if (e.loop == 2) {
        // Wavetable envelope: "decay" is its duration, Lfo::sustain the freeze point in % (0 = one-shot).
        const auto &bank = WavetableEnvelopes::get();
        double duration = e.decay ? e.decay/1000.0 : 1.0, freeze = std::min(100, (int)lf.sustain)*0.01;
        if (!lf.sustain) return v.age >= duration ? 0 : bank.eval((float)(v.age/duration), lf.shape, lf.bend);
        double p = std::min((v.release_age >= 0 ? v.release_age : v.age)/duration, freeze);
        if (v.release_age < 0) return bank.eval((float)p, lf.shape, lf.bend);
        double rel = (v.age-v.release_age) / (e.release ? e.release/1000.0 : 0.05);
        if (rel >= 1) return 0;
        return bank.eval((float)(p + rel*(1-p)), lf.shape, lf.bend) * (float)(1-rel);
    }
    double ms = (v.release_age >= 0 ? v.release_age : v.age) * 1000.0;
    if (ms < e.delay) return 0;
    ms -= e.delay;
    if (ms < e.attack && e.attack) return (float)(ms/e.attack);
    ms -= e.attack;
    if (ms < e.hold) return 1;
    ms -= e.hold;
    float sustain = std::isfinite(e.sustain) ? std::clamp(e.sustain, 0.0f, 1.0f) : 1;
    if (ms < e.decay && e.decay) return 1 - (1-sustain)*(float)(ms/e.decay);
    return sustain;
}

void AudioEngine::render_voice(Voice &v, float &l, float &r, double tempo)
{
    if (!v.active || !block_ || v.slot < 0) return;
    const auto &ptr = block_->samples[v.slot];
    if (!ptr || ptr.get() != v.sample_id) { v.active = false; return; }
    const auto &s = *ptr;
    size_t frames = s.size()/2;
    if (v.releasing && v.release_age < 0) v.release_age = v.age;
    if ((v.control++ & 31) == 0) update_control(v);
    double read_pos = v.pos;
    if (v.mode == 6) {
        int window = v.table_window;
        if (envelope_on(v, 3) && v.table_count > 1) {
            window += (int)std::round(offset(v, 3)*(v.table_count-1));
            window = std::clamp(window, 0, v.table_count-1);
        }
        read_pos = window*v.table_size + v.table_phase;
    }
    if (read_pos < 0 || read_pos > (double)(frames-1)) { v.active = false; return; }
    size_t a = (size_t)read_pos, b = std::min(a+1, frames-1);
    if (v.mode == 6 && (int)(a % v.table_size) == v.table_size-1) b = a - (a % v.table_size);
    float f = (float)(read_pos-a);
    float x[2] = {s[2*a]*(1-f)+s[2*b]*f, s[2*a+1]*(1-f)+s[2*b+1]*f};
    float smooth = (float)std::min(1.0, v.dt * 200.0);
    static const Perf no_perf;
    const Perf &pf = v.perf ? *v.perf : no_perf;
    v.drive += smooth * (std::clamp(v.drive_target+pf.drive, 0.0f, 1.0f) - v.drive);
    v.delay_send += smooth * (std::clamp(v.delay_target+pf.delay, 0.0f, 1.0f) - v.delay_send);
    v.reverb_send += smooth * (std::clamp(v.reverb_target+pf.reverb, 0.0f, 1.0f) - v.reverb_send);
    v.perf_gain += smooth * (v.perf_gain_to - v.perf_gain);
    v.perf_pan += smooth * (v.perf_pan_to - v.perf_pan);
    const int bits = std::clamp(v.bits+pf.bits, 4, 16), filter_type = pf.filter ? pf.filter-1 : v.filter_type;
    float filter = pf.filter ? v.mod_filter : v.filter;
    if (filter > 0 && envelope_on(v, 2)) {
        if (v.envelopes[2].loop >= 1 && v.envelopes[2].loop <= 3) filter = v.mod_filter;
        else filter = std::clamp(filter * (1 + (2*modulation(v, 2)-1)*amount(v, 2)), 0.00001f, 10.0f);
    }
    for (int c = 0; c < 2; ++c) {
        if (v.drive > 0) x[c] = std::tanh(x[c] * (1 + 8*v.drive)) / std::tanh(1 + 8*v.drive);
        if (bits < 16) {
            float scale = (float)(1 << (bits-1));
            x[c] = std::round(x[c]*scale)/scale;
        }
        if (filter > 0) {
            float band = (v.fl[c] + filter*(x[c]-v.fb[c])) / (1+filter*(filter+v.damping));
            float low = v.fb[c] + filter*band;
            v.fl[c] = 2*band-v.fl[c]; v.fb[c] = 2*low-v.fb[c];
            float high = x[c]-v.damping*band-low;
            x[c] = filter_type == 1 ? high : filter_type == 2 ? band : low;
        } else v.fl[c] = v.fb[c] = 0;
    }
    // A wavetable amp envelope runs to its own end: the release, or the full length without a freeze point.
    bool amp_table = envelope_on(v, 0) && v.envelopes[0].loop == 2;
    if (amp_table) {
        const Envelope &e = v.envelopes[0];
        bool done = v.lfos[0].sustain ? v.release_age >= 0 && v.age-v.release_age >= (e.release ? e.release/1000.0 : 0.05)
                                      : v.age >= (e.decay ? e.decay/1000.0 : 1.0);
        if (done) { v.active = false; return; }
    }
    if (v.releasing && (!amp_table || v.cut)) {
        v.env -= v.release;
        if (v.env <= 0) { v.active = false; return; }
    } else v.env = std::min(1.0f, v.env + v.attack);
    float amp = 1, left = v.left*v.perf_gain, right = v.right*v.perf_gain, base_pan = v.pan;
    if (std::abs(v.perf_pan) > 1e-4f) {
        float gain = std::max(left, right);
        base_pan = std::clamp(v.pan+v.perf_pan, 0.0f, 1.0f);
        left = gain*std::min(1.0f, 2*(1-base_pan)); right = gain*std::min(1.0f, 2*base_pan);
    }
    if (envelope_on(v, 0)) {
        float depth = amount(v, 0), m = modulation(v, 0);
        amp = std::clamp(amp_table ? depth*m : 1-depth + depth*m, 0.0f, 2.0f);
    }
    if (envelope_on(v, 1)) {
        bool adsr = v.envelopes[1].loop < 1 || v.envelopes[1].loop > 3;
        float shift = adsr ? (2*modulation(v, 1)-1)*amount(v, 1)*0.5f : offset(v, 1);
        float pan = std::clamp(base_pan + shift, 0.0f, 1.0f);
        float gain = std::max(left, right);
        left = gain*std::min(1.0f, 2*(1-pan)); right = gain*std::min(1.0f, 2*pan);
    }
    if (v.mode == 7 && v.end > v.start) {
        float phase = (float)std::clamp((v.pos-v.start)/(v.end-v.start), 0.0, 1.0);
        if (v.grain_shape == 1) amp *= 1 - std::abs(2*phase-1);
        else if (v.grain_shape == 2) amp *= std::sin(3.14159265f*phase);
    }
    l += x[0]*left*v.env*amp; r += x[1]*right*v.env*amp;
    v.age += v.dt; v.beats += v.dt*tempo/60;
    if (v.mode == 6) {
        v.table_phase = std::fmod(v.table_phase + v.table_increment*v.fine_ratio, (double)v.table_size);
        return;
    }
    double speed = v.speed;
    if (v.glide_duration > 0 && v.step_age < v.glide_duration)
        speed = v.glide_from + (speed-v.glide_from)*v.step_age/v.glide_duration;
    if (v.slide_duration > 0)
        speed *= 1 + (v.slide_ratio-1)*std::min(1.0, v.slide_time/v.slide_duration);
    if (v.arp_period > 0) {
        v.arp_clock += v.dt;
        if (v.arp_clock >= v.arp_period) {
            v.arp_clock = std::fmod(v.arp_clock, v.arp_period);
            int p = v.arp_pos;
            if (v.arp_mode == 2) {
                random_ ^= random_ << 13; random_ ^= random_ >> 17; random_ ^= random_ << 5;
                p = (p + (int)(random_ % 12)) % 12;
            }
            int direction = v.arp_mode == 1 ? -1 : 1;
            for (int k = 0; k < 12 && !(v.arp_mask & (1u << p)); ++k) p = (p+direction+12)%12;
            v.arp_ratio = std::pow(2.0, p/12.0);
            v.arp_pos = (p+direction+12)%12;
        }
        speed *= v.arp_ratio;
    }
    v.pos += v.direction*speed*v.roll_pitch*v.fine_ratio;
    if (v.mode == 7) {
        double span = v.end-v.start;
        if (span <= 0) { v.active = false; return; }
        // Modulated length and position take effect from one grain to the next.
        bool moving = envelope_on(v, 3) || envelope_on(v, 4), wrap = v.pos > v.end || v.pos < v.start;
        if (v.grain_type == 2) {
            double phase = v.direction > 0 ? v.pos-v.start : 2*span-(v.pos-v.start);
            phase = std::fmod(phase, 2*span);
            if (phase < 0) phase += 2*span;
            v.pos = phase < span ? v.start+phase : v.end-(phase-span);
            v.direction = phase < span ? 1 : -1;
            if (moving && wrap) {
                double from_edge = v.direction > 0 ? v.pos-v.start : v.end-v.pos;
                update_grain(v, (double)(frames-1));
                from_edge = std::min(from_edge, v.end-v.start);
                v.pos = v.direction > 0 ? v.start+from_edge : v.end-from_edge;
            }
        } else if (wrap) {
            bool over = v.pos > v.end;
            double rest = std::fmod(over ? v.pos-v.end : v.start-v.pos, span);
            if (moving) { update_grain(v, (double)(frames-1)); rest = std::min(rest, v.end-v.start); }
            v.pos = over ? v.start+rest : v.end-rest;
        }
        return;
    }
    // Forward and backward loops also run the other way (reverse FX, sample playback).
    const bool loops = v.mode == 1 || v.mode == 2;
    if (loops && v.direction > 0 && v.pos >= v.loop2) {
        v.pos = v.loop1 + std::fmod(v.pos-v.loop1, v.loop2-v.loop1);
    } else if (loops && v.direction < 0 && v.pos <= v.loop1) {
        double d = std::fmod(v.loop1-v.pos, v.loop2-v.loop1);
        v.pos = v.loop2-d;
    } else if (v.mode == 3 && (v.pos >= v.loop2 || v.pos < v.loop1)) {
        double span = v.loop2-v.loop1;
        double phase = std::fmod(v.pos-v.loop1, 2*span);
        if (phase < 0) phase += 2*span;
        v.pos = phase <= span ? v.loop1+phase : v.loop2-(phase-span);
        v.direction = phase < span ? 1 : -1;
    } else if (v.pos > v.end || v.pos < v.start) v.active = false;
}

void AudioEngine::key(int slot, int pitch, bool on, int id, double rate, float velocity, const Live &live)
{
    if (on) {
        Voice *target = nullptr;
        for (int i = 8; i < 24; ++i) {
            Voice &v = voices_[i];
            if (v.active && v.key_id == id) { target = &v; break; }
            if (!v.active && !target) target = &v;
        }
        if (!target) { target = &voices_[8 + next_live_ % 16]; ++next_live_; }
        start(*target, slot, pitch-12, velocity, id, rate, nullptr, live);
    } else {
        for (int i = 8; i < 24; ++i)
            if (id < 0 || voices_[i].key_id == id) { voices_[i].releasing = true; voices_[i].cut = id < 0; }
    }
}

static const Pattern kBlankPattern;
static const Pattern &pattern_number(const Project &p, int n)
{
    auto it = p.patterns.find(n);
    return n == p.pattern ? p.pat : it == p.patterns.end() ? kBlankPattern : it->second;
}

SongPlace AudioEngine::place(long long step, int song) const
{
    SongPlace at;
    if (!block_) return at;
    const Project &p = block_->project;
    const int n = (int)p.song.size();
    auto wrap = [](long long x, long long length) { return ((x % length) + length) % length; };
    if (!song || !n) {
        at.row = wrap(step, std::max(1, p.pat.length()));
        return at;
    }
    if (song > 1) {
        at.slot = std::min(song-2, n-1);
        for (int i = 0; i < at.slot; ++i) step -= pattern_number(p, p.song[i]).length();
        at.row = wrap(step, pattern_number(p, p.song[at.slot]).length());
        return at;
    }
    long long total = 0;
    for (int i : p.song) total += pattern_number(p, i).length();
    at.row = wrap(step, total);
    for (at.slot = 0; at.slot < n-1; ++at.slot) {
        int length = pattern_number(p, p.song[at.slot]).length();
        if (at.row < length) break;
        at.row -= length;
    }
    return at;
}

uint64_t AudioEngine::serial() const { return block_ ? block_->serial : 0; }

long long AudioEngine::step_of(SongPlace at) const
{
    if (!block_ || block_->project.song.empty()) return 0;
    const Project &p = block_->project;
    at.slot = std::clamp(at.slot, 0, (int)p.song.size()-1);
    long long step = at.row % pattern_number(p, p.song[at.slot]).length();
    for (int i = 0; i < at.slot; ++i) step += pattern_number(p, p.song[i]).length();
    return step;
}

void AudioEngine::shift(long long steps)
{
    last_step_ += steps;
    for (Repeat &x : repeats_) x.at += (double)steps;
    for (Late &x : late_) x.at += (double)steps;
    for (MidiTrack &m : midi_tracks_) { if (m.gate >= 0) m.gate += (double)steps; m.next += (double)steps; }
}

const Pattern *AudioEngine::pattern_at(long long &row, int song) const
{
    if (!block_) return nullptr;
    const Project &p = block_->project;
    if (song && !p.song.empty()) {
        SongPlace at = place(row, song);
        row = pattern_length_ ? at.row % pattern_length_ : at.row;   // the song keeps its place, the pattern repeats its beginning
        return &pattern_number(p, p.song[at.slot]);
    }
    int length = pattern_length_ ? pattern_length_ : std::max(1, p.pat.length());
    row = ((row % length) + length) % length;
    return &p.pat;
}
int AudioEngine::display_row(long long step, int song) const
{
    const Pattern *pat = pattern_at(step, song);
    return pat ? (int)(step % std::max(1, pat->length())) : -1;
}

// The step a track plays at a pattern row, with pattern length and play mode. roll: a value like that of FX_ROLL.
int AudioEngine::track_row(int track, long long row, int length, int &roll)
{
    if (pattern_length_) length = pattern_length_;
    const int r = (int)(((row % length) + length) % length), mode = perf_[track].play_mode;
    if (mode == 1) return length-1-r;
    if (mode == 2) return (int)(random() % (unsigned)length);
    if (mode < 3) return r;
    const int entry = kPlayOrder[std::min(mode-3, kPlayOrders-1)][r % kPlayOrderSteps], step = entry & 255, kind = entry >> 8;
    if (kind) {
        static constexpr int chance[] = {30, 60, 100}, rolls[] = {4, 4+9, 2+9, 1, 1+9};   // period + 9 * type (1 = falling)
        if ((int)(random() % 100) < chance[(kind-1) % 3]) roll = rolls[(kind-1) / 3];
    }
    return step ? (step-1) % length : 0;
}

void AudioEngine::step(long long row, int song, double rate, double &tempo)
{
    long long local = row;
    const Pattern *pat = pattern_at(local, song);
    if (!pat) return;
    off_ = song && only_track.load() < 0 ? block_->project.off_at(place(row, song).slot) : 0;
    int rows[8]{}, rolls[8]{};
    for (int t = 0; t < block_->project.trackCount; ++t) {     // the tempo first: it already counts for this step
        const Track &track = pat->track[t];
        int none = 0, at = 0;
        if (t < 8) at = rows[t] = track_row(t, local, track.length+1, rolls[t]);
        else if (perf_[t].play_mode < 2) at = track_row(t, local, track.length+1, none);
        else continue;
        if (!tempo_on_ || (off_ & (1u << t))) continue;
        const double set = ce::tempo_effect(track.step[at]);
        if (set < 0) stop_after_ = true;
        if (set > 0) tempo = fx_tempo_ = set;
    }
    for (int t = 0; t < 8 && t < block_->project.trackCount; ++t) {
        if (off_ & (1u << t)) {                // also ends what still sounds from the entry before
            voices_[t].active = false; voices_[t].roll_period = 0;
            repeats_[t].has = late_[t].has = false;
            continue;
        }
        const Step &s = pat->track[t].step[rows[t]];
        late_[t].has = false;
        if (const double delay = ce::micromove_delay(s); delay > 0) {
            late_[t] = {true, (double)row + delay, s, rolls[t]};
            voices_[t].roll_period = 0;
            continue;
        }
        play_step(t, s, rolls[t], false, rate, tempo);
        if (s.note >= 0 && repeats_[t].has) { repeats_[t].at = (double)row; repeats_[t].count = 0; }
    }
}

// repeated: a note of the step repeater, chance and random values are settled already
void AudioEngine::play_step(int t, const Step &s, int roll, bool repeated, double rate, double tempo)
{
    const Project &p = block_->project;
    Voice &v = voices_[t];
    if (s.noteOff()) repeats_[t].has = false;
    v.roll_period = 0;
    if (s.noteOff()) {
        if (s.note == kNoteOffCut) v.active = false;
        else v.releasing = true;
    }
    bool play = true;
    if (!repeated) for (const Fx &fx : s.fx) if (fx.type == ce::FX_CHANCE && fx.value <= 100) {
        random_ ^= random_ << 13; random_ ^= random_ >> 17; random_ ^= random_ << 5;
        if (random_ % 100 >= fx.value) play = false;
    }
    int note = s.note, instrument = s.instrument;
    if (note >= 0 && !repeated) note = std::clamp(note + p.transpose, 0, 120);
    if (!repeated) for (const Fx &fx : s.fx) {
        random_ ^= random_ << 13; random_ ^= random_ >> 17; random_ ^= random_ << 5;
        if (fx.type == ce::FX_RANDOM_NOTE && note >= 0) {
            int range = std::min(120, (int)fx.value);
            note = std::clamp(note + (int)(random_ % (2*range+1)) - range, 0, 120);
        } else if (fx.type == ce::FX_RANDOM_INSTRUMENT && instrument < kInstruments) {
            int range = std::min(47, (int)fx.value);
            instrument = std::clamp(instrument + (int)(random_ % (2*range+1)) - range, 0, 47);
        }
    }
    double previous_speed = v.active ? v.speed : 0;
    if (note >= 0 && play) {
        start(v, instrument, note, 1, -1, rate, &perf_[t]);
        if (!repeated) {
            Repeat &x = repeats_[t];
            x.step = s; x.step.note = (int8_t)note; x.step.instrument = (uint8_t)instrument; x.has = true;
        }
    }
    if (!v.active) return;
    if (s.volume >= 0) v.step_gain = ampLogValues[std::min(100, (int)s.volume)];      // CE setStepVelocity: until the next note
    else if (s.volume == -2) v.step_gain = -1;
    float gain = v.step_gain >= 0 ? v.step_gain : v.gain, pan = v.pan;
    v.speed = v.base_speed;
    v.step_age = 0; v.gate_at = -1; v.roll_period = 0; v.roll_count = 0; v.roll_gain = 1;
    v.slide_duration = v.slide_time = v.glide_duration = 0;
    double step_seconds = 60.0 / (std::max(1.0, tempo)*4);
    v.step_duration = step_seconds; v.roll_pitch = 1;
    int arp = -1, chord = -1;
    for (const Fx &fx : s.fx) {
        if (fx.type == ce::FX_ARP) arp = fx.value;
        if (fx.type == ce::FX_MIDI_CHORD) chord = fx.value;
    }
    if (arp > 0 && arp <= 33 && chord >= 0) {
        static constexpr double periods[] = {8,6,4,3,2,1,.5,1.0/3,.25,1.0/6,.125};
        int value = arp - 1;
        v.arp_mask = chord_mask(chord);
        v.arp_mode = value / 11;
        v.arp_period = periods[value % 11] * step_seconds;
        v.arp_clock = 0; v.arp_pos = v.arp_mode == 1 ? 11 : 1;
        v.arp_ratio = 1;
    }
    const Fx effects[] = {s.fx[0], s.fx[1], {roll ? (uint8_t)ce::FX_ROLL : (uint8_t)0, (uint8_t)roll}};
    for (const Fx &fx : effects) {
        if (fx.type == ce::FX_VOLUME) {
            gain = ampLogValues[std::min(100, (int)fx.value)];
        } else if (fx.type == ce::FX_PANNING) {
            pan = std::min(100, (int)fx.value)/100.0f;
        } else if (fx.type == ce::FX_TUNE) {
            v.speed = v.base_speed * std::pow(2.0, (std::min(48, (int)fx.value)-24)/12.0);
        } else if (fx.type == ce::FX_MICROTUNING) {
            v.speed *= std::pow(2.0, (std::min(198, (int)fx.value)-99)/1200.0);
        } else if (fx.type == ce::FX_BIT_DEPTH) {
            v.bits = 4 + std::min(100, (int)fx.value)*12/100;
        } else if (fx.type == ce::FX_OVERDRIVE) {
            v.drive_target = std::min(100, (int)fx.value)/100.0f;
        } else if (fx.type == ce::FX_DELAY_SEND) {
            v.delay_target = std::min(100, (int)fx.value)/100.0f;
        } else if (fx.type == ce::FX_REVERB_SEND) {
            v.reverb_target = std::min(100, (int)fx.value)/100.0f;
        } else if (fx.type == ce::FX_REVERSE_PLAYBACK) {
            v.direction = (fx.value != 0) != v.perf_reverse ? -1 : 1;
            if (s.note >= 0 && play) v.pos = v.direction < 0 ? v.end : v.start;
        } else if (fx.type == ce::FX_FILTER_LOWPASS || fx.type == ce::FX_FILTER_HIGHPASS ||
                   fx.type == ce::FX_FILTER_BANDPASS) {
            v.filter_type = fx.type == ce::FX_FILTER_LOWPASS ? 0 : fx.type == ce::FX_FILTER_HIGHPASS ? 1 : 2;
            v.cutoff = std::min(100, (int)fx.value)/100.0f;
            v.filter = filter_value(v.cutoff, rate);
            v.control = 0;
        } else if (fx.type == ce::FX_POSITION) {
            v.pos = v.start + (v.end-v.start)*std::min(100, (int)fx.value)/100.0;
        } else if (fx.type == ce::FX_SAMPLE_SLICE && s.note >= 0) {
            const Instrument &in = block_->project.instrument[v.slot];
            int slices = std::min(48, (int)in.slices);
            if (slices > 0) {
                const auto &sample = *block_->samples[v.slot];
                int slice = fx.value % slices;
                double last = sample.size()/2 - 1;
                v.start = last * in.slice_points[slice] / 65535.0;
                v.end = !in.slice_play_through && slice+1 < slices ? last * in.slice_points[slice+1] / 65535.0 : last;
                v.pos = v.direction < 0 ? v.end : v.start;
            }
        } else if (fx.type == ce::FX_GATE_LENGTH) {
            v.gate_at = step_seconds * std::clamp((double)fx.value/100.0, 0.0, 1.0);
        } else if (fx.type == ce::FX_ROLL) {
            static constexpr double divisions[] = {0, 1, 2, 3, 4, 6, 8, 12, 16};
            int period = fx.value % 9;
            if (period) {
                v.roll_period = step_seconds / divisions[period];
                v.next_roll = v.roll_period; v.roll_type = fx.value / 9;
            }
        } else if (fx.type == ce::FX_GLIDE && previous_speed > 0 && s.note >= 0) {
            v.glide_from = previous_speed;
            v.glide_duration = std::max(0.001, step_seconds * std::min(100, (int)fx.value)/100.0);
        } else if (fx.type == ce::FX_SLIDE_UP || fx.type == ce::FX_SLIDE_DOWN) {
            double semitones = std::min(100, (int)fx.value) * 0.24;
            if (fx.type == ce::FX_SLIDE_DOWN) semitones = -semitones;
            v.slide_ratio = std::pow(2.0, semitones/12.0);
            v.slide_duration = step_seconds;
        } else if (fx.type == ce::FX_RANDOM_VOLUME) {
            random_ ^= random_ << 13; random_ ^= random_ >> 17; random_ ^= random_ << 5;
            gain *= 1 - (random_ % 101) / 100.0f * std::min(100, (int)fx.value)/100.0f;
        }
    }
    v.trigger_pos = v.pos;
    v.left = gain*std::min(1.0f, 2*(1-pan));
    v.right = gain*std::min(1.0f, 2*pan);
    v.pan = pan;
}

void AudioEngine::render(float *left, float *right, int frames, bool playing,
                         double ppq, double tempo, double rate, int song,
                         float **aux_l, float **aux_r, MidiSink midi, void *ctx)
{
    if (!std::isfinite(rate) || rate <= 0) rate = 44100;
    if (!std::isfinite(tempo) || tempo <= 0) tempo = 120;
    if (tempo_on_ && fx_tempo_ > 0) tempo = fx_tempo_;
    if (stopped_) playing = false;
    // Apply editor changes to held notes as soon as the new snapshot arrives.
    if (block_ && block_->serial != audio_serial_) {
        audio_serial_ = block_->serial;
        for (Voice &v : voices_) {
            if (!v.active || v.raw || v.slot < 0 || v.slot >= kInstruments) continue;
            const Instrument &in = block_->project.instrument[v.slot];
            for (int i = 0; i < 6; ++i) { v.envelopes[i] = in.envelope[i]; v.lfos[i] = in.lfo[i]; }
            if (v.source_filter_enabled != in.filter_enable || v.source_filter_type != in.filter_type ||
                v.source_cutoff != in.cutoff || v.source_resonance != in.resonance)
                update_filter(v, in, rate);
            if (v.source_drive != in.overdrive) {
                v.source_drive = in.overdrive; v.drive_target = std::clamp(in.overdrive / 100.0f, 0.0f, 1.0f);
            }
            if (v.source_bits != in.bit_depth) {
                v.source_bits = in.bit_depth; v.bits = std::clamp((int)in.bit_depth, 4, 16);
            }
            if (v.source_delay != in.delay_send) {
                v.source_delay = in.delay_send; v.delay_target = std::clamp(in.delay_send / 100.0f, 0.0f, 1.0f);
            }
            if (v.source_reverb != in.reverb_send) {
                v.source_reverb = in.reverb_send; v.reverb_target = std::clamp(in.reverb_send / 100.0f, 0.0f, 1.0f);
            }
        }
    }
    if (!(rate > 0) || !std::isfinite(ppq) || !std::isfinite(tempo) || tempo <= 0) playing = false;
    if (!playing && running_) {
        for (int i = 0; i < 8; ++i) { voices_[i].active = false; voices_[i].roll_period = 0; }
        for (Late &x : late_) x.has = false;
        for (Repeat &x : repeats_) x.has = false;
    }
    update_perf();
    for (int i = 0; i < 8; ++i) apply_position(voices_[i], perf_[i]);
    const std::vector<float> *preview = block_ && block_->preview && block_->preview->size() >= 4 ? block_->preview.get() : nullptr;
    if (block_ && block_->preview_serial != preview_seen_) { preview_seen_ = block_->preview_serial; preview_pos_ = 0; }
    float peaks[8]{}, master[2]{};
    double pos = ppq*4, delta = playing ? tempo*4/(60*rate) : 0;
    unsigned audible = 0xffff;
    if (block_) {
        const Project &p = block_->project;
        bool solo = false;
        for (int t = 0; t < p.trackCount; ++t) solo |= p.mix[t].solo;
        audible = 0;
        for (int t = 0; t < p.trackCount; ++t)
            if (!p.mix[t].mute && (!solo || p.mix[t].solo)) audible |= 1u << t;
        const int only = only_track.load();
        if (only >= 0) audible = 1u << only;
    }
    auto delay_time = [&] { return delay_.empty() ? (size_t)0 : (size_t)std::clamp(rate*60/(tempo > 0 ? tempo : 120), 1.0, (double)delay_.size()-1); };
    size_t delay_samples = delay_time();
    const size_t taps[] = {
        reverb_.size()/5, reverb_.size()*27/100, reverb_.size()*33/100, reverb_.size()*42/100
    };
    for (int n = 0; n < frames; ++n) {
        auto midi_off = [&](int t) {
            MidiTrack &m = midi_tracks_[t];
            if (!midi || m.note < 0) return;
            for (int k = 0; k < 16; ++k) if (m.active & (1u << k)) {
                if (midi(ctx, n, m.channel, m.note+k, false, 0, 8192+t*16+k))
                    m.active &= ~(1u << k);
            }
        };
        auto midi_on = [&](int t, uint16_t mask) {
            MidiTrack &m = midi_tracks_[t];
            if (!midi || m.note < 0) return;
            for (int k = 0; k < 16; ++k) if ((mask & (1u << k)) && m.note+k <= 127) {
                if (midi(ctx, n, m.channel, m.note+k, true, m.velocity, 8192+t*16+k))
                    m.active |= 1u << k;
            }
        };
        auto midi_step = [&](int t, const Step &s, bool repeated) {
            MidiTrack &m = midi_tracks_[t];
            if (s.noteOff() || s.note >= 0) { midi_off(t); m.period = 0; m.gate = -1; }
            if (s.note < 0 || m.active) return;
            m.note = std::clamp((int)s.note + 12 + block_->project.transpose + perf_[t+8].tune, 0, 127);
            m.channel = s.instrument >= 48 && s.instrument < 64 ? s.instrument-48 : t;
            m.velocity = s.volume >= 0 ? std::clamp(s.volume / 100.0f, 0.0f, 1.0f) : 1.0f;
            int arp = -1, chord = -1;
            for (const Fx &f : s.fx) {
                if (f.type == ce::FX_VOLUME) m.velocity = std::min(100, (int)f.value) / 100.0f;
                if (f.type == ce::FX_ARP) arp = f.value;
                if (f.type == ce::FX_MIDI_CHORD) chord = f.value;
                if (f.type == ce::FX_GATE_LENGTH) m.gate = pos + std::min(100, (int)f.value)*0.47/48.0;
            }
            m.velocity = std::clamp(m.velocity + perf_[t+8].volume/100.0f, 0.0f, 1.0f);
            m.chord = chord > 0 ? chord_mask(chord) : 1;
            if (arp > 0 && arp <= 33 && chord >= 0) {
                static constexpr double periods[] = {8,6,4,3,2,1,.5,1.0/3,.25,1.0/6,.125};
                m.period = periods[(arp-1)%11]; m.mode = (arp-1)/11;
                m.position = m.mode == 1 ? 11 : 1; m.next = pos+m.period;
                midi_on(t, 1);
            } else midi_on(t, m.chord);
            if (!repeated) { repeats_[t+8].step = s; repeats_[t+8].has = true; }
        };
        if (!playing && n == 0) for (int t = 0; t < 8; ++t) {
            midi_off(t); midi_tracks_[t].period = 0; midi_tracks_[t].gate = -1;
        }
        if (playing && n == 0) for (int t = 0; t < 8; ++t) if (!(audible & (1u << (t+8)))) {
            midi_off(t); midi_tracks_[t].period = 0; midi_tracks_[t].gate = -1;
        }
        if (playing && stop_after_ && running_ && (long long)std::floor(pos + 1e-8) != last_step_) {     // effect STP
            stopped_ = true; playing = false;
            for (Late &x : late_) x.has = false;
            for (int i = 0; i < 8; ++i) { voices_[i].active = false; voices_[i].roll_period = 0; }
            for (Repeat &x : repeats_) x.has = false;
            for (int t = 0; t < 8; ++t) { midi_off(t); midi_tracks_[t].period = 0; midi_tracks_[t].gate = -1; }
        }
        if (playing) {
            long long row = (long long)std::floor(pos + 1e-8);
            if (!running_ || song != song_ || row != last_step_) {
                if (running_ && (row < last_step_ || row > last_step_+1 || song != song_)) {
                    for (int i = 0; i < 8; ++i) { voices_[i].active = false; voices_[i].roll_period = 0; }
                    for (Late &x : late_) x.has = false;
                    for (Repeat &x : repeats_) x.has = false;
                    for (int t = 0; t < 8; ++t) {
                        midi_off(t); midi_tracks_[t].period = 0; midi_tracks_[t].gate = -1;
                    }
                }
                const double before = tempo;
                step(row, song, rate, tempo);
                if (tempo != before) { delta = tempo*4/(60*rate); delay_samples = delay_time(); }
                long long local_row = row;
                const Pattern *pat = pattern_at(local_row, song);
                if (pat && midi) for (int t = 0; t < 8; ++t) {
                    if (t+8 >= block_->project.trackCount) break;
                    Repeat &x = repeats_[t+8];
                    late_[t+8].has = false;
                    if (off_ & (1u << (t+8))) { midi_off(t); midi_tracks_[t].period = 0; midi_tracks_[t].gate = -1; }
                    if (!(audible & ~off_ & (1u << (t+8)))) { x.has = false; continue; }
                    int roll = 0;                      // rolls are for sample tracks only
                    const Track &track = pat->track[t+8];
                    const Step &s = track.step[track_row(t+8, local_row, track.length+1, roll)];
                    if (const double delay = ce::micromove_delay(s); delay > 0) { late_[t+8] = {true, (double)row + delay, s, 0}; continue; }
                    if (s.noteOff()) x.has = false;
                    midi_step(t, s, false);
                    if (s.note >= 0) { x.at = (double)row; x.count = 0; }
                }
                last_step_ = row; running_ = true; song_ = song;
            }
            for (int t = 0; t < kMaxTracks; ++t) {     // micro-move
                Late &x = late_[t];
                if (!x.has || pos < x.at) continue;
                x.has = false;
                if (t < 8) play_step(t, x.step, x.roll, false, rate, tempo);
                else if (midi) { if (x.step.noteOff()) repeats_[t].has = false; midi_step(t-8, x.step, false); }
                if (x.step.note >= 0 && repeats_[t].has) { repeats_[t].at = x.at; repeats_[t].count = 0; }
            }
            for (int t = 0; t < kMaxTracks; ++t) {     // step repeater
                static constexpr double steps[] = {0, 16, 12, 8, 6, 4, 3, 2, 1, 1.0/2, 1.0/3, 1.0/4, 1.0/6, 1.0/8, 1.0/12, 1.0/16};
                Repeat &x = repeats_[t];
                const int every = perf_[t].repeat;
                if (!every || !x.has) { x.rate = every; if (every) x.count = 0; continue; }
                long long k = (long long)std::floor((pos-x.at)/steps[every] + 1e-7);
                if (x.rate != every) { x.rate = every; x.count = k; }
                else if (k > x.count) {
                    x.count = k;
                    if (t < 8) play_step(t, x.step, 0, true, rate, tempo);
                    else if (midi) midi_step(t-8, x.step, true);
                }
            }
            for (int t = 0; t < 8; ++t) {
                MidiTrack &m = midi_tracks_[t];
                if (m.gate >= 0 && pos >= m.gate) { midi_off(t); m.period = 0; m.gate = -1; }
                if (m.period > 0 && pos >= m.next) {
                    midi_off(t);
                    if (!m.active) {
                        int k = m.position, dir = m.mode == 1 ? -1 : 1;
                        if (m.mode == 2) {
                            random_ ^= random_ << 13; random_ ^= random_ >> 17; random_ ^= random_ << 5;
                            k = (k + random_%12) % 12;
                        }
                        for (int j = 0; j < 12 && !(m.chord & (1u << k)); ++j) k = (k+dir+12)%12;
                        midi_on(t, (uint16_t)(1u << k)); m.position = (k+dir+12)%12;
                    }
                    m.next += m.period;
                }
            }
            pos += delta;
        } else running_ = false;
        float l = 0, r = 0, dl = 0, dr = 0, rl = 0, rr = 0;
        float al[8]{}, ar[8]{};
        for (int i = 0; i < 24; ++i) {
            Voice &v = voices_[i];
            if (!v.active && v.roll_period > 0) v.step_age += 1/rate;
            if (!v.active && !(v.roll_period > 0 && v.step_age >= v.next_roll)) continue;
            if (v.roll_period > 0 && v.step_age >= v.next_roll) {
                v.active = true;
                v.pos = v.trigger_pos; v.table_phase = 0; v.env = 0; v.age = 0; v.control = 0;
                v.releasing = false; v.release_age = -1;
                ++v.roll_count; v.next_roll += v.roll_period;
                double progress = std::clamp(v.step_age / std::max(0.001, v.step_duration), 0.0, 1.0);
                if (v.roll_type == 1) v.roll_gain = (float)(1-progress);
                if (v.roll_type == 2) v.roll_gain = (float)progress;
                if (v.roll_type == 3) v.roll_pitch = std::pow(2.0, -progress);
                if (v.roll_type == 4) v.roll_pitch = std::pow(2.0, progress);
                if (v.roll_type == 5) {
                    random_ ^= random_ << 13; random_ ^= random_ >> 17; random_ ^= random_ << 5;
                    v.roll_pitch = std::pow(2.0, ((int)(random_%25)-12)/12.0);
                }
            }
            if (v.gate_at >= 0 && v.step_age >= v.gate_at) { v.releasing = true; v.gate_at = -1; }
            float vl = 0, vr = 0;
            v.perf = i < 8 ? &perf_[i] : nullptr;
            render_voice(v, vl, vr, tempo);
            if (i < 8 && block_) {
                if (!(audible & (1u << i))) { vl = vr = 0; }
                else {
                    const TrackMix &m = block_->project.mix[i];
                    float gain = mixAmpLogValues[std::min(100, (int)m.volume)], pan = m.pan / 100.0f;
                    vl *= gain*std::min(1.0f, 2*(1-pan));
                    vr *= gain*std::min(1.0f, 2*pan);
                }
            }
            vl *= v.roll_gain; vr *= v.roll_gain;
            if (i < 8) peaks[i] = std::max(peaks[i], std::max(std::abs(vl), std::abs(vr)));
            v.step_age += 1/rate; v.slide_time += 1/rate;
            if (i > 0 && i < 8 && aux_l && aux_r && aux_l[i] && aux_r[i]) {
                al[i] += vl; ar[i] += vr;
            } else { l += vl; r += vr; }
            dl += vl*v.delay_send; dr += vr*v.delay_send;
            rl += vl*v.reverb_send; rr += vr*v.reverb_send;
        }
        // Portable tempo delay and a small feedback reverb.
        if (delay_samples) {
            size_t read = (delay_pos_ + delay_.size() - delay_samples) % delay_.size();
            Stereo wet = delay_[read];
            delay_[delay_pos_] = {dl + wet.r*0.35f, dr + wet.l*0.35f};
            l += wet.l; r += wet.r;
            if (++delay_pos_ == delay_.size()) delay_pos_ = 0;
        }
        if (!reverb_.empty()) {
            float wl = 0, wr = 0;
            for (size_t tap : taps) {
                Stereo s = reverb_[(reverb_pos_ + reverb_.size() - tap) % reverb_.size()];
                wl += s.l * 0.25f; wr += s.r * 0.25f;
            }
            reverb_[reverb_pos_] = {rl + wr*0.72f, rr + wl*0.72f};
            l += wl; r += wr;
            if (++reverb_pos_ == reverb_.size()) reverb_pos_ = 0;
        }
        if (preview) {
            size_t a = (size_t)preview_pos_;
            if (a+1 < preview->size()/2) {
                float f = (float)(preview_pos_-a);
                l += (*preview)[2*a]*(1-f) + (*preview)[2*a+2]*f;
                r += (*preview)[2*a+1]*(1-f) + (*preview)[2*a+3]*f;
                preview_pos_ += 44100/rate;
            } else preview = nullptr;
        }
        float ml = l, mr = r;
        for (int i = 1; i < 8; ++i) { ml += al[i]; mr += ar[i]; }
        master[0] = std::max(master[0], std::abs(ml)); master[1] = std::max(master[1], std::abs(mr));
        if (left) left[n] = l;
        if (right) right[n] = r;
        if (aux_l && aux_r) for (int i = 1; i < 8; ++i) if (aux_l[i] && aux_r[i]) {
            aux_l[i][n] = al[i]; aux_r[i][n] = ar[i];
        }
    }
    position_ = pos/4;
    preview_at_ = preview ? (long long)preview_pos_ : -1;
    const Voice *newest = nullptr;
    for (int i = 8; i < 24; ++i)
        if (const Voice &v = voices_[i]; v.active && v.slot >= 0 && v.mode != 6 && (!newest || v.age < newest->age)) newest = &v;
    live_at_ = newest ? (long long)newest->slot << 40 | (long long)std::max(0.0, newest->pos) : -1;
    for (int i = 0; i < 8; ++i) if (peaks[i] > levels_[i].load()) levels_[i] = peaks[i];
    for (int i = 0; i < 2; ++i) if (master[i] > master_[i].load()) master_[i] = master[i];
}
} // namespace ptv

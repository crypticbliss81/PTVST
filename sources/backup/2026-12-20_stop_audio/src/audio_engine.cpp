#include "audio_engine.h"
#include "ce_format.h"
#include "ce_gain.h"
#include "project_io.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace ptv {
struct AudioEngine::Data {
    Project project;
    uint64_t serial = 0;
    std::shared_ptr<const std::vector<float>> samples[kInstruments];
};

AudioEngine::AudioEngine() = default;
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

void AudioEngine::start(Voice &v, int slot, int note, float velocity, int key_id, double rate)
{
    v = Voice{};
    if (!block_ || slot < 0 || slot >= kInstruments || !block_->samples[slot]) return;
    const auto &s = *block_->samples[slot];
    if (s.size() < 4 || !(rate > 0)) return;
    const Instrument &in = block_->project.instrument[slot];
    double last = (double)(s.size()/2 - 1);
    v.active = true; v.slot = slot; v.note = note; v.key_id = key_id;
    v.sample_id = &s; v.mode = in.play_mode;
    v.start = last * in.start / 65535.0;
    v.end = last * in.end / 65535.0;
    if (v.end <= v.start) v.end = last;
    v.loop1 = std::clamp(last * in.loop1 / 65535.0, v.start, v.end);
    v.loop2 = std::clamp(last * in.loop2 / 65535.0, v.loop1, v.end);
    if (v.loop2 <= v.loop1) { v.loop1 = v.start; v.loop2 = v.end; }
    v.direction = v.mode == 2 ? -1 : 1;
    v.pos = v.direction < 0 ? v.end : v.start;
    // Tracker note 48 is C4; MIDI middle C is 60.
    v.speed = 44100.0 / rate * std::pow(2.0, (note - 48 + in.tune + in.fine_tune / 100.0) / 12.0);
    if (v.mode == 4 && in.slices > 0) {
        int slice = ((note - 48) % in.slices + in.slices) % in.slices;
        double span = (v.end - v.start) / in.slices;
        v.start += span * slice;
        v.end = v.start + span;
        v.pos = v.start;
        v.speed = 44100.0 / rate * std::pow(2.0, (in.tune + in.fine_tune / 100.0) / 12.0);
    }
    v.base_speed = v.speed;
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
    for (int i = 0; i < 3; ++i) { v.envelopes[i] = in.envelope[i]; v.lfos[i] = in.lfo[i]; }
    v.dt = 1.0 / rate;
    if (v.envelopes[0].enable && v.envelopes[0].loop == 0)
        v.release = (float)std::min(1.0, 1.0 / (rate * std::max(0.005, v.envelopes[0].release / 1000.0)));
    v.bits = std::clamp((int)in.bit_depth, 4, 16);
    update_filter(v, in, rate);
}

void AudioEngine::update_filter(Voice &v, const Instrument &in, double rate)
{
    v.source_filter_enabled = in.filter_enable;
    v.source_filter_type = in.filter_type;
    v.source_cutoff = in.cutoff;
    v.source_resonance = in.resonance;
    v.filter_type = in.filter_type;
    v.filter = 0;
    if (in.filter_enable) {
        // State-variable filter with low-, high- and band-pass outputs.
        double cutoff = std::isfinite(in.cutoff) ? std::clamp((double)in.cutoff, 0.0, 1.0) : 1;
        double hz = 20.0 * std::pow(1000.0, cutoff);
        v.filter = (float)std::tan(3.14159265359 * std::min(hz, rate * 0.45) / rate);
        float resonance = std::isfinite(in.resonance) ? std::clamp(in.resonance, 0.0f, 4.3f) : 0;
        v.damping = 2.0f / (1 + 2 * resonance);
    } else for (int c = 0; c < 2; ++c) v.fl[c] = v.fb[c] = 0;
}

float AudioEngine::modulation(const Voice &v, int index) const
{
    const Envelope &e = v.envelopes[index];
    if (!e.enable) return 1;
    if (e.loop == 1) {
        static constexpr double periods[] = {
            128,96,64,48,32,24,16,12,8,6,4,3,2,1.5,1,.75,.5,.375,1.0/3,.25,
            .1875,1.0/6,.125,1.0/12,1.0/16,1.0/24,1.0/32,1.0/48,1.0/64
        };
        const Lfo &lf = v.lfos[index];
        double phase = v.beats / periods[std::min(28, (int)lf.speed)];
        double cycle = std::floor(phase), f = phase-cycle;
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
    if (v.pos < 0 || v.pos > (double)(frames-1)) { v.active = false; return; }
    size_t a = (size_t)v.pos, b = std::min(a+1, frames-1);
    float f = (float)(v.pos-a);
    float x[2] = {s[2*a]*(1-f)+s[2*b]*f, s[2*a+1]*(1-f)+s[2*b+1]*f};
    if (v.releasing && v.release_age < 0) v.release_age = v.age;
    float smooth = (float)std::min(1.0, v.dt * 200.0);
    v.drive += smooth * (v.drive_target - v.drive);
    v.delay_send += smooth * (v.delay_target - v.delay_send);
    v.reverb_send += smooth * (v.reverb_target - v.reverb_send);
    float filter = v.filter;
    if (filter > 0 && v.envelopes[2].enable && v.envelopes[2].loop <= 1) {
        float amount = std::isfinite(v.envelopes[2].amount) ? std::clamp(v.envelopes[2].amount, -1.0f, 1.0f) : 0;
        filter = std::clamp(filter * (1 + (2*modulation(v, 2)-1)*amount), 0.00001f, 10.0f);
    }
    for (int c = 0; c < 2; ++c) {
        if (v.drive > 0) x[c] = std::tanh(x[c] * (1 + 8*v.drive)) / std::tanh(1 + 8*v.drive);
        if (v.bits < 16) {
            float scale = (float)(1 << (v.bits-1));
            x[c] = std::round(x[c]*scale)/scale;
        }
        if (filter > 0) {
            float band = (v.fl[c] + filter*(x[c]-v.fb[c])) / (1+filter*(filter+v.damping));
            float low = v.fb[c] + filter*band;
            v.fl[c] = 2*band-v.fl[c]; v.fb[c] = 2*low-v.fb[c];
            float high = x[c]-v.damping*band-low;
            x[c] = v.filter_type == 1 ? high : v.filter_type == 2 ? band : low;
        }
    }
    if (v.releasing) {
        v.env -= v.release;
        if (v.env <= 0) { v.active = false; return; }
    } else v.env = std::min(1.0f, v.env + v.attack);
    float amp = 1, left = v.left, right = v.right;
    if (v.envelopes[0].enable && v.envelopes[0].loop <= 1) {
        float amount = std::isfinite(v.envelopes[0].amount) ? std::clamp(v.envelopes[0].amount, -1.0f, 1.0f) : 1;
        amp = std::clamp(1-amount + amount*modulation(v, 0), 0.0f, 2.0f);
    }
    if (v.envelopes[1].enable && v.envelopes[1].loop <= 1) {
        float amount = std::isfinite(v.envelopes[1].amount) ? std::clamp(v.envelopes[1].amount, -1.0f, 1.0f) : 0;
        float pan = std::clamp(v.pan + (2*modulation(v, 1)-1)*amount*0.5f, 0.0f, 1.0f);
        float gain = std::max(left, right);
        left = gain*std::min(1.0f, 2*(1-pan)); right = gain*std::min(1.0f, 2*pan);
    }
    l += x[0]*left*v.env*amp; r += x[1]*right*v.env*amp;
    v.age += v.dt; v.beats += v.dt*tempo/60;
    v.pos += v.direction*v.speed;
    if (v.mode == 1 && v.pos >= v.loop2) {
        v.pos = v.loop1 + std::fmod(v.pos-v.loop1, v.loop2-v.loop1);
    } else if (v.mode == 2 && v.pos <= v.loop1) {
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

void AudioEngine::key(int slot, int pitch, bool on, int id, double rate, float velocity)
{
    if (on) {
        Voice *target = nullptr;
        for (int i = 8; i < 24; ++i) {
            Voice &v = voices_[i];
            if (v.active && v.key_id == id) { target = &v; break; }
            if (!v.active && !target) target = &v;
        }
        if (!target) { target = &voices_[8 + next_live_ % 16]; ++next_live_; }
        start(*target, slot, pitch-12, velocity, id, rate);
    } else {
        for (int i = 8; i < 24; ++i)
            if (id < 0 || voices_[i].key_id == id) voices_[i].releasing = true;
    }
}

const Pattern *AudioEngine::pattern_at(long long &row, bool song) const
{
    if (!block_) return nullptr;
    const Project &p = block_->project;
    const Pattern *pat = &p.pat;
    if (song && !p.song.empty()) {
        long long total = 0;
        for (int n : p.song) {
            auto it = p.patterns.find(n);
            total += n == p.pattern || it == p.patterns.end() ? p.pat.length() : it->second.length();
        }
        if (total > 0) row = ((row % total) + total) % total;
        for (int n : p.song) {
            auto it = p.patterns.find(n);
            pat = n == p.pattern || it == p.patterns.end() ? &p.pat : &it->second;
            if (row < pat->length()) break;
            row -= pat->length();
        }
    } else {
        int length = std::max(1, pat->length());
        row = ((row % length) + length) % length;
    }
    return pat;
}

int AudioEngine::display_row(long long step, bool song) const
{
    return pattern_at(step, song) ? (int)step : -1;
}

void AudioEngine::step(long long row, bool song, double rate)
{
    const Pattern *pat = pattern_at(row, song);
    if (!pat) return;
    const Project &p = block_->project;
    for (int t = 0; t < 8 && t < p.trackCount; ++t) {
        const Track &track = pat->track[t];
        int r = (int)(((row % (track.length+1)) + track.length+1) % (track.length+1));
        const Step &s = track.step[r];
        Voice &v = voices_[t];
        if (s.noteOff()) {
            if (s.note == kNoteOffCut) v.active = false;
            else v.releasing = true;
        }
        bool play = true;
        for (const Fx &fx : s.fx) if (fx.type == ce::FX_CHANCE && fx.value <= 100) {
            random_ ^= random_ << 13; random_ ^= random_ >> 17; random_ ^= random_ << 5;
            if (random_ % 100 >= fx.value) play = false;
        }
        if (s.note >= 0 && play) start(v, s.instrument, s.note, 1, -1, rate);
        if (!v.active) continue;
        float gain = v.gain, pan = v.pan;
        v.speed = v.base_speed;
        if (s.volume >= 0) gain *= ampLogValues[std::min(100, (int)s.volume)];
        for (const Fx &fx : s.fx) {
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
                v.direction = fx.value ? -1 : 1;
                if (s.note >= 0 && play) v.pos = v.direction < 0 ? v.end : v.start;
            } else if (fx.type == ce::FX_FILTER_LOWPASS || fx.type == ce::FX_FILTER_HIGHPASS ||
                       fx.type == ce::FX_FILTER_BANDPASS) {
                v.filter_type = fx.type == ce::FX_FILTER_LOWPASS ? 0 : fx.type == ce::FX_FILTER_HIGHPASS ? 1 : 2;
                double hz = 20.0 * std::pow(1000.0, std::min(100, (int)fx.value)/100.0);
                v.filter = (float)std::tan(3.14159265359 * std::min(hz, rate*0.45) / rate);
            } else if (fx.type == ce::FX_POSITION) {
                v.pos = v.start + (v.end-v.start)*std::min(100, (int)fx.value)/100.0;
            } else if (fx.type == ce::FX_SAMPLE_SLICE && s.note >= 0) {
                int slices = block_->project.instrument[v.slot].slices;
                if (slices > 0) {
                    const auto &sample = *block_->samples[v.slot];
                    double span = (sample.size()/2 - 1) / (double)slices;
                    v.start = span * (fx.value % slices);
                    v.end = v.start + span;
                    v.pos = v.direction < 0 ? v.end : v.start;
                }
            }
        }
        v.left = gain*std::min(1.0f, 2*(1-pan));
        v.right = gain*std::min(1.0f, 2*pan);
        v.pan = pan;
    }
}

void AudioEngine::render(float *left, float *right, int frames, bool playing,
                         double ppq, double tempo, double rate, bool song)
{
    if (!std::isfinite(rate) || rate <= 0) rate = 44100;
    if (!std::isfinite(tempo) || tempo <= 0) tempo = 120;
    // Apply editor changes to held notes as soon as the new snapshot arrives.
    if (block_ && block_->serial != audio_serial_) {
        audio_serial_ = block_->serial;
        for (Voice &v : voices_) {
            if (!v.active || v.slot < 0 || v.slot >= kInstruments) continue;
            const Instrument &in = block_->project.instrument[v.slot];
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
    if (!playing && running_) for (int i = 0; i < 8; ++i) voices_[i].active = false;
    double pos = ppq*4, delta = playing ? tempo*4/(60*rate) : 0;
    size_t delay_samples = delay_.empty() ? 0 : (size_t)std::clamp(rate*60/(tempo > 0 ? tempo : 120),
                                                                  1.0, (double)delay_.size()-1);
    const size_t taps[] = {
        reverb_.size()/5, reverb_.size()*27/100, reverb_.size()*33/100, reverb_.size()*42/100
    };
    for (int n = 0; n < frames; ++n) {
        if (playing) {
            long long row = (long long)std::floor(pos + 1e-8);
            if (!running_ || song != song_ || row != last_step_) {
                if (running_ && (row < last_step_ || row > last_step_+1 || song != song_))
                    for (int i = 0; i < 8; ++i) voices_[i].active = false;
                step(row, song, rate);
                last_step_ = row; running_ = true; song_ = song;
            }
            pos += delta;
        } else running_ = false;
        float l = 0, r = 0, dl = 0, dr = 0, rl = 0, rr = 0;
        for (Voice &v : voices_) {
            if (!v.active) continue;
            float vl = 0, vr = 0;
            render_voice(v, vl, vr, tempo);
            l += vl; r += vr;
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
        if (left) left[n] = l;
        if (right) right[n] = r;
    }
}
} // namespace ptv

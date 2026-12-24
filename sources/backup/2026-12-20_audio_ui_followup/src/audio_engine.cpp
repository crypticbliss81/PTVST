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
    std::shared_ptr<const std::vector<float>> samples[kInstruments];
};

AudioEngine::AudioEngine() = default;
AudioEngine::~AudioEngine() = default;

void AudioEngine::publish(const Project &project)
{
    std::lock_guard<std::mutex> guard(publish_lock_);
    auto next = std::make_unique<Data>();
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
    float gain = ampLogValues[std::min(100, (int)in.volume)] * velocity;
    float pan = std::clamp(in.panning / 100.0f, 0.0f, 1.0f);
    v.gain = gain; v.pan = pan;
    v.left = gain * std::min(1.0f, 2 * (1 - pan));
    v.right = gain * std::min(1.0f, 2 * pan);
    // Short ramps prevent discontinuities at note boundaries.
    v.attack = (float)std::min(1.0, 1.0/(rate * 0.001));
    v.release = (float)std::min(1.0, 1.0/(rate * 0.005));
    v.drive = in.overdrive / 100.0f;
    v.bits = std::clamp((int)in.bit_depth, 4, 16);
    v.filter_type = in.filter_type;
    if (in.filter_enable) {
        // One-pole filter, with a second low-pass stage for band-pass.
        double hz = 20.0 * std::pow(1000.0, std::clamp((double)in.cutoff, 0.0, 1.0));
        v.filter = (float)(1.0 - std::exp(-6.28318530718 * std::min(hz, rate * 0.45) / rate));
    }
}

void AudioEngine::render_voice(Voice &v, float &l, float &r)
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
    for (int c = 0; c < 2; ++c) {
        if (v.drive > 0) x[c] = std::tanh(x[c] * (1 + 8*v.drive)) / std::tanh(1 + 8*v.drive);
        if (v.bits < 16) {
            float scale = (float)(1 << (v.bits-1));
            x[c] = std::round(x[c]*scale)/scale;
        }
        if (v.filter > 0) {
            v.fl[c] += v.filter * (x[c]-v.fl[c]);
            float high = x[c]-v.fl[c];
            if (v.filter_type == 1) x[c] = high;
            else if (v.filter_type == 2) {
                v.fb[c] += v.filter * (high-v.fb[c]);
                x[c] = v.fb[c];
            } else x[c] = v.fl[c];
        }
    }
    if (v.releasing) {
        v.env -= v.release;
        if (v.env <= 0) { v.active = false; return; }
    } else v.env = std::min(1.0f, v.env + v.attack);
    l += x[0]*v.left*v.env; r += x[1]*v.right*v.env;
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

void AudioEngine::step(long long row, bool song, double rate)
{
    if (!block_) return;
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
    }
    for (int t = 0; t < 8 && t < p.trackCount; ++t) {
        const Track &track = pat->track[t];
        int r = (int)(((row % (track.length+1)) + track.length+1) % (track.length+1));
        const Step &s = track.step[r];
        Voice &v = voices_[t];
        if (s.noteOff()) {
            if (s.note == kNoteOffCut) v.active = false;
            else v.releasing = true;
        }
        if (s.note >= 0) start(v, s.instrument, s.note, 1, -1, rate);
        if (!v.active) continue;
        float gain = v.gain, pan = v.pan;
        if (s.volume >= 0) gain *= ampLogValues[std::min(100, (int)s.volume)];
        for (const Fx &fx : s.fx) {
            if (fx.type == ce::FX_VOLUME) {
                gain = ampLogValues[std::min(100, (int)fx.value)];
            } else if (fx.type == ce::FX_PANNING) {
                pan = std::min(100, (int)fx.value)/100.0f;
            }
        }
        v.left = gain*std::min(1.0f, 2*(1-pan));
        v.right = gain*std::min(1.0f, 2*pan);
    }
}

void AudioEngine::render(float *left, float *right, int frames, bool playing,
                         double ppq, double tempo, double rate, bool song)
{
    if (!(rate > 0) || !std::isfinite(ppq) || !std::isfinite(tempo) || tempo <= 0) playing = false;
    if (!playing && running_) for (int i = 0; i < 8; ++i) voices_[i].active = false;
    double pos = ppq*4, delta = playing ? tempo*4/(60*rate) : 0;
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
        float l = 0, r = 0;
        for (Voice &v : voices_) render_voice(v, l, r);
        if (left) left[n] = l;
        if (right) right[n] = r;
    }
}
} // namespace ptv

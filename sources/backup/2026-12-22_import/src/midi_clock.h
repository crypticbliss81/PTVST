// midi_clock.h - follows an external MIDI clock (24 per quarter note): tempo and position
//
// Audio thread only. Times are seconds on one clock. The tempo alone would let both sides drift
// apart, so while running the returned tempo is bent slightly until the positions agree.
#pragma once
#include <algorithm>
#include <cmath>

namespace ptv {

class MidiClock {
    static constexpr int kKeep = 48;            // two beats of time stamps even out the jitter
    double times_[kKeep] = {};
    int count_ = 0, next_ = 0;
    double last_ = -1, bpm_ = 0, error_ = 0, base_ = 0;
    long long ticks_ = 0;
    bool running_ = false;

    double measure(int n) const                 // tempo over the last n time stamps
    {
        double span = times_[(next_ + kKeep - 1) % kKeep] - times_[(next_ + kKeep - n) % kKeep];
        return span > 0 ? 60.0 * (n - 1) / (24 * span) : 0;
    }

public:
    void start(double ppq) { running_ = true; ticks_ = 0; base_ = ppq; error_ = 0; }
    void stop() { running_ = false; }
    void move(double beats) { base_ += beats; }                         // the own position jumped on purpose
    bool running() const { return running_; }

    // One clock message that arrived at time t, handled at time now. ppq: the own position at now.
    void clock(double t, double now, double &ppq)
    {
        if (last_ >= 0 && (t - last_ > 0.5 || t < last_)) count_ = 0;   // it had stopped: measure anew
        last_ = t;
        times_[next_] = t;
        next_ = (next_ + 1) % kKeep;
        count_ = std::min(count_ + 1, kKeep);
        if (count_ >= 13) {                     // a new tempo: forget the old time stamps
            double recent = measure(13), all = measure(count_);
            if (std::fabs(recent - all) > 0.03 * all) count_ = 13;
        }
        if (count_ >= 7) {
            double b = measure(count_);
            if (b >= 20 && b <= 999) bpm_ = b;
        }
        if (!running_) return;
        double target = base_ + ticks_++ / 24.0 + (now - t) * (bpm_ > 0 ? bpm_ : 120) / 60;
        double e = target - ppq;
        if (std::fabs(e) > 0.5) { ppq = target; error_ = 0; }           // far off, after a dropout
        else error_ += 0.15 * (e - error_);
    }

    double bpm(double now) const { return last_ >= 0 && now - last_ <= 0.5 ? bpm_ : 0; }   // 0 = no clock
    double tempo(double now) const                                       // the tempo to play at
    {
        return bpm(now) * (running_ ? 1 + std::clamp(error_ * 0.5, -0.04, 0.04) : 1);
    }
};

} // namespace ptv

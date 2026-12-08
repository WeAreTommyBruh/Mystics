// The speed-up's clock: holds a speed the PC can keep. Asked for more than the PC can do, the game would run as fast as each moment
// allows, which shows as a speed that changes all the time. Instead the speed drops, in quarter steps, to what the PC just managed and
// stays there; only after it has held for a while with time to spare is the next step tried, and a step that fails is tried again later
// and later.
#pragma once
#include <algorithm>
#include <cmath>

class SteadySpeed {
public:
    double speed() const { return speed_; }

    // The speed-up was off, or the game was held: the clock starts again, the speed found before stays.
    void restart() { next_ = 0.0; }

    // Once per frame. `now` in seconds, `base` the length of a frame at 1x, `wanted` the chosen speed. Returns when the frame may end
    // (`now` or earlier: at once).
    double frame(double now, double base, double wanted) {
        if (wanted != wanted_) {
            speed_ = wanted_ = wanted;
            measured_ = false;
            hold_until_ = 0.0;
            next_ = 0.0;
        }
        // a first frame, or one long stop (a load, a paused game), which says nothing about the speed
        if (next_ == 0.0 || now - last_ > kStop) return begin(now);
        last_ = now;
        next_ += base / speed_;
        ++frames_;
        const double elapsed = now - since_;
        if (now - next_ > kLate) {
            if (elapsed < kMeasure) return now;
            const double managed = frames_ * base / std::max(elapsed - waited_, 1e-6);
            const bool tried = now - raised_at_ < kProven;  // the step up just taken was too much
            backoff_ = tried ? std::min(backoff_ * 2.0, kLongest) : kHold;
            double lower = std::min(speed_ - kStep, std::floor(managed * 0.95 / kStep) * kStep);
            if (measured_) lower = std::max(lower, speed_ - kDrop);  // one bad moment must not cost too much; the first measurement counts in full
            measured_ = true;
            speed_ = std::max(lower, std::min(wanted_, kFloor));
            hold_until_ = now + backoff_;
            return begin(now);
        }
        if (next_ > now) waited_ += next_ - now;
        last_ = std::max(now, next_);
        if (elapsed >= 1.0) {
            if (speed_ < wanted_ && now >= hold_until_ && waited_ > kSpare * elapsed) {
                speed_ = std::min(speed_ + kStep, wanted_);
                raised_at_ = now;
            }
            since_ = last_;
            waited_ = 0.0;
            frames_ = 0;
        }
        return next_;
    }

private:
    static constexpr double kStep = 0.25;     // the size of a change of speed
    static constexpr double kDrop = 0.5;      // the most one slow spell takes off
    static constexpr double kFloor = 1.5;     // held at least this fast, or the speed-up would seem to do nothing; slower PCs run as fast as they can
    static constexpr double kLate = 0.25;     // this far behind its clock, the game does not keep the speed
    static constexpr double kMeasure = 1.0;   // the least time a measurement takes
    static constexpr double kStop = 0.06;     // a single frame this long is a stop (a load, a shader), not slowness
    static constexpr double kHold = 8.0;      // a speed found stays at least this long
    static constexpr double kLongest = 24.0;  // the longest wait before a step up that failed is tried again
    static constexpr double kProven = 10.0;   // a step up that held this long was right
    static constexpr double kSpare = 0.3;     // the share of the time that must be left over before a step up

    double begin(double now) {
        next_ = last_ = since_ = now;
        waited_ = 0.0;
        frames_ = 0;
        return now;
    }

    double wanted_ = 0.0, speed_ = 1.0;
    double next_ = 0.0, last_ = 0.0;                  // when the frame may end; when the last one did
    double since_ = 0.0, waited_ = 0.0;               // the measurement: its start, the time left over in it
    int frames_ = 0;
    bool measured_ = false;  // the speed was lowered once since it was chosen
    double hold_until_ = 0.0, raised_at_ = -1e9, backoff_ = kHold;
};

#pragma once
#include <stdint.h>

namespace ur12 {

constexpr unsigned nominal = 44100;
constexpr unsigned shifted = 48000;
constexpr unsigned windowsNeeded = 3;
constexpr uint64_t idleDelayMs = 3000;
constexpr uint64_t cooldownMs = 300000;
constexpr uint64_t incidentLimitMs = 30 * 60 * 1000;

enum class Reading { pending, normal, shiftedClock, uncertain };

struct Sample {
    uint64_t position;
    uint64_t time100ns;
    uint64_t consumed;
};

struct Result {
    Reading kind = Reading::pending;
    double rate = 0;
    double consumedRate = 0;
};

inline bool closeTo(double value, double target, double tolerance) {
    return value >= target * (1.0 - tolerance) && value <= target * (1.0 + tolerance);
}

inline Reading classify(unsigned mixRate, double rate, double drained) {
    if (mixRate != nominal) return Reading::uncertain;
    if (closeTo(rate, shifted, 0.005) && closeTo(drained, shifted, 0.015))
        return Reading::shiftedClock;
    if (closeTo(rate, nominal, 0.005) && closeTo(drained, nominal, 0.015))
        return Reading::normal;
    return Reading::uncertain;
}

class Window {
    Sample start_{};
    Sample last_{};
public:
    void clear() { start_ = {}; last_ = {}; }
    Result push(Sample s, uint64_t frequency) {
        if (!frequency || !s.time100ns || s.time100ns < last_.time100ns ||
            s.position < last_.position || s.consumed < last_.consumed ||
            (last_.time100ns && s.time100ns - last_.time100ns > 2500000)) {
            clear();
            return {Reading::uncertain};
        }
        last_ = s;
        if (!start_.time100ns) start_ = s;
        uint64_t elapsed = s.time100ns - start_.time100ns;
        if (elapsed < 20000000) return {};
        double seconds = elapsed / 10000000.0;
        double rate = (s.position - start_.position) * double(nominal) / frequency / seconds;
        double drained = (s.consumed - start_.consumed) / seconds;
        start_ = s;
        return {classify(nominal, rate, drained), rate, drained};
    }
};

class Streak {
    Reading previous_ = Reading::uncertain;
    unsigned count_ = 0;
public:
    void clear() { previous_ = Reading::uncertain; count_ = 0; }
    bool partialShift() const { return previous_ == Reading::shiftedClock && count_ != 0; }
    bool accept(Reading r) {
        if (r == Reading::pending) return false;
        if (r == Reading::uncertain) { clear(); return false; }
        if (previous_ != r) { previous_ = r; count_ = 0; }
        if (count_ < windowsNeeded) ++count_;
        return count_ == windowsNeeded;
    }
};

struct Safety {
    bool targetVerified = false;
    bool allSessionsKnown = false;
    bool playback = true;
    bool capture = true;
    bool studioApp = true;
    bool paused = true;
    bool safe() const {
        return targetVerified && allSessionsKnown && !playback && !capture && !studioApp && !paused;
    }
};

class Recovery {
    bool pending_ = false;
    bool locked_ = false;
    uint64_t detected_ = 0;
    uint64_t nextAllowed_ = 0;
public:
    bool pending() const { return pending_; }
    bool locked() const { return locked_; }
    void cancel() { pending_ = false; }
    void block() { cancel(); locked_ = true; }
    void normal() { cancel(); locked_ = false; }
    bool detect(uint64_t now) {
        if (locked_ || pending_ || now < nextAllowed_) return false;
        pending_ = true;
        detected_ = now;
        return true;
    }
    bool expired(uint64_t now) const {
        return pending_ && now - detected_ >= incidentLimitMs;
    }
    bool begin(const Safety &s, bool confirmed, uint64_t now) {
        if (!s.safe() || !confirmed || !pending_ || expired(now) || locked_ || now < nextAllowed_)
            return false;
        pending_ = false;
        locked_ = true;
        nextAllowed_ = now + cooldownMs;
        return true;
    }
};

}

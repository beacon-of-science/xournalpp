/*
 * Xournal++
 *
 * Zero-dependency closed-form damped harmonic oscillator springs for Studio UI motion.
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include <gdk/gdk.h>
#include <glib.h>

namespace StudioSpring {

struct Spec {
    double omega;  // Natural angular frequency (rad/s)
    double zeta;   // Damping ratio (0..1 underdamped, 1 critical, >1 overdamped)
};

// Canonical Studio 2.0 spring tiers (normalized mass m = 1)
inline constexpr Spec Pop{34.0, 0.52};     // ~14.77% unit-step overshoot, ~108ms first peak
inline constexpr Spec Glide{32.0, 0.66};   // ~6.33% overshoot, ~131ms first peak
inline constexpr Spec Float{28.0, 0.78};   // ~1.99% overshoot, ~179ms first peak
inline constexpr Spec Settle{36.0, 1.00};  // Critically damped, zero overshoot

struct State {
    double x = 0.0;
    double v = 0.0;
    double target = 0.0;

    void snap(double value) noexcept {
        if (!std::isfinite(value)) {
            return;
        }
        x = value;
        target = value;
        v = 0.0;
    }

    void retarget(double value) noexcept {
        if (std::isfinite(value)) {
            target = value;
        }
    }

    void impulse(double dv, double maxAbsV = 36.0) noexcept {
        if (!std::isfinite(dv) || !std::isfinite(maxAbsV) || maxAbsV < 0.0) {
            return;
        }
        v = std::clamp(v + dv, -maxAbsV, maxAbsV);
    }

    void step(double dt, Spec s) noexcept {
        if (dt <= 0.0 || !std::isfinite(dt)) {
            return;
        }
        // Snap stale animations immediately after suspend / window minimize
        if (dt > 0.20) {
            snap(target);
            return;
        }
        if (!(s.omega > 0.0) || s.zeta <= 0.0 || !std::isfinite(s.omega) || !std::isfinite(s.zeta) ||
            !std::isfinite(target)) {
            if (std::isfinite(target)) {
                snap(target);
            } else {
                x = 0.0;
                target = 0.0;
                v = 0.0;
            }
            return;
        }

        const double y = x - target;
        const double w = s.omega;
        const double w2 = w * w;
        const double a = s.zeta * w;
        const double q = w2 - a * a;

        double C = 0.0;
        double S = 0.0;

        if (std::abs(q) <= 1e-8 * w2) {
            // Critically damped
            const double e = std::exp(-a * dt);
            C = e;
            S = dt * e;
        } else if (q > 0.0) {
            // Underdamped
            const double b = std::sqrt(q);
            const double e = std::exp(-a * dt);
            C = e * std::cos(b * dt);
            S = e * std::sin(b * dt) / b;
        } else {
            // Overdamped
            const double b = std::sqrt(-q);
            const double e1 = std::exp((-a + b) * dt);
            const double e2 = std::exp((-a - b) * dt);
            C = 0.5 * (e1 + e2);
            S = 0.5 * (e1 - e2) / b;
        }

        const double nextX = target + y * C + (v + a * y) * S;
        const double nextV = v * C - (a * v + w2 * y) * S;
        if (std::isfinite(nextX) && std::isfinite(nextV)) {
            x = nextX;
            v = nextV;
        } else {
            snap(target);
        }
    }

    bool settled(double posEps = 0.12, double velEps = 2.5) const noexcept {
        return std::abs(x - target) <= posEps && std::abs(v) <= velEps;
    }
};

inline double sample(double seconds, Spec spec) noexcept {
    if (seconds <= 0.0) {
        return 0.0;
    }
    if (seconds > 0.65) {
        return 1.0;
    }
    State s;
    s.target = 1.0;
    // Step in exact closed form without hitting the 0.20s suspend snap threshold
    double rem = seconds;
    while (rem > 0.0) {
        const double chunk = std::min(rem, 0.15);
        s.step(chunk, spec);
        rem -= chunk;
    }
    return s.x;
}

inline double softLimit(double excess, double limit) noexcept {
    if (!std::isfinite(excess) || !std::isfinite(limit) || limit <= 0.0) {
        return 0.0;
    }
    return limit * std::tanh(excess / limit);
}

inline double softClamp(double val, double lo, double hi, double margin) noexcept {
    if (!std::isfinite(val)) {
        return std::isfinite(lo) ? lo : 0.0;
    }
    if (hi < lo) {
        return lo;
    }
    if (val < lo) {
        return lo - softLimit(lo - val, margin);
    }
    if (val > hi) {
        return hi + softLimit(val - hi, margin);
    }
    return val;
}

inline gint64 frameTimeUs(GdkFrameClock* clock) noexcept {
    if (clock) {
        const gint64 ft = gdk_frame_clock_get_frame_time(clock);
        if (ft > 0) {
            return ft;
        }
    }
    return g_get_monotonic_time();
}

inline double computeDt(gint64& lastUs, GdkFrameClock* clock) noexcept {
    const gint64 nowUs = frameTimeUs(clock);
    if (lastUs <= 0) {
        lastUs = nowUs;
        return 0.0;
    }
    const double dt = static_cast<double>(nowUs - lastUs) / 1000000.0;
    lastUs = nowUs;
    return dt > 0.0 ? dt : 0.0;
}

}  // namespace StudioSpring

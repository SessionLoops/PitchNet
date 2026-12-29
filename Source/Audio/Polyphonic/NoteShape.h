#pragma once

#include <algorithm>
#include <cmath>

/** A note's level over its length: a fade in, a fade out and how fast its attack speaks. Used by single lines and chords alike. */
struct NoteShape
{
    float fadeIn = 0.0f, fadeOut = 0.0f;   // seconds; the fade out ends in silence at the note's end
    float attack = 0.0f;                   // -1 (swells in over 150 ms) .. 0 (as played) .. 1 (first 10 ms 12 dB louder)

    bool isFlat() const { return fadeIn <= 0.0f && fadeOut <= 0.0f && attack == 0.0f; }
    bool operator==(const NoteShape& o) const { return fadeIn == o.fadeIn && fadeOut == o.fadeOut && attack == o.attack; }
    bool operator!=(const NoteShape& o) const { return !(*this == o); }

    /** The gain `t` seconds after the note's attack, for a note `length` seconds long. */
    float gainAt(double t, double length) const
    {
        const auto rise = [](double x) { const double s = std::sin(1.5707963267948966 * std::clamp(x, 0.0, 1.0)); return s * s; };
        double in = std::max(0.0f, fadeIn), out = std::max(0.0f, fadeOut);
        if (in + out > length && in + out > 0.0)     // both have to fit
        {
            const double fit = std::max(0.0, length) / (in + out);
            in *= fit;
            out *= fit;
        }
        double g = 1.0;
        if (in > 0.0)
            g *= rise(t / in);
        if (out > 0.0)
            g *= rise((length - t) / out);
        if (attack < 0.0f)
        {
            const double a = std::min(1.0f, -attack);
            g *= 1.0 - a + a * rise(t / (0.15 * a));
        }
        else if (attack > 0.0f)
        {
            const double more = std::pow(10.0, 12.0 * std::min(1.0f, attack) / 20.0) - 1.0;
            g *= 1.0 + more * std::clamp(1.0 + t / 0.0015, 0.0, 1.0) * std::exp(-std::max(0.0, t - 0.01) / 0.025);
        }
        return static_cast<float>(g);
    }
};

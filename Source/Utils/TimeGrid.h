#pragma once

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

/** Another track whose hits the timing macro can take as its grid. */
struct QuantizeReference
{
    std::string name;                                  // UTF-8
    std::function<std::vector<double>()> hits;         // in the time of the project on the canvas, in seconds, ascending
};

/** What the timing macro moves notes to: a note value, or a track of the list it was opened with. */
struct TimeGrid
{
    double quarterNotes = 0.25;
    int track = -1;

    /** The hit a note at `t` belongs to; `t` itself when none is near (a rest in the other track is not a place to go to). */
    static double nearestHit(const std::vector<double>& hits, double t, double farthest = 0.12)
    {
        const auto next = std::lower_bound(hits.begin(), hits.end(), t);
        double best = t, distance = farthest;
        for (const auto it : { next, next != hits.begin() ? next - 1 : next })
            if (it != hits.end() && std::abs(*it - t) <= distance)
            {
                best = *it;
                distance = std::abs(*it - t);
            }
        return best;
    }
};

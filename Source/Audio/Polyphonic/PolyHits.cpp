// Hits: where drums (and any other sharp attacks) start, to the sample. The percussive analysis cuts a recording there, and the
// timing macro can take another track's hits as its grid. No JUCE dependency.
#include "PolyInternal.h"

namespace polyphonic
{
namespace
{
/** Second-order Butterworth section, run in place. */
void biquad(std::vector<float>& x, double hz, double rate, bool high)
{
    const double w = 2.0 * 3.14159265358979 * std::min(hz, 0.45 * rate) / rate, c = std::cos(w), a = std::sin(w) / std::sqrt(2.0), n = 1.0 + a;
    const double b0 = (high ? 1.0 + c : 1.0 - c) / 2.0 / n, b1 = (high ? -(1.0 + c) : 1.0 - c) / n, a1 = -2.0 * c / n, a2 = (1.0 - a) / n;
    double z1 = 0.0, z2 = 0.0;
    for (auto& v : x)
    {
        const double y = b0 * v + z1;
        z1 = b1 * v - a1 * y + z2;
        z2 = b0 * v - a2 * y;
        v = static_cast<float>(y);
    }
}
} // namespace

std::vector<Hit> findHits(const float* mono, int numSamples, double rate, const std::atomic<bool>* cancel)
{
    std::vector<Hit> hits;
    const int step = std::max(1, static_cast<int>(rate / 1000.0));                  // 1 ms
    const int count = numSamples / step;
    if (count < 20)
        return hits;
    // the level per millisecond in five bands, each only as fast as it can be read
    struct Band { double low, high; int after; };
    static constexpr Band bands[] = { { 0.0, 130.0, 12 }, { 130.0, 500.0, 8 }, { 500.0, 2000.0, 5 }, { 2000.0, 6000.0, 4 }, { 6000.0, 0.0, 4 } };
    std::vector<double> novelty(static_cast<size_t>(count), 0.0);
    for (const auto& band : bands)
    {
        if (cancel != nullptr && cancel->load())
            return {};
        std::vector<float> x(mono, mono + numSamples);
        for (int pass = 0; pass < 2; ++pass)
        {
            if (band.low > 0.0) biquad(x, band.low, rate, true);
            if (band.high > 0.0) biquad(x, band.high, rate, false);
        }
        std::vector<double> sum(static_cast<size_t>(count) + 1, 0.0);
        for (int k = 0; k < count; ++k)
        {
            double e = 0.0;
            for (int i = 0; i < step; ++i)
                e += static_cast<double>(x[static_cast<size_t>(k * step + i)]) * x[static_cast<size_t>(k * step + i)];
            sum[static_cast<size_t>(k) + 1] = sum[static_cast<size_t>(k)] + e / step;
        }
        const auto mean = [&](int from, int to) {
            from = std::clamp(from, 0, count);
            to = std::clamp(to, from, count);
            return to > from ? (sum[static_cast<size_t>(to)] - sum[static_cast<size_t>(from)]) / (to - from) : 0.0;
        };
        // what counts as loud in this band: its hits' level, not a single peak's
        std::vector<double> levels;
        for (int k = 0; k + band.after <= count; k += band.after)
            levels.push_back(mean(k, k + band.after));
        std::sort(levels.begin(), levels.end());
        const double loud = levels[static_cast<size_t>(0.98 * static_cast<double>(levels.size() - 1))];
        const double floor = std::max(1e-9, loud * 2.5e-5);                          // 46 dB under it
        for (int k = 0; k < count; ++k)
        {
            // against the loudest of what rang just before: a buzz or a beating tail is not a hit
            const double old = std::max({ mean(k - 6, k - 1), mean(k - 14, k - 1), mean(k - 30, k - 1) }) + floor;
            const double now = mean(k, k + band.after);
            const double jump = 10.0 * std::log10(now / old);
            if (jump > 2.0)
                novelty[static_cast<size_t>(k)] += std::min(18.0, jump - 2.0) * std::clamp((10.0 * std::log10(now / floor) - 6.0) / 20.0, 0.0, 1.0);
        }
    }
    // peaks, the strongest first; one hit's body often jumps again soon after its attack
    std::vector<int> order;
    for (int k = 1; k + 1 < count; ++k)
        if (novelty[static_cast<size_t>(k)] > 4.0 && novelty[static_cast<size_t>(k)] >= novelty[static_cast<size_t>(k) - 1] && novelty[static_cast<size_t>(k)] > novelty[static_cast<size_t>(k) + 1])
            order.push_back(k);
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return novelty[static_cast<size_t>(a)] > novelty[static_cast<size_t>(b)]; });
    std::vector<int> kept;
    for (int k : order)
        if (std::none_of(kept.begin(), kept.end(), [&](int o) {
                const int apart = k - o;                                              // after a hit longer than before one
                return apart >= 0 ? apart < 22 || (apart < 50 && novelty[static_cast<size_t>(k)] < 0.3 * novelty[static_cast<size_t>(o)]) : apart > -20;
            }))
            kept.push_back(k);
    std::sort(kept.begin(), kept.end());
    for (int k : kept)
    {
        // the attack itself: where the sound first leaves what came before it
        const int from = std::max(1, (k - 5) * step), to = std::min(numSamples, (k + 9) * step);
        double before = 0.0, peak = 0.0;
        for (int i = std::max(1, from - 6 * step); i < from; ++i)
            before = std::max(before, static_cast<double>(std::fabs(mono[i] - 0.95f * mono[i - 1])));
        for (int i = from; i < to; ++i)
            peak = std::max(peak, static_cast<double>(std::fabs(mono[i] - 0.95f * mono[i - 1])));
        const double level = std::min(0.8 * peak, std::max(1.5 * before, 0.1 * peak));
        int at = from;
        while (at < to && std::fabs(mono[at] - 0.95f * mono[at - 1]) < level)
            ++at;
        // and back to where the wave last crossed zero, half a millisecond at most
        int start = at;
        while (start > 1 && at - start < step / 2 && (mono[start] > 0.0f) == (mono[start - 1] > 0.0f))
            --start;
        const int sample = std::clamp(start, 0, numSamples - 1);
        if (hits.empty() || sample > hits.back().sample + 10 * step)
            hits.push_back({ sample, static_cast<float>(novelty[static_cast<size_t>(k)]) });
    }
    return hits;
}
} // namespace polyphonic

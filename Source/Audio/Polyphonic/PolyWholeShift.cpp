// Polyphonic engine - moving everything at once.
//
// Where all the notes sounding together move by the same interval (a strummed part taken up a third, a whole
// track transposed), nothing has to be told apart: the sound is moved as it stands, note shares, pick noise and
// body together. That keeps what separation blurs - the strings' beating, the strokes - and leaves nothing behind
// at the old pitch, whatever the detector found or missed.
//
// The method is the renderer's own (peak regions moved in the spectrum, phases accumulated; Laroche & Dolson 1999)
// on the whole spectrum, stroke by stroke: the sound is cut at its attacks, each piece is moved on its own so that
// nothing spreads ahead of a stroke, a partial that starts there keeps the phase it has at the attack, and one that
// rings on from before keeps its phase running. Low partials are read with the long window that tells them apart,
// the rest with one half as long, which follows the strokes better.

#include "PolyInternal.h"

#include <functional>
#include <limits>
#include <mutex>

namespace polyphonic
{
namespace detail
{

namespace
{
using Complex = std::complex<float>;

/** Samples where a stroke starts inside [from, to): soft ones too, the stronger one where two come within 45 ms. */
std::vector<int> strokes(const std::vector<std::vector<float>>& x, int from, int to, double rate, const std::atomic<bool>* cancel)
{
    constexpr float kLeast = 6.0f;         // Hit::strength; a hard stroke has 20 and more
    std::vector<float> mono(static_cast<size_t>(to - from), 0.0f);
    for (const auto& c : x)
        for (int i = from; i < to; ++i)
            mono[static_cast<size_t>(i - from)] += c[static_cast<size_t>(i)] / static_cast<float>(x.size());
    std::vector<Hit> kept;
    for (const auto& h : findHits(mono.data(), to - from, rate, cancel))
    {
        if (h.strength < kLeast || h.sample < 0.01 * rate)
            continue;
        if (kept.empty() || h.sample - kept.back().sample >= 0.045 * rate)
            kept.push_back(h);
        else if (h.strength > kept.back().strength)
            kept.back() = h;
    }
    std::vector<int> out;
    for (const auto& h : kept)
        out.push_back(from + h.sample);
    return out;
}

/** Zero phase: Butterworth sections run forwards, then backwards. */
void smoothBelow(std::vector<float>& x, double hz, double rate, int sections)
{
    const double w = std::tan(kPi * std::min(hz, 0.45 * rate) / rate);
    for (int pass = 0; pass < 2; ++pass)
    {
        for (int s = 0; s < sections; ++s)
        {
            const double q = 2.0 * std::cos(kPi * (2 * s + 1) / (4.0 * sections)), n = 1.0 / (1.0 + q * w + w * w);
            const double b = w * w * n, a1 = 2.0 * (w * w - 1.0) * n, a2 = (1.0 - q * w + w * w) * n;
            double z1 = 0.0, z2 = 0.0;
            for (auto& v : x)
            {
                const double in = v, y = b * in + z1;
                z1 = 2.0 * b * in - a1 * y + z2;
                z2 = b * in - a2 * y;
                v = static_cast<float>(std::fabs(y) < 1e-25 ? 0.0 : y);
            }
        }
        std::reverse(x.begin(), x.end());
    }
}

/** The mean of x over `width` samples around each. */
void average(std::vector<float>& x, int width)
{
    const int n = static_cast<int>(x.size()), half = std::max(1, width / 2);
    std::vector<double> sum(static_cast<size_t>(n) + 1, 0.0);
    for (int i = 0; i < n; ++i)
        sum[static_cast<size_t>(i) + 1] = sum[static_cast<size_t>(i)] + x[static_cast<size_t>(i)];
    for (int i = 0; i < n; ++i)
    {
        const int a = std::max(0, i - half), b = std::min(n, i + half + 1);
        x[static_cast<size_t>(i)] = static_cast<float>((sum[static_cast<size_t>(b)] - sum[static_cast<size_t>(a)]) / (b - a));
    }
}

/**
 * Gives every stroke the punch it was recorded with. Moving a spectrum in pieces tears an attack, which has all of them at once: its
 * first milliseconds come out soft and late (real basses lost 7 dB of the steepness above 2 kHz). So around each stroke the
 * level of each of six bands follows the recording's own course there, counted from the band's level nearby, which
 * leaves the tone and any body or formant move as they are. `out` starts at `from`; `cuts` as in shiftWhole (the first is no stroke).
 */
void restoreBlock(const std::vector<std::vector<float>>& x, int from, const std::vector<int>& cuts, double ratio, double rate,
                    std::vector<std::vector<float>>& out, const std::atomic<bool>* cancel)
{
    static constexpr double edges[] = { 160.0, 500.0, 1200.0, 3000.0, 7000.0 };
    static constexpr double follow[] = { 6.0, 3.0, 2.0, 1.5, 1.2, 1.2 };         // ms: no faster than the band can be read
    constexpr int kBands = 6;
    constexpr double kBefore = 12.0, kFull = 25.0, kAfter = 60.0, kMost = 9.0, kOver = 2.0;   // ms, ms, ms, dB, dB
    const int n = static_cast<int>(out[0].size());
    if (cuts.size() < 2 || n < 64)
        return;
    std::vector<float> weight(static_cast<size_t>(n), 0.0f);
    for (size_t s = 1; s < cuts.size(); ++s)
        for (int i = std::max(0, cuts[s] - from - static_cast<int>((kBefore + 3.0) * 0.001 * rate)); i < std::min(n, cuts[s] - from + static_cast<int>(kAfter * 0.001 * rate)); ++i)
        {
            const double ms = (i - (cuts[s] - from)) * 1000.0 / rate;
            const double w = ms < 0.0 ? std::clamp((ms + kBefore + 3.0) / 3.0, 0.0, 1.0) : (ms < kFull ? 1.0 : 0.5 + 0.5 * std::cos(kPi * (ms - kFull) / (kAfter - kFull)));
            weight[static_cast<size_t>(i)] = std::max(weight[static_cast<size_t>(i)], static_cast<float>(w));
        }
    const size_t numCh = out.size();
    // the bands one after another: what is under each edge, less what was under the one before
    std::vector<std::vector<float>> underX(numCh, std::vector<float>(static_cast<size_t>(n), 0.0f)), underY(underX), sum(underX);
    for (int b = 0; b < kBands; ++b)
    {
        if (cancel != nullptr && cancel->load())
            return;
        std::vector<std::vector<float>> bandY(numCh);
        std::vector<float> was(static_cast<size_t>(n), 0.0f), is(was);
        parallelFor(static_cast<int>(2 * numCh), [&](int j) {
            const size_t c = static_cast<size_t>(j) / 2;
            const bool ours = j % 2 != 0;
            std::vector<float> v = ours ? out[c] : std::vector<float>(x[c].begin() + from, x[c].begin() + from + n);
            if (b < kBands - 1)
                smoothBelow(v, edges[b] * (ours ? ratio : 1.0), rate, 2);
            auto& under = ours ? underY[c] : underX[c];
            for (int i = 0; i < n; ++i)
            {
                const float all = v[static_cast<size_t>(i)];
                v[static_cast<size_t>(i)] -= under[static_cast<size_t>(i)];
                under[static_cast<size_t>(i)] = all;
            }
            if (ours)
                bandY[c] = std::move(v);
            else
            {
                static std::mutex lock;
                const std::lock_guard<std::mutex> hold(lock);
                for (int i = 0; i < n; ++i)
                    was[static_cast<size_t>(i)] += v[static_cast<size_t>(i)] * v[static_cast<size_t>(i)];
            }
        });
        for (size_t c = 0; c < numCh; ++c)
            for (int i = 0; i < n; ++i)
                is[static_cast<size_t>(i)] += bandY[c][static_cast<size_t>(i)] * bandY[c][static_cast<size_t>(i)];
        auto wasNear = was, isNear = is;
        const int fast = static_cast<int>(follow[b] * 0.001 * rate), near = static_cast<int>(0.15 * rate);
        average(was, fast), average(was, fast / 2), average(is, fast), average(is, fast / 2);
        average(wasNear, near), average(isNear, near);
        std::vector<float> gain(static_cast<size_t>(n), 0.0f);           // dB
        for (int i = 0; i < n; ++i)
            if (weight[static_cast<size_t>(i)] > 0.0f)
            {
                const double want = was[static_cast<size_t>(i)] / (wasNear[static_cast<size_t>(i)] + 1e-12) + 1e-4, have = is[static_cast<size_t>(i)] / (isNear[static_cast<size_t>(i)] + 1e-12) + 1e-4;
                double g = std::clamp(10.0 * std::log10(want / have), -2.0 * kMost, kMost);
                if (b >= 3)                                              // the highs of a stroke no louder than they were played
                    g = std::min(g, std::max(-6.0, 10.0 * std::log10((was[static_cast<size_t>(i)] + 1e-9) / (is[static_cast<size_t>(i)] + 1e-9)) + kOver));
                gain[static_cast<size_t>(i)] = static_cast<float>(weight[static_cast<size_t>(i)] * g);
            }
        average(gain, std::max(3, fast / 2));
        for (size_t c = 0; c < numCh; ++c)
            for (int i = 0; i < n; ++i)
            {
                const float g = gain[static_cast<size_t>(i)];
                sum[c][static_cast<size_t>(i)] += bandY[c][static_cast<size_t>(i)] * (g == 0.0f ? 1.0f : std::pow(10.0f, g / 20.0f));
            }
    }
    for (size_t c = 0; c < numCh; ++c)
        for (int i = 0; i < n; ++i)
            if (weight[static_cast<size_t>(i)] > 0.0f)
                out[c][static_cast<size_t>(i)] = sum[c][static_cast<size_t>(i)];
}

/** The same in blocks of 20 s, so that a whole song needs little memory. */
void restoreAttacks(const std::vector<std::vector<float>>& x, int from, const std::vector<int>& cuts, double ratio, double rate,
                    std::vector<std::vector<float>>& out, const std::atomic<bool>* cancel)
{
    const int n = static_cast<int>(out[0].size()), block = static_cast<int>(20.0 * rate), margin = static_cast<int>(0.5 * rate);
    if (n <= block + margin)
        return restoreBlock(x, from, cuts, ratio, rate, out, cancel);
    auto done = out;
    for (int a = 0; a < n; a += block)
    {
        const int lo = std::max(0, a - margin), hi = std::min(n, a + block + margin), end = std::min(n, a + block);
        std::vector<std::vector<float>> part(out.size());
        for (size_t c = 0; c < out.size(); ++c)
            part[c].assign(out[c].begin() + lo, out[c].begin() + hi);
        std::vector<int> inside{ from + lo };
        for (size_t s = 1; s < cuts.size(); ++s)
            if (cuts[s] >= from + lo - margin && cuts[s] < from + hi + margin)
                inside.push_back(cuts[s]);
        restoreBlock(x, from + lo, inside, ratio, rate, part, cancel);
        for (size_t c = 0; c < out.size(); ++c)
            std::copy(part[c].begin() + (a - lo), part[c].begin() + (end - lo), done[c].begin() + a);
    }
    out.swap(done);
}

struct Partial
{
    float bin = 0.0f;                  // its place, in bins
    float power = 0.0f;
    double turn = 0.0;                 // how far it has been turned by the end of the piece
};

/** What a peak region loses by moving a whole number of bins instead of `off` more, through both windows. */
float carrierGain(float off)
{
    // for w = sin^2 in and out: sum w^2 cos(2 pi off n / N) / sum w^2
    auto s = [](double d) { return std::fabs(d) < 1e-9 ? 1.0 : std::sin(kPi * d) / (kPi * d); };
    const double d = off;
    const double g = s(d) + (2.0 / 3.0) * (s(d - 1.0) + s(d + 1.0)) + (1.0 / 6.0) * (s(d - 2.0) + s(d + 2.0));
    return static_cast<float>(1.0 / std::max(0.5, g));
}

/**
 * Where the two windows share the spectrum of a piece: in the quietest place within a third of an octave or so of
 * `about`, so that no partial is cut in two.
 */
double quietPlace(const std::vector<std::vector<float>>& x, int from, int to, double about, double rate, int N)
{
    const int K = N / 2 + 1, lo = std::max(1, static_cast<int>(about * 0.75 * N / rate)), hi = std::min(K - 2, static_cast<int>(about * 1.4 * N / rate) + 1);
    std::vector<double> sum(static_cast<size_t>(K), 0.0);
    std::vector<float> buffer(static_cast<size_t>(N));
    std::vector<Complex> spec(static_cast<size_t>(K));
    RealFFT fft(N);
    const int step = std::max(N / 2, (to - from) / 16);
    for (int a = from; a < to; a += step)
        for (const auto& c : x)
        {
            for (int i = 0; i < N; ++i)
                buffer[static_cast<size_t>(i)] = a + i < to ? c[static_cast<size_t>(a + i)] * static_cast<float>(std::pow(std::sin(kPi * i / N), 2.0)) : 0.0f;
            fft.forward(buffer.data(), spec.data());
            for (int k = 0; k < K; ++k)
                sum[static_cast<size_t>(k)] += std::norm(spec[static_cast<size_t>(k)]);
        }
    int best = lo;
    double least = std::numeric_limits<double>::max();
    for (int k = lo; k <= hi; ++k)
    {
        const double here = sum[static_cast<size_t>(k - 1)] + sum[static_cast<size_t>(k)] + sum[static_cast<size_t>(k + 1)];
        if (here < least)
        {
            least = here;
            best = k;
        }
    }
    return best * rate / N;
}

/** One window length, for source partials below (`high` false) or above each piece's split. Adds to `out` (which starts at `from`). */
void moveBand(const std::vector<std::vector<float>>& x, int from, int to, const std::vector<int>& cuts, const std::vector<double>& splits,
              bool high, double ratio, double rate, int N, const std::function<float(double)>& tone, std::vector<std::vector<float>>& out, const std::atomic<bool>* cancel)
{
    const int H = N / 8, K = N / 2 + 1;
    const size_t numCh = x.size();
    const int fade = std::max(1, static_cast<int>(rate * 0.0015));       // longer (3 to 15 ms) dulls real bass attacks
    // applied before and after: the two pieces of a partial that rings on add up to it
    auto rise = [&](int i) { return static_cast<float>(std::sin(0.5 * kPi * i / fade)); };
    std::vector<float> window(static_cast<size_t>(N));
    for (int i = 0; i < N; ++i)
        window[static_cast<size_t>(i)] = static_cast<float>(std::pow(std::sin(kPi * i / N), 2.0));
    const float norm = static_cast<float>(1.0 / (0.375 * N / H));
    RealFFT fft(N);
    std::vector<float> buffer(static_cast<size_t>(N));
    std::vector<std::vector<Complex>> spec(numCh, std::vector<Complex>(static_cast<size_t>(K))), last(spec);
    std::vector<Complex> moved(static_cast<size_t>(K));
    std::vector<float> power(static_cast<size_t>(K));
    std::vector<float> body(static_cast<size_t>(K), 1.0f);               // each source bin's gain
    for (int k = 1; tone && k < K; ++k)
        body[static_cast<size_t>(k)] = tone(k * rate / N);
    const double turnPerBin = 2.0 * kPi * (ratio - 1.0) / N;             // per sample

    std::vector<Partial> before;                                         // how the piece before ended
    for (size_t s = 0; s < cuts.size(); ++s)
    {
        if (cancel != nullptr && cancel->load())
            return;
        const int a = cuts[s], b = s + 1 < cuts.size() ? cuts[s + 1] : to, len = b - a;
        if (len <= 0)
            continue;
        const int split = std::clamp(static_cast<int>(std::ceil(splits[s] * N / rate)), 0, K), kLow = high ? split : 0, kHigh = high ? K : split;
        const bool attack = s > 0;
        const int over = s + 1 < cuts.size() ? fade : 0;                 // it fades out under the next stroke's first moment
        const int total = len + over;
        auto sample = [&](size_t c, int i) {                             // i from the start of the piece
            if (i < 0 || i >= total || a + i >= to)
                return 0.0f;
            float v = x[c][static_cast<size_t>(a + i)];
            if (attack && i < fade)
                v *= rise(i);
            if (i >= len)
                v *= rise(fade - (i - len));
            return v;
        };
        auto read = [&](int centre, std::vector<std::vector<Complex>>& to2) {
            for (size_t c = 0; c < numCh; ++c)
            {
                for (int i = 0; i < N; ++i)                              // the centre of the frame at 0
                    buffer[static_cast<size_t>((i + N / 2) % N)] = sample(c, centre - N / 2 + i) * window[static_cast<size_t>(i)];
                fft.forward(buffer.data(), to2[c].data());
            }
        };
        std::vector<Partial> peaks;
        auto findPeaks = [&](bool advance) {
            float top = 0.0f;
            for (int k = 0; k < K; ++k)
            {
                float p = 0.0f;
                for (size_t c = 0; c < numCh; ++c)
                    p += std::norm(spec[c][static_cast<size_t>(k)]);
                power[static_cast<size_t>(k)] = p;
                top = std::max(top, p);
            }
            peaks.clear();
            if (top <= 1e-20f)
                return;
            for (int k = 2; k < K - 2; ++k)
            {
                const float p = power[static_cast<size_t>(k)];
                if (!(p > power[static_cast<size_t>(k - 1)] && p >= power[static_cast<size_t>(k + 1)] && p > power[static_cast<size_t>(k - 2)]
                      && p >= power[static_cast<size_t>(k + 2)]))
                    continue;
                const double l = std::log(power[static_cast<size_t>(k - 1)] + 1e-30), m = std::log(p + 1e-30), h = std::log(power[static_cast<size_t>(k + 1)] + 1e-30);
                double at = k + std::clamp(0.5 * (l - h) / (l - 2.0 * m + h - 1e-12), -0.5, 0.5);
                if (advance)                                             // finer: how far its phase went since the last frame
                {
                    std::complex<double> turn = 0.0;
                    for (size_t c = 0; c < numCh; ++c)
                        turn += std::complex<double>(spec[c][static_cast<size_t>(k)]) * std::conj(std::complex<double>(last[c][static_cast<size_t>(k)]));
                    double d = std::arg(turn) - 2.0 * kPi * k * H / N;
                    d -= 2.0 * kPi * std::nearbyint(d / (2.0 * kPi));
                    const double fine = k + d * N / (2.0 * kPi * H);
                    if (std::fabs(fine - at) < 0.6)
                        at = fine;
                }
                peaks.push_back({ static_cast<float>(at), p, 0.0 });
            }
        };
        auto nearest = [](const std::vector<Partial>& v, float bin) {
            const auto it = std::lower_bound(v.begin(), v.end(), bin, [](const Partial& q, float f) { return q.bin < f; });
            if (it == v.end())
                return v.empty() ? nullptr : &v.back();
            return it != v.begin() && bin - std::prev(it)->bin < it->bin - bin ? &*std::prev(it) : &*it;
        };

        // the piece's partials, read where the window first lies wholly inside it: which ring on from before, which are new
        const int settled = std::min(N / 2, len / 2);
        read(settled, spec);
        findPeaks(false);
        std::vector<Partial> anchors = peaks;
        for (auto& q : anchors)
        {
            const Partial* was = nearest(before, q.bin);
            q.turn = was != nullptr && std::fabs(was->bin - q.bin) < 1.5f && q.power < 4.0f * was->power ? was->turn : 0.0;
        }

        std::vector<Partial> running;                                    // the last frame's partials and their turns
        int runningAt = 0;
        const int first = -((N / 2 - 1) / H) * H;
        for (int centre = first; centre < total + N / 2; centre += H)
        {
            read(centre, spec);
            const bool advance = !running.empty() && centre > N / 4;
            findPeaks(advance);
            std::swap(spec, last);                                       // (`last` now holds this frame)
            if (peaks.empty())
                continue;
            for (auto& q : peaks)
            {
                const Partial* anchor = nearest(anchors, q.bin);
                if (centre <= settled || running.empty())
                {
                    const bool same = anchor != nullptr && std::fabs(anchor->bin - q.bin) < 2.0f;
                    q.turn = (same ? anchor->turn : 0.0) + turnPerBin * (same ? anchor->bin : q.bin) * centre;
                    continue;
                }
                const Partial* was = nearest(running, q.bin);
                q.turn = was != nullptr && std::fabs(was->bin - q.bin) <= 3.0f ? was->turn + turnPerBin * q.bin * (centre - runningAt)
                                                                               : turnPerBin * q.bin * centre;
            }
            for (size_t c = 0; c < numCh; ++c)
            {
                std::fill(moved.begin(), moved.end(), Complex{});
                for (size_t i = 0; i < peaks.size(); ++i)
                {
                    const int lo = std::max(kLow, i == 0 ? 0 : (static_cast<int>(std::lround(peaks[i - 1].bin)) + static_cast<int>(std::lround(peaks[i].bin))) / 2 + 1);
                    const int hi = std::min(kHigh, i + 1 == peaks.size() ? K : (static_cast<int>(std::lround(peaks[i].bin)) + static_cast<int>(std::lround(peaks[i + 1].bin))) / 2 + 1);
                    const double by = (ratio - 1.0) * peaks[i].bin;
                    const int shift = static_cast<int>(std::lround(by));
                    const float gain = carrierGain(static_cast<float>(by - shift));
                    const Complex turn(gain * static_cast<float>(std::cos(peaks[i].turn)), gain * static_cast<float>(std::sin(peaks[i].turn)));
                    for (int k = lo; k < hi; ++k)
                        if (k + shift > 0 && k + shift < K - 1)
                            moved[static_cast<size_t>(k + shift)] += last[c][static_cast<size_t>(k)] * turn * body[static_cast<size_t>(k)];
                }
                fft.inverse(moved.data(), buffer.data());
                for (int i = 0; i < N; ++i)
                {
                    const int at = centre - N / 2 + i;
                    if (at < 0 || at >= total || a + at >= to)
                        continue;
                    float g = window[static_cast<size_t>(i)] * norm;
                    if (attack && at < fade)                             // nothing ahead of the stroke
                        g *= rise(at);
                    if (at >= len)
                        g *= rise(fade - (at - len));
                    out[c][static_cast<size_t>(a + at - from)] += buffer[static_cast<size_t>((i + N / 2) % N)] * g;
                }
            }
            running = peaks;
            runningAt = centre;
            if (centre <= std::max(settled, len - N / 2))                // the last frame that is all this piece
            {
                before = peaks;
                for (auto& q : before)
                    q.turn += turnPerBin * q.bin * (len - centre);
            }
        }
    }
}
} // namespace

std::vector<std::vector<float>> shiftWhole(const std::vector<std::vector<float>>& channels, int from, int to, double semitones,
                                           const Params& p, const std::atomic<bool>* cancel, const std::vector<float>& body, double formant)
{
    std::vector<std::vector<float>> out(channels.size(), std::vector<float>(static_cast<size_t>(std::max(0, to - from)), 0.0f));
    if (channels.empty() || to <= from)
        return out;
    std::vector<int> cuts{ from };
    for (int at : strokes(channels, from, to, p.sampleRate, cancel))
        if (at - cuts.back() > p.sampleRate * 0.02)
            cuts.push_back(at);
    const double ratio = std::pow(2.0, semitones / 12.0);
    std::vector<double> splits(cuts.size(), 0.0);
    if (p.wholeSplitHz > 0.0)
        parallelFor(static_cast<int>(cuts.size()), [&](int s) {
            const size_t i = static_cast<size_t>(s);
            splits[i] = quietPlace(channels, cuts[i], i + 1 < cuts.size() ? cuts[i + 1] : to, p.wholeSplitHz, p.sampleRate, p.fftSize);
        });
    std::function<float(double)> tone;
    if (!body.empty() && ((semitones != 0.0 && p.bodyHold > 0.0f) || formant != 0.0))
        tone = [&, level = bodyLevel(body, semitones, p.bodyHold, formant)](double hz) { return level * bodyGain(body, hz, semitones, p.bodyHold, formant); };
    auto low = out;
    parallelFor(2, [&](int band) {
        if (band == 0)
            moveBand(channels, from, to, cuts, splits, false, ratio, p.sampleRate, p.fftSize, tone, low, cancel);
        else
            moveBand(channels, from, to, cuts, splits, true, ratio, p.sampleRate, p.fftSize / 2, tone, out, cancel);
    });
    for (size_t c = 0; c < out.size(); ++c)
        for (size_t i = 0; i < out[c].size(); ++i)
            out[c][i] += low[c][i];
    if (semitones != 0.0)
        restoreAttacks(channels, from, cuts, ratio, p.sampleRate, out, cancel);
    return out;
}

std::vector<WholeSpan> wholeSpans(const Analysis& A, const std::vector<std::vector<float>>& channels, const std::map<int, NoteEdit>& edits)
{
    std::vector<WholeSpan> spans;
    const Params& p = A.params;
    if (p.wholeNotes <= 0 || edits.empty() || channels.empty())
        return spans;
    // a plain move of a note: nothing else about it changes
    auto plain = [&](int i) -> const NoteEdit* {
        const auto it = edits.find(i);
        if (it == edits.end())
            return nullptr;
        const auto& e = it->second;
        const bool ok = (e.semitones != 0.0f || e.formant != 0.0f) && std::fabs(e.semitones) <= 12.0f && e.pitchCurve.empty() && !e.mute && !e.preserveFormants
                     && e.timeOffsetSeconds == 0.0 && e.stretch == 1.0f && e.takeBackground && e.copyOf < 0;
        return ok ? &e : nullptr;
    };
    std::vector<int> order;
    for (int i = 0; i < static_cast<int>(A.notes.size()); ++i)
        if (A.notes[static_cast<size_t>(i)].active && A.notes[static_cast<size_t>(i)].endFrame >= A.notes[static_cast<size_t>(i)].startFrame)
            order.push_back(i);
    if (order.empty())
        return spans;
    auto note = [&](int i) -> const Note& { return A.notes[static_cast<size_t>(i)]; };
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return note(a).startFrame < note(b).startFrame; });
    // strokes: notes that start together
    struct Stroke
    {
        int start = 0, next = 0;       // frames
        std::vector<int> begins, rings;
    };
    std::vector<Stroke> all;
    const int together = std::max(1, static_cast<int>(std::lround(0.05 * p.sampleRate / p.hop)));
    for (int i : order)
    {
        if (all.empty() || note(i).startFrame - all.back().start > together)
        {
            all.push_back({});
            all.back().start = note(i).startFrame;
        }
        all.back().begins.push_back(i);
    }
    const int longest = static_cast<int>(std::lround(0.12 * p.sampleRate / p.hop));
    int lastEnd = 0;
    for (int i : order)
        lastEnd = std::max(lastEnd, note(i).endFrame);
    for (size_t s = 0; s < all.size(); ++s)
        all[s].next = s + 1 < all.size() ? all[s + 1].start : lastEnd + 1;
    for (int i : order)
        for (auto& s : all)
        {
            if (s.start <= note(i).startFrame)
                continue;
            if (s.start > note(i).endFrame)
                break;
            // rings into it for more than a moment
            if (std::min(note(i).endFrame + 1, s.next) - s.start >= std::min(longest, std::max(1, (s.next - s.start) / 2)))
                s.rings.push_back(i);
        }
    const int numSamples = static_cast<int>(channels[0].size());
    auto edge = [&](const Stroke& s) {                                   // just before its attack
        double rise = 0.0;
        const double at = attackFrame(channels, s.start, p, &rise);
        return std::clamp(static_cast<int>(std::lround((rise >= 10.0 ? at : s.start - 2.0) * p.hop)), 0, numSamples);
    };
    for (size_t s = 0; s < all.size();)
    {
        const NoteEdit* like = plain(all[s].begins.front());
        auto fits = [&](const Stroke& k) {
            auto same = [&](int i) {
                const auto* e = plain(i);
                return e != nullptr && e->semitones == like->semitones && e->gainDb == like->gainDb && e->formant == like->formant && e->shape == like->shape;
            };
            return std::all_of(k.begins.begin(), k.begins.end(), same) && std::all_of(k.rings.begin(), k.rings.end(), same);
        };
        if (like == nullptr || !fits(all[s]))
        {
            ++s;
            continue;
        }
        size_t e = s;
        size_t most = 0;
        WholeSpan w;
        w.semitones = like->semitones;
        w.gainDb = like->gainDb;
        w.formant = like->formant;
        w.shape = like->shape;
        const bool shaped = !like->shape.isFlat();                       // each stroke then has its own fades
        for (; e < all.size() && fits(all[e]) && !(shaped && e > s); ++e)
        {
            most = std::max(most, all[e].begins.size() + all[e].rings.size());
            w.notes.insert(w.notes.end(), all[e].begins.begin(), all[e].begins.end());
        }
        // fewer, even one note on its own, where they start out of near silence and so does what follows: nothing else
        // sounds that would move along
        auto clear = [&](const Stroke& k) {
            double rise = 0.0;
            attackFrame(channels, k.start, p, &rise);
            return rise >= p.wholeRise;
        };
        const bool alone = p.wholeRise > 0.0 && std::all_of(all.begin() + static_cast<std::ptrdiff_t>(s), all.begin() + static_cast<std::ptrdiff_t>(e), clear)
                        && (e >= all.size() || clear(all[e]));
        if (alone || static_cast<int>(most) >= p.wholeNotes || static_cast<int>(w.notes.size()) >= p.wholeRun)
        {
            w.from = edge(all[s]);
            if (e < all.size())
                w.to = edge(all[e]);
            else
            {
                // after the last note its room rings out; then back to the recording
                w.to = std::min(numSamples, static_cast<int>(lastEnd * static_cast<double>(p.hop) + 2.0 * p.sampleRate));
                w.fadeOut = static_cast<int>(p.sampleRate);
            }
            if (shaped)
            {
                int last = 0;
                for (int i : all[s].begins)
                    last = std::max(last, note(i).endFrame);
                w.shapeEnd = std::min(w.to, last * p.hop);
                // the recording is out before the attack: a soft start would let a sliver of it through
                w.shapeFrom = w.from;
                w.from = std::max(0, w.from - static_cast<int>(0.0015 * p.sampleRate));
            }
            if (w.to > w.from)
                spans.push_back(std::move(w));
        }
        s = e;
    }
    return spans;
}

} // namespace detail
} // namespace polyphonic

// Polyphonic engine - sound model: a pitch-informed harmonic NMF (after Ewert & Mueller 2012) that gives each
// note its share of the bins around its partials.

#include "PolyInternal.h"

namespace polyphonic
{
namespace detail
{

namespace
{
// Magnitude of the Hann window's transform at a fractional bin offset, 1 at the centre.
inline float hannLobe(float d)
{
    d = std::fabs(d);
    if (d >= 2.0f)
        return 0.0f;
    if (d < 1e-6f)
        return 1.0f;
    const float den = 1.0f - d * d;
    if (std::fabs(den) < 1e-5f)
        return 0.5f;
    const float x = static_cast<float>(kPi) * d;
    return std::fabs(std::sin(x) / x / den);
}

inline int roundHalfEven(float v) { return static_cast<int>(std::nearbyint(v)); }

struct Entry
{
    int t, k, note, harm, seg;
    float phi, kc;
};
} // namespace

namespace
{
// Learned shares. `contrib` holds each entry's model power; `order` lists the entries cell by cell.
void refineShares(const ShareRefiner& refiner, const std::vector<Candidate>& notes, const std::vector<int>& idx,
                  const std::vector<Entry>& entries, const std::vector<size_t>& order, const std::vector<int>& cell,
                  const std::vector<double>& contrib, const std::vector<double>& cellV, const std::vector<double>& cellNoise,
                  const std::vector<int>& first, const std::vector<int>& last, int H, std::vector<float>& shares)
{
    constexpr int W = SharePatch::kWidth;
    constexpr float kShareFrom = 0.01f;    // others at this share of the bin: the learned share counts in full
    const int N = static_cast<int>(idx.size());
    // per entry: the whole model magnitude of its note in its cell (neighbouring harmonics can meet there), and of the others
    std::vector<float> self(entries.size()), others(entries.size()), part(entries.size());
    for (size_t q = 0; q < order.size();)
    {
        size_t r = q;
        while (r < order.size() && cell[order[r]] == cell[order[q]])
            ++r;
        double all = 0.0;
        for (size_t s = q; s < r; ++s)
            all += std::sqrt(contrib[order[s]]);
        for (size_t s = q; s < r; ++s)
        {
            double own = 0.0;
            for (size_t u = q; u < r; ++u)
                if (entries[order[u]].note == entries[order[s]].note)
                    own += std::sqrt(contrib[order[u]]);
            self[order[s]] = static_cast<float>(own);
            others[order[s]] = static_cast<float>(std::max(0.0, all - own));
            part[order[s]] = static_cast<float>(std::sqrt(contrib[order[s]]) / (own + 1e-30));
        }
        q = r;
    }
    std::vector<std::vector<size_t>> byNote(static_cast<size_t>(N));
    for (size_t e = 0; e < entries.size(); ++e)
        byNote[static_cast<size_t>(entries[e].note)].push_back(e);
    std::vector<float> learned(entries.size(), -1.0f);
    for (int q = 0; q < N; ++q)
    {
        const auto& own = byNote[static_cast<size_t>(q)];
        if (own.empty())
            continue;
        SharePatch s;
        s.note = idx[static_cast<size_t>(q)];
        const auto& n = notes[static_cast<size_t>(s.note)];
        s.firstFrame = first[static_cast<size_t>(q)];
        s.frames = last[static_cast<size_t>(q)] - s.firstFrame + 1;
        // a note on its own needs no dividing
        bool meets = false;
        for (size_t e : own)
        {
            s.harmonics = std::max(s.harmonics, entries[e].harm + 1);
            meets = meets || others[e] > 0.1f * kShareFrom * static_cast<float>(cellV[static_cast<size_t>(cell[e])]);
        }
        if (!meets)
            continue;
        s.harmonics = std::min(s.harmonics, H);
        s.startFrame = n.start;
        s.endFrame = n.end;
        s.midi = n.midi();
        s.self.assign(s.cells(), 0.0f);
        s.others = s.noise = s.self;
        s.mix.assign(s.cells(), -1.0f);
        s.bin.assign(static_cast<size_t>(s.frames) * s.harmonics, 0);
        s.offset.assign(s.bin.size(), 0.0f);
        auto place = [&](const Entry& en) {
            const int o = en.k - roundHalfEven(en.kc) + W / 2;
            return o < 0 || o >= W ? static_cast<size_t>(-1)
                                   : (static_cast<size_t>(en.t - s.firstFrame) * s.harmonics + static_cast<size_t>(en.harm)) * W + static_cast<size_t>(o);
        };
        for (size_t e : own)
        {
            const size_t i = place(entries[e]);
            if (i == static_cast<size_t>(-1))
                continue;
            s.self[i] = self[e];
            s.others[i] = others[e];
            s.noise[i] = static_cast<float>(cellNoise[static_cast<size_t>(cell[e])]);
            s.mix[i] = static_cast<float>(cellV[static_cast<size_t>(cell[e])]);
            s.bin[i / W] = roundHalfEven(entries[e].kc);
            s.offset[i / W] = entries[e].kc - static_cast<float>(roundHalfEven(entries[e].kc));
        }
        std::vector<float> share;
        if (!refiner(s, share) || share.size() != s.cells())
            continue;                  // this note keeps the model's own
        for (size_t e : own)
        {
            const size_t i = place(entries[e]);
            if (i != static_cast<size_t>(-1))
            {
                // only where another note is there to share with: elsewhere the model's own answer is the better one
                const float mix = s.mix[i], met = std::clamp(s.others[i] / (kShareFrom * mix + 1e-12f), 0.0f, 1.0f);
                learned[e] = met * std::clamp(share[i], 0.0f, 1.0f) * part[e] + (1.0f - met) * shares[e];
            }
        }
    }
    // the network divides what the notes have there; how much that is together, the model has already said
    // (left to itself it claims a little less than all, which stays behind when a whole chord is moved)
    for (size_t q = 0; q < order.size();)
    {
        size_t r = q;
        float before = 0.0f, sum = 0.0f;
        bool any = false;
        for (; r < order.size() && cell[order[r]] == cell[order[q]]; ++r)
        {
            const size_t e = order[r];
            any = any || learned[e] >= 0.0f;
            before += shares[e];
            sum += learned[e] >= 0.0f ? learned[e] : shares[e];
        }
        const float k = sum > 1e-6f ? std::min(before, 1.0f) / sum : 0.0f;
        for (size_t s = q; any && k > 0.0f && s < r; ++s)
        {
            const size_t e = order[s];
            shares[e] = std::min(1.0f, (learned[e] >= 0.0f ? learned[e] : shares[e]) * k);
        }
        q = r;
    }
}

// One NMF solve over frames [lo, hi) for the notes in `idx`; masks are stored for [coreLo, coreHi).
void nmfBlock(const Context& ctx, const std::vector<Candidate>& notes, const std::vector<int>& idx,
              int lo, int hi, int coreLo, int coreHi, Analysis& out)
{
    const Params& p = ctx.p;
    const int K = ctx.numBins;
    const float binHz = static_cast<float>(p.sampleRate / p.fftSize);
    const int H = p.nmfHarmonics;
    const int kmax = std::min(K - 2, static_cast<int>(p.nmfMaxHz / binHz));
    const int segLen = std::max(1, static_cast<int>(std::lround(p.nmfSegmentSeconds * p.sampleRate / p.hop)));
    const int N = static_cast<int>(idx.size());
    const auto& pk = ctx.peaks;

    std::vector<Entry> entries;
    std::vector<int> nseg(static_cast<size_t>(N), 1), first(static_cast<size_t>(N)), last(static_cast<size_t>(N)), gOff(static_cast<size_t>(N) + 1, 0);
    for (int q = 0; q < N; ++q)
    {
        const auto& n = notes[static_cast<size_t>(idx[static_cast<size_t>(q)])];
        const int a = std::max({0, n.start - p.preFrames, lo});
        const int b = std::min({ctx.numFrames - 1, n.end + p.postFrames, hi - 1});
        first[static_cast<size_t>(q)] = a;
        last[static_cast<size_t>(q)] = std::max(a, b);
        nseg[static_cast<size_t>(q)] = 1 + (std::max(a, b) - a) / segLen;
        gOff[static_cast<size_t>(q) + 1] = gOff[static_cast<size_t>(q)] + (std::max(a, b) - a + 1);
        for (int t = a; t <= b; ++t)
        {
            const float f0 = n.f0At(t);
            for (int h = 1; h <= H; ++h)
            {
                const float fh = static_cast<float>(f0 * h * std::sqrt(1.0 + n.B * h * h));
                if (!(fh < std::min(p.nmfMaxHz, static_cast<float>(p.sampleRate / 2 - 200))))
                    continue;
                float kc = fh / binHz;
                if (pk.begin(t) < pk.end(t))
                {
                    const int j = pk.nearest(t, kc);
                    const float tol = std::min(std::max(1.0f, 0.01f * kc), 0.35f * f0 / binHz);
                    if (std::fabs(pk.fbin[static_cast<size_t>(j)] - kc) < tol)
                        kc = pk.fbin[static_cast<size_t>(j)];
                }
                const int k0 = roundHalfEven(kc);
                for (int o = -p.nmfHalfWidth; o <= p.nmfHalfWidth; ++o)
                {
                    const int kk = k0 + o;
                    const float d = std::fabs(static_cast<float>(kk) - kc);
                    const float phi = std::max(hannLobe(d), p.nmfSkirt / (1.0f + d));
                    if (kk < 1 || kk > kmax || phi <= 1e-3f)
                        continue;
                    entries.push_back({t, kk, q, h - 1, (t - a) / segLen, phi, kc});
                }
            }
        }
    }
    if (entries.empty())
        return;
    int maxSeg = 1;
    for (int s : nseg)
        maxSeg = std::max(maxSeg, s);
    auto wIndex = [&](int n, int s, int h) { return (static_cast<size_t>(n) * maxSeg + static_cast<size_t>(s)) * H + static_cast<size_t>(h); };
    auto gIndex = [&](int n, int t) { return static_cast<size_t>(gOff[static_cast<size_t>(n)] + (t - first[static_cast<size_t>(n)])); };
    std::vector<double> W(static_cast<size_t>(N) * maxSeg * H, 0.0), numW(W.size()), denW(W.size());
    for (int q = 0; q < N; ++q)
        for (int s = 0; s < nseg[static_cast<size_t>(q)]; ++s)
            for (int h = 0; h < H; ++h)
                W[wIndex(q, s, h)] = 1.0 / (h + 1);
    std::vector<double> G(static_cast<size_t>(gOff.back()), 0.05), numG(G.size()), denG(G.size());

    // cells: distinct (t, k) touched by the model
    std::vector<size_t> flat(entries.size()), order(entries.size());
    for (size_t e = 0; e < entries.size(); ++e)
    {
        flat[e] = static_cast<size_t>(entries[e].t) * K + static_cast<size_t>(entries[e].k);
        order[e] = e;
    }
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return flat[a] < flat[b]; });
    std::vector<int> cell(entries.size());
    int numCells = 0;
    for (size_t q = 0; q < order.size(); ++q)
    {
        if (q > 0 && flat[order[q]] != flat[order[q - 1]])
            ++numCells;
        cell[order[q]] = numCells;
    }
    ++numCells;
    std::vector<double> Vh(static_cast<size_t>(numCells)), cellV(static_cast<size_t>(numCells)), cellNoise(static_cast<size_t>(numCells));
    {
        // magnitude and noise floor for this block only (recomputed: nothing frame-sized is kept)
        StftFrames frames(ctx.audio, ctx.numSamples, p);
        Matrix magB(hi - lo, K), noiseB(hi - lo, K);
        std::vector<std::complex<float>> spec(static_cast<size_t>(K));
        std::vector<float> scratch;
        for (int t = lo; t < hi; ++t)
        {
            frames.spectrum(t, spec.data());
            float* m = magB.row(t - lo);
            for (int k = 0; k < K; ++k)
                m[k] = std::abs(spec[static_cast<size_t>(k)]);
            medianRow(m, K, p.noiseMedianBins, noiseB.row(t - lo), scratch);
        }
        for (size_t e = 0; e < entries.size(); ++e)
        {
            cellV[static_cast<size_t>(cell[e])] = magB.at(entries[e].t - lo, entries[e].k);
            cellNoise[static_cast<size_t>(cell[e])] = noiseB.at(entries[e].t - lo, entries[e].k);
        }
    }
    const double eps = 1e-12;
    std::vector<double> contrib(entries.size());
    auto evaluate = [&]() {
        for (int c = 0; c < numCells; ++c)
            Vh[static_cast<size_t>(c)] = cellNoise[static_cast<size_t>(c)];
        for (size_t e = 0; e < entries.size(); ++e)
        {
            const auto& en = entries[e];
            contrib[e] = G[gIndex(en.note, en.t)] * W[wIndex(en.note, en.seg, en.harm)] * en.phi;
            Vh[static_cast<size_t>(cell[e])] += contrib[e];
        }
    };
    std::vector<double> tmp(static_cast<size_t>(maxSeg) * H);
    for (int it = 0; it < p.nmfIterations; ++it)
    {
        evaluate();
        std::fill(numW.begin(), numW.end(), 0.0);
        std::fill(denW.begin(), denW.end(), 0.0);
        for (size_t e = 0; e < entries.size(); ++e)
        {
            const auto& en = entries[e];
            const double r = cellV[static_cast<size_t>(cell[e])] / (Vh[static_cast<size_t>(cell[e])] + eps);
            const double g = G[gIndex(en.note, en.t)] * en.phi;
            numW[wIndex(en.note, en.seg, en.harm)] += g * r;
            denW[wIndex(en.note, en.seg, en.harm)] += g;
        }
        for (size_t i = 0; i < W.size(); ++i)
            W[i] *= numW[i] / (denW[i] + eps);
        for (int q = 0; q < N; ++q)
        {
            const int ns = nseg[static_cast<size_t>(q)];
            if (ns > 1)
            {
                for (int s = 0; s < ns; ++s)
                    for (int h = 0; h < H; ++h)
                    {
                        const double l = W[wIndex(q, std::max(0, s - 1), h)], c = W[wIndex(q, s, h)], r = W[wIndex(q, std::min(ns - 1, s + 1), h)];
                        tmp[static_cast<size_t>(s) * H + static_cast<size_t>(h)] = 0.5 * c + 0.25 * (l + r);
                    }
                for (int s = 0; s < ns; ++s)
                    for (int h = 0; h < H; ++h)
                        W[wIndex(q, s, h)] = tmp[static_cast<size_t>(s) * H + static_cast<size_t>(h)];
            }
            double meanScale = 0.0;
            for (int s = 0; s < ns; ++s)
            {
                double sum = eps;
                for (int h = 0; h < H; ++h)
                    sum += W[wIndex(q, s, h)];
                for (int h = 0; h < H; ++h)
                    W[wIndex(q, s, h)] /= sum;
                meanScale += sum;
            }
            meanScale /= ns;
            for (int g = gOff[static_cast<size_t>(q)]; g < gOff[static_cast<size_t>(q) + 1]; ++g)
                G[static_cast<size_t>(g)] *= meanScale;
        }
        evaluate();
        std::fill(numG.begin(), numG.end(), 0.0);
        std::fill(denG.begin(), denG.end(), 0.0);
        for (size_t e = 0; e < entries.size(); ++e)
        {
            const auto& en = entries[e];
            const double r = cellV[static_cast<size_t>(cell[e])] / (Vh[static_cast<size_t>(cell[e])] + eps);
            const double w = W[wIndex(en.note, en.seg, en.harm)] * en.phi;
            numG[gIndex(en.note, en.t)] += w * r;
            denG[gIndex(en.note, en.t)] += w;
        }
        for (size_t i = 0; i < G.size(); ++i)
            G[i] *= numG[i] / (denG[i] + eps);
    }
    evaluate();

    // shares by power: a bin one note clearly owns goes to it almost whole
    auto square = [](double v) { return v * v; };
    for (int c = 0; c < numCells; ++c)
        Vh[static_cast<size_t>(c)] = square(p.shareNoise * cellNoise[static_cast<size_t>(c)]);
    for (size_t e = 0; e < entries.size(); ++e)
    {
        contrib[e] = square(contrib[e]);
        Vh[static_cast<size_t>(cell[e])] += contrib[e];
    }
    // where the notes explain next to nothing of a bin, a note nobody detected sounds there: it stays
    for (int c = 0; c < numCells; ++c)
        Vh[static_cast<size_t>(c)] = std::max(Vh[static_cast<size_t>(c)], square(p.unexplainedBelow * cellV[static_cast<size_t>(c)]));

    std::vector<float> shares(entries.size());
    for (size_t e = 0; e < entries.size(); ++e)
        shares[e] = static_cast<float>(contrib[e] / (Vh[static_cast<size_t>(cell[e])] + 1e-30));
    if (p.refiner && *p.refiner)
        refineShares(*p.refiner, notes, idx, entries, order, cell, contrib, cellV, cellNoise, first, last, H, shares);

    std::vector<size_t> byKey;
    for (size_t e = 0; e < entries.size(); ++e)
        if (entries[e].t >= coreLo && entries[e].t < coreHi)
            byKey.push_back(e);
    std::sort(byKey.begin(), byKey.end(), [&](size_t a, size_t b) {
        const auto& x = entries[a];
        const auto& y = entries[b];
        if (x.note != y.note) return x.note < y.note;
        if (x.t != y.t) return x.t < y.t;
        if (x.harm != y.harm) return x.harm < y.harm;
        return x.k < y.k;
    });
    size_t q = 0;
    while (q < byKey.size())
    {
        const auto& e0 = entries[byKey[q]];
        size_t r = q;
        int kLo = e0.k, kHi = e0.k;
        while (r < byKey.size() && entries[byKey[r]].note == e0.note && entries[byKey[r]].t == e0.t && entries[byKey[r]].harm == e0.harm)
        {
            kLo = std::min(kLo, entries[byKey[r]].k);
            kHi = std::max(kHi, entries[byKey[r]].k);
            ++r;
        }
        auto& nm = out.masks[static_cast<size_t>(idx[static_cast<size_t>(e0.note)])];
        PartialMask pm;
        pm.frame = e0.t;
        pm.harmonic = e0.harm + 1;
        pm.lo = kLo;
        pm.count = kHi - kLo + 1;
        pm.weightOffset = static_cast<int>(nm.weights.size());
        pm.freqHz = e0.kc * binHz;
        pm.amplitude = static_cast<float>(G[gIndex(e0.note, e0.t)] * W[wIndex(e0.note, e0.seg, e0.harm)]);
        nm.weights.resize(nm.weights.size() + static_cast<size_t>(pm.count), 0.0f);
        for (size_t s = q; s < r; ++s)
        {
            const size_t e = byKey[s];
            nm.weights[static_cast<size_t>(pm.weightOffset + entries[e].k - kLo)] =
                shares[e];
        }
        nm.partials.push_back(pm);
        q = r;
    }
}
} // namespace

// Notes only interact where they overlap in time, so the NMF is solved in blocks of a few seconds
// (with margins) to bound memory on long recordings. A recording shorter than one block is
// solved in one piece.
namespace
{
constexpr double kBodyFromHz = 30.0;
constexpr int kBodyPerOctave = 12, kBodySteps = 9 * kBodyPerOctave + 4;
} // namespace

std::vector<float> bodyTone(const float* mono, int numSamples, double sampleRate)
{
    int N = 1024;
    while (N < sampleRate * 0.35)
        N *= 2;
    if (mono == nullptr || numSamples < N)
        return {};
    const int K = N / 2 + 1, frames = 1 + (numSamples - N) / (N / 2);
    const auto window = hannPeriodic(N);
    const int parts = std::min(16, frames);
    std::vector<std::vector<double>> sums(static_cast<size_t>(parts), std::vector<double>(static_cast<size_t>(K), 0.0));
    parallelFor(parts, [&](int part) {
        RealFFT fft(N);
        std::vector<float> buffer(static_cast<size_t>(N));
        std::vector<std::complex<float>> spec(static_cast<size_t>(K));
        auto& sum = sums[static_cast<size_t>(part)];
        for (int f = part; f < frames; f += parts)
        {
            const float* x = mono + static_cast<size_t>(f) * static_cast<size_t>(N / 2);
            for (int i = 0; i < N; ++i)
                buffer[static_cast<size_t>(i)] = x[i] * window[static_cast<size_t>(i)];
            fft.forward(buffer.data(), spec.data());
            for (int k = 0; k < K; ++k)
                sum[static_cast<size_t>(k)] += std::norm(spec[static_cast<size_t>(k)]);
        }
    });
    std::vector<double> power(static_cast<size_t>(K), 0.0), octave(static_cast<size_t>(K), 0.0);
    double total = 0.0;
    for (int k = 1; k < K; ++k)
    {
        for (const auto& s : sums)
            power[static_cast<size_t>(k)] += s[static_cast<size_t>(k)];
        total += power[static_cast<size_t>(k)];
        octave[static_cast<size_t>(k)] = std::log2(k * sampleRate / N / kBodyFromHz) * kBodyPerOctave;
    }
    if (!(total > 1e-12 * frames))                                      // silence
        return {};
    // per octave, smoothed by a bell a third of an octave wide
    const double sigma = kBodyPerOctave / 6.0;
    std::vector<float> body(static_cast<size_t>(kBodySteps));
    for (int b = 0; b < kBodySteps; ++b)
    {
        double top = 0.0, weight = 0.0;
        const double hz = kBodyFromHz * std::pow(2.0, static_cast<double>(b) / kBodyPerOctave), span = std::pow(2.0, 4.0 * sigma / kBodyPerOctave);
        const int lo = std::max(1, static_cast<int>(hz / span * N / sampleRate)), hi = std::min(K - 1, static_cast<int>(hz * span * N / sampleRate) + 1);
        for (int k = lo; k <= hi; ++k)
        {
            const double d = (octave[static_cast<size_t>(k)] - b) / sigma, w = std::exp(-0.5 * d * d);
            top += w * power[static_cast<size_t>(k)];
            weight += w / k;
        }
        body[static_cast<size_t>(b)] = static_cast<float>(10.0 * std::log10((weight > 0.0 ? top / weight : 0.0) + total * 1e-12));
    }
    // below the lowest strong notes there is nothing to read the body from: as there; the same above the last band in the file
    const float strong = *std::max_element(body.begin(), body.end()) - 10.0f;
    const auto low = std::find_if(body.begin(), body.end(), [&](float v) { return v > strong; });
    std::fill(body.begin(), low, *low);
    const int last = std::clamp(static_cast<int>(std::log2(0.45 * sampleRate / kBodyFromHz) * kBodyPerOctave), 1, kBodySteps - 1);
    std::fill(body.begin() + last, body.end(), body[static_cast<size_t>(last)]);
    // Gaps up to half an octave are the space between the notes played, not the body: bridged (a recording of a few notes
    // would otherwise lose each one as it leaves its own peak), then smoothed a little.
    auto widest = [&](const std::vector<float>& v, int before, int after, bool top) {
        std::vector<float> r(v.size());
        for (int b = 0; b < kBodySteps; ++b)
        {
            const auto lo = v.begin() + std::max(0, b - before), hi = v.begin() + std::min(kBodySteps, b + after + 1);
            r[static_cast<size_t>(b)] = top ? *std::max_element(lo, hi) : *std::min_element(lo, hi);
        }
        return r;
    };
    const auto bridged = widest(widest(body, 3, 3, true), 3, 3, false);
    for (int b = 0; b < kBodySteps; ++b)
    {
        double sum = 0.0, weight = 0.0;
        for (int d = -3; d <= 3; ++d)
        {
            const double w = std::exp(-0.5 * d * d / 2.25);
            sum += w * bridged[static_cast<size_t>(std::clamp(b + d, 0, kBodySteps - 1))];
            weight += w;
        }
        body[static_cast<size_t>(b)] = static_cast<float>(sum / weight);
    }
    // How much of this is the body and how much the few notes played? Where they are few, most of the range between 100 Hz and 3 kHz
    // lies empty, and the curve is drawn towards a broad one, which a move of a few semitones hardly changes.
    int heard = 0, looked = 0;
    for (int b = static_cast<int>(std::log2(100.0 / kBodyFromHz) * kBodyPerOctave); b < std::min(last, static_cast<int>(std::log2(3000.0 / kBodyFromHz) * kBodyPerOctave)); ++b)
    {
        const double hz = kBodyFromHz * std::pow(2.0, static_cast<double>(b) / kBodyPerOctave);
        const int lo = std::max(1, static_cast<int>(std::floor(hz * 0.97 * N / sampleRate))), hi = std::min(K - 1, static_cast<int>(std::ceil(hz * 1.03 * N / sampleRate)));
        double sum = 0.0, weight = 0.0;
        for (int k = lo; k <= hi; ++k)
        {
            sum += power[static_cast<size_t>(k)];
            weight += 1.0 / k;
        }
        ++looked;
        heard += 10.0 * std::log10(sum / weight + total * 1e-12) > body[static_cast<size_t>(b)] - 12.0;
    }
    const double trust = std::clamp((static_cast<double>(heard) / std::max(1, looked) - 0.3) / 0.4, 0.0, 1.0);
    if (trust < 1.0)
    {
        std::vector<float> broad(body.size());
        for (int b = 0; b < kBodySteps; ++b)
        {
            double sum = 0.0, weight = 0.0;
            for (int d = -36; d <= 36; ++d)
            {
                const double w = std::exp(-0.5 * d * d / 144.0);
                sum += w * body[static_cast<size_t>(std::clamp(b + d, 0, kBodySteps - 1))];
                weight += w;
            }
            broad[static_cast<size_t>(b)] = static_cast<float>(sum / weight);
        }
        for (size_t b = 0; b < body.size(); ++b)
            body[b] = static_cast<float>(broad[b] + trust * (body[b] - broad[b]));
    }
    return body;
}

float bodyGain(const std::vector<float>& body, double hz, double semitones, double hold, double formant)
{
    if (body.empty() || hz <= 0.0)
        return 1.0f;
    auto at = [&](double octaves) {
        const double x = std::clamp(octaves * kBodyPerOctave, 0.0, static_cast<double>(body.size() - 1));
        const size_t i = std::min(body.size() - 2, static_cast<size_t>(x));
        return body[i] + (x - static_cast<double>(i)) * (body[i + 1] - body[i]);
    };
    const double from = std::log2(hz / kBodyFromHz), to = from + semitones / 12.0;
    // held as Params::bodyHold says, more of it at the top, where a lowered guitar or bass went dull; a formant move is
    // wanted in full
    constexpr double kTop = 0.75;
    const double rise = std::clamp(std::log2(hz * std::pow(2.0, semitones / 12.0) / 1000.0) / 1.3, 0.0, 1.0);
    if (hold > 0.0)
        hold += (std::max(kTop, hold) - hold) * rise;
    const double held = std::clamp(hold * (at(to) - at(from)), -12.0, 12.0);
    const double moved = formant == 0.0 ? 0.0 : std::clamp(at(to - formant / 12.0) - at(to), -18.0, 18.0);
    return static_cast<float>(std::pow(10.0, (held + moved) / 20.0));
}

float bodyLevel(const std::vector<float>& body, double semitones, double hold, double formant)
{
    double before = 0.0, after = 0.0;
    for (size_t b = 0; b < body.size(); ++b)
    {
        const double power = std::pow(10.0, body[b] / 10.0);
        const double g = bodyGain(body, kBodyFromHz * std::pow(2.0, static_cast<double>(b) / kBodyPerOctave), semitones, hold, formant);
        before += power;
        after += power * g * g;
    }
    return after > 0.0 ? static_cast<float>(std::clamp(std::sqrt(before / after), 0.25, 4.0)) : 1.0f;
}

void buildMasks(const Context& ctx, const std::vector<Candidate>& notes, Analysis& out,
                const std::function<void(float)>& progress)
{
    out.body = bodyTone(ctx.audio, ctx.numSamples, ctx.p.sampleRate);
    const Params& p = ctx.p;
    const int T = ctx.numFrames;
    out.masks.assign(out.notes.size(), {});
    const int core = std::max(16, static_cast<int>(std::lround(4.0 * p.sampleRate / p.hop)));
    const int margin = static_cast<int>(std::lround(0.5 * p.sampleRate / p.hop));
    std::vector<std::pair<int, int>> blocks;   // cores [blockStart, coreEnd)
    for (int blockStart = 0; blockStart < T; blockStart += core)
    {
        int coreEnd = std::min(T, blockStart + core);
        if (T - coreEnd < margin)                     // fold a short tail into this block
            coreEnd = T;
        blocks.emplace_back(blockStart, coreEnd);
        if (coreEnd == T)
            break;
    }

    // Each block is solved on its own (all cores at once) into its own masks, which are then
    // appended to each note block by block: the same masks as solving the blocks in turn.
    std::vector<std::vector<NoteMasks>> solved(blocks.size());
    parallelFor(
        static_cast<int>(blocks.size()),
        [&](int b) {
            const auto [blockStart, coreEnd] = blocks[static_cast<size_t>(b)];
            const int lo = std::max(0, blockStart - margin), hi = std::min(T, coreEnd + margin);
            std::vector<int> idx;
            for (int ni = 0; ni < static_cast<int>(notes.size()); ++ni)
            {
                const auto& n = notes[static_cast<size_t>(ni)];
                if (n.end + p.postFrames >= lo && n.start - p.preFrames < hi)
                    idx.push_back(ni);
            }
            if (idx.empty())
                return;
            Analysis block;
            block.masks.assign(out.masks.size(), {});
            nmfBlock(ctx, notes, idx, lo, hi, blockStart, coreEnd, block);
            solved[static_cast<size_t>(b)] = std::move(block.masks);
        },
        [&](int finished) {
            if (progress)
                progress(static_cast<float>(finished) / static_cast<float>(blocks.size()));
        });

    // room for exactly what comes: growing by doubling left a third of it empty (hundreds of MB for a long take)
    for (size_t ni = 0; ni < out.masks.size(); ++ni)
    {
        size_t partials = 0, weights = 0;
        for (const auto& block : solved)
            if (ni < block.size() && ! block[ni].partials.empty())
            {
                partials += block[ni].partials.size();
                weights += block[ni].weights.size();
            }
        out.masks[ni].partials.reserve(partials);
        out.masks[ni].weights.reserve(weights);
    }
    for (auto& block : solved)
        for (size_t ni = 0; ni < block.size() && ni < out.masks.size(); ++ni)
        {
            auto& from = block[ni];
            if (from.partials.empty())
                continue;
            auto& to = out.masks[ni];
            const int offset = static_cast<int>(to.weights.size());
            for (auto& pm : from.partials)
            {
                pm.weightOffset += offset;
                to.partials.push_back(pm);
            }
            to.weights.insert(to.weights.end(), from.weights.begin(), from.weights.end());
        }
}

} // namespace detail
} // namespace polyphonic

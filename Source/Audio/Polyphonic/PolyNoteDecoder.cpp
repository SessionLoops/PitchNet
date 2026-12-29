// Polyphonic engine - notes read straight from strong neural evidence (NoteNet: which semitones sound and which
// start, per frame), with their pitch taken from the recording.
//
// The harmonic search (PolyExtraction.cpp) explains a chord by withdrawing one harmonic series after another, and
// its order matters: a chord's inner notes, octaves and close neighbours are what is left when their partials have
// already been given away. Here the network has heard the whole chord at once and says which keys are down; the
// spectrum only says where exactly within that semitone each note sounds, frame by frame.

#include "PolyInternal.h"

#include <array>

namespace polyphonic
{
namespace detail
{

namespace
{
struct Track
{
    int key = 0;                       // 0..87 from A0
    int start = 0, end = 0;            // frames, inclusive
    float mean = 0.0f;                 // of the note evidence
    float attack = 0.0f;               // the onset evidence at its start
};

/** The evidence on the analysis frames. */
struct Grid
{
    int frames = 0;
    std::vector<float> note, onset;
    float n(int t, int k) const { return note[static_cast<size_t>(t) * 88 + static_cast<size_t>(k)]; }
    float o(int t, int k) const { return onset[static_cast<size_t>(t) * 88 + static_cast<size_t>(k)]; }
};

Grid onFrames(const Context& ctx, const NoteEvidence& ev)
{
    Grid g;
    g.frames = ctx.numFrames;
    g.note.assign(static_cast<size_t>(g.frames) * 88, 0.0f);
    g.onset.assign(g.note.size(), 0.0f);
    const int last = static_cast<int>(ev.frameTimes.size()) - 1;
    int e = 0;
    for (int t = 0; t < g.frames; ++t)
    {
        const float sec = static_cast<float>(t * ctx.p.hop / ctx.p.sampleRate);
        while (e < last && ev.frameTimes[static_cast<size_t>(e + 1)] <= sec)
            ++e;
        // between two evidence frames: in proportion for the note, the larger for the (short) onset
        const int f = std::min(last, e + 1);
        const float ta = ev.frameTimes[static_cast<size_t>(e)], tb = ev.frameTimes[static_cast<size_t>(f)];
        const float u = tb > ta ? std::clamp((sec - ta) / (tb - ta), 0.0f, 1.0f) : 0.0f;
        for (int k = 0; k < 88; ++k)
        {
            const size_t a = static_cast<size_t>(e) * 88 + static_cast<size_t>(k), b = static_cast<size_t>(f) * 88 + static_cast<size_t>(k);
            const size_t i = static_cast<size_t>(t) * 88 + static_cast<size_t>(k);
            g.note[i] = ev.note[a] * (1.0f - u) + ev.note[b] * u;
            g.onset[i] = u < 0.5f ? ev.onset[a] : ev.onset[b];
        }
    }
    return g;
}

/** Runs of one key above `on`, held while above `keep`, cut where the onset evidence says it is struck again. */
void tracksOfKey(const Grid& g, int k, const Params& p, float on, float keep, int minLen, std::vector<Track>& out)
{
    const int T = g.frames;
    auto isOnset = [&](int t) {
        if (g.o(t, k) < p.decodeOnset)
            return false;
        for (int d = -3; d <= 3; ++d)
            if (d != 0 && t + d >= 0 && t + d < T && (g.o(t + d, k) > g.o(t, k) || (g.o(t + d, k) == g.o(t, k) && d < 0)))
                return false;
        return true;
    };
    for (int t = 0; t < T; ++t)
    {
        if (g.n(t, k) < on)
            continue;
        int a = t, b = t;
        while (a > 0 && g.n(a - 1, k) >= keep)
            --a;
        int below = 0;
        for (int s = t + 1; s < T; ++s)
        {
            if (g.n(s, k) >= keep)
            {
                b = s;
                below = 0;
            }
            else if (++below > 2)
                break;
        }
        // the onsets inside: the first one near the start sets the start, later ones cut
        std::vector<int> starts{ a };
        for (int s = std::max(0, a - 4); s <= b - minLen / 2; ++s)
        {
            if (!isOnset(s))
                continue;
            if (s <= a + 5 && starts.size() == 1)
                starts.front() = s;
            else if (s - starts.back() >= minLen)
                starts.push_back(s);
        }
        for (size_t q = 0; q < starts.size(); ++q)
        {
            Track n;
            n.key = k;
            n.start = starts[q];
            n.end = q + 1 < starts.size() ? starts[q + 1] - 1 : b;
            double s = 0.0;
            for (int f = n.start; f <= n.end; ++f)
                s += g.n(f, k);
            n.mean = static_cast<float>(s / std::max(1, n.end - n.start + 1));
            for (int f = std::max(0, n.start - 2); f <= std::min(T - 1, n.start + 2); ++f)
                n.attack = std::max(n.attack, g.o(f, k));
            if (n.end - n.start + 1 >= minLen)
                out.push_back(n);
        }
        t = b + 1;
    }
}

/** A gliding or widely vibrating note crosses into the next semitone: pieces that hand over without an onset are one note. */
std::vector<std::vector<Track>> chains(std::vector<Track> tracks, const Params& p, int shortPiece)
{
    std::sort(tracks.begin(), tracks.end(), [](const Track& a, const Track& b) { return a.start != b.start ? a.start < b.start : a.key < b.key; });
    std::vector<std::vector<Track>> out;
    for (const auto& t : tracks)
    {
        int best = -1;
        for (size_t i = 0; i < out.size(); ++i)
        {
            const auto& l = out[i].back();
            const bool brief = std::min(l.end - l.start, t.end - t.start) < shortPiece;
            if (std::abs(l.key - t.key) == 1 && std::abs(t.start - l.end) <= 4 && t.attack < p.decodeOnset && brief)
                best = static_cast<int>(i);
        }
        if (best >= 0)
            out[static_cast<size_t>(best)].push_back(t);
        else
            out.push_back({ t });
    }
    return out;
}
} // namespace

namespace
{
/** f(harmonic, peak) for the peak nearest each of n's partials in frame t, where there is one. */
template <typename F>
void partialPeaks(const Context& ctx, const Candidate& n, float f0, int t, int harmonics, F&& f)
{
    const auto& pk = ctx.peaks;
    const float binHz = static_cast<float>(ctx.p.sampleRate / ctx.p.fftSize);
    if (pk.begin(t) == pk.end(t))
        return;
    for (int h = 1; h <= harmonics; ++h)
    {
        const float fh = static_cast<float>(f0 * h * std::sqrt(1.0 + n.B * h * h));
        if (fh > ctx.p.sampleRate / 2 - 200)
            return;
        const int j = pk.nearest(t, fh / binHz);
        if (std::fabs(pk.fbin[static_cast<size_t>(j)] * binHz - fh) < std::max(1.2f * binHz, 0.012f * fh))
            f(h, static_cast<size_t>(j));
    }
}
} // namespace

void followTails(const Context& ctx, std::vector<Candidate>& notes)
{
    const Params& p = ctx.p;
    const auto& pk = ctx.peaks;
    const int longest = static_cast<int>(std::lround(p.tailSeconds * p.sampleRate / p.hop));
    if (longest <= 0 || notes.empty())
        return;
    // who has a peak already: the notes as they stand
    std::vector<int> owner(pk.amp.size(), -1);
    for (size_t i = 0; i < notes.size(); ++i)
        for (int t = notes[i].start; t <= std::min(ctx.numFrames - 1, notes[i].end); ++t)
            partialPeaks(ctx, notes[i], notes[i].f0At(t), t, 24, [&](int, size_t j) { owner[j] = static_cast<int>(i); });
    for (size_t i = 0; i < notes.size(); ++i)
    {
        auto& n = notes[i];
        // up to the next note of this pitch
        int stop = std::min(ctx.numFrames - 1, n.end + longest);
        for (const auto& m : notes)
            if (m.start > n.start && m.start <= stop && m.end > n.end && std::fabs(m.midi() - n.midi()) < 1.5f)
                stop = std::min(stop, m.start - 1);
        double top = 0.0, level = 0.0;
        for (int t = n.start; t <= n.end; ++t)
        {
            double s = 0.0;
            partialPeaks(ctx, n, n.f0At(t), t, 8, [&](int, size_t j) { s += static_cast<double>(pk.amp[j]) * pk.amp[j]; });
            top = std::max(top, s);
            level = t == n.start ? s : 0.8 * level + 0.2 * s;
        }
        float f0 = n.f0.back();
        int last = n.end, quiet = 0;
        std::vector<float> more;
        for (int t = n.end + 1; t <= stop && quiet <= 2; ++t)
        {
            double all = 0.0, own = 0.0, sumF = 0.0, sumW = 0.0;
            int free = 0;
            partialPeaks(ctx, n, f0, t, 8, [&](int h, size_t j) {
                const double e = static_cast<double>(pk.amp[j]) * pk.amp[j];
                all += e;
                if (owner[j] >= 0)
                    return;
                own += e;
                ++free;
                if (h <= 4)
                {
                    sumF += e * pk.fbin[j] * p.sampleRate / p.fftSize / (h * std::sqrt(1.0 + n.B * h * h));
                    sumW += e;
                }
            });
            // still there, still its own, and not swelling (that would be another note)
            const bool rings = free >= 2 && own >= 0.3 * all && own >= 1.0e-4 * top && all <= 2.0 * level;
            if (rings)
            {
                if (sumW > 0.0 && std::fabs(1200.0 * std::log2(sumF / sumW / f0)) < 20.0)
                    f0 = static_cast<float>(0.8 * f0 + 0.2 * sumF / sumW);
                last = t;
                quiet = 0;
                level = std::min(level, 0.8 * level + 0.2 * all);
            }
            else
                ++quiet;
            more.push_back(f0);
        }
        more.resize(static_cast<size_t>(last - n.end));
        for (float hz : more)
        {
            n.f0.push_back(hz);
            n.cents.push_back(hzToField(hz, p));
            n.strength.push_back(n.strength.back());
        }
        for (int t = n.end + 1; t <= last; ++t)
            partialPeaks(ctx, n, n.f0[static_cast<size_t>(t - n.start)], t, 24, [&](int, size_t j) { if (owner[j] < 0) owner[j] = static_cast<int>(i); });
        n.end = last;
    }
}

void joinDoubled(const Context& ctx, std::vector<Candidate>& notes)
{
    const int minLen = std::max(3, static_cast<int>(std::lround(ctx.p.decodeMinSeconds * ctx.p.sampleRate / ctx.p.hop)));
    // keep frames [a, b] of a note
    auto trim = [](Candidate& n, int a, int b) {
        const auto cut = [&](auto& v) {
            v.erase(v.begin() + (b - n.start + 1), v.end());
            v.erase(v.begin(), v.begin() + (a - n.start));
        };
        cut(n.f0);
        cut(n.cents);
        cut(n.strength);
        n.start = a;
        n.end = b;
    };
    std::stable_sort(notes.begin(), notes.end(), [](const Candidate& x, const Candidate& y) { return x.start < y.start; });
    std::vector<uint8_t> gone(notes.size(), 0), joined(notes.size(), 0);
    for (size_t i = 0; i < notes.size(); ++i)
        for (size_t j = i + 1; j < notes.size() && !gone[i]; ++j)
        {
            auto &a = notes[i], &b = notes[j];
            if (b.start > a.end)
                break;
            if (gone[j])
                continue;
            const int from = std::max(a.start, b.start), to = std::min(a.end, b.end);
            int close = 0;
            double sa = 0.0, sb = 0.0;
            for (int t = from; t <= to; ++t)
            {
                close += std::fabs(1200.0f * std::log2(a.f0At(t) / b.f0At(t))) < 60.0f ? 1 : 0;
                sa += a.strength[static_cast<size_t>(t - a.start)];
                sb += b.strength[static_cast<size_t>(t - b.start)];
            }
            const int overlap = to - from + 1;
            if (close < 0.6 * overlap)
                continue;
            if (overlap >= 0.6 * std::min(a.length(), b.length()))
            {
                const bool first = a.length() != b.length() ? a.length() > b.length() : sa >= sb;
                auto &keep = first ? a : b;
                const auto &other = first ? b : a;
                gone[first ? j : i] = 1;
                joined[first ? i : j] = 1;
                // each had only its own side of the gap between the keys: frame by frame, the pitch of the clearer one
                for (int t = from; t <= to; ++t)
                {
                    const size_t k = static_cast<size_t>(t - keep.start), o = static_cast<size_t>(t - other.start);
                    if (other.strength[o] > keep.strength[k])
                    {
                        keep.f0[k] = other.f0[o];
                        keep.cents[k] = other.cents[o];
                        keep.strength[k] = other.strength[o];
                    }
                }
            }
            else if (b.end > a.end && b.start - a.start >= minLen)
                trim(a, a.start, b.start - 1);          // the first hands over to the second
        }
    // and then its own partials, wherever the swing takes them
    for (size_t i = 0; i < notes.size(); ++i)
        if (joined[i] && !gone[i])
        {
            std::vector<Candidate> one{ std::move(notes[i]) };
            for (size_t f = 0; f < one[0].f0.size(); ++f)
                one[0].cents[f] = hzToField(one[0].f0[f], ctx.p);
            refineCandidates(ctx, one);
            for (size_t f = 0; f < one[0].f0.size(); ++f)
                one[0].cents[f] = hzToField(one[0].f0[f], ctx.p);
            notes[i] = std::move(one[0]);
        }
    size_t k = 0;
    for (size_t i = 0; i < notes.size(); ++i)
        if (!gone[i])
        {
            if (k != i)
                notes[k] = std::move(notes[i]);
            ++k;
        }
    notes.resize(k);
}

std::vector<Candidate> decodeNotes(const Context& ctx, const NoteEvidence& evidence, std::vector<Candidate>& unsure)
{
    const Params& p = ctx.p;
    const Grid g = onFrames(ctx, evidence);
    const int minLen = std::max(3, static_cast<int>(std::lround(p.decodeMinSeconds * p.sampleRate / p.hop)));
    std::vector<Track> tracks;
    {
        std::array<std::vector<Track>, 88> byKey;
        parallelFor(88, [&](int k) { tracksOfKey(g, k, p, p.decodeUnsure, p.decodeUnsure * 0.6f, minLen, byKey[static_cast<size_t>(k)]); });
        // what the higher threshold keeps are the notes; what only the lower one sees stays a candidate
        for (int k = 0; k < 88; ++k)
        {
            std::vector<Track> sure;
            tracksOfKey(g, k, p, p.decodeOn, p.decodeKeep, minLen, sure);
            for (auto& t : byKey[static_cast<size_t>(k)])
            {
                const bool covered = std::any_of(sure.begin(), sure.end(), [&](const Track& s) { return s.start <= t.end && s.end >= t.start; });
                if (!covered)
                {
                    t.mean = -t.mean;              // marks it as unsure
                    tracks.push_back(t);
                }
            }
            tracks.insert(tracks.end(), sure.begin(), sure.end());
        }
    }
    std::vector<Track> sure, maybe;
    for (const auto& t : tracks)
        (t.mean >= 0.0f ? sure : maybe).push_back(t);
    const int shortPiece = static_cast<int>(std::lround(0.18 * p.sampleRate / p.hop));
    auto notes = chains(std::move(sure), p, shortPiece);
    const size_t numSure = notes.size();
    for (const auto& t : maybe)
        notes.push_back({ t });

    // where in the semitone: the best path through the harmonic-sum landscape near the key
    const int reach = static_cast<int>(std::lround(110.0f / p.centsStep));
    const int width = 2 * reach + 1;
    std::vector<Candidate> found(notes.size());
    std::vector<std::vector<float>> near(notes.size());
    auto keyAt = [](const std::vector<Track>& c, int t) {
        int key = c.front().key;
        for (const auto& k : c)
            if (k.start <= t)
                key = k.key;
        return key;
    };
    auto centre = [&](const std::vector<Track>& c, int t) {
        return static_cast<int>(std::lround(hzToField(440.0f * std::pow(2.0f, (keyAt(c, t) + 21 - 69) / 12.0f), p)));
    };
    std::vector<uint8_t> down(static_cast<size_t>(g.frames) * 88, 0);
    for (size_t i = 0; i < numSure; ++i)
        for (const auto& k : notes[i])
            for (int t = k.start; t <= k.end; ++t)
                down[static_cast<size_t>(t) * 88 + static_cast<size_t>(k.key)] = 1;
    auto sounding = [&](int t, int key) { return key >= 0 && key < 88 && down[static_cast<size_t>(t) * 88 + static_cast<size_t>(key)] != 0; };
    for (size_t i = 0; i < notes.size(); ++i)
    {
        auto& n = found[i];
        n.start = notes[i].front().start;
        n.end = n.start;
        double s = 0.0;
        int frames = 0;
        for (const auto& k : notes[i])
        {
            n.end = std::max(n.end, k.end);
            s += std::fabs(k.mean) * (k.end - k.start + 1);
            frames += k.end - k.start + 1;
        }
        // notes score from the activation threshold up, candidates below it (the note assignment slider's scale)
        const float mean = static_cast<float>(s / std::max(1, frames)), th = p.activationThreshold;
        n.probability = i < numSure ? th + (1.0f - th) * std::clamp((mean - p.decodeKeep) / (1.0f - p.decodeKeep), 0.0f, 1.0f)
                                    : 0.98f * th * std::clamp(mean / p.decodeOn, 0.0f, 1.0f);
        near[i].assign(static_cast<size_t>(n.length()) * width, 0.0f);
    }
    landscape(ctx, [&](int t, const float* row, int lo, int count) {
        for (size_t i = 0; i < notes.size(); ++i)
        {
            const auto& n = found[i];
            if (t < n.start || t > n.end)
                continue;
            const int c = centre(notes[i], t) - reach - lo;
            // beside a neighbour a semitone away, each keeps to its own half of the gap
            const int key = keyAt(notes[i], t), half = static_cast<int>(std::lround(45.0f / p.centsStep));
            const int from = sounding(t, key - 1) ? reach - half : 0, to_ = sounding(t, key + 1) ? reach + half : width - 1;
            float* to = near[i].data() + static_cast<size_t>(t - n.start) * width;
            for (int j = 0; j < width; ++j)
                if (j >= from && j <= to_ && c + j >= 0 && c + j < count)
                {
                    const float off = static_cast<float>(j - reach) / static_cast<float>(reach);
                    to[j] = row[c + j] * (1.0f - 0.6f * off * off);
                }
        }
    });
    parallelFor(static_cast<int>(notes.size()), [&](int ii) {
        const size_t i = static_cast<size_t>(ii);
        auto& n = found[i];
        const int len = n.length();
        std::vector<float> score(static_cast<size_t>(width), 0.0f), next(score);
        std::vector<int8_t> from(static_cast<size_t>(len) * width, 0);
        int before = centre(notes[i], n.start);
        for (int f = 0; f < len; ++f)
        {
            const int c = centre(notes[i], n.start + f), step = c - before;
            before = c;
            const float* row = near[i].data() + static_cast<size_t>(f) * width;
            const float top = std::max(1e-9f, *std::max_element(row, row + width));
            for (int j = 0; j < width; ++j)
            {
                float best = -1e9f;
                int arg = 0;
                for (int d = -3; d <= 3; ++d)
                {
                    const int q = j + step + d;
                    if (q < 0 || q >= width)
                        continue;
                    const float v = score[static_cast<size_t>(q)] - 0.12f * static_cast<float>(d * d);
                    if (v > best)
                    {
                        best = v;
                        arg = d;
                    }
                }
                if (best < -1e8f)
                    best = score[static_cast<size_t>(std::clamp(j + step, 0, width - 1))] - 1.0f;
                next[static_cast<size_t>(j)] = best + row[j] / top;
                from[static_cast<size_t>(f) * width + static_cast<size_t>(j)] = static_cast<int8_t>(arg);
            }
            std::swap(score, next);
        }
        n.cents.resize(static_cast<size_t>(len));
        n.strength.resize(static_cast<size_t>(len));
        int j = static_cast<int>(std::max_element(score.begin(), score.end()) - score.begin());
        for (int f = len - 1; f >= 0; --f)
        {
            const int c = centre(notes[i], n.start + f);
            n.cents[static_cast<size_t>(f)] = static_cast<float>(c - reach + j);
            n.strength[static_cast<size_t>(f)] = near[i][static_cast<size_t>(f) * width + static_cast<size_t>(j)];
            const int step = f > 0 ? c - centre(notes[i], n.start + f - 1) : 0;
            j = std::clamp(j + step + from[static_cast<size_t>(f) * width + static_cast<size_t>(j)], 0, width - 1);
        }
        n.energy = 0.0;
        for (float v : n.strength)
            n.energy += static_cast<double>(v);
    });
    unsure.assign(std::make_move_iterator(found.begin() + static_cast<std::ptrdiff_t>(numSure)), std::make_move_iterator(found.end()));
    found.resize(numSure);
    return found;
}

} // namespace detail
} // namespace polyphonic

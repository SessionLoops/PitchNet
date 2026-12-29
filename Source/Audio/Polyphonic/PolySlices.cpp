// The percussive mode (drums, and anything else that is struck rather than sung): the recording is cut at its hits and each piece
// is moved, turned up or down, faded, re-pitched or left out as it is, with all of its sound. Nothing is separated, so an
// unedited take is the recording itself, sample for sample. No JUCE dependency.
#include "PolyInternal.h"

namespace polyphonic
{
namespace detail
{
namespace
{
/** One piece as it is played. */
struct Piece
{
    int key = -1;                      // its key in the edits; -1: what sounds before the first hit
    int from = 0, to = 0;              // of the recording
    int at = 0, until = 0;             // where it plays: from its attack to where the next hit takes over
    bool joinsIn = false, joinsOut = false;   // carries straight on from, or into, its neighbour in the recording: no crossfade
    const NoteEdit* edit = nullptr;
    bool operator==(const Piece& o) const
    {
        static const NoteEdit none;
        return key == o.key && from == o.from && to == o.to && at == o.at && until == o.until && joinsIn == o.joinsIn && joinsOut == o.joinsOut
            && (edit != nullptr ? *edit : none) == (o.edit != nullptr ? *o.edit : none);
    }
};

int firstSample(const Note& n) { return static_cast<int>(n.energy); }

int endOf(const Analysis& A, int note, int numSamples)
{
    for (size_t i = static_cast<size_t>(note) + 1; i < A.notes.size(); ++i)
        if (A.notes[i].active)
            return firstSample(A.notes[i]);
    return numSamples;
}

/** Every piece in the order it plays, copies after the rest (they are laid on top). A piece rings on over the gap a later hit
 *  leaves when it moves away, and stops where an earlier one arrives. */
std::vector<Piece> plan(const Analysis& A, int numSamples, const std::map<int, NoteEdit>& edits)
{
    std::vector<Piece> main, copies;
    const double rate = A.params.sampleRate;
    int first = numSamples;
    for (int i = 0; i < static_cast<int>(A.notes.size()); ++i)
    {
        if (!A.notes[static_cast<size_t>(i)].active)
            continue;
        Piece x;
        x.key = i;
        x.from = firstSample(A.notes[static_cast<size_t>(i)]);
        x.to = endOf(A, i, numSamples);
        first = std::min(first, x.from);
        const auto it = edits.find(i);
        if (it != edits.end() && !it->second.isIdentity())
            x.edit = &it->second;
        x.at = x.from + (x.edit != nullptr ? static_cast<int>(std::lround(x.edit->timeOffsetSeconds * rate)) : 0);
        if (x.edit == nullptr || !x.edit->mute)
            main.push_back(x);
    }
    if (first > 0)
    {
        Piece lead;
        lead.to = first;
        lead.joinsIn = true;
        main.push_back(lead);
    }
    std::stable_sort(main.begin(), main.end(), [](const Piece& a, const Piece& b) { return a.at != b.at ? a.at < b.at : a.key < b.key; });
    const auto plainMove = [](const Piece& x) { return x.edit == nullptr; };
    for (size_t k = 0; k < main.size(); ++k)
    {
        auto& x = main[k];
        const double ratio = x.edit != nullptr ? std::clamp(static_cast<double>(x.edit->stretch), 0.0, 4.0) : 1.0;
        const int natural = x.at + static_cast<int>(std::lround((x.to - x.from) * ratio));
        const int next = k + 1 < main.size() ? main[k + 1].at : numSamples;
        // the next hit was moved away from this one's end: ring on into the gap (not where it was deleted or this one cut)
        const bool rings = k + 1 < main.size() && main[k + 1].from == x.to && ratio >= 1.0 && next > natural;
        x.until = rings ? next : std::min(next, natural);
        if (k + 1 < main.size() && main[k + 1].from == x.to && next == natural && plainMove(x) && plainMove(main[k + 1]))
            x.joinsOut = main[k + 1].joinsIn = true;
    }
    for (const auto& [key, e] : edits)
        if (isCopyKey(key) && !e.mute && e.copyOf >= 0 && e.copyOf < static_cast<int>(A.notes.size()) && A.notes[static_cast<size_t>(e.copyOf)].active)
        {
            Piece x;
            x.key = key;
            x.edit = &e;
            x.from = firstSample(A.notes[static_cast<size_t>(e.copyOf)]);
            x.to = endOf(A, e.copyOf, numSamples);
            x.at = x.from + static_cast<int>(std::lround(e.timeOffsetSeconds * rate));
            x.until = x.at + static_cast<int>(std::lround((x.to - x.from) * std::clamp(static_cast<double>(e.stretch), 0.0, 4.0)));
            copies.push_back(x);
        }
    main.insert(main.end(), copies.begin(), copies.end());
    return main;
}

/** A hit begins to sound a little before its attack (a stick's breath, a soft beater, the room): that goes with it, faded in
 *  over this long, and is left out of what rings on where it was. */
int joint(const Params& p) { return std::max(1, static_cast<int>(0.005 * p.sampleRate)); }
} // namespace

Analysis findSlices(const float* mono, int numSamples, const Params& p, const std::atomic<bool>* cancel, std::vector<Note> notes)
{
    Analysis A;
    A.params = p;
    A.numSamples = numSamples;
    A.numFrames = 1 + (numSamples + p.hop - 1) / p.hop;
    A.numBins = p.fftSize / 2 + 1;
    if (notes.empty())
    {
        const auto hits = findHits(mono, numSamples, p.sampleRate, cancel);
        for (size_t i = 0; i < hits.size(); ++i)
        {
            Note n;
            n.id = static_cast<int>(i);
            n.energy = hits[i].sample;
            n.startFrame = hits[i].sample / p.hop;
            const int next = i + 1 < hits.size() ? hits[i + 1].sample : numSamples;
            n.endFrame = std::max(n.startFrame, next / p.hop - 1);
            // how bright: the balance point of its first 60 ms, spread over the keyboard from the kick up
            const int N = 2048, from = hits[i].sample;
            RealFFT fft(N);
            std::vector<float> x(static_cast<size_t>(N), 0.0f);
            for (int k = 0; k < std::min(N, next - from); ++k)
                x[static_cast<size_t>(k)] = mono[from + k] * static_cast<float>(std::pow(std::cos(1.5707963 * k / N), 2.0));
            std::vector<std::complex<float>> X(static_cast<size_t>(N / 2 + 1));
            fft.forward(x.data(), X.data());
            double sum = 1e-20, where = 0.0;
            for (int k = 1; k < N / 2; ++k)
            {
                const double hz = k * p.sampleRate / N, e = std::norm(X[static_cast<size_t>(k)]) * std::sqrt(hz);
                sum += e;
                where += e * std::log2(hz / 60.0);
            }
            const float midi = static_cast<float>(std::clamp(std::round(36.0 + 6.0 * where / sum), 36.0, 84.0));
            n.f0.assign(static_cast<size_t>(n.numFrames()), 440.0f * std::pow(2.0f, (midi - 69.0f) / 12.0f));
            notes.push_back(std::move(n));
        }
    }
    A.notes = std::move(notes);
    // what is drawn: each hit's level, a frame at a time
    A.masks.resize(A.notes.size());
    A.candidateLevels.resize(A.notes.size());
    for (size_t i = 0; i < A.notes.size(); ++i)
    {
        const auto& n = A.notes[i];
        for (int f = n.startFrame; f <= n.endFrame; ++f)
        {
            const int a = std::clamp(std::max(firstSample(n), f * p.hop), 0, numSamples), b = std::clamp((f + 1) * p.hop, a, numSamples);
            double e = 0.0;
            for (int k = a; k < b; ++k)
                e += static_cast<double>(mono[k]) * mono[k];
            const float level = b > a ? static_cast<float>(std::sqrt(2.0 * e / (b - a))) : 0.0f;
            if (n.active)
            {
                PartialMask m;
                m.frame = f;
                m.harmonic = 1;
                m.freqHz = n.f0At(f);
                m.amplitude = level;
                A.masks[i].partials.push_back(m);
            }
            else
                A.candidateLevels[i].push_back(level);
        }
    }
    return A;
}

std::vector<std::vector<float>> renderSlices(const Analysis& A, const std::vector<std::vector<float>>& channels, const std::map<int, NoteEdit>& edits,
                                             int from, int to, const std::atomic<bool>* cancel, RenderCache*, const std::vector<int>* only)
{
    const int numSamples = channels.empty() ? 0 : static_cast<int>(channels[0].size());
    to = to < 0 ? numSamples : std::min(to, numSamples);
    from = std::clamp(from, 0, std::max(0, to));
    std::vector<std::vector<double>> sum(channels.size(), std::vector<double>(static_cast<size_t>(to - from), 0.0));
    const int fade = joint(A.params);
    const double rate = A.params.sampleRate;
    for (const auto& x : plan(A, numSamples, edits))
    {
        if (cancel != nullptr && cancel->load())
            return {};
        if (only != nullptr && std::find(only->begin(), only->end(), x.key) == only->end())
            continue;
        const int lo = std::max(from, x.at - (x.joinsIn ? 0 : fade)), hi = std::min(to, x.until);
        if (hi <= lo)
            continue;
        const NoteEdit none;
        const NoteEdit& e = x.edit != nullptr ? *x.edit : none;
        // its sound: the recording, or a re-pitched copy of it
        const bool pitched = (e.semitones != 0.0f || e.formant != 0.0f) && x.to > x.from;
        std::vector<std::vector<float>> moved;
        const int lead = std::min(fade, x.from);
        if (pitched)
        {
            moved = shiftWhole(channels, x.from - lead, x.to, std::clamp(static_cast<double>(e.semitones), -24.0, 24.0), A.params, cancel, A.body, e.formant);
            if (moved.empty() || (cancel != nullptr && cancel->load()))
                return {};
        }
        const double gain = std::pow(10.0, e.gainDb / 20.0), length = (x.until - x.at) / rate;
        // past its own end (before the next hit begins to sound) it rings on: its last 60 ms back and forth, dying away
        const int whole = x.to - x.from, body = x.until > x.at + whole && x.to < numSamples && whole > 2 * fade ? whole - fade : whole, loop = std::min(body, static_cast<int>(0.06 * rate));
        for (size_t c = 0; c < channels.size(); ++c)
        {
            const float* s = pitched ? moved[c].data() + lead : channels[c].data() + x.from;
            const auto sound = [&](int t) -> double {
                if (t < body)
                    return s[t];
                const int over = t - body, turn = loop > 0 ? over / loop : 0, in = loop > 0 ? over % loop : 0;
                return s[turn % 2 == 0 ? body - 1 - in : body - loop + in] * std::exp(-static_cast<double>(over) / (0.08 * rate));
            };
            auto& y = sum[c];
            for (int i = lo; i < hi; ++i)
            {
                const int t = i - x.at;
                if (t < -lead)
                    continue;
                double v = sound(t) * gain;
                if (!x.joinsIn && t < 0)
                    v *= static_cast<double>(t + fade) / fade;
                if (!x.joinsOut && x.until < numSamples && i >= x.until - fade)
                    v *= static_cast<double>(x.until - i) / fade;
                if (!e.shape.isFlat())
                    v *= e.shape.gainAt(t / rate, length);
                y[static_cast<size_t>(i - from)] += v;
            }
        }
    }
    std::vector<std::vector<float>> out(channels.size());
    for (size_t c = 0; c < out.size(); ++c)
        out[c].assign(sum[c].begin(), sum[c].end());
    return out;
}

SampleRange slicesRange(const Analysis& A, int numSamples, const std::map<int, NoteEdit>& edits, const std::vector<int>& keys)
{
    SampleRange r{ numSamples, 0 };
    for (const auto& x : plan(A, numSamples, edits))
        if (std::find(keys.begin(), keys.end(), x.key) != keys.end())
        {
            r.start = std::min(r.start, std::clamp(x.at - joint(A.params), 0, numSamples));
            r.end = std::max(r.end, std::clamp(x.until, 0, numSamples));
        }
    return r.empty() ? SampleRange{} : r;
}

SampleRange slicesChanged(const Analysis& A, int numSamples, const std::map<int, NoteEdit>& previous, const std::map<int, NoteEdit>& edits)
{
    const auto a = plan(A, numSamples, previous), b = plan(A, numSamples, edits);
    SampleRange r{ numSamples, 0 };
    const int fade = joint(A.params);
    const auto reach = [&](int from, int to) {
        r.start = std::min(r.start, std::clamp(from, 0, numSamples));
        r.end = std::max(r.end, std::clamp(to, 0, numSamples));
    };
    const auto add = [&](const std::vector<Piece>& these, const std::vector<Piece>& those) {
        for (const auto& x : these)
        {
            // the same but for how it meets its neighbours: only there
            const auto same = std::find_if(those.begin(), those.end(), [&](Piece o) {
                o.joinsIn = x.joinsIn;
                o.joinsOut = x.joinsOut;
                return o == x;
            });
            if (same == those.end())
                reach(x.at - fade, x.until);
            else
            {
                if (same->joinsIn != x.joinsIn)
                    reach(x.at - fade, x.at);
                if (same->joinsOut != x.joinsOut)
                    reach(x.until - fade, x.until);
            }
        }
    };
    add(a, b);
    add(b, a);
    return r.empty() ? SampleRange{} : r;
}
} // namespace detail
} // namespace polyphonic

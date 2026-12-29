// The chord engine under random use: random sound at several rates (silence, clicks, clipping, DC, chords,
// noise, a file shorter than a window), random edits of random notes. Every render must be finite, sane in
// level and as long as its input, and the same when only the changed part is rendered.
// PolyStressTests [cases] [from]
#include "../Source/Audio/Polyphonic/PolyEngine.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>
#include <vector>

int main(int argc, char** argv)
{
    const int cases = argc > 1 ? std::atoi(argv[1]) : 12, from = argc > 2 ? std::atoi(argv[2]) : 0;
    int notes = 0, renders = 0;
    for (int seed = from; seed < from + cases; ++seed)
    {
        std::mt19937 r(static_cast<unsigned>(seed));
        auto u = [&](double a, double b) { return std::uniform_real_distribution<double>(a, b)(r); };
        auto pick = [&](int n) { return static_cast<int>(r() % static_cast<unsigned>(n)); };
        const double rates[] = {22050, 44100, 48000, 88200, 96000};
        const double rate = rates[pick(5)];
        const int kind = pick(8), n = kind == 7 ? 1 + pick(3000) : static_cast<int>(rate * u(0.3, 2.0)), channels = 1 + pick(2);
        std::vector<std::vector<float>> x(static_cast<size_t>(channels), std::vector<float>(static_cast<size_t>(n), 0.0f));
        for (int v = 0; kind != 0 && v < 1 + pick(5); ++v)
        {
            const double f = 40.0 * std::pow(2.0, u(0, 5)), at = u(0, 0.7) * n, fall = u(0.5, 12), level = u(0.02, 0.4), bend = u(-0.02, 0.02);
            for (int c = 0; c < channels; ++c)
                for (int i = static_cast<int>(at); i < n; ++i)
                {
                    const double t = (i - at) / rate; double y = 0;
                    for (int h = 1; h < 12 && h * f < rate / 2; ++h) y += std::sin(2 * 3.14159265 * h * f * t * (1 + bend * t)) / h;
                    x[static_cast<size_t>(c)][static_cast<size_t>(i)] += static_cast<float>(level * std::exp(-t * fall) * y);
                }
        }
        for (auto& c : x)
            for (auto& v : c)
            {
                if (kind == 2) v += static_cast<float>(u(-0.3, 0.3));
                if (kind == 3) v = std::clamp(v * 20.0f, -1.0f, 1.0f);
                if (kind == 4) v += 0.4f;
                if (kind == 5 && pick(4000) == 0) v = 1.0f;
                if (kind == 6) v *= 1.0e-5f;
            }
        auto p = polyphonic::Params::forSampleRate(rate);
        // two in three: notes read from evidence (here random blocks, steps, spikes and nonsense values),
        // half of those with a refiner that answers at random, sometimes not at all
        polyphonic::NoteEvidence ev;
        if (pick(3) != 0)
        {
            p.detectionMode = polyphonic::DetectionMode::Learned;
            const int frames = 1 + static_cast<int>(n / rate * 86.13);
            for (int t = 0; t < frames; ++t) ev.frameTimes.push_back(static_cast<float>(t * 256 / 22050.0));
            ev.note.assign(static_cast<size_t>(frames) * 88, 0.02f);
            ev.onset = ev.note;
            for (int b = 0; b < pick(14); ++b)
            {
                const int k = pick(88), from2 = pick(frames), to = std::min(frames, from2 + 1 + pick(60));
                for (int t = from2; t < to; ++t)
                    ev.note[static_cast<size_t>(t) * 88 + static_cast<size_t>(std::clamp(k + (pick(9) == 0 ? 1 : 0), 0, 87))] = static_cast<float>(u(0.1, 1.0));
                if (pick(3)) ev.onset[static_cast<size_t>(from2) * 88 + static_cast<size_t>(k)] = 0.9f;
            }
            if (pick(6) == 0) for (auto& v : ev.onset) v = static_cast<float>(u(0, 1));
            if (pick(2))
                p.refiner = std::make_shared<const polyphonic::ShareRefiner>([seed](const polyphonic::SharePatch& q, std::vector<float>& share) {
                    std::mt19937 g(static_cast<unsigned>(seed * 31 + q.note * 7 + q.firstFrame));
                    if (g() % 5 == 0) return false;
                    share.resize(q.cells());
                    for (auto& v : share) v = static_cast<float>(g() % 1400) / 1000.0f - 0.2f;
                    return true;
                });
        }
        else if (pick(2))
            p.detectionMode = polyphonic::DetectionMode::Percussive;
        const auto A = polyphonic::analyze(x[0].data(), n, p, ev.empty() ? nullptr : &ev);
        for (const auto& m : A.masks)
            for (float w : m.weights)
                if (!(w >= 0.0f && w <= 1.0001f)) { std::printf("FAILED: case %d: a share of %g\n", seed, w); return 1; }
        notes += static_cast<int>(A.notes.size());
        std::map<int, polyphonic::NoteEdit> edits, before;
        auto running = polyphonic::render(A, x, edits);
        double top = 1.0e-4;
        for (auto& c : x) for (float v : c) top = std::max(top, static_cast<double>(std::fabs(v)));
        for (int step = 0; step < 4; ++step)
        {
            before = edits;
            for (int k = 0; k < 1 + pick(4) && !A.notes.empty(); ++k)
            {
                auto& e = edits[pick(static_cast<int>(A.notes.size()))];
                switch (pick(9))
                {
                    case 0: e.semitones = static_cast<float>(u(-24, 24)); break;
                    case 1: e.mute = !e.mute; break;
                    case 2: e.timeOffsetSeconds = u(-1, 1); break;
                    case 3: e.stretch = static_cast<float>(u(0, 4)); break;
                    case 4: e.pitchCurve.assign(static_cast<size_t>(1 + pick(80)), 0.0f); for (auto& v : e.pitchCurve) v = static_cast<float>(u(-3, 3)); break;
                    case 6: e.formant = static_cast<float>(u(-12, 12)); break;
                    case 7: e.shape = { static_cast<float>(u(0, 2)), static_cast<float>(u(0, 2)), static_cast<float>(u(-1, 1)) }; if (pick(3) == 0) e.shape = {}; break;
                    case 5: e.takeBackground = !e.takeBackground; break;
                    default: e.semitones = static_cast<float>(pick(25) - 12);
                }
            }
            const auto full = polyphonic::render(A, x, edits);
            ++renders;
            auto fail = [&](const char* what) { std::printf("FAILED: case %d step %d: %s (kind %d, %.0f Hz, %d samples, %d notes)\n", seed, step, what, kind, rate, n, static_cast<int>(A.notes.size())); std::exit(1); };
            if (full.size() != x.size()) fail("channels");
            for (auto& c : full)
            {
                if (static_cast<int>(c.size()) != n) fail("length");
                for (float v : c) { if (!std::isfinite(v)) fail("not a number"); if (std::fabs(v) > 12.0 * top) fail("far too loud"); }
            }
            const auto range = polyphonic::changedRange(A, x, before, edits);
            const auto part = polyphonic::renderRange(A, x, edits, range);
            for (size_t c = 0; c < part.size(); ++c)
                for (size_t i = 0; i < part[c].size(); ++i) running[c][static_cast<size_t>(range.start) + i] = part[c][i];
            if (running != full) fail("rendering the changed part only gives another result");
        }
    }
    std::printf("%d random cases, %d notes, %d renders passed\n", cases, notes, renders);
    return 0;
}

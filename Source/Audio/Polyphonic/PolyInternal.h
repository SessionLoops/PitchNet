#pragma once

// Internal building blocks of the polyphonic engine. Not part of the public API.

#include "PolyEngine.h"
#include "PolyFFT.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cmath>
#include <complex>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace polyphonic
{
namespace detail
{

constexpr double kPi = 3.14159265358979323846;

/**
 * fn(i) for every i in [0, n), on up to one thread per core (the calling thread is one of them).
 * The calls must not depend on each other; whatever combines their results afterwards does so in
 * index order, so the outcome does not depend on the number of threads. `done(count)`, when
 * given, runs on the calling thread after each call it made, with how many calls have finished.
 * An exception from fn stops the remaining calls and is rethrown here.
 */
template <typename Fn>
void parallelFor(int n, Fn&& fn, const std::function<void(int)>& done = {})
{
    if (n <= 0)
        return;
    const int threads = std::max(1, std::min(n, static_cast<int>(std::thread::hardware_concurrency())));
    std::atomic<int> next{0}, finished{0};
    std::exception_ptr error;
    std::mutex errorMutex;
    auto work = [&](bool caller) {
        for (int i = next++; i < n; i = next++)
        {
            try
            {
                fn(i);
            }
            catch (...)
            {
                const std::lock_guard<std::mutex> lock(errorMutex);
                if (!error)
                    error = std::current_exception();
                next = n;
            }
            const int count = ++finished;
            if (caller && done)
                done(count);
        }
    };
    std::vector<std::thread> pool;
    pool.reserve(static_cast<size_t>(threads - 1));
    for (int k = 1; k < threads; ++k)
        pool.emplace_back(work, false);
    work(true);
    for (auto& t : pool)
        t.join();
    if (error)
        std::rethrow_exception(error);
}

/**
 * STFT frames computed on demand (nothing frame-sized is stored for the whole signal).
 * Frame t is centred on sample t * hop; spectra are normalised so a sinusoid of
 * amplitude A peaks at ~A.
 */
class StftFrames
{
public:
    StftFrames(const float* signal, int numSamples, const Params& p);
    int numFrames() const { return frames; }
    int numBins() const { return bins; }
    void spectrum(int t, std::complex<float>* out);

private:
    const float* x;
    int n, frames, bins, N, H;
    std::vector<float> window, buffer;
    float norm;
    std::unique_ptr<RealFFT> fft;
};

/** Dense frames x bins float matrix. */
struct Matrix
{
    int rows = 0;
    int cols = 0;
    std::vector<float> data;

    Matrix() = default;
    Matrix(int r, int c, float v = 0.0f) : rows(r), cols(c), data(static_cast<size_t>(r) * c, v) {}
    float* row(int r) { return data.data() + static_cast<size_t>(r) * cols; }
    const float* row(int r) const { return data.data() + static_cast<size_t>(r) * cols; }
    float& at(int r, int c) { return data[static_cast<size_t>(r) * cols + c]; }
    float at(int r, int c) const { return data[static_cast<size_t>(r) * cols + c]; }
};

/** Spectral peaks, grouped by frame (CSR layout). */
struct Peaks
{
    std::vector<int> frameStart;       // numFrames + 1 offsets
    std::vector<int> bin;              // integer peak bin
    std::vector<float> fbin;           // refined frequency in bins
    std::vector<float> amp;            // sinusoid amplitude
    std::vector<float> tonality;       // 0..1
    std::vector<float> wamp;           // whitened amplitude

    int begin(int t) const { return frameStart[static_cast<size_t>(t)]; }
    int end(int t) const { return frameStart[static_cast<size_t>(t) + 1]; }
    /** Index of the peak in frame t nearest to frequency `bins`, or -1. */
    int nearest(int t, float bins) const;
};

/** A note candidate during analysis, before the note filter decides whether it is real. */
struct Candidate
{
    int start = 0;
    int end = 0;                       // inclusive
    std::vector<float> cents;          // field index per frame
    std::vector<float> strength;       // relevance along the crest
    double energy = 0.0;
    int hits = 1;
    std::vector<float> f0;             // Hz per frame (after refinement)
    float B = 0.0f;
    float probability = 1.0f;

    int length() const { return end - start + 1; }
    float f0At(int t) const
    {
        const int i = std::clamp(t - start, 0, static_cast<int>(f0.size()) - 1);
        return f0[static_cast<size_t>(i)];
    }
    float midi() const;
};

struct Context
{
    Params p;
    const float* audio = nullptr;      // mono analysis signal (owned by the caller of analyze())
    int numSamples = 0;
    int numFrames = 0;
    int numBins = 0;
    const NoteEvidence* evidence = nullptr; // non-owning; only for neural-guided candidate search
    Peaks peaks;
    std::vector<float> r0max;          // per frame: maximum of the initial relevance landscape
};

// ---- PolySpectral.cpp ----
std::vector<float> hannPeriodic(int n);
void medianRow(const float* in, int K, int width, float* out, std::vector<float>& scratch);
/** One streaming pass: spectral peaks with instantaneous frequency, tonality and whitening. */
void analyzeSpectra(Context& ctx, const std::atomic<bool>* cancel);

// ---- PolyExtraction.cpp ----
int numCentsBins(const Params& p);
float hzToField(float hz, const Params& p);
float fieldToHz(float c, const Params& p);
std::vector<Candidate> extractCandidates(Context& ctx, const std::atomic<bool>* cancel);
void pruneCandidates(const Context& ctx, std::vector<Candidate>& cands);
/** Pitch from the spectral peaks at the partials; never further than maxCents from the candidate's own path. */
void refineCandidates(const Context& ctx, std::vector<Candidate>& cands, float maxCents = 1200.0f);
std::vector<float> harmonicEnvelope(const Context& ctx, const Candidate& n, int numHarmonics, int t0, int t1);
/** envMax: the maximum of env when the caller already has it (computed otherwise). */
bool isReattack(const std::vector<float>& env, int i, float ratio = 2.0f, float floorRel = 0.1f, float envMax = -1.0f);
/** Amplitude of each of the first numHarmonics partials, per frame in [t0, t1]. */
std::vector<std::vector<float>> partialEnvelopes(const Context& ctx, const Candidate& n, int numHarmonics, int t0, int t1);
/** True when at least `minShare` of the partials present around frame i rise together there. */
bool partialsRiseTogether(const std::vector<std::vector<float>>& partials, int i, float minShare);
constexpr float kReattackShare = 0.6f;
constexpr float kReattackDip = 0.7f;
constexpr float kReattackStandOut = 2.5f;   // rise over the note's typical frame-to-frame change
/** Split candidates where their own partials are struck again (repeated notes at one pitch). */
std::vector<Candidate> splitReattacks(const Context& ctx, const std::vector<Candidate>& cands);
/** One note per stroke from overlapping or touching notes of one pitch (see PolyExtraction.cpp). */
std::vector<Candidate> mergeFragments(const Context& ctx, std::vector<Candidate> notes, bool overlapsOnly = false);
void refineOnsets(const Context& ctx, std::vector<Candidate>& notes);

/** The harmonic-sum landscape, frame by frame: each(t, row, firstField, count). */
void landscape(const Context& ctx, const std::function<void(int, const float*, int, int)>& each);

// ---- PolyNoteDecoder.cpp ----
/** A note rings on after the evidence has let go of it: it ends where its own partials have died away or are another's. */
void followTails(const Context& ctx, std::vector<Candidate>& notes);
/** After refinement: one pitch between two keys (a slide, wide vibrato, a take off concert pitch) read as both is one note. */
void joinDoubled(const Context& ctx, std::vector<Candidate>& notes);
/** The notes evidence with onsets (NoteEvidence::onset) says are there, and in `unsure` what it only half believes. */
std::vector<Candidate> decodeNotes(const Context& ctx, const NoteEvidence& evidence, std::vector<Candidate>& unsure);

// ---- PolyPurifier.cpp ----
void scoreCandidates(const Context& ctx, std::vector<Candidate>& cands, const NoteEvidence* evidence,
                     std::vector<CandidateFeatures>* exportTo = nullptr);

// ---- PolyRenderer.cpp ----
/** Where the recording's attack near a note's first frame is, in frames, and how sharply it rises (power). */
double attackFrame(const std::vector<std::vector<float>>& channels, int startFrame, const Params& p, double* rise = nullptr);

// ---- PolyWholeShift.cpp ----
/** A stretch of the recording in which every note moves alike, moved as one sound. */
struct WholeSpan
{
    int from = 0, to = 0;              // samples
    int fadeOut = 0;                   // samples before `to` over which it returns to the recording
    float semitones = 0.0f, gainDb = 0.0f, formant = 0.0f;
    NoteShape shape;                   // of one stroke, over [shapeFrom, shapeEnd)
    int shapeFrom = 0, shapeEnd = 0;
    std::vector<int> notes;            // the notes it plays (their own edits are then left out)
    bool operator==(const WholeSpan& o) const
    {
        return from == o.from && to == o.to && fadeOut == o.fadeOut && semitones == o.semitones && gainDb == o.gainDb && formant == o.formant && shape == o.shape && shapeFrom == o.shapeFrom && shapeEnd == o.shapeEnd && notes == o.notes;
    }
};
std::vector<WholeSpan> wholeSpans(const Analysis& A, const std::vector<std::vector<float>>& channels, const std::map<int, NoteEdit>& edits);
/** Samples [from, to) of the recording, moved as a whole; depends on nothing outside them. */
std::vector<std::vector<float>> shiftWhole(const std::vector<std::vector<float>>& channels, int from, int to, double semitones,
                                           const Params& p, const std::atomic<bool>* cancel,
                                           const std::vector<float>& body = {}, double formant = 0.0);

// ---- PolySlices.cpp ----
/** The percussive analysis: a note per hit, from its attack to the next one's; its row on the keyboard says how bright it is. */
Analysis findSlices(const float* mono, int numSamples, const Params& p, const std::atomic<bool>* cancel, std::vector<Note> notes = {});
/** Samples [from, to) of a percussive take as edited. `only`: these notes on their own (keys of `edits`), nothing else. */
std::vector<std::vector<float>> renderSlices(const Analysis& A, const std::vector<std::vector<float>>& channels, const std::map<int, NoteEdit>& edits,
                                             int from, int to, const std::atomic<bool>* cancel, RenderCache* cache = nullptr, const std::vector<int>* only = nullptr);
/** Where the notes in `keys` sound as edited, and where two sets of edits differ. */
SampleRange slicesRange(const Analysis& A, int numSamples, const std::map<int, NoteEdit>& edits, const std::vector<int>& keys);
SampleRange slicesChanged(const Analysis& A, int numSamples, const std::map<int, NoteEdit>& previous, const std::map<int, NoteEdit>& edits);

// ---- PolySoundModel.cpp ----
/** Analysis::body of a recording: its average power, a third of an octave smooth, flat below its lowest strong notes. */
std::vector<float> bodyTone(const float* mono, int numSamples, double sampleRate);
/** The gain of a partial at `hz` when its note moves by `semitones` and the body stays (`hold`) or moves by `formant`. */
float bodyGain(const std::vector<float>& body, double hz, double semitones, double hold, double formant);
/** What makes up for the level those gains add or take over the whole recording. */
float bodyLevel(const std::vector<float>& body, double semitones, double hold, double formant);
// `progress` (optional) gets the share of the recording done, 0..1, after each block.
void buildMasks(const Context& ctx, const std::vector<Candidate>& notes, Analysis& out,
                const std::function<void(float)>& progress = {});

} // namespace detail
} // namespace polyphonic

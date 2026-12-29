// polyphonic_cli - analyse a WAV file into notes and render per-note edits.
//
//   polyphonic_cli in.wav [options]
//     --detector harmonic|guided|learned  select the detector (guided needs neural evidence, learned NoteNet's)
//     --model basic_pitch_nmp.onnx       neural note evidence (build with ONNX Runtime)
//     --evidence file.ev                 precomputed evidence (see --dump-evidence)
//     --shares sharenet.onnx             learned shares for the sound model (ONNX Runtime)
//     --dump-shares STEMS NOTES OUT       ShareNet training data: STEMS holds the notes' own recordings (raw float32, one after
//                                        another, each as long as the input), NOTES their "midi onset offset" lines
//     --decode ON,KEEP,ONSET             thresholds of the learned detector (Params::decodeOn ...)
//     --notes-only                       find the notes, no sound model (quick; for scoring)
//     --hold SHARE                        Params::bodyHold
//     --formant NOTE:SEMITONES            NoteEdit::formant
//     --whole NOTES,HZ,RUN                Params::wholeNotes, wholeSplitHz and wholeRun
//     --candidates                       also list rejected candidates
//     --json notes.json                  notes and f0 curves
//     --edit INDEX:SEMITONES[:GAIN_DB[:mute]]   (repeatable) pitch / gain / mute a note
//     --pitch-curve INDEX:FILE            per-frame semitone offsets (whitespace-separated text)
//     --move INDEX:SECONDS               (repeatable) move a note in time
//     --stretch INDEX:RATIO              (repeatable) lengthen (> 1) or shorten (< 1) a note
//     --pad SECONDS                      append silence first (room for lengthened notes)
//     --take-background                  edited and muted notes also take their part of what no note owns (the editor and engine default; off here so the measurements in docs/polyphonic-editing.md stay reproducible)
//     --no-natural-decay                 lengthened decaying notes are time-stretched too (Params::naturalDecaySlopeDb = 0)
//     --out out.wav                      render with the edits (32-bit float WAV)
//     --solo INDEX solo.wav              one note's separated signal
//     --solo-all DIR                     every active note's separated signal
//     --dump-features file.tsv           purifier features per candidate (training)
//     --dump-evidence file.ev            the evidence computed with --model
// polyphonic_guided_cli defaults to guided; --detector overrides either executable's default.
#include "../../Source/Audio/Polyphonic/PolyEngine.h"
#include "../../Source/Audio/Polyphonic/BasicPitchEvidence.h"
#include "../../Source/Audio/Polyphonic/PolyInternal.h"
#include "../../Source/Audio/Polyphonic/ShareNet.h"
#include "WavIO.h"
#include <chrono>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>

static bool readEvidence(const std::string& path, polyphonic::NoteEvidence& ev)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    int32_t frames = 0;
    f.read(reinterpret_cast<char*>(&frames), 4);
    ev.frameTimes.resize(static_cast<size_t>(frames));
    ev.note.resize(static_cast<size_t>(frames) * 88);
    f.read(reinterpret_cast<char*>(ev.frameTimes.data()), 4 * frames);
    f.read(reinterpret_cast<char*>(ev.note.data()), 4 * 88 * frames);
    const bool ok = static_cast<bool>(f);
    ev.onset.resize(ev.note.size());       // optional: older files hold the note evidence only
    f.read(reinterpret_cast<char*>(ev.onset.data()), 4 * 88 * frames);
    if (!f) ev.onset.clear();
    return ok;
}

// Training data for ShareNet: each patch's network input, what the model's own shares are judged on, and the share of
// each bin that is really the note's: Re(stem x conj(mix)) / |mix|^2, the best real weight there is.
static std::shared_ptr<const polyphonic::ShareRefiner> shareDump(const std::vector<float>& mono, const polyphonic::Params& p,
                                                                 const std::string& stemsPath, const std::string& notesPath, const std::string& outPath)
{
    struct Truth { double midi, on, off; std::vector<float> x; };
    struct State { std::vector<float> mono; polyphonic::Params p; std::vector<Truth> truth; std::ofstream out; std::mutex lock; };
    auto s = std::make_shared<State>();
    s->mono = mono;
    s->p = p;
    std::ifstream notes(notesPath), stems(stemsPath, std::ios::binary);
    for (Truth t; notes >> t.midi >> t.on >> t.off;)
    {
        t.x.resize(mono.size());
        stems.read(reinterpret_cast<char*>(t.x.data()), static_cast<std::streamsize>(4 * mono.size()));
        s->truth.push_back(std::move(t));
    }
    if (outPath != "ideal")
        s->out.open(outPath, std::ios::binary);
    return std::make_shared<const polyphonic::ShareRefiner>([s, ideal = outPath == "ideal"](const polyphonic::SharePatch& q, std::vector<float>& share) {
        constexpr int W = polyphonic::SharePatch::kWidth;
        const double k = s->p.hop / s->p.sampleRate;
        const Truth* best = nullptr;
        double most = 0.0;
        for (const auto& t : s->truth)
        {
            const double overlap = std::min(t.off, q.endFrame * k) - std::max(t.on, q.startFrame * k);
            if (std::fabs(t.midi - q.midi) < 0.5 && overlap > most && std::fabs(t.on - q.startFrame * k) < 0.1) { most = overlap; best = &t; }
        }
        if (best == nullptr) return true;      // (an empty share leaves the model's own)
        polyphonic::detail::StftFrames mix(s->mono.data(), static_cast<int>(s->mono.size()), s->p), stem(best->x.data(), static_cast<int>(best->x.size()), s->p);
        std::vector<std::complex<float>> X(static_cast<size_t>(mix.numBins())), S(X.size());
        std::vector<float> want(q.cells(), 0.0f);
        for (int t = 0; t < q.frames; ++t)
        {
            mix.spectrum(q.firstFrame + t, X.data());
            stem.spectrum(q.firstFrame + t, S.data());
            for (int h = 0; h < q.harmonics; ++h)
                for (int o = 0; o < W; ++o)
                {
                    const size_t g = static_cast<size_t>(t) * q.harmonics + h, i = g * W + o;
                    if (q.mix[i] < 0.0f) continue;
                    const size_t b = static_cast<size_t>(q.bin[g] + o - W / 2);
                    want[i] = std::real(S[b] * std::conj(X[b])) / (std::norm(X[b]) + 1e-20f);
                }
        }
        if (ideal)
        {
            share = std::move(want);           // the ceiling: what a perfect divider would give
            return true;
        }
        const auto x = polyphonic::ShareNet::features(q);
        const int32_t head[] = {q.frames, q.harmonics};
        const std::lock_guard<std::mutex> hold(s->lock);
        s->out.write(reinterpret_cast<const char*>(head), sizeof head);
        s->out.write(reinterpret_cast<const char*>(x.data()), static_cast<std::streamsize>(4 * x.size()));
        s->out.write(reinterpret_cast<const char*>(q.mix.data()), static_cast<std::streamsize>(4 * q.mix.size()));
        s->out.write(reinterpret_cast<const char*>(want.data()), static_cast<std::streamsize>(4 * want.size()));
        return true;
    });
}

int main(int argc, char** argv)
{
    if (argc < 2) { std::fprintf(stderr, "usage: %s in.wav [options]\n", argv[0]); return 2; }
    wavio::Audio in;
    std::string err;
    if (!wavio::read(argv[1], in, &err)) { std::fprintf(stderr, "%s\n", err.c_str()); return 1; }
    std::map<int, polyphonic::NoteEdit> edits;
    std::string outPath, jsonPath, evPath, soloPath, soloDir, modelPath, dumpEvidence, dumpFeatures;
    std::string sharesPath, stemsPath, stemNotes, sharesOut;
    int soloIndex = -1;
    bool notesOnly = false;
    float tail = -1.0f, hold = -1.0f;
    int whole = -1, wholeRun = 6;
    double wholeSplit = 0.0;
    float decode[3] = {-1.0f, 0.0f, 0.0f};
    bool printCandidates = false;
    bool takeBackground = false;
    bool naturalDecay = true;
    double padSeconds = 0.0;
    float activationThreshold = -1.0f;   // < 0: engine default
#if defined(POLYPHONIC_GUIDED_DEFAULT) && POLYPHONIC_GUIDED_DEFAULT
    auto detectionMode = polyphonic::DetectionMode::NeuralGuided;
#else
    auto detectionMode = polyphonic::DetectionMode::Harmonic;
#endif
    for (int i = 2; i < argc; ++i)
    {
        const std::string a = argv[i];
        auto next = [&]() { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
        if (a == "--out") outPath = next();
        else if (a == "--json") jsonPath = next();
        else if (a == "--evidence") evPath = next();
        else if (a == "--notes-only") notesOnly = true;
        else if (a == "--whole") { const auto v = next(); if (std::sscanf(v.c_str(), "%d,%lf,%d", &whole, &wholeSplit, &wholeRun) < 2) return 2; }
        else if (a == "--tail") tail = static_cast<float>(std::atof(next().c_str()));
        else if (a == "--decode") { const auto v = next(); if (std::sscanf(v.c_str(), "%f,%f,%f", &decode[0], &decode[1], &decode[2]) != 3) { std::fprintf(stderr, "--decode ON,KEEP,ONSET\n"); return 2; } }
        else if (a == "--shares") sharesPath = next();
        else if (a == "--dump-shares") { stemsPath = next(); stemNotes = next(); sharesOut = next(); }
        else if (a == "--model") modelPath = next();
        else if (a == "--detector")
        {
            const auto name = next();
            if (name == "harmonic") detectionMode = polyphonic::DetectionMode::Harmonic;
            else if (name == "learned") detectionMode = polyphonic::DetectionMode::Learned;
            else if (name == "guided") detectionMode = polyphonic::DetectionMode::NeuralGuided;
            else
            {
                std::fprintf(stderr, "--detector expects harmonic or guided\n");
                return 2;
            }
        }
        else if (a == "--threshold") activationThreshold = static_cast<float>(std::atof(next().c_str()));
        else if (a == "--dump-evidence") dumpEvidence = next();
        else if (a == "--dump-features") dumpFeatures = next();
        else if (a == "--candidates") printCandidates = true;
        else if (a == "--take-background") takeBackground = true;
        else if (a == "--no-natural-decay") naturalDecay = false;
        else if (a == "--solo") { soloIndex = std::atoi(next().c_str()); soloPath = next(); }
        else if (a == "--solo-all") soloDir = next();
        else if (a == "--pad") padSeconds = std::atof(next().c_str());
        else if (a == "--pitch-curve")
        {
            const auto spec = next();
            const auto colon = spec.find(':');
            int index = -1;
            const auto indexEnd = spec.data() + (colon == std::string::npos ? spec.size() : colon);
            const auto parsed = std::from_chars(spec.data(), indexEnd, index);
            if (colon == std::string::npos || parsed.ec != std::errc{} || parsed.ptr != indexEnd || index < 0)
            {
                std::fprintf(stderr, "--pitch-curve expects a nonnegative INDEX:FILE\n");
                return 2;
            }
            std::ifstream f(spec.substr(colon + 1));
            std::vector<float> curve;
            bool finite = true;
            std::string token;
            while (f >> token)
            {
                std::istringstream number(token);
                float value;
                if (!(number >> value) || number.peek() != std::char_traits<char>::eof() || !std::isfinite(value))
                {
                    finite = false;
                    break;
                }
                curve.push_back(value);
            }
            if (curve.empty() || !finite || !f.eof())
            {
                std::fprintf(stderr, "cannot read finite pitch offsets from %s\n", spec.substr(colon + 1).c_str());
                return 2;
            }
            edits[index].pitchCurve = std::move(curve);
        }
        else if (a == "--hold") hold = static_cast<float>(std::atof(next().c_str()));
        else if (a == "--edit" || a == "--move" || a == "--stretch" || a == "--formant")
        {
            std::stringstream ss(next());
            std::string tok;
            std::vector<std::string> parts;
            while (std::getline(ss, tok, ':')) parts.push_back(tok);
            if (parts.size() < 2) continue;
            auto& e = edits[std::atoi(parts[0].c_str())];
            if (a == "--move") e.timeOffsetSeconds = std::atof(parts[1].c_str());
            else if (a == "--formant") e.formant = static_cast<float>(std::atof(parts[1].c_str()));
            else if (a == "--stretch") e.stretch = static_cast<float>(std::atof(parts[1].c_str()));
            else
            {
                e.semitones = static_cast<float>(std::atof(parts[1].c_str()));
                if (parts.size() > 2) e.gainDb = static_cast<float>(std::atof(parts[2].c_str()));
                if (parts.size() > 3 && parts[3] == "mute") e.mute = true;
            }
        }
    }
    for (auto& entry : edits)
        entry.second.takeBackground = takeBackground;
    if (padSeconds > 0.0)
        for (auto& ch : in.channels)
            ch.resize(ch.size() + static_cast<size_t>(padSeconds * in.sampleRate), 0.0f);
    std::vector<float> mono(static_cast<size_t>(in.numSamples()), 0.0f);
    for (const auto& ch : in.channels)
        for (size_t i = 0; i < mono.size(); ++i) mono[i] += ch[i] / static_cast<float>(in.channels.size());
    polyphonic::NoteEvidence ev;
    if (!evPath.empty() && !readEvidence(evPath, ev)) { std::fprintf(stderr, "cannot read evidence %s\n", evPath.c_str()); return 1; }
    if (!modelPath.empty())
    {
        polyphonic::BasicPitchEvidence bp;
        if (!bp.load(modelPath)) { std::fprintf(stderr, "cannot load %s: %s\n", modelPath.c_str(), bp.lastError().c_str()); return 1; }
        const auto e0 = std::chrono::steady_clock::now();
        ev = bp.compute(mono.data(), static_cast<int>(mono.size()), in.sampleRate);
        std::fprintf(stderr, "evidence: %.2f s, %zu frames\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - e0).count(), ev.frameTimes.size());
        if (!dumpEvidence.empty())
        {
            std::ofstream f(dumpEvidence, std::ios::binary);
            const int32_t frames = static_cast<int32_t>(ev.frameTimes.size());
            f.write(reinterpret_cast<const char*>(&frames), 4);
            f.write(reinterpret_cast<const char*>(ev.frameTimes.data()), 4 * frames);
            f.write(reinterpret_cast<const char*>(ev.note.data()), 4 * 88 * frames);
            f.write(reinterpret_cast<const char*>(ev.onset.data()), static_cast<std::streamsize>(4 * ev.onset.size()));
        }
    }
    auto params = polyphonic::Params::forSampleRate(in.sampleRate);
    params.detectionMode = detectionMode;
    if (activationThreshold >= 0.0f)
        params.activationThreshold = params.guidedActivationThreshold = activationThreshold;
    if (decode[0] >= 0.0f) { params.decodeOn = decode[0]; params.decodeKeep = decode[1]; params.decodeOnset = decode[2]; }
    if (hold >= 0.0f) params.bodyHold = hold;
    if (whole >= 0) { params.wholeNotes = whole; params.wholeSplitHz = wholeSplit; params.wholeRun = wholeRun; }
    if (tail >= 0.0f) params.tailSeconds = tail;
    params.exportFeatures = !dumpFeatures.empty();
    if (!naturalDecay)
        params.naturalDecaySlopeDb = 0.0f;
    if (!sharesPath.empty())
    {
        params.refiner = polyphonic::ShareNet::load(sharesPath, &err);
        if (!params.refiner) { std::fprintf(stderr, "cannot load %s: %s\n", sharesPath.c_str(), err.c_str()); return 1; }
    }
    if (!sharesOut.empty())
        params.refiner = shareDump(mono, params, stemsPath, stemNotes, sharesOut);
    const char* detectorName = detectionMode == polyphonic::DetectionMode::Learned ? "learned"
                             : detectionMode == polyphonic::DetectionMode::NeuralGuided ? "guided" : "harmonic";
    if (detectionMode == polyphonic::DetectionMode::NeuralGuided)
        std::fprintf(stderr, "detector: guided%s\n", ev.empty() ? " (harmonic fallback: no neural evidence)" : "");
    const auto t0 = std::chrono::steady_clock::now();
    const auto A = notesOnly ? polyphonic::detect(mono.data(), static_cast<int>(mono.size()), params, ev.empty() ? nullptr : &ev)
                             : polyphonic::analyze(mono.data(), static_cast<int>(mono.size()), params, ev.empty() ? nullptr : &ev);
    const auto t1 = std::chrono::steady_clock::now();
    std::fprintf(stderr, "analysis: %.2f s for %.2f s of audio, %zu notes/candidates\n",
                 std::chrono::duration<double>(t1 - t0).count(), in.numSamples() / static_cast<double>(in.sampleRate), A.notes.size());
    for (size_t i = 0; i < A.notes.size(); ++i)
    {
        const auto& n = A.notes[i];
        if (!n.active && !printCandidates) continue;
        std::printf("%s %3zu midi %6.2f  %6.3f-%6.3f s  B=%.5f p=%.2f%s\n", n.active ? "note" : "cand", i, n.medianMidi(),
                    A.frameToSeconds(n.startFrame), A.frameToSeconds(n.endFrame), n.inharmonicity, n.probability,
                    n.parent >= 0 ? (" parent " + std::to_string(n.parent)).c_str() : "");
    }
    if (!dumpFeatures.empty())
    {
        std::ofstream f(dumpFeatures);
        for (const auto& c : A.candidateFeatures)
        {
            f << A.frameToSeconds(c.startFrame) << '\t' << A.frameToSeconds(c.endFrame) << '\t' << c.midi << '\t' << c.probability;
            for (float v : c.x)
                f << '\t' << v;
            f << '\n';
        }
    }
    if (!jsonPath.empty())
    {
        std::ofstream j(jsonPath);
        j << "{\"detector\":\"" << detectorName << "\",\"hop\":" << params.hop
          << ",\"sampleRate\":" << params.sampleRate << ",\"notes\":[";
        for (size_t i = 0; i < A.notes.size(); ++i)
        {
            const auto& n = A.notes[i];
            j << (i ? "," : "") << "{\"start\":" << n.startFrame << ",\"end\":" << n.endFrame << ",\"active\":" << (n.active ? "true" : "false")
              << ",\"p\":" << n.probability << ",\"B\":" << n.inharmonicity << ",\"energy\":" << n.energy << ",\"f0\":[";
            for (size_t k = 0; k < n.f0.size(); ++k) j << (k ? "," : "") << n.f0[k];
            j << "]}";
        }
        j << "]}\n";
    }
    if (!outPath.empty())
    {
        const auto t2 = std::chrono::steady_clock::now();
        wavio::Audio out;
        out.sampleRate = in.sampleRate;
        out.channels = polyphonic::render(A, in.channels, edits);
        const auto t3 = std::chrono::steady_clock::now();
        std::fprintf(stderr, "render: %.2f s\n", std::chrono::duration<double>(t3 - t2).count());
        wavio::writeFloat(outPath, out);
    }
    if (soloIndex >= 0 && !soloPath.empty())
    {
        wavio::Audio out;
        out.sampleRate = in.sampleRate;
        for (const auto& ch : in.channels) out.channels.push_back(polyphonic::extractNote(A, ch, soloIndex));
        wavio::writeFloat(soloPath, out);
    }
    if (!soloDir.empty())
    {
        for (size_t i = 0; i < A.notes.size(); ++i)
        {
            if (!A.notes[i].active) continue;
            wavio::Audio out;
            out.sampleRate = in.sampleRate;
            for (const auto& ch : in.channels) out.channels.push_back(polyphonic::extractNote(A, ch, static_cast<int>(i)));
            wavio::writeFloat(soloDir + "/note_" + std::to_string(i) + ".wav", out);
        }
    }
    return 0;
}

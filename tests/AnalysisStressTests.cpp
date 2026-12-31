// The whole analysis and both engines with sound nobody would record, and controllers deleted, restarted and switched at any moment.
//
//   AnalysisStressTests [cases 40] [seed 1]
//
// Meant for the sanitizers too (-fsanitize=address or thread). Skipped without the models.
#include "../Source/Audio/EditorController.h"
#include "../Source/Utils/OnnxRuntime.h"
#include "../Source/Utils/PitchCurveProcessor.h"
#include "../Source/Utils/PlatformPaths.h"
#include "TestAssert.h"

#include <cmath>
#include <functional>
#include <iostream>
#include <limits>

namespace
{
using Buffer = juce::AudioBuffer<float>;

void pump(int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil(ms); }

bool waitFor(const std::function<bool()>& done, int seconds)
{
    const auto end = juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(seconds * 1000);
    while (!done())
    {
        if (juce::Time::getMillisecondCounter() > end)
            return false;
        pump(5);
    }
    return true;
}

Buffer sung(double seconds, double rate, juce::Random& random)
{
    Buffer x(1, juce::jmax(1, static_cast<int>(seconds * rate)));
    auto* d = x.getWritePointer(0);
    double phase = 0.0, hz = 220.0;
    for (int i = 0; i < x.getNumSamples(); ++i)
    {
        const int beat = juce::jmax(1, static_cast<int>(0.4 * rate));
        if (i % beat == 0)
            hz = 110.0 * std::pow(2.0, random.nextInt(24) / 12.0);
        phase += juce::MathConstants<double>::twoPi * hz / rate;
        const double fade = std::min(1.0, (i % beat) / (0.03 * rate)) * (i % beat < 0.85 * beat ? 1.0 : 0.0);
        double v = 0.0;
        for (int h = 1; h <= 10 && h * hz < 0.45 * rate; ++h)
            v += std::sin(phase * h) / h;
        d[i] = static_cast<float>(0.2 * fade * v + 0.001 * (random.nextFloat() - 0.5f));
    }
    return x;
}

void checkFinite(const Project& project, const char* what)
{
    const auto& a = project.getAudioData();
    const auto finite = [&](const std::vector<float>& v) { return std::all_of(v.begin(), v.end(), [](float f) { return std::isfinite(f); }); };
    if (!finite(a.f0) || !finite(a.rawF0) || !finite(a.denseF0))
    {
        std::cerr << what << ": the pitch curve is not finite\n";
        CHECK(false);
    }
    for (const auto& note : project.getNotes())
        if (!std::isfinite(note.getMidiNote()) || note.getEndFrame() < note.getStartFrame())
        {
            std::cerr << what << ": a note is broken\n";
            CHECK(false);
        }
}

void checkFinite(const Buffer& x, const char* what)
{
    for (int c = 0; c < x.getNumChannels(); ++c)
        for (int i = 0; i < x.getNumSamples(); ++i)
            if (!std::isfinite(x.getSample(c, i)))
            {
                std::cerr << what << ": the sound is not finite at " << i << "\n";
                CHECK(false);
            }
}

struct Editor
{
    std::unique_ptr<EditorController> controller = std::make_unique<EditorController>(false);
    explicit Editor(bool polyphonic)
    {
        controller->setPolyphonicAnalysisEnabled(polyphonic);
        controller->reloadInferenceModels(false);
    }

    bool analyse(const Buffer& x, double rate, int seconds = 240)
    {
        auto done = std::make_shared<bool>(false);
        controller->setHostAudioAsync(x, rate, [](double, const juce::String&) {}, [done](const Buffer&) { *done = true; });
        return waitFor([&] { return *done || !controller->isLoading(); }, seconds);
    }

    bool moveAll(float semitones, SynthesisEngineType engine)
    {
        auto& p = *controller->getProject();
        int first = std::numeric_limits<int>::max(), last = 0;
        for (auto& note : p.getNotes())
        {
            if (note.isRest())
                continue;
            note.setMidiNote(note.getMidiNote() + semitones);
            note.markDirty();
            note.markSynthDirty();
            first = std::min(first, note.getStartFrame());
            last = std::max(last, note.getEndFrame());
        }
        if (last == 0)
            return false;
        PitchCurveProcessor::rebuildBaseFromNotes(p);
        p.markNoteEditDirtyRange(first, last);
        controller->setSynthesisEngineType(engine);
        return true;
    }
};

void oddSound(juce::Random& random, bool polyphonic)
{
    const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    struct Case { const char* name; double rate; std::function<Buffer(double)> make; };
    const auto spoiled = [&](float with) { return [&random, with](double rate) { auto x = sung(3.0, rate, random); for (int k = 0; k < 20; ++k) x.setSample(0, random.nextInt(x.getNumSamples()), with); return x; }; };
    const auto constant = [](float v, double seconds) { return [v, seconds](double rate) { Buffer x(1, juce::jmax(1, static_cast<int>(seconds * rate))); for (int i = 0; i < x.getNumSamples(); ++i) x.setSample(0, i, v); return x; }; };
    const auto length = [&](int samples) { return [&random, samples](double rate) { auto x = sung(3.0, rate, random); Buffer y(1, samples); y.copyFrom(0, 0, x, 0, 0, samples); return y; }; };
    const Case cases[] = {
        {"one sample", 44100, length(1)}, {"100 samples", 44100, length(100)}, {"511 samples", 44100, length(511)}, {"513 samples", 48000, length(513)},
        {"2000 samples", 44100, length(2000)}, {"a tenth of a second", 48000, length(4800)},
        {"silence", 44100, constant(0.0f, 4.0)}, {"a constant", 48000, constant(0.9f, 4.0)}, {"almost silence", 44100, constant(1.0e-20f, 3.0)},
        {"NaN", 44100, spoiled(nan)}, {"infinity", 44100, spoiled(inf)}, {"minus infinity", 48000, spoiled(-inf)}, {"huge", 44100, spoiled(1.0e30f)},
        {"100 dB over", 44100, [&](double r) { auto x = sung(3.0, r, random); x.applyGain(1.0e5f); return x; }},
        {"full-scale square", 48000, [](double r) { Buffer x(1, static_cast<int>(3 * r)); for (int i = 0; i < x.getNumSamples(); ++i) x.setSample(0, i, (i / 97) % 2 ? 1.0f : -1.0f); return x; }},
        {"noise", 44100, [&](double r) { Buffer x(1, static_cast<int>(4 * r)); for (int i = 0; i < x.getNumSamples(); ++i) x.setSample(0, i, 2.0f * random.nextFloat() - 1.0f); return x; }},
        {"8 kHz", 8000, [&](double r) { return sung(4.0, r, random); }}, {"11.025 kHz", 11025, [&](double r) { return sung(4.0, r, random); }},
        {"22.05 kHz", 22050, [&](double r) { return sung(4.0, r, random); }}, {"88.2 kHz", 88200, [&](double r) { return sung(4.0, r, random); }},
        {"192 kHz", 192000, [&](double r) { return sung(4.0, r, random); }},
        {"31 s", 44100, [&](double r) { return sung(31.0, r, random); }}};
    for (const auto& c : cases)
    {
        std::cout << "  " << c.name << std::flush;
        Editor editor(polyphonic);
        const auto x = c.make(c.rate);
        if (!editor.analyse(x, c.rate))
        {
            std::cerr << ": the analysis never ended\n";
            CHECK(false);
        }
        pump(30);
        auto* project = editor.controller->getProject();
        CHECK(project != nullptr);
        checkFinite(*project, c.name);
        checkFinite(project->getAudioData().waveform, c.name);
        int rendered = 0;
        if (!project->isPolyphonic())
            for (const auto engine : {SynthesisEngineType::Psola, SynthesisEngineType::Vocoder})
                if (editor.moveAll(engine == SynthesisEngineType::Psola ? -3.0f : 5.0f, engine))
                {
                    std::atomic<bool> rerun{false};
                    auto done = std::make_shared<bool>(false);
                    editor.controller->resynthesizeIncrementalAsync(*project, nullptr, [done](bool) { *done = true; }, rerun, true);
                    if (!waitFor([&] { return *done; }, 120))
                    {
                        std::cerr << ": the render never ended\n";
                        CHECK(false);
                    }
                    checkFinite(project->getAudioData().waveform, c.name);
                    ++rendered;
                }
        std::cout << (project->isPolyphonic() ? ": polyphonic\n" : ": ") << (project->isPolyphonic() ? "" : std::to_string(project->getNotes().size()) + " notes, " + std::to_string(rendered) + " renders\n") << std::flush;
    }
}

void anyMoment(juce::Random& random, int cases)
{
    const auto x = sung(6.0, 44100, random), y = sung(2.5, 48000, random);
    int inAnalysis = 0, inRender = 0;
    for (int k = 0; k < cases; ++k)
    {
        // Two at once share the models; either may go first, at any point.
        Editor a(random.nextInt(4) == 0), b(random.nextInt(4) == 0);
        a.controller->setHostAudioAsync(x, 44100, [](double, const juce::String&) {}, [](const Buffer&) {});
        b.controller->setHostAudioAsync(y, 48000, [](double, const juce::String&) {}, [](const Buffer&) {});
        const int wait = random.nextInt(1500);
        for (int t = 0; t < wait; t += 7)
        {
            if (random.nextInt(4) != 0)
                pump(7);
            else
                juce::Thread::sleep(7); // messages pile up
        }
        switch (random.nextInt(5))
        {
        case 0: a.controller->setHostAudioAsync(y, 48000, [](double, const juce::String&) {}, [](const Buffer&) {}); break; // another clip at once
        case 1: a.controller->requestCancelLoading(); break;
        case 2: a.controller->reloadInferenceModels(true); break;
        default: break;
        }
        inAnalysis += a.controller->isLoading() ? 1 : 0;
        if (random.nextBool())
            a.controller.reset();
        if (waitFor([&] { return !b.controller->isLoading(); }, 240) && b.controller->getProject() != nullptr && !b.controller->getProject()->isPolyphonic() &&
            b.moveAll(static_cast<float>(random.nextInt(25) - 12), random.nextBool() ? SynthesisEngineType::Psola : SynthesisEngineType::Vocoder))
        {
            auto rerun = std::make_shared<std::atomic<bool>>(false);
            b.controller->resynthesizeIncrementalAsync(*b.controller->getProject(), nullptr, [rerun](bool) {}, *rerun, true);
            for (int t = random.nextInt(400); t > 0; t -= 7)
                pump(7);
            inRender += b.controller->isInferenceBusy() ? 1 : 0;
            b.controller.reset();
            pump(30);
            (void)rerun->load();
        }
        a.controller.reset();
        b.controller.reset();
        pump(20);
    }
    std::cout << "  " << cases << " pairs deleted at any moment (" << inAnalysis << " while analysing, " << inRender << " while rendering)\n" << std::flush;
}
} // namespace

int main(int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI gui;
    juce::File(PITCHNET_SOURCE_DIR).setAsCurrentWorkingDirectory();
    if (!OnnxRuntime::initialise() || !PlatformPaths::getModelFile("swift_f0.onnx").existsAsFile() ||
        !PlatformPaths::getModelsDirectory().getChildFile("GAME").isDirectory())
    {
        std::cout << "skipped: no models here\n";
        return 0;
    }
    EditorController::errorDisplay = [](const juce::String& title, const juce::String& text)
    {
        std::cerr << "error shown: " << title << ": " << text << "\n";
        CHECK(false);
    };
    juce::Random random(argc > 2 ? juce::String(argv[2]).getIntValue() : 1);
    std::cout << "as chords\n";
    oddSound(random, true);
    std::cout << "as a voice\n";
    oddSound(random, false);
    anyMoment(random, argc > 1 ? juce::String(argv[1]).getIntValue() : 40);
    pump(200);
    std::cout << "Analysis stress tests passed\n";
    return 0;
}

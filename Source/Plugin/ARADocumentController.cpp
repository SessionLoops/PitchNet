#include "ARADocumentController.h"
#include "../Utils/AudioResampler.h"

#if JucePlugin_Enable_ARA

#include "../Models/ProjectSerializer.h"
#include "../Utils/Constants.h"
#include "PluginProcessor.h"
#include "PitchNetAudioModification.h"
#include "../UI/IMainView.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

#include "AraDiagnostics.h"

juce::String
pitchnetModificationKey(const juce::ARAAudioModification &modification) {
  // The modification mints a process-local serial at construction and owns it
  // for its lifetime. Deliberately not getPersistentID(): that string is an
  // archive-reconnection token which hosts are permitted to change on a live
  // object, and REAPER does so on a project's first save.
  if (const auto *pitchModification =
          dynamic_cast<const PitchNetAudioModification *>(&modification))
    return pitchModification->getLiveKey();
  return {};
}

juce::String pitchnetRegionKey(const juce::ARAPlaybackRegion &region) {
  const auto *modification = region.getAudioModification();
  if (modification == nullptr)
    return {};

  // Every region referencing a modification is a window onto the same edit
  // layer, so they all resolve to one key. Splitting a clip therefore costs
  // nothing - the new regions already find the edits through the modification
  // they share.
  return pitchnetModificationKey(*modification);
}

juce::String pitchnetRegionSelector(const juce::ARAPlaybackRegion &region) {
  const auto *modification = region.getAudioModification();
  if (modification == nullptr)
    return {};

  // Modification live key first so siblings group together in a log; the
  // region's live serial distinguishes them. No persistent ID here either - the
  // selector would inherit the same instability. Every region is created by
  // doCreatePlaybackRegion(), so the cast only fails for a region we did not
  // make, which then has no selector rather than a reusable one.
  const auto *pitchRegion =
      dynamic_cast<const PitchNetPlaybackRegion *>(&region);
  if (pitchRegion == nullptr)
    return {};
  return pitchnetModificationKey(*modification) + "#" +
         juce::String(pitchRegion->getLiveSerial());
}

namespace {
constexpr juce::int64 kPitchNetAraModificationArchiveMagic =
    -0x504E41524D4F444LL; // -PNARMOD
// Alpha archive layout: one document-level project archive, followed by
// per-modification region projects and processed audio.
// v4: projects are stored in AUDIO MODIFICATION time, not timeline time, and
// identity is the modification rather than the playback region. v3 payloads are
// read for stream alignment only and then discarded - their note frames and
// waveforms are timeline-anchored, so reusing them here would place edits and
// rendered audio at the wrong offset. Affected modifications simply re-analyse.
// v5: the rendered audio may be packed (marked 2 where v4 has 1).
constexpr int kPitchNetAraModificationArchiveVersion = 5;
constexpr int kPitchNetAraFirstModificationTimeArchiveVersion = 4;

juce::AudioBuffer<float> resampleAuditionBuffer(
    const juce::AudioBuffer<float> &source, double sourceRate,
    double destinationRate) {
  if (source.getNumSamples() <= 0 || !std::isfinite(sourceRate) ||
      !std::isfinite(destinationRate) || sourceRate <= 0.0 ||
      destinationRate <= 0.0 ||
      juce::approximatelyEqual(sourceRate, destinationRate)) {
    juce::AudioBuffer<float> copy;
    copy.makeCopyOf(source);
    return copy;
  }

  const int outputSamples = std::max(
      1, static_cast<int>(std::lround(source.getNumSamples() *
                                       destinationRate / sourceRate)));
  juce::AudioBuffer<float> output(source.getNumChannels(), outputSamples);
  for (int channel = 0; channel < source.getNumChannels(); ++channel) {
    const auto *input = source.getReadPointer(channel);
    auto *destination = output.getWritePointer(channel);
    for (int sample = 0; sample < outputSamples; ++sample) {
      const double inputPosition = std::min(
          static_cast<double>(source.getNumSamples() - 1),
          sample * sourceRate / destinationRate);
      const int left = static_cast<int>(inputPosition);
      const int right = std::min(source.getNumSamples() - 1, left + 1);
      const float fraction = static_cast<float>(inputPosition - left);
      const float leftSample = std::isfinite(input[left]) ? input[left] : 0.0f;
      const float rightSample = std::isfinite(input[right]) ? input[right] : 0.0f;
      const float value = leftSample + fraction * (rightSample - leftSample);
      destination[sample] = std::isfinite(value) ? value : 0.0f;
    }
  }
  return output;
}

bool readPlaybackRegionIntoBlock(
    juce::ARAPlaybackRegion *region, juce::ARAAudioSourceReader &reader,
    double outputSampleRate, juce::int64 blockStartSample,
    juce::AudioBuffer<float> &buffer, AraResamplingState *state = nullptr) {
  if (!region || !region->getAudioModification() || outputSampleRate <= 0.0)
    return false;

  auto *source = region->getAudioModification()->getAudioSource();
  if (!source || source->getSampleRate() <= 0.0)
    return false;

  const juce::Range<double> blockRange(
      static_cast<double>(blockStartSample) / outputSampleRate,
      static_cast<double>(blockStartSample + buffer.getNumSamples()) /
          outputSampleRate);
  const auto intersection =
      juce::Range<double>(region->getStartInPlaybackTime(),
                          region->getEndInPlaybackTime())
          .getIntersectionWith(blockRange);
  if (intersection.isEmpty())
    return false;

  const double sourceRate = source->getSampleRate();
  const auto sourceStart = region->getStartInAudioModificationSamples() +
      static_cast<juce::int64>(std::llround(
          (intersection.getStart() - region->getStartInPlaybackTime()) *
          sourceRate));
  const int outputStart = static_cast<int>(std::llround(
      (intersection.getStart() - blockRange.getStart()) * outputSampleRate));
  const int outputLength = std::min(
      buffer.getNumSamples() - outputStart,
      static_cast<int>(std::llround(intersection.getLength() *
                                    outputSampleRate)));
  if (outputStart < 0 || outputLength <= 0)
    return false;

  const int sourceChannels = source->getChannelCount();
  if (juce::approximatelyEqual(sourceRate, outputSampleRate))
    return reader.read(&buffer, outputStart, outputLength, sourceStart, true,
                       sourceChannels > 1);

  const double ratio = sourceRate / outputSampleRate;

  // Persistent resampler: continue reading from state.nextSourceSample and keep
  // interpolator phase across blocks; reset only on ratio change or a playhead
  // jump. Falls back to a fresh interpolator per call when state is null.
  juce::int64 readStart = sourceStart;
  if (state != nullptr) {
    const auto absoluteOutputStart = blockStartSample + outputStart;
    if (!state->initialised || !juce::approximatelyEqual(state->ratio, ratio) ||
        state->lastRenderedOutputEnd != absoluteOutputStart) {
      state->interpolators.clear();
      state->interpolators.reserve(
          static_cast<size_t>(std::max(1, buffer.getNumChannels())));
      for (int i = 0; i < std::max(1, buffer.getNumChannels()); ++i)
        state->interpolators.emplace_back();
      state->nextSourceSample = sourceStart;
      state->lastRenderedOutputEnd = absoluteOutputStart;
      state->ratio = ratio;
      state->initialised = true;
    }
    readStart = state->nextSourceSample;
  }

  const int sourceLength =
      std::max(1, static_cast<int>(std::ceil(outputLength * ratio)) + 16);
  juce::AudioBuffer<float> sourceBuffer(buffer.getNumChannels(), sourceLength);
  sourceBuffer.clear();
  if (!reader.read(&sourceBuffer, 0, sourceLength, readStart, true,
                   sourceChannels > 1))
    return false;

  int inputSamplesUsed = 0;
  for (int ch = 0; ch < buffer.getNumChannels(); ++ch) {
    juce::LagrangeInterpolator localInterpolator;
    juce::LagrangeInterpolator &interpolator =
        state != nullptr ? state->interpolators[static_cast<size_t>(ch)]
                         : localInterpolator;
    const int used = interpolator.process(
        ratio,
        sourceBuffer.getReadPointer(
            std::min(ch, sourceBuffer.getNumChannels() - 1)),
        buffer.getWritePointer(ch, outputStart), outputLength);
    inputSamplesUsed = std::max(inputSamplesUsed, used);
  }
  if (state != nullptr) {
    state->nextSourceSample += inputSamplesUsed;
    state->lastRenderedOutputEnd = blockStartSample + outputStart + outputLength;
  }
  return true;
}

// Mix a region's pre-rendered PROCESSED audio into the output at its timeline
// position. Mirrors readPlaybackRegionIntoBlock but sources from an in-memory
// buffer and adds into the output so multiple regions sum. processed[0]
// corresponds to modification sample processedStartInModification (the
// region's start in its modification when the audio was rendered); if the
// region has since been trimmed or shifted within its modification, the read
// position is offset so the processed audio stays aligned with the source
// material instead of anchoring blindly to the region's current start (which
// played the wrong part of the take after a trim). Ranges the processed audio
// does not cover return false so the caller falls back to the raw source.
// Returns true if anything was mixed.
static bool mixProcessedRegionAudio(juce::AudioBuffer<float> &buffer,
                                    const juce::ARAPlaybackRegion &region,
                                    const juce::AudioBuffer<float> &processed,
                                    double processedRate,
                                    juce::int64 processedStartInModification,
                                    double modificationSampleRate,
                                    double outputSampleRate,
                                    juce::int64 blockStartSample,
                                    AraResamplingState *state = nullptr) {
  if (processedRate <= 0.0 || outputSampleRate <= 0.0 ||
      processed.getNumSamples() <= 0)
    return false;

  const juce::Range<double> blockRange(
      static_cast<double>(blockStartSample) / outputSampleRate,
      static_cast<double>(blockStartSample + buffer.getNumSamples()) /
          outputSampleRate);
  const auto intersection =
      juce::Range<double>(region.getStartInPlaybackTime(),
                          region.getEndInPlaybackTime())
          .getIntersectionWith(blockRange);
  if (intersection.isEmpty())
    return false;

  // Seconds (in modification time) between the region's current start and the
  // start the processed audio was rendered for. Positive when the region's
  // left edge was trimmed later into the take.
  const double modificationOffsetSeconds =
      modificationSampleRate > 0.0
          ? static_cast<double>(region.getStartInAudioModificationSamples() -
                                processedStartInModification) /
                modificationSampleRate
          : 0.0;

  const auto sourceStart = static_cast<juce::int64>(std::llround(
      ((intersection.getStart() - region.getStartInPlaybackTime()) +
       modificationOffsetSeconds) *
      processedRate));
  const int outputStart = static_cast<int>(std::llround(
      (intersection.getStart() - blockRange.getStart()) * outputSampleRate));
  const int outputLength = std::min(
      buffer.getNumSamples() - outputStart,
      static_cast<int>(std::llround(intersection.getLength() * outputSampleRate)));
  if (outputStart < 0 || outputLength <= 0 || sourceStart < 0 ||
      sourceStart >= processed.getNumSamples())
    return false;

  if (juce::approximatelyEqual(processedRate, outputSampleRate)) {
    const int samplesToCopy =
        std::min(outputLength,
                 processed.getNumSamples() - static_cast<int>(sourceStart));
    if (samplesToCopy <= 0)
      return false;
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
      buffer.addFrom(ch, outputStart, processed,
                     std::min(ch, processed.getNumChannels() - 1),
                     static_cast<int>(sourceStart), samplesToCopy);
    return true;
  }

  const double ratio = processedRate / outputSampleRate;

  // Persistent resampler: continue from state.nextSourceSample and keep phase
  // across blocks; reset on ratio change or playhead jump. Fresh per call when
  // state is null.
  juce::int64 readStart = sourceStart;
  if (state != nullptr) {
    const auto absoluteOutputStart = blockStartSample + outputStart;
    if (!state->initialised || !juce::approximatelyEqual(state->ratio, ratio) ||
        state->lastRenderedOutputEnd != absoluteOutputStart) {
      state->interpolators.clear();
      state->interpolators.reserve(
          static_cast<size_t>(std::max(1, buffer.getNumChannels())));
      for (int i = 0; i < std::max(1, buffer.getNumChannels()); ++i)
        state->interpolators.emplace_back();
      state->nextSourceSample = sourceStart;
      state->lastRenderedOutputEnd = absoluteOutputStart;
      state->ratio = ratio;
      state->initialised = true;
    }
    readStart = state->nextSourceSample;
  }
  if (readStart < 0 || readStart >= processed.getNumSamples())
    return false;

  const int sourceLength =
      std::max(1, static_cast<int>(std::ceil(outputLength * ratio)) + 16);
  const int copyLen = std::min(
      sourceLength, processed.getNumSamples() - static_cast<int>(readStart));
  if (copyLen <= 0)
    return false;

  juce::AudioBuffer<float> sourceBuffer(std::max(1, processed.getNumChannels()),
                                        sourceLength);
  sourceBuffer.clear();
  for (int ch = 0; ch < sourceBuffer.getNumChannels(); ++ch)
    sourceBuffer.copyFrom(ch, 0, processed,
                          std::min(ch, processed.getNumChannels() - 1),
                          static_cast<int>(readStart), copyLen);

  juce::AudioBuffer<float> resampled(buffer.getNumChannels(), outputLength);
  resampled.clear();
  int inputSamplesUsed = 0;
  for (int ch = 0; ch < buffer.getNumChannels(); ++ch) {
    juce::LagrangeInterpolator localInterpolator;
    juce::LagrangeInterpolator &interpolator =
        state != nullptr ? state->interpolators[static_cast<size_t>(ch)]
                         : localInterpolator;
    const int used = interpolator.process(
        ratio,
        sourceBuffer.getReadPointer(
            std::min(ch, sourceBuffer.getNumChannels() - 1)),
        resampled.getWritePointer(ch), outputLength);
    inputSamplesUsed = std::max(inputSamplesUsed, used);
  }
  for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
    buffer.addFrom(ch, outputStart, resampled, ch, 0, outputLength);
  if (state != nullptr) {
    state->nextSourceSample += inputSamplesUsed;
    state->lastRenderedOutputEnd = blockStartSample + outputStart + outputLength;
  }
  return true;
}
} // namespace

//==============================================================================
// PitchNetPlaybackRenderer
//==============================================================================

PitchNetDocumentController *
PitchNetPlaybackRenderer::getDocController() const {
  auto *docController = getDocumentController();
  return juce::ARADocumentControllerSpecialisation::
      getSpecialisedDocumentController<PitchNetDocumentController>(
          docController);
}

void PitchNetPlaybackRenderer::prepareToPlay(
    double sampleRateIn, int maxBlockSize, int numChannelsIn,
    juce::AudioProcessor::ProcessingPrecision,
    AlwaysNonRealtime alwaysNonRealtime) {
  sampleRate = sampleRateIn;
  numChannels = numChannelsIn;
  tempBuffer =
      std::make_unique<juce::AudioBuffer<float>>(numChannels, maxBlockSize);

  bool useBuffered = (alwaysNonRealtime == AlwaysNonRealtime::no);
  juce::ignoreUnused(useBuffered);

  if (auto *docCtrl = getDocController()) {
    docCtrl->ensureHeadlessPlaybackBinding();
    docCtrl->prepareDocumentPlayback(sampleRate, maxBlockSize);
    docCtrl->processPlaybackRegions(getPlaybackRegions(), sampleRate);
  }

  // Readers and resampler slots for the regions assigned so far. Regions the
  // host assigns later arrive via didAddPlaybackRegion(), also on the model
  // thread, so processBlock() never has to allocate.
  for (auto *region : getPlaybackRegions<juce::ARAPlaybackRegion>())
    ensureRenderResourcesFor(region);
}

void PitchNetPlaybackRenderer::releaseResources() {
  readers.clear();
  rawResamplingStates.clear();
  processedResamplingStates.clear();
  tempBuffer.reset();
}

void PitchNetPlaybackRenderer::ensureRenderResourcesFor(
    juce::ARAPlaybackRegion *region) {
  // Model thread only (prepareToPlay and region assignment). Allocating the
  // reader and both resampler slots here is what keeps processBlock()
  // allocation-free.
  if (region == nullptr)
    return;

  rawResamplingStates.try_emplace(region);
  processedResamplingStates.try_emplace(region);

  auto *modification = region->getAudioModification();
  auto *source =
      modification != nullptr ? modification->getAudioSource() : nullptr;
  if (source != nullptr && readers.find(source) == readers.end())
    readers.emplace(source,
                    std::make_unique<juce::ARAAudioSourceReader>(source));

  ARA_DIAG("renderResources region=" + ARA_DIAG_PTR(region) +
           " mod=" + ARA_DIAG_PTR(modification) + " readerOk=" +
           juce::String(source != nullptr &&
                        readers.find(source) != readers.end() ? 1 : 0));
}

void PitchNetPlaybackRenderer::didAddPlaybackRegion(
    ARA::PlugIn::PlaybackRegion *playbackRegion) noexcept {
  ensureRenderResourcesFor(
      static_cast<juce::ARAPlaybackRegion *>(playbackRegion));
}

void PitchNetPlaybackRenderer::willRemovePlaybackRegion(
    ARA::PlugIn::PlaybackRegion *playbackRegion) noexcept {
  // Drop resampler state keyed by this pointer so a later region that reuses
  // the address cannot inherit it. Readers are keyed by audio source and are
  // cleared in releaseResources().
  auto *region = static_cast<juce::ARAPlaybackRegion *>(playbackRegion);
  rawResamplingStates.erase(region);
  processedResamplingStates.erase(region);
}

bool PitchNetPlaybackRenderer::renderProcessedRegions(
    juce::AudioBuffer<float> &buffer, juce::int64 timeInSamples,
    int numSamples, bool offline) {
  // Per-region playback (VocalNet's model): a region that was CHANGED plays
  // the processed audio stored on its ARA modification; a region that was NOT
  // changed plays its raw ARA source. This is per-region and works with the
  // editor closed. The output buffer must already be cleared; regions sum into
  // it.
  bool renderedAny = false;

  const juce::Range<double> blockRange(
      static_cast<double>(timeInSamples) / sampleRate,
      static_cast<double>(timeInSamples + numSamples) / sampleRate);

  for (auto *region : getPlaybackRegions<juce::ARAPlaybackRegion>()) {
    if (!region || !region->getAudioModification())
      continue;

    const bool intersectsBlock =
        !juce::Range<double>(region->getStartInPlaybackTime(),
                             region->getEndInPlaybackTime())
             .getIntersectionWith(blockRange)
             .isEmpty();

    bool renderedRegion = false;
    auto *docController = getDocController();

    // In note assignment mode the clip on the canvas plays its source (the
    // raw path below), as the standalone app does.
    if (auto *modification =
            region->getAudioModification<PitchNetAudioModification>();
        modification != nullptr &&
        !(docController != nullptr && docController->playsOriginal(modification))) {
      // Playback never waits; a bounce does, or this block would come out as
      // the unedited source.
      const auto lock = modification->tryLockProcessedAudio();
      if (processedAudioLockWait.acquire(lock, offline)) {
        // The modification owns one processed buffer and every region
        // referencing it is a window onto that one edit layer, so they all
        // render from it. This replaces the former per-region rule, which
        // existed when regions owned their own state and a shared fallback
        // would have made an unedited region play an edited sibling's audio.
        const auto *data = modification->getProcessedData();
        if (data != nullptr && data->hasAudio()) {
          auto *source = modification->getAudioSource();
          const double modificationRate =
              source != nullptr ? source->getSampleRate() : 0.0;
          // Never operator[] here: it would insert and allocate on the audio
          // thread. A missing slot degrades resampling quality for a block
          // rather than dropping the region.
          auto processedState = processedResamplingStates.find(region);
          renderedRegion = mixProcessedRegionAudio(
              buffer, *region, data->audio, data->sampleRate,
              data->startSampleInModification, modificationRate, sampleRate,
              timeInSamples,
              processedState != processedResamplingStates.end()
                  ? &processedState->second
                  : nullptr);
        }
      }
    }

    bool rawAttempted = false;
    bool rawHadResources = false;

    if (!renderedRegion && intersectsBlock) {
      auto *source = region->getAudioModification()->getAudioSource();
      auto it = source != nullptr ? readers.find(source) : readers.end();
      auto rawState = rawResamplingStates.find(region);
      rawAttempted = true;
      rawHadResources =
          (it != readers.end() && rawState != rawResamplingStates.end());
      // Resources are created on the model thread by ensureRenderResourcesFor().
      // A missing resampler slot must not mean silence: readPlaybackRegionIntoBlock
      // accepts a null state and falls back to a fresh interpolator per call, which
      // allocates nothing. Only a missing reader forces us to skip.
      if (it != readers.end()) {
        AraResamplingState *rawStatePtr =
            rawState != rawResamplingStates.end() ? &rawState->second : nullptr;
        tempBuffer->clear();
        if (readPlaybackRegionIntoBlock(region, *it->second, sampleRate,
                                        timeInSamples, *tempBuffer,
                                        rawStatePtr)) {
          for (int ch = 0; ch < std::min(buffer.getNumChannels(),
                                         tempBuffer->getNumChannels());
               ++ch)
            buffer.addFrom(ch, 0, *tempBuffer, ch, 0, numSamples);
          renderedRegion = true;
        }
      }
    }


    renderedAny = renderedAny || renderedRegion;
  }

  return renderedAny;
}

bool PitchNetPlaybackRenderer::processBlock(
    juce::AudioBuffer<float> &buffer, juce::AudioProcessor::Realtime realtime,
    const juce::AudioPlayHead::PositionInfo &posInfo) noexcept {
  // Get document controller for accessing MainComponent
  auto *docCtrl = getDocController();
  if (!docCtrl) {
    buffer.clear();
    return true;
  }

  // Produce nothing while the host is mutating the model graph: any region
  // this block would read may be freed before the block finishes.
  //
  // "Nothing" has to mean silence, not passthrough. Every other exit from this
  // function clears, and neither processBlockForARA() nor the processor's ARA
  // branch clears afterwards, so returning early without clearing would hand
  // the host's own input buffer to the output for the length of an editing
  // cycle. An offline render waits for the cycle to end instead.
  const bool offline = realtime == juce::AudioProcessor::Realtime::no;
  auto processingLock = docCtrl->getProcessingLock();
  if (!modelLockWait.acquire(processingLock, offline)) {
    buffer.clear();
    return true;
  }

  auto timeInSamples = posInfo.getTimeInSamples().orFallback(0);
  bool isPlaying = posInfo.getIsPlaying();
  int numSamples = buffer.getNumSamples();
  const bool shouldSyncUi = (realtime == juce::AudioProcessor::Realtime::yes);
  const bool hasPlaybackRegions = !getPlaybackRegions().empty();

  syncHostLoopState(docCtrl, posInfo, shouldSyncUi);
  syncHostPosition(docCtrl, posInfo, isPlaying, numSamples, shouldSyncUi);

  auto notifyHostStopped = [&]() {
    if (shouldSyncUi && docCtrl && docCtrl->getMainComponent()) {
      auto state = hostUiSyncState;
      if (!state->stoppedPending.exchange(true)) {
        juce::Component::SafePointer<juce::Component> safeMain(
            docCtrl->getMainComponent()->getComponent());
        juce::MessageManager::callAsync([safeMain, state]() {
          state->stoppedPending.store(false);
          if (auto *view = dynamic_cast<IMainView *>(safeMain.getComponent()))
            view->notifyHostStopped();
        });
      }
    }
  };

  auto notifyHostPlayState = [&](bool playing) {
    if (shouldSyncUi && docCtrl && docCtrl->getMainComponent()) {
      auto state = hostUiSyncState;
      if (state->latestPlaying.exchange(playing) == playing)
        return;

      if (!state->playStatePending.exchange(true)) {
        juce::Component::SafePointer<juce::Component> safeMain(
            docCtrl->getMainComponent()->getComponent());
        juce::MessageManager::callAsync([safeMain, state]() {
          state->playStatePending.store(false);
          if (auto *view = dynamic_cast<IMainView *>(safeMain.getComponent()))
            view->updateHostPlaybackState(state->latestPlaying.load());
        });
      }
    }
  };

  if (!isPlaying) {
    notifyHostPlayState(false);
    notifyHostStopped();
    buffer.clear();
    return true;
  }

  if (!hasPlaybackRegions) {
    notifyHostPlayState(true);
    buffer.clear();
    return true;
  }

  notifyHostPlayState(true);

  // ARA transport playback is strictly per-region (VocalNet's model): a region
  // plays either the processed audio stored on its AudioModification (if it
  // was changed) or its raw ARA source (if not). The realtime playback engine
  // is deliberately NOT part of this path — it holds a single (edited/composite)
  // project shared across all plugin instances, so voicing it here bled the
  // wrong audio across tracks and masked publication bugs.
  buffer.clear();
  renderProcessedRegions(buffer, timeInSamples, numSamples, offline);
  return true;
}

//==============================================================================
// PitchNetEditorRenderer
//==============================================================================

PitchNetDocumentController *PitchNetEditorRenderer::getDocController() const {
  auto *docController = getDocumentController();
  return juce::ARADocumentControllerSpecialisation::
      getSpecialisedDocumentController<PitchNetDocumentController>(
          docController);
}

PitchNetEditorRenderer::~PitchNetEditorRenderer() {
  for (auto *sequence : listenedRegionSequences)
    sequence->removeListener(this);
}

void PitchNetEditorRenderer::prepareToPlay(
    double sampleRateIn, int, int numChannelsIn,
    juce::AudioProcessor::ProcessingPrecision,
    AlwaysNonRealtime alwaysNonRealtime) {
  sampleRate = sampleRateIn;
  numChannels = numChannelsIn;
  previewBuffer = std::make_shared<juce::AudioBuffer<float>>(
      numChannels, static_cast<int>(std::ceil(sampleRate)));
  previewBuffer->clear();
  previousPreviewBuffer.reset();
  lastAuditionBuffer.reset();
  previousPreviewLoopPosition = 0;
  previewTransitionRemaining = 0;
  previewTransitionTotal = 0;
  lastPreviewStartTime = -1.0;
  lastPreviewEndTime = -1.0;
  lastPreviewRegion = nullptr;
  lastPreviewRenderProducedAudio = false;
  wasPreviewing = false;
  if (auto *docCtrl = getDocController())
    docCtrl->getPreviewState().editorRendererSampleRate.store(sampleRate);
  previewLoopRange = {};
  previewLoopPosition = 0;

  readers.clear();
  mayCreateReadersWhileRendering = (alwaysNonRealtime == AlwaysNonRealtime::yes);
  if (alwaysNonRealtime == AlwaysNonRealtime::yes)
    return;

  for (auto *region : getPlaybackRegions<juce::ARAPlaybackRegion>())
    ensureReaderFor(region);

  // Readers may have appeared. Release last, after every reader is in place, so
  // a render thread that observes the new generation also observes the readers.
  readerConfigGeneration.fetch_add(1, std::memory_order_release);
}

void PitchNetEditorRenderer::ensureReaderFor(juce::ARAPlaybackRegion *region) {
  // Model thread only (prepareToPlay and region assignment).
  if (region == nullptr || region->getAudioModification() == nullptr)
    return;

  auto *source = region->getAudioModification()->getAudioSource();
  if (source != nullptr && readers.find(source) == readers.end())
    readers.emplace(source,
                    std::make_unique<juce::ARAAudioSourceReader>(source));
}

void PitchNetEditorRenderer::didAddPlaybackRegion(
    ARA::PlugIn::PlaybackRegion *) noexcept {
  // Do not touch the reader map here: this call is allowed while rendering, so
  // processBlock() may be reading it right now. Defer to configure().
  asyncConfigCallback.startConfigure();
}

void PitchNetEditorRenderer::didAddRegionSequence(
    ARA::PlugIn::RegionSequence *regionSequence) noexcept {
  auto *sequence = static_cast<juce::ARARegionSequence *>(regionSequence);
  if (sequence != nullptr && listenedRegionSequences.insert(sequence).second)
    sequence->addListener(this);
  asyncConfigCallback.startConfigure();
}

void PitchNetEditorRenderer::willRemoveRegionSequence(
    ARA::PlugIn::RegionSequence *regionSequence) noexcept {
  auto *sequence = static_cast<juce::ARARegionSequence *>(regionSequence);
  if (sequence != nullptr && listenedRegionSequences.erase(sequence) > 0)
    sequence->removeListener(this);
}

void PitchNetEditorRenderer::didAddPlaybackRegionToRegionSequence(
    juce::ARARegionSequence *, juce::ARAPlaybackRegion *) {
  // A region appearing in a sequence this renderer already previews needs a
  // reader too, and arrives without didAddPlaybackRegion() being called.
  asyncConfigCallback.startConfigure();
}

void PitchNetEditorRenderer::configure() {
  // Message thread, holding asyncConfigCallback's lock exclusively, so
  // processBlock() cannot be inside the reader map while it is rewritten.
  if (mayCreateReadersWhileRendering)
    return;

  forEachAssignedPlaybackRegion([this](juce::ARAPlaybackRegion *region) {
    ensureReaderFor(region);
    return true;
  });

  // REAPER can ask for a preview of a region it never assigned to this
  // renderer, and processBlock() honours that (see previewRegionIsAssigned).
  // Such a region is in neither list above, so prepare its reader explicitly.
  if (auto *docCtrl = getDocController())
    ensureReaderFor(docCtrl->getPreviewState().previewedRegion.load());

  // Readers may have appeared. Released last, after every reader is in place,
  // so a render thread that observes the new generation also observes the
  // readers. This is the late-reader path a silent preview waits on -
  // prepareToPlay() bumps it too, but a preview requested after that point is
  // only rescued from here.
  readerConfigGeneration.fetch_add(1, std::memory_order_release);
}

void PitchNetEditorRenderer::releaseResources() {
  readers.clear();
  previewBuffer.reset();
}

bool PitchNetEditorRenderer::readPlaybackRangeIntoBuffer(
    juce::Range<double> playbackRange, juce::ARAPlaybackRegion *region,
    juce::AudioBuffer<float> &buffer) {
  if (!region || !region->getAudioModification())
    return false;

  auto *audioModification = region->getAudioModification();
  auto *source = audioModification->getAudioSource();
  if (!source || source->getSampleRate() <= 0.0 || source->getChannelCount() <= 0)
    return false;

  auto sourceRange = juce::Range<double>(region->getStartInPlaybackTime(),
                                         region->getEndInPlaybackTime())
                         .getIntersectionWith(playbackRange);
  if (sourceRange.isEmpty())
    return false;

  auto it = readers.find(source);
  if (it == readers.end()) {
    // Reached from processBlock() via renderPreviewBuffer(). On a realtime
    // thread a miss means this region has no reader yet: give up rather than
    // allocate. Offline rendering is not realtime and has no pre-made readers,
    // so it is allowed to create one here.
    if (!mayCreateReadersWhileRendering)
      return false;
    it = readers.emplace(source, std::make_unique<juce::ARAAudioSourceReader>(
                                     source))
             .first;
  }

  const auto sourceSampleRate = source->getSampleRate();
  const int sourceChannels = source->getChannelCount();
  const auto inputOffset =
      static_cast<juce::int64>(std::llround(
          (sourceRange.getStart() - region->getStartInPlaybackTime()) *
          sourceSampleRate)) +
      region->getStartInAudioModificationSamples();
  const auto outputOffset = static_cast<juce::int64>(std::llround(
      (sourceRange.getStart() - playbackRange.getStart()) * sampleRate));
  const auto readLength = std::min(
      static_cast<juce::int64>(buffer.getNumSamples()) - outputOffset,
      static_cast<juce::int64>(
          std::llround(sourceRange.getLength() * sampleRate)));

  if (readLength <= 0 || outputOffset < 0)
    return false;

  if (juce::approximatelyEqual(sourceSampleRate, sampleRate)) {
    return it->second->read(&buffer, static_cast<int>(outputOffset),
                            static_cast<int>(readLength), inputOffset, true,
                            sourceChannels > 1);
  }

  const double ratio = sourceSampleRate / sampleRate;
  const int sourceSamplesToRead =
      std::max(1, static_cast<int>(std::ceil(readLength * ratio)) + 16);
  juce::AudioBuffer<float> sourceBuffer(buffer.getNumChannels(),
                                        sourceSamplesToRead);
  sourceBuffer.clear();
  if (!it->second->read(&sourceBuffer, 0, sourceSamplesToRead, inputOffset,
                        true, sourceChannels > 1))
    return false;

  for (int ch = 0; ch < buffer.getNumChannels(); ++ch) {
    juce::LagrangeInterpolator interpolator;
    interpolator.process(
        ratio, sourceBuffer.getReadPointer(std::min(ch, sourceChannels - 1)),
        buffer.getWritePointer(ch, static_cast<int>(outputOffset)),
        static_cast<int>(readLength));
  }

  return true;
}

void PitchNetEditorRenderer::renderPreviewBuffer(
    juce::ARAPlaybackRegion *region, double previewStartTime,
    double previewEndTime) {
  if (!previewBuffer) {
    if (region == nullptr || region->getAudioModification() == nullptr)
      return;

    if (auto *source = region->getAudioModification()->getAudioSource()) {
      if (source->getSampleRate() > 0.0)
        sampleRate = source->getSampleRate();
      if (source->getChannelCount() > 0)
        numChannels = source->getChannelCount();
    }

    previewBuffer = std::make_shared<juce::AudioBuffer<float>>(
        std::max(1, numChannels),
        static_cast<int>(std::ceil(std::max(1.0, sampleRate))));
    previewLoopRange = {};
    previewLoopPosition = 0;
  }

  const juce::Range<double> regionRange(region->getStartInPlaybackTime(),
                                        region->getEndInPlaybackTime());
  const auto previewRange =
      regionRange.getIntersectionWith({previewStartTime, previewEndTime});
  if (previewRange.isEmpty()) {
    previewLoopRange = {};
    return;
  }

  const auto previewSamples = static_cast<int>(
      std::max<juce::int64>(1, std::llround(previewRange.getLength() *
                                            sampleRate)));
  previewBuffer->setSize(numChannels, previewSamples, false, false, true);
  previewBuffer->clear();

  juce::AudioBuffer<float> input(numChannels, previewBuffer->getNumSamples());
  input.clear();

  bool renderedPreview = false;
  auto *docController = getDocController();
  // In note assignment mode the clip previews its source too.
  if (auto *modification =
          region->getAudioModification<PitchNetAudioModification>();
      modification != nullptr &&
      !(docController != nullptr && docController->playsOriginal(modification))) {
    const auto lock = modification->tryLockProcessedAudio();
    if (lock.isLocked()) {
      // One modification, one processed buffer - see the playback renderer.
      const auto *data = modification->getProcessedData();
      if (data != nullptr && data->hasAudio()) {
        auto *source = modification->getAudioSource();
        const double modificationRate =
            source != nullptr ? source->getSampleRate() : 0.0;
        const auto previewStartSample = static_cast<juce::int64>(
            std::llround(previewRange.getStart() * sampleRate));
        renderedPreview = mixProcessedRegionAudio(
            input, *region, data->audio, data->sampleRate,
            data->startSampleInModification, modificationRate, sampleRate,
            previewStartSample);
      }
    }
  }

  if (!renderedPreview &&
      !readPlaybackRangeIntoBuffer(previewRange, region, input)) {
    previewLoopRange = {};
    return;
  }

  previewBuffer->makeCopyOf(input);

  previewLoopRange = juce::Range<juce::int64>::withStartAndLength(
      0, previewBuffer->getNumSamples());
  previewLoopPosition = previewLoopRange.getStart();
}

void PitchNetEditorRenderer::writePreviewOnce(
    juce::AudioBuffer<float> &buffer) {
  buffer.clear();

  if (!previewBuffer || previewLoopRange.isEmpty()) {
    return;
  }

  const int sourceChannels = previewBuffer->getNumChannels();
  const int channelsToCopy = sourceChannels == 1
                                 ? buffer.getNumChannels()
                                 : std::min(buffer.getNumChannels(), sourceChannels);
  int written = 0;
  while (written < buffer.getNumSamples()) {
    const int available =
        static_cast<int>(previewLoopRange.getEnd() - previewLoopPosition);
    const int toCopy = std::min(buffer.getNumSamples() - written, available);
    for (int ch = 0; ch < channelsToCopy; ++ch) {
      const int sourceChannel = sourceChannels == 1 ? 0 : ch;
      buffer.copyFrom(ch, written, *previewBuffer, sourceChannel,
                      static_cast<int>(previewLoopPosition), toCopy);
    }
    written += toCopy;
    previewLoopPosition += toCopy;
    if (previewLoopPosition >= previewLoopRange.getEnd()) {
      previewLoopRange = {};
      break;
    }
  }

  juce::ignoreUnused(written);
}

void PitchNetEditorRenderer::writePreviewLoop(
    juce::AudioBuffer<float> &buffer) {
  buffer.clear();
  if (!previewBuffer || previewLoopRange.isEmpty())
    return;

  const int sourceChannels = previewBuffer->getNumChannels();
  const int channelsToCopy = sourceChannels == 1
                                 ? buffer.getNumChannels()
                                 : std::min(buffer.getNumChannels(), sourceChannels);
  const int loopStart = static_cast<int>(previewLoopRange.getStart());
  const int loopEnd = static_cast<int>(previewLoopRange.getEnd());
  const int loopLength = loopEnd - loopStart;
  const int crossfade = std::min(8192, std::max(1, loopLength / 2));
  const int crossfadeStart = loopEnd - crossfade;
  auto renderLoopSample = [](const juce::AudioBuffer<float> &source,
                             juce::int64 position, int channel, bool loop) {
    const int length = source.getNumSamples();
    if (length <= 0 || channel < 0 || channel >= source.getNumChannels())
      return 0.0f;
    if (!loop) // played once: silence after the end
      return position >= 0 && position < length
                 ? source.getSample(channel, static_cast<int>(position))
                 : 0.0f;
    position %= length;
    if (position < 0)
      position += length;
    const int overlap = std::min(8192, std::max(1, length / 2));
    const int overlapStart = length - overlap;
    float value = source.getSample(channel, static_cast<int>(position));
    if (position >= overlapStart) {
      const float t = static_cast<float>(position - overlapStart) / overlap;
      value = value * std::cos(t * juce::MathConstants<float>::halfPi) +
              source.getSample(channel, static_cast<int>(position - overlapStart)) *
                  std::sin(t * juce::MathConstants<float>::halfPi);
    }
    return value;
  };
  auto advanceLoopPosition = [](const juce::AudioBuffer<float> &source,
                                juce::int64 &position, bool loop) {
    const int length = source.getNumSamples();
    if (length <= 0) {
      position = 0;
      return;
    }
    if (!loop) {
      if (position < length)
        ++position;
      return;
    }
    position %= length;
    if (position < 0)
      position += length;
    const int overlap = std::min(8192, std::max(1, length / 2));
    if (++position >= length)
      position -= length - overlap;
  };
  for (int sample = 0; sample < buffer.getNumSamples(); ++sample) {
    const int position = static_cast<int>(previewLoopPosition);
    const bool inCrossfade = previewLoops && position >= crossfadeStart;
    const float t = inCrossfade
                        ? static_cast<float>(position - crossfadeStart) /
                              static_cast<float>(crossfade)
                        : 0.0f;
    const float tailGain = std::cos(t * juce::MathConstants<float>::halfPi);
    const float headGain = std::sin(t * juce::MathConstants<float>::halfPi);
    for (int ch = 0; ch < channelsToCopy; ++ch) {
      const int sourceChannel = sourceChannels == 1 ? 0 : ch;
      float value = previewBuffer->getSample(sourceChannel, position);
      if (inCrossfade)
        value = value * tailGain +
                previewBuffer->getSample(sourceChannel,
                                         loopStart + position - crossfadeStart) *
                    headGain;
      if (previewTransitionRemaining > 0 && previousPreviewBuffer &&
          (previousPreviewBuffer->getNumChannels() == 1 ||
           ch < previousPreviewBuffer->getNumChannels())) {
        const int previousSourceChannel =
            previousPreviewBuffer->getNumChannels() == 1 ? 0 : ch;
        const float oldValue = renderLoopSample(*previousPreviewBuffer,
                                                previousPreviewLoopPosition,
                                                previousSourceChannel,
                                                previousPreviewLoops);
        const float handoff = 1.0f - static_cast<float>(previewTransitionRemaining) /
                                           static_cast<float>(previewTransitionTotal);
        value = oldValue * std::cos(handoff * juce::MathConstants<float>::halfPi) +
                value * std::sin(handoff * juce::MathConstants<float>::halfPi);
      }
      buffer.setSample(ch, sample, std::isfinite(value) ? value : 0.0f);
    }
    ++previewLoopPosition;
    if (previewTransitionRemaining > 0 && previousPreviewBuffer &&
        previousPreviewBuffer->getNumSamples() > 0) {
      advanceLoopPosition(*previousPreviewBuffer, previousPreviewLoopPosition,
                          previousPreviewLoops);
      --previewTransitionRemaining;
    }
    if (previewLoopPosition >= loopEnd) {
      if (!previewLoops) {
        // Played once: the rest of the block (already cleared) stays silent.
        previewLoopRange = {};
        previousPreviewBuffer.reset();
        previewTransitionRemaining = 0;
        break;
      }
      previewLoopPosition -= loopLength - crossfade;
    }
  }
}

bool PitchNetEditorRenderer::readFromARARegions(
    juce::AudioBuffer<float> &buffer, juce::int64 timeInSamples,
    int numSamples) {
  buffer.clear();
  bool didRender = false;
  for (auto *region : getPlaybackRegions()) {
    if (!region || !region->getAudioModification())
      continue;

    auto *source = region->getAudioModification()->getAudioSource();
    auto it = readers.find(const_cast<juce::ARAAudioSource *>(source));
    if (it == readers.end() && source)
      it = readers.emplace(const_cast<juce::ARAAudioSource *>(source),
                           std::make_unique<juce::ARAAudioSourceReader>(
                               const_cast<juce::ARAAudioSource *>(source)))
               .first;
    if (it == readers.end())
      continue;

    juce::AudioBuffer<float> regionBuffer(buffer.getNumChannels(), numSamples);
    regionBuffer.clear();
    if (!readPlaybackRegionIntoBlock(region, *it->second, sampleRate,
                                     timeInSamples, regionBuffer))
      continue;

    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
      buffer.addFrom(ch, 0, regionBuffer, ch, 0, numSamples);
    didRender = true;
  }

  return didRender;
}

bool PitchNetEditorRenderer::processBlock(
    juce::AudioBuffer<float> &buffer, juce::AudioProcessor::Realtime realtime,
    const juce::AudioPlayHead::PositionInfo &posInfo) noexcept {
  juce::ignoreUnused(realtime);

  auto *docCtrl = getDocController();
  if (!docCtrl)
    return true;

  // See PitchNetPlaybackRenderer::processBlock(): the editor renderer reads
  // the same regions and needs the same exclusion during host graph edits.
  const auto processingLock = docCtrl->getProcessingLock();
  if (!processingLock.isLocked())
    return true;

  // Editor-renderer region assignment is allowed while rendering, so the
  // editing lock above does not cover it (see AraAsyncConfigurationCallback).
  // This second try-lock excludes the reader rebuild in configure().
  //
  // Deliberately no buffer.clear() on either early return: the playback
  // renderer has already written this block into the same buffer
  // (processBlockForARA calls it first), and clearing would silence it.
  const auto configLock = asyncConfigCallback.tryLockForRender();
  if (!configLock.isLocked())
    return true;

  auto &previewState = docCtrl->getPreviewState();
  const bool previewRequested = previewState.auditionActive.load() ||
                                previewState.previewedRegion.load() != nullptr;
  // Some ARA hosts momentarily report a playing transport while asking the
  // editor renderer for a stopped-preview block. Honour an explicit preview
  // request in that case; normal transport playback still takes the path
  // below when no preview is active.
  if (!posInfo.getIsPlaying() || previewRequested) {
    auto audition = std::atomic_load(&previewState.auditionBuffer);
    if (previewState.auditionActive.load() && audition) {
      auto *claimedRenderer = previewState.previewClaimedRenderer.load();
      if (claimedRenderer == nullptr) {
        PitchNetEditorRenderer *expected = nullptr;
        previewState.previewClaimedRenderer.compare_exchange_strong(expected,
                                                                     this);
        claimedRenderer = previewState.previewClaimedRenderer.load();
      }
      if (claimedRenderer != this) {
        buffer.clear();
        return true;
      }
      if (audition != lastAuditionBuffer) {
        // Allocated storage is not necessarily rendered audio. Only crossfade
        // from a preview that is still playing, never the initial scratch
        // buffer or a completed/stopped preview.
        const bool hasActivePreview = wasPreviewing && previewBuffer &&
                                      !previewLoopRange.isEmpty();
        previousPreviewBuffer = hasActivePreview ? std::move(previewBuffer)
                                                 : nullptr;
        previousPreviewLoopPosition = hasActivePreview ? previewLoopPosition : 0;
        previousPreviewLoops = previewLoops;
        previewLoops = previewState.auditionLoop.load();
        previewTransitionTotal = 4096;
        previewTransitionRemaining = previousPreviewBuffer ? previewTransitionTotal : 0;
        previewBuffer = audition;
        previewLoopRange = juce::Range<juce::int64>::withStartAndLength(
            0, previewBuffer->getNumSamples());
        previewLoopPosition = previewLoopRange.getStart();
        lastAuditionBuffer = audition;
      }
      writePreviewLoop(buffer);
      if (!std::exchange(wasPreviewing, true))
        buffer.applyGainRamp(0, std::min(50, buffer.getNumSamples()), 0.0f,
                             1.0f);
      return true;
    }
    auto *previewRegion = previewState.previewedRegion.load();
    const auto previewRegionIsAssigned = [&]() {
      if (previewRegion == nullptr)
        return false;

      const auto &assignedRegions = getPlaybackRegions();
      // REAPER can request an editor preview before assigning this renderer a
      // region. The document-level preview selection is authoritative there.
      if (assignedRegions.empty())
        return true;

      for (auto *region : assignedRegions)
        if (region == previewRegion)
          return true;

      return false;
    }();

    if (!previewRegion || !previewRegionIsAssigned) {
      buffer.clear();
      lastPreviewStartTime = -1.0;
      lastPreviewEndTime = -1.0;
      lastPreviewRegion = nullptr;
      previewLoopRange = {};
      previewLoopPosition = 0;
      if (std::exchange(wasPreviewing, false))
        buffer.applyGainRamp(0, std::min(50, buffer.getNumSamples()), 1.0f,
                             0.0f);
      return true;
    }

    auto *claimedRenderer = previewState.previewClaimedRenderer.load();
    if (claimedRenderer != this) {
      if (claimedRenderer != nullptr) {
        buffer.clear();
        return true;
      }

      PitchNetEditorRenderer *expected = nullptr;
      if (!previewState.previewClaimedRenderer.compare_exchange_strong(
              expected, this)) {
        buffer.clear();
        return true;
      }
    }

    const auto previewGeneration =
        previewState.previewGeneration.load(std::memory_order_acquire);
    const auto readerConfig =
        readerConfigGeneration.load(std::memory_order_acquire);
    const double previewStartTime = previewState.previewStartTime.load();
    const double previewEndTime = previewState.previewEndTime.load();

    // Two independent reasons to render, and they must not be merged. An
    // explicit request always renders, even for the span that just played -
    // pressing audition again has to make sound. A reader-configuration change
    // renders only a preview that produced nothing, so readers appearing while
    // a preview is playing cannot restart it.
    //
    // The outcome is recorded from the render itself rather than inferred
    // later: writePreviewOnce() empties previewLoopRange when playback finishes
    // normally, which would make a completed preview indistinguishable from a
    // failed one and retry it on the next reader change.
    const bool explicitRequest = previewGeneration != lastPreviewGeneration;
    const bool spanChanged =
        !juce::approximatelyEqual(previewStartTime, lastPreviewStartTime) ||
        !juce::approximatelyEqual(previewEndTime, lastPreviewEndTime) ||
        previewRegion != lastPreviewRegion;
    const bool retryFailedRender = readerConfig != lastReaderConfigGeneration &&
                                   !lastPreviewRenderProducedAudio;
    lastReaderConfigGeneration = readerConfig;

    if (explicitRequest || spanChanged || retryFailedRender) {
      renderPreviewBuffer(previewRegion, previewStartTime, previewEndTime);
      lastPreviewRenderProducedAudio = !previewLoopRange.isEmpty();
      lastPreviewGeneration = previewGeneration;
      lastPreviewStartTime = previewStartTime;
      lastPreviewEndTime = previewEndTime;
      lastPreviewRegion = previewRegion;
    }

    writePreviewOnce(buffer);
    if (!std::exchange(wasPreviewing, true))
      buffer.applyGainRamp(0, std::min(50, buffer.getNumSamples()), 0.0f,
                           1.0f);
    return true;
  }

  // During host playback the PlaybackRenderer already renders the program into
  // this buffer. The host calls both renderers with the same buffer
  // (processBlockForARA: playbackRenderer->processBlock then
  // editorRenderer->processBlock), so if we render and add the program here as
  // well, the two identical copies sum and the output is +6 dB too loud (for a
  // stereo source each channel doubles, which sounds like L and R were summed).
  // The editor renderer only auditions edits via the preview path above while
  // the transport is stopped; during playback it must contribute nothing.
  lastPreviewStartTime = -1.0;
  lastPreviewEndTime = -1.0;
  lastPreviewRegion = nullptr;
  previewLoopRange = {};
  previewLoopPosition = 0;
  wasPreviewing = false;
  return true;
}

void PitchNetPlaybackRenderer::syncHostLoopState(
    PitchNetDocumentController *docCtrl,
    const juce::AudioPlayHead::PositionInfo &posInfo, bool shouldSyncUi) {
  if (!shouldSyncUi || !docCtrl || !docCtrl->getMainComponent())
    return;

  HostLoopState loopState;
  loopState.enabled = posInfo.getIsLooping();

  if (auto loopPoints = posInfo.getLoopPoints()) {
    if (auto bpm = posInfo.getBpm()) {
      if (*bpm > 0.0) {
        loopState.startSeconds = loopPoints->ppqStart * 60.0 / *bpm;
        loopState.endSeconds = loopPoints->ppqEnd * 60.0 / *bpm;
        loopState.hasRange = loopState.endSeconds > loopState.startSeconds;
      }
    }
  }

  if (hasPreviousLoopState && loopState == previousLoopState)
    return;

  previousLoopState = loopState;
  hasPreviousLoopState = true;
  auto state = hostUiSyncState;
  state->latestLoopStartSeconds.store(loopState.startSeconds);
  state->latestLoopEndSeconds.store(loopState.endSeconds);
  state->latestLoopEnabled.store(loopState.enabled);
  state->latestLoopHasRange.store(loopState.hasRange);

  if (!state->loopPending.exchange(true)) {
    juce::Component::SafePointer<juce::Component> safeMain(
        docCtrl->getMainComponent()->getComponent());
    juce::MessageManager::callAsync([safeMain, state]() {
      state->loopPending.store(false);
      if (auto *view = dynamic_cast<IMainView *>(safeMain.getComponent())) {
        view->updateHostLoopRange(
            state->latestLoopStartSeconds.load(),
            state->latestLoopEndSeconds.load(),
            state->latestLoopEnabled.load(),
            state->latestLoopHasRange.load());
      }
    });
  }
}

// The editor's own processor only learns the host position from its own
// processBlock() playhead. ARA hosts may bind the editor-view role and the
// playback-renderer role to different plug-in instances (LUNA does this), so
// the instance showing the editor can sit idle while the transport moves. The
// renderer always sees the live transport, so it publishes the position to
// the shared editor too - the same way it already publishes play state/loop.
void PitchNetPlaybackRenderer::syncHostPosition(
    PitchNetDocumentController *docCtrl,
    const juce::AudioPlayHead::PositionInfo &posInfo, bool isPlaying,
    int numSamples, bool shouldSyncUi) {
  if (!shouldSyncUi || !docCtrl || !docCtrl->getMainComponent())
    return;

  double seconds = 0.0;
  if (auto t = posInfo.getTimeInSeconds())
    seconds = *t;
  else if (auto s = posInfo.getTimeInSamples()) {
    if (sampleRate <= 0.0)
      return;
    seconds = static_cast<double>(*s) / sampleRate;
  } else
    return;

  // A renderer processes a block before it is heard; report roughly where the
  // audible playhead is rather than the start of the block being rendered.
  if (isPlaying && sampleRate > 0.0)
    seconds -= static_cast<double>(numSamples) / sampleRate;

  const bool changed = lastPostedPositionSeconds < 0.0 ||
                       std::abs(seconds - lastPostedPositionSeconds) > 0.0001;
  samplesSincePositionPost += numSamples;

  // While playing, ~30 updates per second; while stopped, only on a seek.
  const auto playingInterval =
      static_cast<juce::int64>(juce::jmax(1.0, sampleRate / 30.0));
  const bool shouldPost =
      changed && (!isPlaying || samplesSincePositionPost >= playingInterval);
  if (!shouldPost)
    return;

  lastPostedPositionSeconds = seconds;
  samplesSincePositionPost = 0;

  auto state = hostUiSyncState;
  state->latestPositionSeconds.store(seconds);
  if (!state->positionPending.exchange(true)) {
    juce::Component::SafePointer<juce::Component> safeMain(
        docCtrl->getMainComponent()->getComponent());
    juce::MessageManager::callAsync([safeMain, state]() {
      state->positionPending.store(false);
      if (auto *view = dynamic_cast<IMainView *>(safeMain.getComponent()))
        view->updatePlaybackPositionFromRenderer(
            state->latestPositionSeconds.load());
    });
  }
}

//==============================================================================
// PitchNetDocumentController
//==============================================================================

PitchNetDocumentController::~PitchNetDocumentController() {
  mainComponent = nullptr;
  editorProcessor = nullptr;
  realtimeProcessor = nullptr;
  currentAudioSource = nullptr;
  // Final teardown joins directly instead of starting another joiner thread.
  if (analysisState)
    analysisState->cancel.store(true);
  if (analysisThread.joinable())
    analysisThread.join();
  if (analysisJoinerThread.joinable())
    analysisJoinerThread.join();
}

void PitchNetDocumentController::setMainComponent(IMainView *mc) {
  if (mc == nullptr && mainComponent != nullptr) {
    stopAnalysisThread();
    currentAudioSource = nullptr;
  }

  mainComponent = mc;
  if (mainComponent != nullptr) {
    refreshHostMusicalTimeline();
    // A new editor has no chords yet, though the refresh saw no change.
    pushHostChordsToEditor();
  }
  if (mainComponent && pendingRestoredProjectData.getSize() > 0 &&
      !restoreProjectStateCallback) {
    juce::String jsonString(
        juce::CharPointer_UTF8(
            static_cast<const char *>(pendingRestoredProjectData.getData())),
        pendingRestoredProjectData.getSize());
    mainComponent->restoreProjectJson(jsonString);
  }
}
void PitchNetDocumentController::setPersistenceCallbacks(
    std::function<bool(juce::MemoryBlock &)> serializeProjectState,
    std::function<bool(const void *, size_t)> restoreProjectState) {
  serializeProjectStateCallback = std::move(serializeProjectState);
  restoreProjectStateCallback = std::move(restoreProjectState);
  if (restoreProjectStateCallback && pendingRestoredProjectData.getSize() > 0) {
    if (restoreProjectStateCallback(pendingRestoredProjectData.getData(),
                                    pendingRestoredProjectData.getSize()))
      pendingRestoredProjectData.setSize(0);
  }
}

void PitchNetDocumentController::restoreAraRegionProjectOrPend(
    const juce::String &regionKey, const void *data, size_t sizeInBytes) {
  if (regionKey.isEmpty() || data == nullptr || sizeInBytes == 0)
    return;

  if (auto *processor = getRegionCanvasProcessor()) {
    processor->restoreAraRegionProject(regionKey, data, sizeInBytes);
    return;
  }

  for (auto &pending : pendingRestoredRegionProjects) {
    if (pending.regionKey == regionKey) {
      pending.data.replaceAll(data, sizeInBytes);
      return;
    }
  }

  juce::MemoryBlock copy(data, sizeInBytes);
  pendingRestoredRegionProjects.push_back({regionKey, std::move(copy)});
}

void PitchNetDocumentController::flushPendingAraRegionProjects() {
  auto *processor = getRegionCanvasProcessor();
  if (processor == nullptr || pendingRestoredRegionProjects.empty())
    return;

  for (const auto &pending : pendingRestoredRegionProjects) {
    processor->restoreAraRegionProject(pending.regionKey,
                                       pending.data.getData(),
                                       pending.data.getSize());
  }

  pendingRestoredRegionProjects.clear();
}

RealtimePitchProcessor *PitchNetDocumentController::getRealtimeProcessor() {
  // Prefer the live (editor/processor) realtime processor, but ONLY when it is
  // actually ready. Headless — before any editor has bound its project — the
  // processor's realtime processor is attached but not ready, because the
  // restored project landed in documentProjectSnapshot. Returning the not-ready
  // processor here would force the playback renderer into its raw-ARA-source
  // fallback, so headless playback would lose all edits and differ from what
  // the editor shows. In that case use the document's own realtime processor,
  // which is restored from the saved project and prepared at the host rate.
  if (realtimeProcessor && realtimeProcessor->isReady())
    return realtimeProcessor;
  if (documentProjectSnapshot)
    return &documentRealtimeProcessor;
  return realtimeProcessor;
}

void PitchNetDocumentController::setOwningProcessor(
    PitchNetAudioProcessor *processor) {
  if (processor == nullptr) {
    owningProcessor = nullptr;
    setRealtimeProcessor(nullptr);
    setPersistenceCallbacks(nullptr, nullptr);
    return;
  }

  owningProcessor = processor;
  ensureHeadlessPlaybackBinding();
  flushPendingAraRegionProjects();
}

void PitchNetDocumentController::releaseOwningProcessor(
    PitchNetAudioProcessor *processor) {
  if (processor == nullptr || owningProcessor != processor)
    return;

  if (realtimeProcessor == &processor->getRealtimeProcessor())
    setRealtimeProcessor(nullptr);

  owningProcessor = nullptr;
  setPersistenceCallbacks(nullptr, nullptr);
}

void PitchNetDocumentController::setEditorProcessor(
    PitchNetAudioProcessor *processor) {
  editorProcessor = processor;
  flushPendingAraRegionProjects();
}

void PitchNetDocumentController::releaseEditorProcessor(
    PitchNetAudioProcessor *processor) {
  if (processor != nullptr && editorProcessor == processor)
    editorProcessor = nullptr;
}

PitchNetAudioProcessor *
PitchNetDocumentController::getRegionCanvasProcessor() const {
  if (editorProcessor != nullptr &&
      editorProcessor->getMainComponent() != nullptr)
    return editorProcessor;
  return owningProcessor;
}

void PitchNetDocumentController::ensureHeadlessPlaybackBinding() {
  if (!owningProcessor)
    return;

  setRealtimeProcessor(&owningProcessor->getRealtimeProcessor());
  setPersistenceCallbacks(
      [processor = owningProcessor](juce::MemoryBlock &destData) {
        return processor->serializePersistentProjectState(destData, true);
      },
      [processor = owningProcessor](const void *data, size_t sizeInBytes) {
        return processor->restorePersistentProjectState(data, sizeInBytes);
      });
}

bool PitchNetDocumentController::restoreProjectStateToDocument(
    const void *data, size_t sizeInBytes) {
  if (!data || sizeInBytes == 0)
    return false;

  auto restoredProject = std::make_unique<Project>();
  if (ProjectSerializer::fromBinaryArchive(*restoredProject, data,
                                           sizeInBytes)) {
    documentProjectSnapshot = std::move(restoredProject);
    documentRealtimeProcessor.setProject(documentProjectSnapshot.get());
    return true;
  }

  juce::String projectJson(
      juce::CharPointer_UTF8(static_cast<const char *>(data)), sizeInBytes);
  auto parsed = juce::JSON::parse(projectJson);
  if (!parsed.isObject() ||
      !ProjectSerializer::fromJson(*restoredProject, parsed))
    return false;

  documentProjectSnapshot = std::move(restoredProject);
  documentRealtimeProcessor.setProject(documentProjectSnapshot.get());
  return true;
}

bool PitchNetDocumentController::serializeDocumentProjectState(
    juce::MemoryBlock &destData) const {
  destData.setSize(0);
  if (!documentProjectSnapshot)
    return false;
  // An ARA document archive can always recover immutable audio from the host.
  // Edited playback is persisted separately as ProcessedRegionData, so storing
  // either project waveform or the source-derived mel here only duplicates the
  // largest payloads in the DAW project.
  return ProjectSerializer::toBinaryArchive(
      *documentProjectSnapshot, destData,
      ProjectSerializer::BinaryArchiveMode::hostBackedARA);
}

void PitchNetDocumentController::prepareDocumentPlayback(double sampleRate,
                                                         int maxBlockSize) {
  documentRealtimeProcessor.prepareToPlay(sampleRate, maxBlockSize);
  if (documentProjectSnapshot)
    documentRealtimeProcessor.setProject(documentProjectSnapshot.get());
}

void PitchNetDocumentController::setDocumentProjectSnapshot(
    const Project &project, bool notifyHost) {
  documentProjectSnapshot = std::make_unique<Project>(project);
  documentRealtimeProcessor.setProject(documentProjectSnapshot.get());
  if (notifyHost)
    notifyAudioModificationContentChanged(true);
}

void PitchNetDocumentController::notifyAudioModificationContentChanged(
    bool notifyHost) {
  auto notifyModification = [notifyHost](juce::ARAAudioModification *mod) {
    if (!mod)
      return;
    mod->notifyContentChanged(
        juce::ARAContentUpdateScopes::samplesAreAffected(), notifyHost);
    for (auto *region : mod->getPlaybackRegions())
      if (region)
        region->notifyContentChanged(
            juce::ARAContentUpdateScopes::samplesAreAffected(), notifyHost);
  };

  if (currentDocument) {
    for (auto *source : currentDocument->getAudioSources<juce::ARAAudioSource>()) {
      if (!source)
        continue;
      for (auto *modification : source->getAudioModifications()) {
        if (!modification)
          continue;

        bool belongsToCurrentSequence = currentRegionSequence == nullptr;
        for (auto *region : modification->getPlaybackRegions()) {
          if (region && region->getRegionSequence() == currentRegionSequence) {
            belongsToCurrentSequence = true;
            break;
          }
        }

        if (belongsToCurrentSequence)
          notifyModification(modification);
      }
    }
    return;
  }

  if (currentPlaybackRegion)
    notifyModification(currentPlaybackRegion->getAudioModification());
}

void PitchNetDocumentController::stopAnalysisThread() {
  if (analysisState)
    analysisState->cancel.store(true);
  if (analysisThread.joinable()) {
    if (analysisJoinerThread.joinable())
      analysisJoinerThread.join();
    auto old = std::move(analysisThread);
    analysisJoinerThread = std::thread([t = std::move(old)]() mutable {
      if (t.joinable())
        t.join();
    });
  }
}
void PitchNetDocumentController::clearMainComponentHostAudio() {
  if (!mainComponent)
    return;

  stopAnalysisThread();
  currentAudioSource = nullptr;
  currentPlaybackRegions.clear();

  juce::Component::SafePointer<juce::Component> safeMain(
      mainComponent->getComponent());
  juce::MessageManager::callAsync([safeMain]() {
    if (auto *view = dynamic_cast<IMainView *>(safeMain.getComponent()))
      view->clearHostAudio();
  });
}

void PitchNetDocumentController::clearStaleRegionSequenceFilter(
    juce::ARADocument *document) {
  if (!document)
    return;

  if (!currentPlaybackRegions.empty()) {
    std::vector<juce::ARAPlaybackRegion *> liveRegions;
    for (auto *source : document->getAudioSources<juce::ARAAudioSource>()) {
      if (!source)
        continue;
      for (auto *modification : source->getAudioModifications()) {
        if (!modification)
          continue;
        for (auto *region : modification->getPlaybackRegions()) {
          if (std::find(currentPlaybackRegions.begin(),
                        currentPlaybackRegions.end(),
                        region) != currentPlaybackRegions.end())
            liveRegions.push_back(region);
        }
      }
    }

    currentPlaybackRegions = std::move(liveRegions);
    if (currentPlaybackRegions.empty())
      currentPlaybackRegion = nullptr;
  }

  if (!currentRegionSequence)
    return;

  for (auto *regionSequence :
       document->getRegionSequences<juce::ARARegionSequence>()) {
    if (regionSequence == currentRegionSequence)
      return;
  }

  // Pro Tools can keep the document controller alive while replacing the ARA
  // model objects during plugin unload/reload. If we keep filtering by the old
  // sequence pointer, every restored region is ignored.
  currentRegionSequence = nullptr;
  currentPlaybackRegion = nullptr;
}

bool PitchNetDocumentController::shouldProcessPlaybackRegion(
    juce::ARAPlaybackRegion *region) const {
  if (!region)
    return false;

  // The editor selection is more recent and more specific than the renderer's
  // cached region list. Some hosts do not rebuild that list when selection
  // moves between already-existing regions, so rejecting currentPlaybackRegion
  // here drops its subsequent position updates until the editor is reopened.
  if (region == currentPlaybackRegion)
    return true;

  if (!currentPlaybackRegions.empty())
    return std::find(currentPlaybackRegions.begin(),
                     currentPlaybackRegions.end(),
                     region) != currentPlaybackRegions.end();

  return !currentRegionSequence ||
         region->getRegionSequence() == currentRegionSequence;
}

void PitchNetDocumentController::didAddAudioSourceToDocument(
    juce::ARADocument *document, juce::ARAAudioSource *audioSource) {
  currentDocument = document;
  currentAudioSource = audioSource;
}

bool PitchNetDocumentController::processExistingAudioSources(
    juce::ARADocument *document) {
  if (!document)
    return false;

  clearStaleRegionSequenceFilter(document);

  currentDocument = document;
  bool hasSource = false;
  currentPlaybackRegion = nullptr;
  currentPlaybackRegions.clear();
  for (auto *source : document->getAudioSources<juce::ARAAudioSource>()) {
    if (!source || source->getSampleCount() <= 0 ||
        source->getChannelCount() <= 0 || source->getSampleRate() <= 0.0)
      continue;

    if (!hasSource) {
      hasSource = true;
      currentAudioSource = source;
    }
    for (auto *modification : source->getAudioModifications()) {
      if (!modification || currentPlaybackRegion)
        continue;
      for (auto *region : modification->getPlaybackRegions()) {
        if (!shouldProcessPlaybackRegion(region))
          continue;
        currentPlaybackRegion = region;
        if (!currentRegionSequence)
          currentRegionSequence = region->getRegionSequence();
        break;
      }
    }
  }

  // A valid source alone is not enough to initialise a region-based editor.
  // Some hosts (notably Studio One Event FX) expose the source before a usable
  // playback region is found and do not send an initial selection callback.
  return currentPlaybackRegion != nullptr;
}

bool PitchNetDocumentController::processPlaybackRegions(
    const std::vector<juce::ARAPlaybackRegion *> &playbackRegions,
    double projectSampleRate) {
  ensureHeadlessPlaybackBinding();

  auto *firstRegion = playbackRegions.empty() ? nullptr : playbackRegions.front();
  if (!firstRegion || !firstRegion->getAudioModification())
    return false;

  currentPlaybackRegion = firstRegion;
  currentPlaybackRegions = playbackRegions;
  analysisTimelineSampleRate = projectSampleRate > 0.0 ? projectSampleRate
                                                       : 0.0;
  currentRegionSequence = firstRegion->getRegionSequence();
  currentAudioSource = firstRegion->getAudioModification()->getAudioSource();
  currentDocument = currentAudioSource ? currentAudioSource->getDocument()
                                       : nullptr;
  if (!currentDocument)
    return false;

  return true;
}

void PitchNetDocumentController::willRemoveAudioSourceFromDocument(
    juce::ARADocument *document, juce::ARAAudioSource *audioSource) {
  if (!document || !audioSource)
    return;
  if (audioSource == currentAudioSource)
    currentAudioSource = nullptr;
  currentPlaybackRegions.erase(
      std::remove_if(currentPlaybackRegions.begin(),
                     currentPlaybackRegions.end(),
                     [audioSource](auto *region) {
                       auto *modification =
                           region ? region->getAudioModification() : nullptr;
                       return modification &&
                              modification->getAudioSource() == audioSource;
                     }),
      currentPlaybackRegions.end());
}

void PitchNetDocumentController::didEnableAudioSourceSamplesAccess(
    juce::ARAAudioSource *audioSource, bool enable) {
  // The analysis path reads the ARA source samples directly. On unload/reload
  // (e.g. removing and re-inserting the plugin), the host re-creates the audio
  // sources with sample access DISABLED and only enables it afterwards. Any
  // analysis kicked off before that point read silence and produced nothing.
  // When samples become readable, retry only the currently selected region.
  // Saved/restored region projects should be used as-is; we do not rebuild the
  // whole document just because the host toggled sample access.
  if (!enable || !audioSource)
    return;

  auto *document = audioSource->getDocument();
  if (!document)
    document = currentDocument;
  if (!document)
    return;

  clearStaleRegionSequenceFilter(document);
  currentAudioSource = audioSource;
  currentDocument = document;

  // A host that never opens the editor (a headless ARA host such as Recorder 8
  // asking only for notes) sends no region selection, so nothing is bound yet.
  // Bind the source's first usable region so its notes can be analysed.
  if (currentPlaybackRegion == nullptr) {
    for (auto *modification : audioSource->getAudioModifications()) {
      if (!modification)
        continue;
      for (auto *region : modification->getPlaybackRegions()) {
        if (!region || !shouldProcessPlaybackRegion(region))
          continue;
        currentPlaybackRegion = region;
        if (!currentRegionSequence)
          currentRegionSequence = region->getRegionSequence();
        break;
      }
      if (currentPlaybackRegion)
        break;
    }
  }
  ARA_DIAG("samplesEnabled bound=" +
           juce::String(currentPlaybackRegion ? 1 : 0));

  if (currentPlaybackRegion) {
    if (auto *modification = currentPlaybackRegion->getAudioModification();
        modification != nullptr &&
        modification->getAudioSource() == audioSource) {
      requestRegionCanvasAnalysis(currentPlaybackRegion);
    }
  }
}

void PitchNetDocumentController::requestRegionCanvasAnalysis(
    juce::ARAPlaybackRegion *region) {
  auto *processor = getRegionCanvasProcessor();
  ARA_DIAG("canvasRequestEnter hostEditing=" + juce::String(hostEditing ? 1 : 0) +
           " region=" + juce::String(region ? 1 : 0) +
           " processor=" + juce::String(processor ? 1 : 0) + " workerRunning=" +
           juce::String(processor && processor->isAraCanvasWorkerRunning() ? 1 : 0));
  if (hostEditing)
    return;
  if (region == nullptr || processor == nullptr ||
      processor->isAraCanvasWorkerRunning())
    return;

  auto *modification = region->getAudioModification();
  auto *source = modification ? modification->getAudioSource() : nullptr;
  if (source == nullptr || !source->isSampleAccessEnabled() ||
      source->getSampleRate() <= 0.0)
    return; // Samples not ready yet; the sample-access handler will retry.

  const auto liveKey = pitchnetRegionKey(*region);
  ARA_DIAG("canvasRequest key=" + liveKey + " hasProject=" +
           juce::String(processor->hasAraRegionProject(liveKey) ? 1 : 0) +
           " needsHydration=" +
           juce::String(processor->araRegionProjectNeedsSourceHydration(liveKey)
                            ? 1 : 0));
  if (processor->hasAraRegionProject(liveKey) &&
      !processor->araRegionProjectNeedsSourceHydration(liveKey)) {
    processor->showAraRegionProjectIfActive(liveKey);
    return;
  }
  if (!processor->hasAraRegionProject(liveKey)) {
    auto *pitchModification =
        region->getAudioModification<PitchNetAudioModification>();
    if (pitchModification != nullptr) {
      juce::MemoryBlock archive;
      if (pitchModification->copyProjectArchive(archive)) {
        processor->restoreAraRegionProject(liveKey, archive.getData(),
                                           archive.getSize());
        if (!processor->araRegionProjectNeedsSourceHydration(liveKey) &&
            processor->showAraRegionProjectIfActive(liveKey))
          return;
      }
    }
  }

  // Analyse the whole audio modification rather than one region's slice. The
  // edits belong to the modification and every region referencing it is a
  // window onto the same material, so the project is stored in MODIFICATION
  // time with no leading timeline padding. Timeline placement is applied when
  // rendering and when drawing, not baked into the analysis.
  const double sourceSampleRate = source->getSampleRate();
  const auto sourceSampleCount = source->getSampleCount();
  if (sourceSampleCount <= 0 ||
      sourceSampleCount > std::numeric_limits<int>::max())
    return;

  const int numSamples = static_cast<int>(sourceSampleCount);
  // The source's own channels (at most two): a polyphonic take keeps its
  // stereo image. The vocal path reads the first channel, as it always has.
  const int numChannels =
      juce::jlimit(1, 2, static_cast<int>(source->getChannelCount()));
  auto channels = std::make_shared<juce::AudioBuffer<float>>(numChannels, numSamples);
  channels->clear();

  juce::ARAAudioSourceReader reader(source);
  if (!reader.read(channels.get(), 0, numSamples, 0, true, numChannels > 1))
    return;
  juce::AudioBuffer<float> buffer(1, numSamples);
  buffer.copyFrom(0, 0, *channels, 0, 0, numSamples);

  // ARA region archives retain edit data, but not project waveforms or mel.
  // Reattach the source and rebuild mel/rendered audio now, without running
  // pitch detection or note segmentation again.
  if (processor->hasAraRegionProject(liveKey) &&
      processor->hydrateAraRegionProject(liveKey, buffer,
                                         sourceSampleRate, channels)) {
    processor->showAraRegionProjectIfActive(liveKey);
    if (auto *restored =
            region->getAudioModification<PitchNetAudioModification>())
      processor->renderPendingAraEdits(liveKey, *restored);
    return;
  }

  auto *pitchModification =
      region->getAudioModification<PitchNetAudioModification>();
  ARA_DIAG("canvasFallThroughToAnalyse key=" + liveKey + " hasProject=" +
           juce::String(processor->hasAraRegionProject(liveKey) ? 1 : 0) +
           " needsHydration=" +
           juce::String(processor->araRegionProjectNeedsSourceHydration(liveKey)
                            ? 1 : 0) +
           " sourceSamples=" + juce::String(numSamples));
  processor->analyzeAraRegionForCanvas(liveKey, pitchModification,
                                       /*startSampleInModification*/ 0,
                                       /*timelineOffsetSeconds*/ 0.0, buffer,
                                       sourceSampleRate, std::move(channels));
}

void PitchNetDocumentController::setCurrentPlaybackRegion(
    juce::ARAPlaybackRegion *region) {
  if (region == nullptr || region->getAudioModification() == nullptr)
    return;

  currentPlaybackRegion = region;
  currentRegionSequence = region->getRegionSequence();
  currentAudioSource = region->getAudioModification()->getAudioSource();
  currentDocument = currentAudioSource ? currentAudioSource->getDocument()
                                       : currentDocument;
  if (!hostEditing)
    refreshHostMusicalTimeline();
}

void PitchNetDocumentController::willDestroyAudioSource(
    juce::ARAAudioSource *audioSource) {
  if (audioSource == currentAudioSource)
    currentAudioSource = nullptr;
}

void PitchNetDocumentController::didAddPlaybackRegionToRegionSequence(
    juce::ARARegionSequence *regionSequence,
    juce::ARAPlaybackRegion *playbackRegion) {
  if (!regionSequence || !playbackRegion)
    return;

  if (!currentPlaybackRegions.empty() ||
      (currentRegionSequence && currentRegionSequence != regionSequence))
    return;

  currentRegionSequence = regionSequence;
  currentPlaybackRegion = playbackRegion;
  currentDocument = regionSequence->getDocument();
}

void PitchNetDocumentController::willDestroyRegionSequence(
    juce::ARARegionSequence *regionSequence) {
  if (regionSequence != currentRegionSequence)
    return;

  currentRegionSequence = nullptr;
  currentPlaybackRegion = nullptr;
}

juce::ScopedTryReadLock PitchNetDocumentController::getProcessingLock() {
  return juce::ScopedTryReadLock{processBlockLock};
}

void PitchNetDocumentController::willBeginEditing(juce::ARADocument *document) {
  juce::ignoreUnused(document);
  hostEditing = true;
  deferredRegionUpdates.clear();

  // Exclude the audio thread for the duration of the host's graph edit. Paired
  // with exitWrite() in didEndEditing(); both must run exactly once per cycle.
  //
  // There is no longer anything to snapshot here. Edits belong to the audio
  // modification, so regions the host creates during this cycle - split parts,
  // glued events, duplicates - already resolve to the state they should have
  // through the modification they reference.
  ARA_DIAG("editBegin");
  processBlockLock.enterWrite();
}

void PitchNetDocumentController::didEndEditing(juce::ARADocument *document) {
  juce::ignoreUnused(document);
  hostEditing = false;

  // The graph is stable again. Let the audio thread back in before the tail
  // below, which reads source audio and dispatches analysis and must not run
  // with the render path locked out.
  processBlockLock.exitWrite();
  ARA_DIAG("editEnd");

  auto updates = std::move(deferredRegionUpdates);
  deferredRegionUpdates.clear();
  for (auto *region : updates)
    didUpdatePlaybackRegionProperties(region);

  // Tempo map edits, region moves and context changes all land here; the
  // refresh only notifies the editor when the result actually changed.
  refreshHostMusicalTimeline();

  if (auto *processor = getRegionCanvasProcessor();
      processor != nullptr && currentPlaybackRegion != nullptr) {
    // With an editor open, show the region. Without one (a host that only
    // wants the notes) there is nothing to show, but the analysis still has
    // to run: sample access is often enabled inside the host's edit block,
    // where the request above is refused, and nothing else would retry it.
    if (processor->getMainComponent() != nullptr)
      processor->setActiveAraRegion(currentPlaybackRegion);
    requestRegionCanvasAnalysis(currentPlaybackRegion);
  }
}

void PitchNetDocumentController::snapshotRegionState(
    juce::ARAPlaybackRegion &region) {
  auto *modification = region.getAudioModification<PitchNetAudioModification>();
  if (modification == nullptr)
    return;
  // Flush the editor's live Project into the modification, which owns it.
  // What used to follow - archive->archive and processed->processed copies -
  // was a re-filing from the live key to the archived key. With one keyless
  // slot per modification those would copy a slot onto itself.
  auto *processor = getRegionCanvasProcessor();
  if (processor == nullptr)
    return;

  juce::MemoryBlock archive;
  if (processor->serializeAraRegionProject(pitchnetRegionKey(region), archive)) {
    modification->setProjectArchive(archive.getData(), archive.getSize());
    processor->publishAraNotes(*modification, pitchnetRegionKey(region));
  }
}

void PitchNetDocumentController::didUpdateAudioModificationProperties(
    juce::ARAAudioModification *audioModification) {
  if (auto *modification =
          dynamic_cast<PitchNetAudioModification *>(audioModification)) {
    // Nothing to re-key: state is keyless and owned by this object, and the
    // constructor already deep-copied it from any clone source. The persistent
    // ID is logged precisely because it is the string that moves underneath
    // us - REAPER rewrites it here on a project's first save.
    ARA_DIAG("modProps mod=" + ARA_DIAG_PTR(modification) +
             " liveKey=" + modification->getLiveKey() +
             " id=" + juce::String(modification->getPersistentID()) +
             " hasArchive=" +
             juce::String(modification->hasProjectArchive() ? 1 : 0));
  }
}

void PitchNetDocumentController::willDeactivateAudioModificationForUndoHistory(
    juce::ARAAudioModification *audioModification, bool deactivate) {
  // ARA requires the host to destroy every playback region before deactivating
  // a modification, and reading or updating a deactivated one is invalid. Drop
  // the canvas binding but keep the cached state: redo can reactivate this same
  // object, and the host is not required to re-restore it from an archive.
  if (!deactivate)
    return;

  if (auto *modification =
          dynamic_cast<PitchNetAudioModification *>(audioModification))
    if (auto *processor = getRegionCanvasProcessor())
      processor->releaseAraModificationCanvas(modification);
}

void PitchNetDocumentController::willDestroyAudioModification(
    juce::ARAAudioModification *audioModification) {
  auto *modification =
      dynamic_cast<PitchNetAudioModification *>(audioModification);
  if (modification == nullptr)
    return;

  if (currentPlaybackRegion != nullptr &&
      currentPlaybackRegion->getAudioModification() == audioModification) {
    if (previewState.previewedRegion.load() == currentPlaybackRegion)
      previewState.previewedRegion.store(nullptr);
    currentPlaybackRegion = nullptr;
  }
  currentPlaybackRegions.erase(
      std::remove_if(currentPlaybackRegions.begin(),
                     currentPlaybackRegions.end(),
                     [audioModification](auto *region) {
                       return region == nullptr ||
                              region->getAudioModification() ==
                                  audioModification;
                     }),
      currentPlaybackRegions.end());

  if (auto *processor = getRegionCanvasProcessor())
    processor->forgetAraModification(modification);
}

void PitchNetDocumentController::didAddPlaybackRegionToAudioModification(
    juce::ARAAudioModification *audioModification,
    juce::ARAPlaybackRegion *playbackRegion) {
  if (!audioModification)
    return;

  if (playbackRegion != nullptr)
    ARA_DIAG("regionAdd region=" + ARA_DIAG_PTR(playbackRegion) +
             " mod=" + ARA_DIAG_PTR(audioModification) +
             " id=" + juce::String(audioModification->getPersistentID()) +
             " startInMod=" +
             juce::String(playbackRegion->getStartInAudioModificationSamples()) +
             " playback=[" +
             juce::String(playbackRegion->getStartInPlaybackTime(), 3) + "," +
             juce::String(playbackRegion->getEndInPlaybackTime(), 3) + "]");

  auto *audioSource = audioModification->getAudioSource();
  auto *document = audioSource ? audioSource->getDocument() : currentDocument;
  clearStaleRegionSequenceFilter(document);

  // Do not use shouldProcessPlaybackRegion() here.  Once the controller has
  // any tracked regions that predicate is a membership test, and a genuinely
  // new region cannot be a member until this callback inserts it below.  That
  // circular check made every live add get ignored until reopening the editor
  // rebuilt currentPlaybackRegions from the host.
  if (playbackRegion != nullptr && currentRegionSequence != nullptr &&
      playbackRegion->getRegionSequence() != currentRegionSequence)
    return;

  currentAudioSource = audioSource;
  currentDocument = document;
  currentPlaybackRegion = playbackRegion;
  if (playbackRegion &&
      std::find(currentPlaybackRegions.begin(), currentPlaybackRegions.end(),
                playbackRegion) == currentPlaybackRegions.end())
    currentPlaybackRegions.push_back(playbackRegion);
  currentRegionSequence = playbackRegion ? playbackRegion->getRegionSequence()
                                         : currentRegionSequence;

  // A region added while the editor is open is also the region the user is
  // creating, so make it the active canvas region immediately.  Do this only
  // with a live editor: the headless add/restore path already establishes its
  // selection when the editor is constructed, and pre-selecting it here would
  // make that later selection look like a no-op.
  if (auto *processor = getRegionCanvasProcessor();
      !hostEditing && playbackRegion != nullptr && processor != nullptr &&
      processor->getMainComponent() != nullptr)
    processor->setActiveAraRegion(playbackRegion);
}

void PitchNetDocumentController::willRemovePlaybackRegionFromAudioModification(
    juce::ARAAudioModification *audioModification,
    juce::ARAPlaybackRegion *playbackRegion) {
  if (!audioModification || !playbackRegion)
    return;

  snapshotRegionState(*playbackRegion);

  if (!shouldProcessPlaybackRegion(playbackRegion))
    return;

  auto *audioSource = audioModification->getAudioSource();
  if (!audioSource)
    return;

  deferredRegionUpdates.erase(std::remove(deferredRegionUpdates.begin(),
      deferredRegionUpdates.end(), playbackRegion), deferredRegionUpdates.end());
  if (playbackRegion == currentPlaybackRegion) {
    previewState.previewedRegion.store(nullptr);
    currentPlaybackRegion = nullptr;
  }
  currentPlaybackRegions.erase(std::remove(currentPlaybackRegions.begin(),
                                           currentPlaybackRegions.end(),
                                           playbackRegion),
                               currentPlaybackRegions.end());

  // snapshotRegionState() preserves an archive for version reactivation.
  // Release the live Project and undo manager in willDestroyPlaybackRegion().
  currentDocument = audioSource->getDocument();
}

void PitchNetDocumentController::didUpdatePlaybackRegionProperties(
    juce::ARAPlaybackRegion *playbackRegion) {
  if (playbackRegion != nullptr)
    ARA_DIAG("regionProps region=" + ARA_DIAG_PTR(playbackRegion) +
             " mod=" + ARA_DIAG_PTR(playbackRegion->getAudioModification()) +
             " startInMod=" +
             juce::String(playbackRegion->getStartInAudioModificationSamples()) +
             " playback=[" +
             juce::String(playbackRegion->getStartInPlaybackTime(), 3) + "," +
             juce::String(playbackRegion->getEndInPlaybackTime(), 3) + "]" +
             " hostEditing=" + juce::String(hostEditing ? 1 : 0));
  if (!playbackRegion)
    return;

  if (hostEditing) {
    deferredRegionUpdates.push_back(playbackRegion);
    return;
  }

  const auto updatedKey = pitchnetRegionKey(*playbackRegion);
  if (!shouldProcessPlaybackRegion(playbackRegion))
    return;

  // ARA hosts may update several regions in one edit transaction. While a new
  // region is being analysed, a property update from an older region must not
  // steal its canvas. Once analysis is idle, however, some hosts report a
  // manual region drag only as a property update (without a preceding editor
  // selection notification). In that case the moved region must become active
  // here, otherwise its boundary moves while its cached notes/waveform remain
  // at the old position until the editor is reopened.
  auto *processor = getRegionCanvasProcessor();
  const bool isProcessorActiveRegion =
      processor != nullptr && updatedKey == processor->getActiveAraRegionKey();
  const bool hasNoProcessorSelection =
      processor == nullptr || processor->getActiveAraRegionKey().isEmpty();
  const bool canFollowMovedRegion =
      processor != nullptr && !isProcessorActiveRegion &&
      !processor->isAraRegionCanvasAnalysisPending();

  if (isProcessorActiveRegion || hasNoProcessorSelection ||
      canFollowMovedRegion) {
    if (auto *audioModification = playbackRegion->getAudioModification()) {
      currentAudioSource = audioModification->getAudioSource();
      currentDocument = currentAudioSource ? currentAudioSource->getDocument()
                                           : currentDocument;
      currentPlaybackRegion = playbackRegion;
      currentRegionSequence = playbackRegion->getRegionSequence();
    }
  }

  if (canFollowMovedRegion)
    processor->setActiveAraRegion(playbackRegion);
  else if (processor != nullptr)
    processor->updateActiveAraRegionProperties(playbackRegion);
}

void PitchNetDocumentController::willDestroyPlaybackRegion(
    juce::ARAPlaybackRegion *playbackRegion) {
  deferredRegionUpdates.erase(std::remove(deferredRegionUpdates.begin(),
      deferredRegionUpdates.end(), playbackRegion), deferredRegionUpdates.end());
  if (playbackRegion == currentPlaybackRegion) {
    previewState.previewedRegion.store(nullptr);
    currentPlaybackRegion = nullptr;
  }
  if (auto *processor = getRegionCanvasProcessor())
    processor->forgetAraPlaybackRegion(playbackRegion);

  // Edit state belongs to the audio modification, and this key is shared by
  // every region referencing it, so dropping it here destroyed the Project and
  // undo history of every sibling - splitting a clip and then deleting one
  // slice lost the edits on the others. It is also wrong for a modification
  // that legitimately outlives its regions, such as an inactive track version.
  // Only willDestroyAudioModification() may erase modification-owned state.
}

// ---------------------------------------------------------------------------
// Host tempo map (#30)
// ---------------------------------------------------------------------------

void PitchNetDocumentController::doUpdateMusicalContextContent(
    juce::ARAMusicalContext *musicalContext,
    juce::ARAContentUpdateScopes scopeFlags) {
  juce::ignoreUnused(musicalContext);
  // Tempo and bar signatures are timeline content, the chord track harmonic.
  if (!scopeFlags.affectTimeline() && !scopeFlags.affectHarmonies())
    return;

  // Content updates arrive inside the host's editing cycle; read the map once
  // the graph is consistent again.
  if (hostEditing) {
    hostMusicalTimelineDirty = true;
    return;
  }
  refreshHostMusicalTimeline();
}

void PitchNetDocumentController::willDestroyMusicalContext(
    juce::ARAMusicalContext *musicalContext) {
  juce::ignoreUnused(musicalContext);
  // The context may still be the current one; re-resolve after the host has
  // finished removing it.
  hostMusicalTimelineDirty = true;
}

juce::ARAMusicalContext *
PitchNetDocumentController::findCurrentMusicalContext() const {
  if (currentPlaybackRegion != nullptr)
    if (auto *sequence = currentPlaybackRegion->getRegionSequence())
      if (auto *context = sequence->getMusicalContext())
        return context;

  if (currentRegionSequence != nullptr)
    if (auto *context = currentRegionSequence->getMusicalContext())
      return context;

  if (currentDocument != nullptr) {
    const auto &contexts = currentDocument->getMusicalContexts();
    if (!contexts.empty())
      return contexts.front();
  }

  return nullptr;
}

void PitchNetDocumentController::refreshHostMusicalTimeline() {
  hostMusicalTimelineDirty = false;

  std::optional<pitchnet::ara::MusicalTimeline> timeline;
  std::vector<polyphonic::ChordSpan> chords;
  auto *context = findCurrentMusicalContext();
  // A host tearing a document down destroys its musical context inside its
  // last edit block, so this can run after the context is gone from the
  // document while a region or sequence still points at it. Only read host
  // content from a context the document still holds, and never from an empty
  // document.
  if (context != nullptr) {
    const auto *document = currentDocument;
    bool held = false;
    if (document != nullptr && !document->getAudioSources().empty())
      for (auto *candidate : document->getMusicalContexts())
        held = held || candidate == context;
    if (!held)
      context = nullptr;
  }
  if (context != nullptr) {
    const ARA::PlugIn::HostContentReader<ARA::kARAContentTypeTempoEntries>
        tempoReader(context);
    if (tempoReader && tempoReader.getEventCount() >= 2) {
      std::vector<pitchnet::ara::TempoMapEntry> tempoEntries;
      tempoEntries.reserve(static_cast<size_t>(tempoReader.getEventCount()));
      for (ARA::ARAInt32 i = 0; i < tempoReader.getEventCount(); ++i)
        if (const auto *entry = tempoReader.getDataPtrForEvent(i))
          tempoEntries.push_back({entry->timePosition, entry->quarterPosition});

      std::vector<pitchnet::ara::BarSignatureEntry> barSignatures;
      const ARA::PlugIn::HostContentReader<ARA::kARAContentTypeBarSignatures>
          barReader(context);
      if (barReader) {
        barSignatures.reserve(static_cast<size_t>(barReader.getEventCount()));
        for (ARA::ARAInt32 i = 0; i < barReader.getEventCount(); ++i)
          if (const auto *entry = barReader.getDataPtrForEvent(i))
            barSignatures.push_back(
                {static_cast<int>(entry->numerator),
                 static_cast<int>(entry->denominator), entry->position});
      }

      // PitchNet's grid holds a single tempo, so use the one in effect where
      // the edited region starts.
      const double regionStart =
          currentPlaybackRegion != nullptr
              ? currentPlaybackRegion->getStartInPlaybackTime()
              : 0.0;
      timeline = pitchnet::ara::musicalTimelineAt(tempoEntries, barSignatures,
                                                  regionStart);

      // The host's chord track (Studio One, for example), placed on its
      // tempo map. A host that has none gives no reader or no events; the
      // plug-in then shows no chord track.
      const ARA::PlugIn::HostContentReader<ARA::kARAContentTypeSheetChords>
          chordReader(context);
      if (chordReader && chordReader.getEventCount() > 0) {
        std::vector<pitchnet::ara::SheetChordEntry> sheet;
        sheet.reserve(static_cast<size_t>(chordReader.getEventCount()));
        for (ARA::ARAInt32 i = 0; i < chordReader.getEventCount(); ++i)
          if (const auto *entry = chordReader.getDataPtrForEvent(i)) {
            pitchnet::ara::SheetChordEntry chord;
            chord.quarterPosition = entry->position;
            chord.root = static_cast<int>(entry->root);
            chord.bass = static_cast<int>(entry->bass);
            for (size_t k = 0; k < chord.intervals.size(); ++k)
              chord.intervals[k] = static_cast<std::uint8_t>(entry->intervals[k]);
            if (entry->name != nullptr)
              chord.name = entry->name;
            sheet.push_back(std::move(chord));
          }
        chords = pitchnet::ara::sheetChordSpans(tempoEntries, sheet);
      }
    }
  }

  const bool chordsChanged = chords != hostChords;
  hostChords = std::move(chords);

  const bool changed =
      timeline.has_value() != hostMusicalTimeline.has_value() ||
      (timeline && (std::abs(timeline->bpm - hostMusicalTimeline->bpm) > 1.0e-6 ||
                    timeline->numerator != hostMusicalTimeline->numerator ||
                    timeline->denominator != hostMusicalTimeline->denominator ||
                    timeline->hasBarSignature !=
                        hostMusicalTimeline->hasBarSignature));
  hostMusicalTimeline = timeline;

  ARA_DIAG("tempoMap " +
           (timeline ? juce::String(timeline->bpm, 3) + " bpm " +
                           juce::String(timeline->numerator) + "/" +
                           juce::String(timeline->denominator)
                     : juce::String("unavailable")));

  ARA_DIAG("sheetChords " + juce::String(static_cast<int>(hostChords.size())));

  if (changed)
    pushHostMusicalTimelineToEditor();
  if (chordsChanged)
    pushHostChordsToEditor();
}

void PitchNetDocumentController::pushHostChordsToEditor() {
  if (mainComponent != nullptr)
    mainComponent->updateHostChords(hostChords);
}

void PitchNetDocumentController::pushHostMusicalTimelineToEditor() {
  if (mainComponent == nullptr)
    return;

  if (hostMusicalTimeline)
    mainComponent->updateHostMusicalTimeline(
        true, hostMusicalTimeline->bpm, hostMusicalTimeline->numerator,
        hostMusicalTimeline->denominator, hostMusicalTimeline->hasBarSignature);
  else
    mainComponent->updateHostMusicalTimeline(false, 0.0, 0, 0, false);
}
// Takes MODIFICATION seconds, because that is the space the Project - and so
// the piano roll the user is selecting in - lives in. Previously it took
// playback seconds while its only caller passed modification seconds, so the
// two agreed only while a region sat at timeline zero. Move the event and
// auditioning a span before the region start found no region at all (silence),
// while a span after it played audio offset by the region's timeline position.
void PitchNetDocumentController::startPreviewRange(
    double previewStartInModificationSeconds,
    double previewEndInModificationSeconds) {
  if (!currentDocument)
    return;

  // No time-stretching is supported, so a region's modification span and its
  // playback span have the same length.
  const auto regionSpanInModification = [](const juce::ARAPlaybackRegion *r) {
    const double start = r->getStartInAudioModificationTime();
    return std::pair<double, double>{
        start, start + (r->getEndInPlaybackTime() - r->getStartInPlaybackTime())};
  };

  const auto coversRequestedSpan = [&](const juce::ARAPlaybackRegion *r) {
    if (r == nullptr)
      return false;
    if (currentRegionSequence && r->getRegionSequence() != currentRegionSequence)
      return false;
    const auto [startInMod, endInMod] = regionSpanInModification(r);
    return previewEndInModificationSeconds > startInMod &&
           previewStartInModificationSeconds < endInMod;
  };

  // Prefer the region the user actually selected in the host. Splitting an
  // event produces several playback regions aliasing ONE audio modification,
  // so they all share a persistent ID and cannot be told apart by key - but the
  // host reports the selection through ARAViewSelection, and the editor stores
  // the resolved region here. Without this the search below simply takes the
  // first region that happens to overlap, which for duplicates means auditioning
  // through whichever copy the document enumerates first rather than the one
  // being edited.
  juce::ARAPlaybackRegion *previewRegion = nullptr;
  if (auto *selected = getCurrentPlaybackRegion(); coversRequestedSpan(selected))
    previewRegion = selected;

  // Nothing selected, or the selection does not cover the requested span: fall
  // back to whichever region overlaps it.
  if (previewRegion == nullptr) {
    for (auto *source : currentDocument->getAudioSources<juce::ARAAudioSource>()) {
      if (!source)
        continue;
      for (auto *modification : source->getAudioModifications()) {
        if (!modification)
          continue;
        for (auto *region : modification->getPlaybackRegions()) {
          if (!region ||
              (currentRegionSequence &&
               region->getRegionSequence() != currentRegionSequence))
            continue;
          const auto [regionStartInMod, regionEndInMod] =
              regionSpanInModification(region);
          if (previewEndInModificationSeconds > regionStartInMod &&
              previewStartInModificationSeconds < regionEndInMod) {
            previewRegion = region;
            break;
          }
        }
        if (previewRegion)
          break;
      }
      if (previewRegion)
        break;
    }
  }

  if (!previewRegion)
    return;

  // Clamp in modification space, then convert to the playback time the render
  // path downstream expects.
  const auto [regionStartInMod, regionEndInMod] =
      regionSpanInModification(previewRegion);
  const double startInMod = juce::jlimit(regionStartInMod, regionEndInMod,
                                         previewStartInModificationSeconds);
  const double endInMod = juce::jlimit(regionStartInMod, regionEndInMod,
                                       previewEndInModificationSeconds);
  if (endInMod <= startInMod)
    return;

  const double modificationToPlayback =
      previewRegion->getStartInPlaybackTime() - regionStartInMod;
  previewState.previewStartTime.store(startInMod + modificationToPlayback);
  previewState.previewEndTime.store(endInMod + modificationToPlayback);
  previewState.previewClaimedRenderer.store(nullptr);
  previewState.previewedRegion.store(previewRegion);
  // Last, so a render thread that observes the bump also sees the new range.
  previewState.previewGeneration.fetch_add(1, std::memory_order_release);

  // Model thread. A host may preview a region it never assigned to an editor
  // renderer, in which case no assignment callback fires and the renderer has
  // no reader for it. Ask for one now; the renderer does the thread bridging.
  for (auto *renderer :
       getDocumentController()->getEditorRenderers<PitchNetEditorRenderer>())
    if (renderer != nullptr)
      renderer->requestReaderConfiguration();
}

void PitchNetDocumentController::startPreviewAudio(
    const juce::AudioBuffer<float> &buffer, double sampleRate, bool loop) {
  if (buffer.getNumSamples() <= 0)
    return;
  const double sourceRate = sampleRate > 0.0 ? sampleRate : 44100.0;
  const double rendererRate = previewState.editorRendererSampleRate.load();
  auto preview = std::make_shared<juce::AudioBuffer<float>>(
      resampleAuditionBuffer(buffer, sourceRate,
                             rendererRate > 0.0 ? rendererRate : sourceRate));
  if (preview->getNumSamples() <= 0 || preview->getNumChannels() <= 0)
    return;
  previewState.auditionLoop.store(loop);
  std::atomic_store(&previewState.auditionBuffer, std::move(preview));
  // startPreviewRange() has already selected a region and caused the host's
  // normal preview signal flow to run. Keep that selection intact while the
  // editor renderer substitutes this temporary resampled audition buffer.
  // Do not release the selected renderer for each drag update: another ARA
  // renderer may claim it and leave this editor's output silent.
  if (!previewState.auditionActive.exchange(true))
    previewState.previewClaimedRenderer.store(nullptr);
}

void PitchNetDocumentController::stopPreview() {
  previewState.auditionActive.store(false);
  std::atomic_store(&previewState.auditionBuffer,
                    std::shared_ptr<juce::AudioBuffer<float>>{});
  previewState.previewStartTime.store(0.0);
  previewState.previewEndTime.store(0.0);
  previewState.previewedRegion.store(nullptr);
  previewState.previewClaimedRenderer.store(nullptr);
}

juce::ARAPlaybackRenderer *
PitchNetDocumentController::doCreatePlaybackRenderer() noexcept {
  ensureHeadlessPlaybackBinding();
  return new PitchNetPlaybackRenderer(
      ARADocumentControllerSpecialisation::getDocumentController());
}

juce::ARAEditorRenderer *PitchNetDocumentController::doCreateEditorRenderer() {
  return new PitchNetEditorRenderer(
      ARADocumentControllerSpecialisation::getDocumentController());
}

juce::ARAPlaybackRegion *PitchNetDocumentController::doCreatePlaybackRegion(
    juce::ARAAudioModification *modification,
    ARA::ARAPlaybackRegionHostRef hostRef) {
  return new PitchNetPlaybackRegion(modification, hostRef);
}

namespace {

// Serves one list of notes to the host in ARAContentNote form.
class PitchNetNoteReader final : public ARA::PlugIn::ContentReader {
public:
  PitchNetNoteReader(const std::vector<pitchnet::ara::HostNote> &hostNotes,
                     const ARA::ARAContentTimeRange *range) {
    for (const auto &n : hostNotes) {
      if (range != nullptr &&
          (n.startPosition + n.noteDuration <= range->start ||
           n.startPosition >= range->start + range->duration))
        continue;
      ARA::ARAContentNote note{};
      note.frequency = static_cast<float>(n.frequency);
      note.pitchNumber = static_cast<ARA::ARAPitchNumber>(n.pitchNumber);
      note.volume = n.volume;
      note.startPosition = n.startPosition;
      note.attackDuration = n.attackDuration;
      note.noteDuration = n.noteDuration;
      note.signalDuration = n.signalDuration;
      notes.push_back(note);
    }
  }

  ARA::ARAInt32 getEventCount() noexcept override {
    return static_cast<ARA::ARAInt32>(notes.size());
  }
  const void *getDataForEvent(ARA::ARAInt32 eventIndex) noexcept override {
    return eventIndex >= 0 && static_cast<size_t>(eventIndex) < notes.size()
               ? &notes[static_cast<size_t>(eventIndex)]
               : nullptr;
  }

private:
  std::vector<ARA::ARAContentNote> notes;
};

const PitchNetAudioModification *
pitchNetModificationOf(const ARA::PlugIn::AudioModification *modification) {
  return dynamic_cast<const PitchNetAudioModification *>(modification);
}

} // namespace

bool PitchNetDocumentController::doIsAudioModificationContentAvailable(
    const ARA::PlugIn::AudioModification *audioModification,
    ARA::ARAContentType type) noexcept {
  if (type != ARA::kARAContentTypeNotes)
    return false;
  const auto *modification = pitchNetModificationOf(audioModification);
  return modification != nullptr && !modification->copyPublishedNotes().empty();
}

ARA::ARAContentGrade PitchNetDocumentController::doGetAudioModificationContentGrade(
    const ARA::PlugIn::AudioModification *, ARA::ARAContentType) noexcept {
  return ARA::kARAContentGradeAdjusted;
}

ARA::PlugIn::ContentReader *
PitchNetDocumentController::doCreateAudioModificationContentReader(
    ARA::PlugIn::AudioModification *audioModification, ARA::ARAContentType type,
    const ARA::ARAContentTimeRange *range) noexcept {
  const auto *modification = pitchNetModificationOf(audioModification);
  if (type != ARA::kARAContentTypeNotes || modification == nullptr)
    return nullptr;
  return new PitchNetNoteReader(
      pitchnet::ara::forModification(modification->copyPublishedNotes()), range);
}

bool PitchNetDocumentController::doIsPlaybackRegionContentAvailable(
    const ARA::PlugIn::PlaybackRegion *playbackRegion,
    ARA::ARAContentType type) noexcept {
  return playbackRegion != nullptr &&
         doIsAudioModificationContentAvailable(
             playbackRegion->getAudioModification(), type);
}

ARA::ARAContentGrade PitchNetDocumentController::doGetPlaybackRegionContentGrade(
    const ARA::PlugIn::PlaybackRegion *, ARA::ARAContentType) noexcept {
  return ARA::kARAContentGradeAdjusted;
}

ARA::PlugIn::ContentReader *
PitchNetDocumentController::doCreatePlaybackRegionContentReader(
    ARA::PlugIn::PlaybackRegion *playbackRegion, ARA::ARAContentType type,
    const ARA::ARAContentTimeRange *range) noexcept {
  if (type != ARA::kARAContentTypeNotes || playbackRegion == nullptr)
    return nullptr;
  const auto *modification =
      pitchNetModificationOf(playbackRegion->getAudioModification());
  if (modification == nullptr)
    return nullptr;
  const pitchnet::ara::RegionWindow window{
      playbackRegion->getStartInAudioModificationTime(),
      playbackRegion->getDurationInAudioModificationTime(),
      playbackRegion->getStartInPlaybackTime(),
      playbackRegion->getDurationInPlaybackTime()};
  return new PitchNetNoteReader(
      pitchnet::ara::forRegion(modification->copyPublishedNotes(), window),
      range);
}

juce::ARAAudioModification *PitchNetDocumentController::doCreateAudioModification(
    juce::ARAAudioSource *audioSource,
    ARA::ARAAudioModificationHostRef hostRef,
    const juce::ARAAudioModification *optionalModificationToClone) {
  if (optionalModificationToClone != nullptr)
    for (auto *region : optionalModificationToClone
                            ->getPlaybackRegions<juce::ARAPlaybackRegion>())
      if (region != nullptr)
        snapshotRegionState(*region);

  auto *created = new PitchNetAudioModification(audioSource, hostRef,
                                               optionalModificationToClone);
  ARA_DIAG("createMod mod=" + ARA_DIAG_PTR(created) +
           " src=" + ARA_DIAG_PTR(audioSource) + " clonedFrom=" +
           (optionalModificationToClone
                ? ARA_DIAG_PTR(optionalModificationToClone) + " cloneSrcId=" +
                      juce::String(
                          optionalModificationToClone->getPersistentID())
                : juce::String("none")) +
           " idAtCreate=" + juce::String(created->getPersistentID()));
  return created;
}

bool PitchNetDocumentController::doRestoreObjectsFromStream(
    juce::ARAInputStream &input,
    const juce::ARARestoreObjectsFilter *filter) noexcept {
  auto dataSize = input.readInt64();
  if (dataSize == kPitchNetAraModificationArchiveMagic) {
    const auto version = input.readInt();
    if (version < 3 || version > kPitchNetAraModificationArchiveVersion)
      return !input.failed();

    // See the version constant: pre-v4 payloads are timeline-anchored and
    // cannot be mapped into the modification-time model, so they are consumed
    // and dropped rather than restored.
    const bool payloadIsUsable =
        version >= kPitchNetAraFirstModificationTimeArchiveVersion;

    auto restoreProjectArchive = [this](const juce::MemoryBlock &data) {
      if (data.getSize() == 0)
        return;

      restoreProjectStateToDocument(data.getData(), data.getSize());

      if (restoreProjectStateCallback)
        restoreProjectStateCallback(data.getData(), data.getSize());
      else if (mainComponent) {
        juce::String jsonString(
            juce::CharPointer_UTF8(static_cast<const char *>(data.getData())),
            data.getSize());
        mainComponent->restoreProjectJson(jsonString);
      } else {
        pendingRestoredProjectData = data;
      }
    };

    const auto documentArchiveSize = input.readInt64();
    if (documentArchiveSize < 0 ||
        documentArchiveSize > std::numeric_limits<int>::max())
      return false;

    juce::MemoryBlock documentData(static_cast<size_t>(documentArchiveSize));
    if (documentArchiveSize > 0 &&
        input.read(documentData.getData(),
                   static_cast<int>(documentArchiveSize)) !=
            documentArchiveSize)
      return false;

    if (payloadIsUsable)
      restoreProjectArchive(documentData);

    const auto numAudioModifications = input.readInt64();
    for (juce::int64 i = 0; i < numAudioModifications; ++i) {
      const auto persistentID = input.readString();

      // Match the modification first so per-region audio (which has no size
      // prefix) can be read or skipped inline, keeping the stream aligned.
      auto *audioModification =
          filter ? filter->getAudioModificationToRestoreStateWithID<
                       juce::ARAAudioModification>(
                       persistentID.getCharPointer())
                 : nullptr;
      auto *pitchModification =
          dynamic_cast<PitchNetAudioModification *>(audioModification);

      ARA_DIAG("restoreMod archivedId=" + persistentID +
               " matched=" + juce::String(audioModification != nullptr ? 1 : 0) +
               " version=" + juce::String(version) +
               " payloadUsable=" + juce::String(payloadIsUsable ? 1 : 0));

      // Per region: a project JSON and, optionally, rendered processed audio.
      // Read in stream order; restore when the region is matched, otherwise
      // consume the bytes so the stream stays aligned.
      const int numRegions = input.readInt();
      for (int r = 0; r < numRegions; ++r) {
        const int regionIndex = input.readInt();
        const auto jsonSize = input.readInt64();
        if (jsonSize < 0 || jsonSize > std::numeric_limits<int>::max())
          return false;
        juce::MemoryBlock json(static_cast<size_t>(jsonSize));
        if (jsonSize > 0 &&
            input.read(json.getData(), static_cast<int>(jsonSize)) != jsonSize)
          return false;
        const int hasAudio = input.readInt();

        // Legacy archives carry one entry per region index; live identity is
        // the modification, so every entry restores into the same slot.
        juce::ignoreUnused(regionIndex);
        // The archived persistent ID has now done its only job - asking the
        // host's filter which live modification this payload belongs to. From
        // here on identity is the live object, so restored state is filed
        // under its live key. Filing under the archived string is what broke:
        // REAPER reports one form at restore and another moments later.
        const auto liveKey = audioModification != nullptr
                                 ? pitchnetModificationKey(*audioModification)
                                 : juce::String();

        ARA_DIAG("restoreEntry archivedId=" + persistentID +
                 " regionIndex=" + juce::String(regionIndex) + " liveKey=" +
                 (liveKey.isEmpty() ? juce::String("none") : liveKey) +
                 " jsonBytes=" + juce::String((int)json.getSize()) +
                 " hasAudio=" + juce::String(hasAudio));
        if (payloadIsUsable && liveKey.isNotEmpty())
          restoreAraRegionProjectOrPend(liveKey, json.getData(),
                                        json.getSize());
        if (payloadIsUsable && pitchModification != nullptr &&
            json.getSize() > 0)
          pitchModification->setProjectArchive(json.getData(), json.getSize());

        if (hasAudio == 2) {
          if (!PitchNetAudioModification::readPackedAudioFromStream(
                  input, payloadIsUsable ? pitchModification : nullptr))
            return false;
        } else if (hasAudio != 0) {
          if (payloadIsUsable && pitchModification != nullptr) {
            if (!pitchModification->readProcessedAudioFromStream(input))
              return false;
          } else if (!PitchNetAudioModification::skipProcessedAudioFromStream(
                         input)) {
            return false;
          }
        }
      }

      if (!audioModification)
        continue;

      audioModification->notifyContentChanged(
          juce::ARAContentUpdateScopes::samplesAreAffected(), false);
      for (auto *region : audioModification->getPlaybackRegions())
        if (region)
          region->notifyContentChanged(
              juce::ARAContentUpdateScopes::samplesAreAffected(), false);
    }

    return !input.failed();
  }

  if (dataSize <= 0)
    return true;

  juce::MemoryBlock data;
  data.setSize(static_cast<size_t>(dataSize));
  input.read(data.getData(), static_cast<int>(dataSize));

  restoreProjectStateToDocument(data.getData(), data.getSize());

  if (restoreProjectStateCallback)
    restoreProjectStateCallback(data.getData(), data.getSize());
  else if (mainComponent) {
    juce::String jsonString(
        juce::CharPointer_UTF8(static_cast<const char *>(data.getData())),
        data.getSize());
    mainComponent->restoreProjectJson(jsonString);
  }
  else
    pendingRestoredProjectData = data;

  return !input.failed();
}

bool PitchNetDocumentController::doStoreObjectsToStream(
    juce::ARAOutputStream &output,
    const juce::ARAStoreObjectsFilter *filter) noexcept {
  juce::MemoryBlock archiveData;
  if (serializeProjectStateCallback)
    serializeProjectStateCallback(archiveData);
  else
    serializeDocumentProjectState(archiveData);

  if (archiveData.getSize() == 0)
    serializeDocumentProjectState(archiveData);

  if (archiveData.getSize() == 0 && mainComponent) {
    auto jsonString = mainComponent->serializeProjectJson();
    archiveData.append(jsonString.toRawUTF8(),
                       jsonString.getNumBytesAsUTF8());
  }

  if (filter) {
    const auto &audioModificationsToPersist =
        filter->getAudioModificationsToStore<juce::ARAAudioModification>();

    if (!audioModificationsToPersist.empty()) {
      if (!output.writeInt64(kPitchNetAraModificationArchiveMagic))
        return false;
      if (!output.writeInt(kPitchNetAraModificationArchiveVersion))
        return false;
      if (!output.writeInt64(static_cast<juce::int64>(archiveData.getSize())))
        return false;
      if (archiveData.getSize() > 0 &&
          !output.write(archiveData.getData(), archiveData.getSize()))
        return false;
      if (!output.writeInt64(
              static_cast<juce::int64>(audioModificationsToPersist.size())))
        return false;

      for (auto *audioModification : audioModificationsToPersist) {
        if (!audioModification)
          continue;

        // Two values, deliberately kept visibly separate. The archived ID is
        // the reconnection token and is written here and used nowhere else;
        // the live key below resolves state in memory and is never written.
        // Conflating them is the defect this change removes, and getting it
        // the wrong way round is silent - saving would write empty archives
        // while every diagnostic still reported success.
        const auto archivedModificationID =
            juce::String(audioModification->getPersistentID());
        const auto liveKey = pitchnetModificationKey(*audioModification);

        if (!output.writeString(archivedModificationID))
          return false;

        // One entry per audio modification. Identity is the modification, not
        // the playback region: every region referencing it is a window onto the
        // same edit layer, so a clip split into ten slices writes one payload
        // instead of ten copies of it. Archives written before this carry one
        // entry per region index; restore still reads them and collapses every
        // entry into this same slot.
        const auto *pitchModification =
            dynamic_cast<const PitchNetAudioModification *>(audioModification);
        struct RegionEntry {
          int index;
          juce::MemoryBlock json;
        };
        std::vector<RegionEntry> regionEntries;

        auto *processor = getRegionCanvasProcessor();
        juce::MemoryBlock json;

        // The processor owns the live Project, so prefer serialising it at the
        // instant the host asks us to save; the modification's cache can lag an
        // edit or an asynchronous resynthesis callback. Neither lookup needs a
        // live playback region, so an inactive track version whose regions the
        // host has removed still persists its edits here rather than needing a
        // separate branch.
        bool hasProject = processor != nullptr && liveKey.isNotEmpty() &&
                          processor->serializeAraRegionProject(liveKey, json);
        if (!hasProject && pitchModification != nullptr)
          hasProject = pitchModification->copyProjectArchive(json);

        ARA_DIAG("store mod=" + ARA_DIAG_PTR(pitchModification) +
                 " liveKey=" + liveKey +
                 " archivedId=" + archivedModificationID + " regions=" +
                 juce::String((int)audioModification
                                  ->getPlaybackRegions<juce::ARAPlaybackRegion>()
                                  .size()) +
                 " hasProject=" + juce::String(hasProject ? 1 : 0) +
                 " bytes=" + juce::String((int)json.getSize()));

        if (hasProject && json.getSize() > 0) {
          if (pitchModification != nullptr)
            pitchModification->setProjectArchive(json.getData(),
                                                 json.getSize());
          regionEntries.push_back({0, std::move(json)});
        }

        if (!output.writeInt(static_cast<int>(regionEntries.size())))
          return false;
        for (const auto &entry : regionEntries) {
          if (!output.writeInt(entry.index))
            return false;
          if (!output.writeInt64(static_cast<juce::int64>(entry.json.getSize())))
            return false;
          if (entry.json.getSize() > 0 &&
              !output.write(entry.json.getData(), entry.json.getSize()))
            return false;

          // No key to disagree about: the predicate and the writer read the
          // one slot this modification owns, so a "yes" here is always
          // writable. If they could disagree, the failed write would abort the
          // whole archive.
          const bool hasAudio = pitchModification != nullptr &&
                                pitchModification->hasProcessedAudio();
          if (hasAudio) {
            juce::MemoryOutputStream packedAudio;
            if (pitchModification->writePackedAudioToStream(packedAudio)) {
              if (!output.writeInt(2) ||
                  !output.write(packedAudio.getData(),
                                packedAudio.getDataSize()))
                return false;
              continue;
            }
          }
          if (!output.writeInt(hasAudio ? 1 : 0))
            return false;
          if (hasAudio && !pitchModification->writeProcessedAudioToStream(output))
            return false;
        }
      }
      return true;
    }
  }

  output.writeInt64(static_cast<juce::int64>(archiveData.getSize()));
  return output.write(archiveData.getData(), archiveData.getSize());
}

#endif // JucePlugin_Enable_ARA

#include "TimingHandler.h"

#include "../../PianoRollComponent.h"
#include "../../../Audio/BreathSibilanceDetector.h"
#include "../../../Utils/Constants.h"
#include "../../../Utils/TimingRegionUtils.h"
#include "../../../Utils/UI/Theme.h"

#include <algorithm>
#include <cmath>
#include <limits>

TimingHandler::TimingHandler(PianoRollComponent& owner)
    : InteractionHandler(owner) {}

std::vector<TimingHandler::Boundary> TimingHandler::buildBoundaries() const
{
  std::vector<Note*> notes;
  if (!owner_.project)
    return {};

  for (auto& note : owner_.project->getNotes())
    if (!note.isRest())
      notes.push_back(&note);
  std::sort(notes.begin(), notes.end(), [](const Note* a, const Note* b)
  {
    return a->getStartFrame() < b->getStartFrame();
  });

  std::vector<Boundary> result;
  auto addEdge = [&](float frame, Note* left, Note* right)
  {
    auto existing = std::find_if(result.begin(), result.end(),
                                 [frame](const Boundary& b)
                                 { return std::abs(b.frame - frame) < 0.001f; });
    if (existing == result.end())
    {
      result.push_back({frame, left, right, nullptr, 0.0f, 0.0f});
      return;
    }
    if (left)
      existing->left = left;
    if (right)
      existing->right = right;
  };

  for (auto* note : notes)
  {
    addEdge(note->getVisualStartFrame(), nullptr, note);
    addEdge(note->getVisualEndFrame(), note, nullptr);
  }

  for (auto& boundary : result)
  {
    std::vector<Note*> drawnNotes;
    if (boundary.left)
      drawnNotes.push_back(boundary.left);
    if (boundary.right)
      drawnNotes.push_back(boundary.right);

    if (!boundary.left && boundary.right)
    {
      for (auto* note : notes)
        if (note->getVisualEndFrame() < boundary.frame &&
            (!boundary.restCompanion ||
             note->getVisualEndFrame() >
                 boundary.restCompanion->getVisualEndFrame()))
          boundary.restCompanion = note;
    }
    else if (boundary.left && !boundary.right)
    {
      for (auto* note : notes)
        if (note->getVisualStartFrame() > boundary.frame &&
            (!boundary.restCompanion ||
             note->getVisualStartFrame() <
                 boundary.restCompanion->getVisualStartFrame()))
          boundary.restCompanion = note;
    }

    float top = std::numeric_limits<float>::max();
    float bottom = std::numeric_limits<float>::lowest();
    for (auto* note : drawnNotes)
    {
      const float y = owner_.midiToY(note->getAdjustedMidiNote());
      top = std::min(top, y);
      bottom = std::max(bottom, y + owner_.pixelsPerSemitone);
    }
    boundary.top = top;
    boundary.bottom = bottom;
  }

  std::sort(result.begin(), result.end(), [](const Boundary& a,
                                             const Boundary& b)
  { return a.frame < b.frame; });
  return result;
}

int TimingHandler::findBoundary(float worldX, float,
                                const std::vector<Boundary>& boundaries) const
{
  constexpr float hitPadding = 6.0f;
  int best = -1;
  float bestDistance = hitPadding + 1.0f;
  for (size_t i = 0; i < boundaries.size(); ++i)
  {
    const auto& boundary = boundaries[i];
    const float x = static_cast<float>(framesToSeconds(boundary.frame) *
                                       owner_.pixelsPerSecond);
    const float distance = std::abs(worldX - x);
    if (distance <= hitPadding && distance < bestDistance)
    {
      best = static_cast<int>(i);
      bestDistance = distance;
    }
  }
  return best;
}

std::vector<Note*> TimingHandler::collectAffectedNotes(
    const Boundary& boundary) const
{
  std::vector<Note*> notes;
  for (auto* note : {boundary.left, boundary.right, boundary.restCompanion})
    if (note && std::find(notes.begin(), notes.end(), note) == notes.end())
      notes.push_back(note);
  return notes;
}

std::vector<Note*> TimingHandler::collectAffectedNotes(
    const std::vector<Boundary>& boundaries) const
{
  std::vector<Note*> notes;
  for (const auto& boundary : boundaries)
    for (auto* note : collectAffectedNotes(boundary))
      if (std::find(notes.begin(), notes.end(), note) == notes.end())
        notes.push_back(note);
  return notes;
}

std::vector<NoteTimingState> TimingHandler::captureAffected(
    const std::vector<Boundary>& boundaries) const
{
  std::vector<NoteTimingState> states;
  for (auto* note : collectAffectedNotes(boundaries))
    states.push_back(NoteTimingState::capture(*note));
  return states;
}

std::pair<float, float> TimingHandler::getGroupDeltaRange(
    const std::vector<Boundary>& boundaries) const
{
  if (!owner_.project || boundaries.empty())
    return {0.0f, 0.0f};

  const auto movesStart = [&](const Note* note)
  {
    return std::any_of(boundaries.begin(), boundaries.end(),
                       [note](const Boundary& boundary)
                       { return boundary.right == note; });
  };
  const auto movesEnd = [&](const Note* note)
  {
    return std::any_of(boundaries.begin(), boundaries.end(),
                       [note](const Boundary& boundary)
                       { return boundary.left == note; });
  };

  const float frameCount = static_cast<float>(
      owner_.project->getAudioData().getNumFrames());
  float minimum = std::numeric_limits<float>::lowest();
  float maximum = std::numeric_limits<float>::max();

  for (const auto& boundary : boundaries)
  {
    minimum = std::max(minimum, -boundary.frame);
    maximum = std::min(maximum, frameCount - boundary.frame);

    if (boundary.left && !movesStart(boundary.left))
      minimum = std::max(
          minimum,
          boundary.left->getVisualStartFrame() + 1.0f - boundary.frame);
    if (boundary.right && !movesEnd(boundary.right))
      maximum = std::min(
          maximum,
          boundary.right->getVisualEndFrame() - 1.0f - boundary.frame);

    // A boundary next to a rest may approach the neighboring region/note, but
    // never cross it or remove the required one-frame rest. If both sides are
    // selected, their shared translation preserves the rest length.
    if (!boundary.left && boundary.restCompanion &&
        !movesEnd(boundary.restCompanion))
      minimum = std::max(
          minimum,
          boundary.restCompanion->getVisualEndFrame() + 1.0f -
              boundary.frame);
    if (!boundary.right && boundary.restCompanion &&
        !movesStart(boundary.restCompanion))
      maximum = std::min(
          maximum,
          boundary.restCompanion->getVisualStartFrame() - 1.0f -
              boundary.frame);

    // The unpitched audio attached to a region's first/last note moves without
    // changing length. Constraints between two selected regions cancel out;
    // only the project edge or an unselected neighboring region limits them.
    if (boundary.right &&
        timingRegions::isFirstNote(*owner_.project, *boundary.right))
    {
      const auto region =
          timingRegions::getSourceRegion(*owner_.project, *boundary.right);
      const float leadLength = static_cast<float>(
          boundary.right->getSrcStartFrame() - region.start);
      float earliestRegionStart = 0.0f;
      if (region.index > 0)
      {
        const auto previousRegion =
            timingRegions::regionAt(*owner_.project, region.index - 1);
        const auto* previousLast =
            timingRegions::lastNote(*owner_.project, previousRegion);
        if (!previousLast || !movesEnd(previousLast))
          earliestRegionStart =
              timingRegions::visualEnd(*owner_.project, previousRegion) +
              1.0f;
      }
      minimum = std::max(
          minimum,
          earliestRegionStart + leadLength - boundary.frame);
    }

    if (boundary.left &&
        timingRegions::isLastNote(*owner_.project, *boundary.left))
    {
      const auto region =
          timingRegions::getSourceRegion(*owner_.project, *boundary.left);
      const float tailLength = static_cast<float>(
          region.end - boundary.left->getSrcEndFrame());
      float latestRegionEnd = frameCount;
      if (region.index + 1 < timingRegions::regionCount(*owner_.project))
      {
        const auto nextRegion =
            timingRegions::regionAt(*owner_.project, region.index + 1);
        const auto* nextFirst =
            timingRegions::firstNote(*owner_.project, nextRegion);
        if (!nextFirst || !movesStart(nextFirst))
          latestRegionEnd =
              timingRegions::visualStart(*owner_.project, nextRegion) -
              1.0f;
      }
      maximum = std::min(
          maximum,
          latestRegionEnd - tailLength - boundary.frame);
    }
  }

  return minimum <= maximum ? std::pair<float, float>{minimum, maximum}
                            : std::pair<float, float>{0.0f, 0.0f};
}

void TimingHandler::applyPreviewDelta(float delta)
{
  previewDelta = std::clamp(delta, minimumDelta, maximumDelta);
  for (const auto& boundary : dragBoundaries)
  {
    const float frame = boundary.frame + previewDelta;
    if (boundary.left)
      boundary.left->setTimingPreviewEndFrame(frame);
    if (boundary.right)
      boundary.right->setTimingPreviewStartFrame(frame);
  }
  owner_.repaint();
}

void TimingHandler::clearAffectedPreviews()
{
  for (auto* note : collectAffectedNotes(dragBoundaries))
    note->clearTimingPreview();
}

TimingHandler::BoundaryKey TimingHandler::keyFor(const Boundary& boundary)
{
  return {boundary.left, boundary.right};
}

bool TimingHandler::keysMatch(const BoundaryKey& a, const BoundaryKey& b)
{
  return a.left == b.left && a.right == b.right;
}

bool TimingHandler::isSelected(const Boundary& boundary) const
{
  const auto key = keyFor(boundary);
  return std::any_of(selectedBoundaries.begin(), selectedBoundaries.end(),
                     [&](const BoundaryKey& selected)
                     { return keysMatch(selected, key); });
}

void TimingHandler::addSelected(const Boundary& boundary)
{
  if (!isSelected(boundary))
    selectedBoundaries.push_back(keyFor(boundary));
}

void TimingHandler::removeSelected(const Boundary& boundary)
{
  const auto key = keyFor(boundary);
  selectedBoundaries.erase(
      std::remove_if(selectedBoundaries.begin(), selectedBoundaries.end(),
                     [&](const BoundaryKey& selected)
                     { return keysMatch(selected, key); }),
      selectedBoundaries.end());
}

std::vector<TimingHandler::Boundary> TimingHandler::resolveSelection(
    const std::vector<Boundary>& boundaries) const
{
  std::vector<Boundary> result;
  for (const auto& boundary : boundaries)
    if (isSelected(boundary))
      result.push_back(boundary);
  return result;
}

void TimingHandler::updateMarqueeSelection(float worldX)
{
  selectionCurrentX = worldX;
  selectedBoundaries = selectionBaseline;
  const float left = std::min(selectionStartX, selectionCurrentX);
  const float right = std::max(selectionStartX, selectionCurrentX);
  for (const auto& boundary : buildBoundaries())
  {
    const float x = static_cast<float>(framesToSeconds(boundary.frame) *
                                       owner_.pixelsPerSecond);
    if (x >= left && x <= right)
      addSelected(boundary);
  }
  owner_.repaint();
}

bool TimingHandler::mouseDown(const juce::MouseEvent& e, float worldX,
                              float worldY)
{
  if (!owner_.isCanvasPoint(e))
    return false;

  const auto boundaries = buildBoundaries();
  const int index = findBoundary(worldX, worldY, boundaries);
  if (index < 0)
  {
    selecting = true;
    selectionStartX = selectionCurrentX = worldX;
    selectionBaseline = e.mods.isShiftDown()
                            ? selectedBoundaries
                            : std::vector<BoundaryKey>{};
    selectedBoundaries = selectionBaseline;
    owner_.repaint();
    return true;
  }

  activeBoundary = boundaries[static_cast<size_t>(index)];
  if (e.mods.isShiftDown() && isSelected(activeBoundary))
  {
    removeSelected(activeBoundary);
    owner_.repaint();
    return true;
  }

  if (!e.mods.isShiftDown() && !isSelected(activeBoundary))
    selectedBoundaries.clear();
  addSelected(activeBoundary);
  dragBoundaries = resolveSelection(boundaries);
  before = captureAffected(dragBoundaries);
  const auto deltaRange = getGroupDeltaRange(dragBoundaries);
  minimumDelta = deltaRange.first;
  maximumDelta = deltaRange.second;
  previewDelta = 0.0f;
  dragging = true;
  owner_.repaint();
  return true;
}

int TimingHandler::vowelLeadSourceFrames(const Note& note) const
{
  if (!owner_.project)
    return 0;
  const auto& audio = owner_.project->getAudioData();
  const auto& voiced = audio.voicedMask;
  const auto& labels = audio.breathSibilance;
  const int start = note.getSrcStartFrame();
  const int end = note.getSrcEndFrame();
  // A consonant longer than this is not a lead-in (a held "s", a note that
  // is mostly noise): such a note snaps by its start.
  const int longest = std::min(
      end - start - 1,
      static_cast<int>(std::lround(0.3 * SAMPLE_RATE / HOP_SIZE)));
  const auto isVowel = [&](int frame)
  {
    return frame >= 0 && frame < static_cast<int>(voiced.size()) &&
           voiced[static_cast<size_t>(frame)] &&
           !breathsibilance::isNoise(breathsibilance::labelAt(labels, frame));
  };
  for (int frame = start; frame <= start + longest; ++frame)
    // Two vowel frames in a row, so a voicing blip in the consonant does not count.
    if (isVowel(frame) && isVowel(frame + 1))
      return frame - start;
  return 0;
}

float TimingHandler::snapBoundaryFrame(float rawFrame,
                                       const juce::ModifierKeys& mods) const
{
  const auto toSeconds = [](double frame)
  { return frame * HOP_SIZE / static_cast<double>(SAMPLE_RATE); };
  const auto toFrames = [](double seconds)
  { return seconds * SAMPLE_RATE / static_cast<double>(HOP_SIZE); };
  const auto snapFrame = [&](double frame)
  { return toFrames(owner_.snapDragTime(toSeconds(frame), mods)); };

  if (!owner_.shouldSnapTimeDrag(mods))
    return static_cast<float>(rawFrame);

  const Note* note = activeBoundary.right;
  const int lead = note ? vowelLeadSourceFrames(*note) : 0;
  const double sourceLength = note ? note->getSrcDurationFrames() : 0.0;
  if (!note || lead <= 0 || sourceLength <= 0.0)
    return static_cast<float>(snapFrame(rawFrame));

  // The note plays its source evenly over its length, so the consonant takes
  // the same share k of it wherever its start is moved.
  const double k = lead / sourceLength;
  const double end = note->getEndFrame();
  const bool endMoves = std::any_of(
      dragBoundaries.begin(), dragBoundaries.end(),
      [note](const Boundary& boundary) { return boundary.left == note; });
  if (endMoves)
  {
    // The whole note moves (both its ends are selected): the consonant keeps
    // its length.
    const double leadFrames = k * (end - activeBoundary.frame);
    return static_cast<float>(snapFrame(rawFrame + leadFrames) - leadFrames);
  }
  // Only the start moves, so the note's length, and the consonant's with it,
  // follow: the vowel is at S + k (end - S). Snap it, then solve for S.
  const double vowel = rawFrame + k * (end - rawFrame);
  return static_cast<float>((snapFrame(vowel) - k * end) / (1.0 - k));
}

bool TimingHandler::isOverBoundary(float worldX, float worldY) const
{
  return findBoundary(worldX, worldY, buildBoundaries()) >= 0;
}

bool TimingHandler::mouseDrag(const juce::MouseEvent& e, float worldX, float)
{
  if (selecting)
  {
    updateMarqueeSelection(worldX);
    return true;
  }
  if (!dragging || !owner_.project)
    return false;

  // Drag Snap puts the grabbed boundary (or the vowel of the note it starts)
  // on the grid; the others in the selection keep their distance to it.
  const double seconds = worldX / std::max(1.0f, owner_.pixelsPerSecond);
  const float frame = snapBoundaryFrame(
      static_cast<float>(seconds * SAMPLE_RATE / static_cast<double>(HOP_SIZE)),
      e.mods);
  applyPreviewDelta(frame - activeBoundary.frame);
  if (owner_.onPitchEdited)
    owner_.onPitchEdited();
  return true;
}

bool TimingHandler::mouseUp(const juce::MouseEvent&, float, float)
{
  if (selecting)
  {
    selecting = false;
    selectionBaseline.clear();
    owner_.repaint();
    return true;
  }
  if (!dragging || !owner_.project)
    return false;

  dragging = false;
  const float snappedDelta = std::clamp(
      static_cast<float>(std::lround(previewDelta)), minimumDelta,
      maximumDelta);
  clearAffectedPreviews();
  for (const auto& boundary : dragBoundaries)
  {
    const int committedFrame = static_cast<int>(
        std::lround(boundary.frame + snappedDelta));
    if (boundary.left)
      boundary.left->setEndFrame(committedFrame);
    if (boundary.right)
      boundary.right->setStartFrame(committedFrame);
  }
  auto after = captureAffected(dragBoundaries);
  bool changed = before.size() == after.size();
  if (changed)
  {
    changed = false;
    for (size_t i = 0; i < before.size(); ++i)
      if (before[i].startFrame != after[i].startFrame ||
          before[i].endFrame != after[i].endFrame)
      {
        changed = true;
        break;
      }
  }

  if (changed)
  {
    // Preview commits stage the snapped frames directly on the notes. Restore
    // the captured state first so applyNoteTimingStates can distinguish notes
    // that actually moved from unchanged rest companions. Otherwise a prior
    // inward region edit can clear audio written by this edit.
    for (const auto& state : before)
    {
      if (!state.note)
        continue;
      state.note->setStartFrame(state.startFrame);
      state.note->setEndFrame(state.endFrame);
    }
    applyNoteTimingStates(*owner_.project, after);
    owner_.invalidateBasePitchCache();
    if (owner_.undoManager)
      owner_.undoManager->addAction(std::make_unique<TimingAction>(
          *owner_.project, before, after));
  }
  if (changed && owner_.onPitchEditFinished)
    owner_.onPitchEditFinished();
  before.clear();
  dragBoundaries.clear();
  owner_.repaint();
  return true;
}

void TimingHandler::mouseMove(const juce::MouseEvent& e, float worldX,
                              float worldY)
{
  if (!owner_.isCanvasPoint(e))
  {
    if (hoveredBoundaryFrame >= 0.0f)
    {
      hoveredBoundaryFrame = -1.0f;
      owner_.repaint();
    }
    owner_.setMouseCursor(juce::MouseCursor::NormalCursor);
    return;
  }

  const auto boundaries = buildBoundaries();
  const int index = findBoundary(worldX, worldY, boundaries);
  const float nextHover = index >= 0
                              ? boundaries[static_cast<size_t>(index)].frame
                              : -1.0f;
  if (std::abs(nextHover - hoveredBoundaryFrame) > 0.001f)
  {
    hoveredBoundaryFrame = nextHover;
    owner_.repaint();
  }
  owner_.setMouseCursor(index >= 0
                            ? juce::MouseCursor::LeftRightResizeCursor
                            : juce::MouseCursor::NormalCursor);
}

void TimingHandler::draw(juce::Graphics& g)
{
  const float canvasHeight =
      (MAX_MIDI_NOTE - MIN_MIDI_NOTE + 1) * owner_.pixelsPerSemitone;
  for (const auto& boundary : buildBoundaries())
  {
    const float x = static_cast<float>(framesToSeconds(boundary.frame) *
                                       owner_.pixelsPerSecond);
    const bool selected = isSelected(boundary);
    const bool hovered = std::abs(boundary.frame -
                                  hoveredBoundaryFrame) < 0.001f;
    const bool highlighted = hovered || (dragging && selected);
    g.setColour(highlighted
                    ? juce::Colour(0xFFFFFFFFu)
                    : selected ? juce::Colour(0xFFFFFFFFu)
                               : APP_COLOR_TEXT_PRIMARY.withAlpha(0.72f));
    const float width = highlighted || selected ? 2.0f : 1.0f;
    g.fillRect(x - width * 0.5f, 0.0f, width, canvasHeight);
  }

  if (selecting)
  {
    const float left = std::min(selectionStartX, selectionCurrentX);
    const float width = std::abs(selectionCurrentX - selectionStartX);
    g.setColour(juce::Colours::white.withAlpha(0.12f));
    g.fillRect(left, 0.0f, width, canvasHeight);
    g.setColour(juce::Colours::white.withAlpha(0.75f));
    g.drawRect(left, 0.0f, width, canvasHeight, 1.0f);
  }
}

void TimingHandler::cancel()
{
  if (dragging && owner_.project)
    clearAffectedPreviews();
  dragging = false;
  selecting = false;
  before.clear();
  dragBoundaries.clear();
  selectedBoundaries.clear();
  selectionBaseline.clear();
  hoveredBoundaryFrame = -1.0f;
  owner_.repaint();
}

bool TimingHandler::nudgeNotesTiming(const std::vector<Note*>& targetNotes,
                                     bool moveStart,
                                     bool moveEnd,
                                     int frameDelta)
{
  if (!owner_.project || targetNotes.empty() || (!moveStart && !moveEnd) || frameDelta == 0)
    return false;

  const auto allBoundaries = buildBoundaries();
  if (allBoundaries.empty())
    return false;

  const auto isTarget = [&targetNotes](const Note* n)
  {
    return n != nullptr &&
           std::find(targetNotes.begin(), targetNotes.end(), n) != targetNotes.end();
  };

  std::vector<Boundary> matchingBoundaries;
  for (const auto& boundary : allBoundaries)
  {
    const bool hitStart = moveStart && isTarget(boundary.right);
    const bool hitEnd = moveEnd && isTarget(boundary.left);
    if (hitStart || hitEnd)
      matchingBoundaries.push_back(boundary);
  }

  if (matchingBoundaries.empty())
    return false;

  const auto [minDelta, maxDelta] = getGroupDeltaRange(matchingBoundaries);
  const int clampedDelta = static_cast<int>(std::lround(
      std::clamp(static_cast<float>(frameDelta), std::ceil(minDelta), std::floor(maxDelta))));
  if (clampedDelta == 0)
    return false;

  auto beforeStates = captureAffected(matchingBoundaries);
  auto afterStates = beforeStates;

  for (const auto& boundary : matchingBoundaries)
  {
    const int newFrame = static_cast<int>(std::lround(boundary.frame)) + clampedDelta;
    for (auto& state : afterStates)
    {
      if (state.note == boundary.left)
        state.endFrame = newFrame;
      if (state.note == boundary.right)
        state.startFrame = newFrame;
    }
  }

  bool anyChanged = false;
  for (size_t i = 0; i < beforeStates.size(); ++i)
  {
    if (beforeStates[i].startFrame != afterStates[i].startFrame ||
        beforeStates[i].endFrame != afterStates[i].endFrame)
    {
      anyChanged = true;
      break;
    }
  }
  if (!anyChanged)
    return false;

  applyNoteTimingStates(*owner_.project, afterStates);
  owner_.invalidateBasePitchCache();
  if (owner_.undoManager)
  {
    const juce::String actionName = (moveStart && moveEnd) ? "Move Note Timing"
                                    : moveStart            ? "Adjust Note Start"
                                                           : "Adjust Note End";
    owner_.undoManager->addAction(
        std::make_unique<TimingAction>(*owner_.project, beforeStates, afterStates, actionName));
  }

  owner_.updatePitchToolHandlesFromSelection();
  if (owner_.onPitchEditFinished)
    owner_.onPitchEditFinished();
  owner_.repaint();
  return true;
}

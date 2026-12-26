#pragma once

#include "TimingAction.h"
#include "../Utils/Constants.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <optional>
#include <vector>

/**
 * New starts and ends for any number of vocal notes at once, by the Timing
 * Tool's rules: notes that touch share their boundary, so a note's neighbour
 * follows it; every note keeps at least a frame, and so does every rest; and
 * the unpitched sound before a region's first note and after its last one
 * moves along at its own length and stays clear of the next region.
 */
class NoteTimingPlan
{
public:
    explicit NoteTimingPlan(Project& project) : project(project) {}

    void setStart(Note& note, int frame) { wanted[&note].start = frame; }
    void setEnd(Note& note, int frame) { wanted[&note].end = frame; }

    // The notes that move, before and after; or why it can't be done.
    juce::String resolve(std::vector<NoteTimingState>& before, std::vector<NoteTimingState>& after)
    {
        struct Item
        {
            Note* note;
            int start, end;
            Want want;
        };
        std::vector<Item> items;
        for (auto& note : project.getNotes())
            if (!note.isRest())
            {
                const auto found = wanted.find(&note);
                const auto want = found != wanted.end() ? found->second : Want{};
                items.push_back({&note, want.start.value_or(note.getStartFrame()),
                                 want.end.value_or(note.getEndFrame()), want});
            }
        std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
            return a.note->getStartFrame() < b.note->getStartFrame();
        });

        const auto name = [](const Item& item) { return "note " + juce::String(item.note->getId()); };
        for (size_t i = 1; i < items.size(); ++i)
        {
            auto& left = items[i - 1];
            auto& right = items[i];
            if (left.note->getEndFrame() != right.note->getStartFrame())
                continue;
            if (left.want.end && right.want.start && std::abs(left.end - right.start) > 1)
                return name(left) + " and " + name(right)
                       + " touch, so the end of the one is the start of the other: give both the same time, or only one of them.";
            if (right.want.start)
                left.end = right.start;
            else
                right.start = left.end;
        }

        const int frames = project.getAudioData().getNumFrames();
        for (size_t i = 0; i < items.size(); ++i)
        {
            const auto& item = items[i];
            if (item.end - item.start < 1)
                return name(item) + " would have no length left (" + seconds(item.start) + " to " + seconds(item.end)
                       + " s).";
            if (i == 0)
                continue;
            const auto& previous = items[i - 1];
            const int gap = item.start - previous.end;
            const int oldGap = item.note->getStartFrame() - previous.note->getEndFrame();
            if (oldGap != 0 && gap < std::min(1, oldGap))
                return name(item) + " would start at " + seconds(item.start) + " s, before " + name(previous)
                       + " has ended (" + seconds(previous.end) + " s).";
        }

        // The regions, with the sound around their notes.
        std::map<const Note*, const Item*> byNote;
        for (const auto& item : items)
            byNote[item.note] = &item;
        int lastEnd = 0, lastOldEnd = 0;
        for (int r = 0; r < timingRegions::regionCount(project); ++r)
        {
            const auto region = timingRegions::regionAt(project, r);
            const auto* first = timingRegions::firstNote(project, region);
            const auto* last = timingRegions::lastNote(project, region);
            const int start = region.start + (first ? byNote[first]->start - first->getSrcStartFrame() : 0);
            const int end = region.end + (last ? byNote[last]->end - last->getSrcEndFrame() : 0);
            const int oldStart = region.start + (first ? first->getStartFrame() - first->getSrcStartFrame() : 0);
            const int oldEnd = region.end + (last ? last->getEndFrame() - last->getSrcEndFrame() : 0);
            const bool fits = r == 0 ? start >= std::min(0, oldStart)
                                     : start - lastEnd >= std::min(1, oldStart - lastOldEnd);
            if (!fits && first != nullptr)
                return name(*byNote[first]) + " can't start before "
                       + seconds(byNote[first]->start + (r == 0 ? -start : lastEnd + 1 - start))
                       + " s: the breath or consonant before it needs the room.";
            if (!fits)
                return "the notes would run into the sound at " + seconds(start) + " s.";
            if (end > std::max(frames, oldEnd) && last != nullptr)
                return name(*byNote[last]) + " would go past the end of the recording (" + seconds(frames) + " s).";
            lastEnd = end;
            lastOldEnd = oldEnd;
        }

        for (const auto& item : items)
            if (item.start != item.note->getStartFrame() || item.end != item.note->getEndFrame())
            {
                before.push_back(NoteTimingState::capture(*item.note));
                after.push_back({item.note, item.start, item.end});
            }
        return {};
    }

private:
    struct Want
    {
        std::optional<int> start, end;
    };
    static juce::String seconds(int frame) { return juce::String(framesToSeconds(frame), 3); }

    Project& project;
    std::map<const Note*, Want> wanted;
};

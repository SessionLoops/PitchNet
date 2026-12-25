#pragma once

#include "../Models/Note.h"
#include "../Models/Project.h"

#include <unordered_map>
#include <vector>

/**
 * A note an undo step will need again later, held by id.
 *
 * Adding or removing any note moves the others in memory, so a Note pointer is
 * only good until the note list next changes; an undo step outlives that.
 * get() looks the note up, and is null once the note is gone.
 */
class NoteRef
{
public:
    NoteRef() = default;
    NoteRef(const Note* note) : id(note != nullptr ? note->getId() : 0) {}

    Note* get(Project& project) const
    {
        return id != 0 ? project.findNoteById(id) : nullptr;
    }
    juce::int64 getId() const { return id; }

private:
    juce::int64 id = 0;
};

/** Several notes held by id; see NoteRef. */
class NoteRefs
{
public:
    NoteRefs() = default;
    NoteRefs(const std::vector<Note*>& notes) : refs(notes.begin(), notes.end()) {}

    size_t size() const { return refs.size(); }

    // The notes as they are now, in the order they were given: null for one
    // that no longer exists, so the entries still match per-note values.
    std::vector<Note*> get(Project& project) const
    {
        std::unordered_map<juce::int64, Note*> byId;
        for (auto& note : project.getNotes())
            byId.emplace(note.getId(), &note);
        std::vector<Note*> notes;
        notes.reserve(refs.size());
        for (const auto& ref : refs)
        {
            const auto found = byId.find(ref.getId());
            notes.push_back(found != byId.end() ? found->second : nullptr);
        }
        return notes;
    }

private:
    std::vector<NoteRef> refs;
};

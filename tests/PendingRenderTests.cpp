// An edit saved before its audio was rendered must still ask for that render
// after the project is loaded again; rendered and untouched notes must not.
#include "../Source/Models/ProjectSerializer.h"
#include "TestAssert.h"

#include <iostream>

namespace
{
Note makeNote(int start, float midi)
{
    Note note(start, start + 20, midi);
    note.setOriginalMidiNote(midi);
    return note;
}
} // namespace

int main()
{
    Project project;
    auto untouched = makeNote(0, 60.0f);

    auto waiting = makeNote(20, 60.0f);
    waiting.setMidiNote(63.0f);
    waiting.markDirty();
    waiting.markSynthDirty();

    auto rendered = makeNote(40, 60.0f);
    rendered.setMidiNote(63.0f);
    rendered.setRenderedEdit(true);
    rendered.setSynthDirty(false);

    // Rendered once, then put back: the old render is still in the audio.
    auto reverted = makeNote(60, 60.0f);
    reverted.setRenderedEdit(true);
    reverted.markDirty();
    reverted.markSynthDirty();

    for (const auto& note : {untouched, waiting, rendered, reverted})
        project.addNote(note);
    project.getAudioData().f0.assign(80, 261.6f);

    juce::MemoryBlock archive;
    CHECK(ProjectSerializer::toBinaryArchive(
        project, archive, ProjectSerializer::BinaryArchiveMode::hostBackedARA));
    Project loaded;
    CHECK(ProjectSerializer::fromBinaryArchive(loaded, archive.getData(), archive.getSize()));

    const auto& notes = loaded.getNotes();
    CHECK(notes.size() == 4);
    CHECK(!notes[0].isDirty());
    CHECK(notes[1].isDirty() && notes[1].isSynthDirty());
    CHECK(!notes[2].isDirty() && !notes[2].isSynthDirty());
    CHECK(notes[3].isDirty() && notes[3].isSynthDirty() && notes[3].hasRenderedEdit());
    std::cout << "Pending render tests passed\n";
}

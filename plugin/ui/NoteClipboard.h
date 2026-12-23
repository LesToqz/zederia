// The notes copied last, for every piano roll in the process: Zederia's own copies, a Standard MIDI File any
// program put on the system clipboard, and in FL Studio what its own piano roll copied. The clip player's Paste
// and the agents' (AgentLink) take the same notes from here.
#pragma once

#include "zederia/patch/Patch.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <cstdint>
#include <functional>
#include <vector>

namespace zui {

// The notes that Copy notes, Ctrl+C and Ctrl+X took, from the first one's start (beat 0): one
// clipboard for every piano roll in the process, so notes go between slots and between the
// Zederias in one host.
//
// Notes come from outside as well: a Standard MIDI File any program put on the system clipboard, and in
// FL Studio what its own piano roll copied last, which FL keeps to itself until it is asked
// (ui/HostPianoRoll.h). A paste takes the latest copy, wherever it was made.
struct NoteClipboard {
    std::vector<zed::ClipNote> notes;
    std::uint32_t sequence = 0; // the system clipboard's when they were copied: a later one is a later copy
    // Ctrl+C or Ctrl+X in FL Studio's piano roll since: its window, and the system clipboard's sequence then.
    void* hostRoll = nullptr;
    bool hostCut = false;
    std::uint32_t hostSequence = 0;
    std::uint32_t fetched = 0; // the system clipboard's when FL's notes had come there: they are FL's still

    enum class Latest { Nothing, Notes, System, HostRoll, HostCut };
    Latest latest() const;
};
NoteClipboard& noteClipboard();

// The clipboard's MIDI data as notes to paste, with what else a clip takes from it; no notes when it has none.
// They keep their place in the bar: whole empty bars before them go, as FL Studio pastes.
struct MidiNotes {
    std::vector<zed::ClipNote> notes;
    double tempo = 120.0;
    int beatsPerBar = 4;
};
MidiNotes clipboardMidiNotes();

// Has FL Studio bring the notes that Ctrl+C copied in its piano roll to the system clipboard
// (ui/HostPianoRoll.h). `done` comes later, from the message loop; they are the latest copy then, as MIDI.
// `window` is a part of Zederia's window: it comes back in front of the piano roll. False when FL's piano roll
// is no longer there.
bool fetchHostNotes(juce::Component* window, std::function<void(bool copied)> done);

// What the user is told when there is nothing to take from FL Studio.
extern const char* const kCutInHost;        // it was a cut, which FL keeps
extern const char* const kHostRollClosed;   // its piano roll is not open
extern const char* const kHostNotesRefused; // it did not hand them over

// The latest copy, for an agent's paste. FL Studio's notes come a moment after the first call: `pending` until
// then, and the caller looks again.
struct CopiedNotes {
    const char* from = "nothing"; // "zederia", "midi" or "fl_studio"
    bool pending = false;
    bool midi = false; // `tempo` and `beatsPerBar` in `data` are the copy's own
    MidiNotes data;
    juce::String problem; // why there are none, "" when there are or nothing was copied
};
CopiedNotes copiedNotes(juce::Component* window);
const char* copiedFrom(); // the same without asking for them

} // namespace zui

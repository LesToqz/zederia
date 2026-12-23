#include "NoteClipboard.h"

#include "FileClipboard.h"
#include "HostPianoRoll.h"

#include "zederia/midi/MidiFile.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace zui {

const char* const kCutInHost = "FL Studio keeps notes it cut to itself: undo the cut there, press Ctrl+C, then paste here.";
const char* const kHostRollClosed = "Open FL Studio's piano roll with the notes to copy, then paste again.";
const char* const kHostNotesRefused = "FL Studio did not hand over its notes: choose File > Copy to MIDI clipboard in its piano roll's menu, then paste.";

NoteClipboard::Latest NoteClipboard::latest() const {
    const bool midi = midiWaiting();
    const auto now = clipboardSequence();
    if (hostRoll != nullptr && !(midi && now != hostSequence))
        return hostCut ? Latest::HostCut : Latest::HostRoll;
    if (midi && now != sequence)
        return Latest::System;
    return notes.empty() ? Latest::Nothing : Latest::Notes;
}

NoteClipboard& noteClipboard() {
    static NoteClipboard board;
    return board;
}

MidiNotes clipboardMidiNotes() {
    MidiNotes out;
    zed::midi::FileInfo info;
    std::string error;
    if (!zed::midi::readNotes(midiOnClipboard(), out.notes, info, error) || out.notes.empty())
        return {};
    out.tempo = std::clamp(info.tempo, 20.0, 999.0);
    out.beatsPerBar = std::max(1, info.beatsPerBar);
    const double before = std::floor(out.notes.front().start / out.beatsPerBar + 1.0e-6) * out.beatsPerBar;
    for (auto& n : out.notes)
        n.start -= before;
    return out;
}

bool fetchHostNotes(juce::Component* window, std::function<void(bool copied)> done) {
    return pianoroll::copyAllNotes(noteClipboard().hostRoll, [safe = juce::Component::SafePointer<juce::Component>(window), done = std::move(done)](bool copied) {
        if (copied) { // they are on the system clipboard now, for the next paste too
            noteClipboard().hostRoll = nullptr;
            noteClipboard().fetched = clipboardSequence();
        }
        if (safe != nullptr)
            if (auto* peer = safe->getPeer())
                pianoroll::toFront(pianoroll::pluginFrame(peer->getNativeHandle()));
        done(copied);
    });
}

namespace {
// An agent's request for FL Studio's notes: one at a time in the process, and how it went, told once.
enum class Fetch { None, UnderWay, Refused };
Fetch& agentFetch() {
    static Fetch fetch = Fetch::None;
    return fetch;
}
} // namespace

const char* copiedFrom() {
    if (agentFetch() == Fetch::UnderWay)
        return "fl_studio";
    switch (noteClipboard().latest()) {
    case NoteClipboard::Latest::HostRoll:
    case NoteClipboard::Latest::HostCut: return "fl_studio";
    case NoteClipboard::Latest::System: return clipboardSequence() == noteClipboard().fetched ? "fl_studio" : "midi";
    case NoteClipboard::Latest::Notes: return "zederia";
    case NoteClipboard::Latest::Nothing: break;
    }
    return "nothing";
}

CopiedNotes copiedNotes(juce::Component* window) {
    CopiedNotes out;
    out.from = copiedFrom();
    auto& fetch = agentFetch();
    if (fetch == Fetch::UnderWay) {
        out.pending = true;
        return out;
    }
    if (std::exchange(fetch, Fetch::None) == Fetch::Refused) {
        out.problem = kHostNotesRefused;
        return out;
    }
    switch (noteClipboard().latest()) {
    case NoteClipboard::Latest::HostCut: out.problem = kCutInHost; break;
    case NoteClipboard::Latest::HostRoll:
        fetch = Fetch::UnderWay;
        if (fetchHostNotes(window, [](bool copied) { agentFetch() = copied ? Fetch::None : Fetch::Refused; })) {
            out.pending = true;
        } else {
            fetch = Fetch::None;
            out.problem = kHostRollClosed;
        }
        break;
    case NoteClipboard::Latest::System:
        out.data = clipboardMidiNotes();
        out.midi = true;
        if (out.data.notes.empty())
            out.problem = "The clipboard's MIDI data has no notes.";
        break;
    case NoteClipboard::Latest::Notes: out.data.notes = noteClipboard().notes; break;
    case NoteClipboard::Latest::Nothing: break;
    }
    return out;
}

} // namespace zui

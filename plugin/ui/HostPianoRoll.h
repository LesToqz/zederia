// FL Studio's piano roll, reached from inside FL Studio's process (Windows). FL Studio pastes only
// the notes it copied itself, from a clipboard of its own, and takes notes from elsewhere as a MIDI
// file dropped on its piano roll. A plug-in runs in FL Studio's process, on its interface thread, so
// Zederia finds that window and hands it the clip's MIDI file as a drag of the file there ends (the
// same calls, to the drop target the window registered): FL adds the notes to the pattern the piano
// roll shows. Elsewhere (another host, a bridged plug-in, another system) there is no such window,
// and nothing is found.
#pragma once

#include <juce_core/juce_core.h>

namespace zui::pianoroll {

// FL Studio's piano roll when it is open in this process (its native window), or null.
void* open();

// The piano roll that `nativeWindow` is or lies in (FL gives the keyboard to the piano roll's window
// itself), or null.
void* containing(void* nativeWindow);

// Drops `midiFile` on the piano roll, near the start of its note grid; true when the piano roll took
// it. The piano roll must be a window of this thread.
bool drop(void* pianoRoll, const juce::File& midiFile);

// What makes a window FL Studio's piano roll: its class and the start of its title.
bool isPianoRoll(const juce::String& windowClass, const juce::String& title);

} // namespace zui::pianoroll

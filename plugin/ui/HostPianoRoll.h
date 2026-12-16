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

// FL Studio's window around a plug-in's own (a TPluginForm, titled with the channel's name), from the
// plug-in's native window, or null.
void* pluginFrame(void* nativeWindow);
// Asks FL Studio for the piano roll of the selected channel, as its F7 key does (posted to the plug-in's
// frame): FL opens the piano roll on that channel, or turns the open one to it. The piano roll does not
// follow the channel rack by itself, but a click in a plug-in's window selects the plug-in's channel.
bool showSelectedChannel(void* pluginFrame);

// What makes a window FL Studio's piano roll: its class and the start of its title.
bool isPianoRoll(const juce::String& windowClass, const juce::String& title);

} // namespace zui::pianoroll

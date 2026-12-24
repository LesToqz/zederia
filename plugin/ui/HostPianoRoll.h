// FL Studio's piano roll, reached from inside FL Studio's process (Windows). FL Studio pastes only
// the notes it copied itself, from a clipboard of its own, and takes notes from elsewhere as a MIDI
// file dropped on its piano roll. A plug-in runs in FL Studio's process, on its interface thread, so
// Zederia finds that window and hands it the clip's MIDI file as a drag of the file there ends (the
// same calls, to the drop target the window registered). FL puts a dropped file's notes in the place of
// those the pattern has, unless its import window is told to blend them, so Zederia has that window open
// and tells it so. Elsewhere (another host, a bridged plug-in, another system) there is no such window,
// and nothing is found.
#pragma once

#include <juce_core/juce_core.h>

#include <functional>

namespace zui::pianoroll {

// FL Studio's piano roll when it is open in this process (its native window), or null.
void* open();

// The piano roll that `nativeWindow` is or lies in (FL gives the keyboard to the piano roll's window
// itself), or null.
void* containing(void* nativeWindow);

// How FL Studio took a file's notes.
enum class Taken {
    Added,  // with those the pattern has
    Asked,  // its import window is open for the person to answer: it is not the window known here
    Unasked // without its import window, over whatever the pattern had
};

// Adds the notes of `midiFile` to the pattern the piano roll shows: drops it near the start of the note
// grid and answers the import window FL Studio opens for a file of several tracks (one of a single track
// FL imports at once, over the notes that are there: see zed::midi::withEmptyTrack). True when the piano
// roll took the file; `done` then comes once from the message loop, which FL also runs inside the drop.
// The piano roll must be a window of this thread. False, and nothing dropped, while another file is under
// way, and while Shift is held, with which FL opens no import window.
bool addNotes(void* pianoRoll, const juce::File& midiFile, std::function<void(Taken)> done);

// FL Studio's window around a plug-in's own (a TPluginForm, titled with the channel's name), from the
// plug-in's native window, or null.
void* pluginFrame(void* nativeWindow);
// Asks FL Studio for the piano roll of the selected channel, as its F7 key does (posted to the plug-in's
// frame): FL opens the piano roll on that channel, or turns the open one to it. The piano roll does not
// follow the channel rack by itself, but a click in a plug-in's window selects the plug-in's channel.
bool showSelectedChannel(void* pluginFrame);

// Has FL Studio put the notes its piano roll shows on the system clipboard, as a Standard MIDI File: all
// notes of the channel, whichever are selected. FL keeps what its Ctrl+C copies to itself, and the one way
// out is its piano roll's menu, File > Copy to MIDI clipboard, so the menu opens for a moment and that
// item is chosen in it, by messages to FL's windows (the mouse and the keyboard are left alone). The item
// is found by its place, which is the same in every language of FL Studio, and only while the menus have
// the shape known; else the menu closes and nothing is chosen. `done` comes later from the message loop,
// once: true when the notes are on the clipboard. Does nothing (false) while one is under way.
bool copyAllNotes(void* pianoRoll, std::function<void(bool copied)> done);

// Brings a window of FL's to the front of its others, without giving it the keyboard: the click that opens
// the piano roll's menu brings the piano roll in front of the plug-in.
void toFront(void* window);

// What makes a window FL Studio's piano roll: its class and the start of its title.
bool isPianoRoll(const juce::String& windowClass, const juce::String& title);

} // namespace zui::pianoroll

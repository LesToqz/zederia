// The clip player's copies on the system clipboard (Copy clip, Copy to DAW). One copy serves every
// reader at once: Zederia's own text (Paste clip), the notes as a Standard MIDI File (the format FL
// Studio reads as its MIDI clipboard) and the clip's MIDI file, as Explorer's Copy puts files there
// (hosts and folders that take pasted files).
#pragma once

#include <juce_core/juce_core.h>

#include <cstdint>
#include <vector>

namespace zui {

// Replaces what the clipboard holds with the clip: `text` as text, `midi` as a Standard MIDI File and
// `midiFile` as a copied file (each when given; elsewhere than Windows the text only). Returns the
// clipboard's sequence number after the copy, which changes with any later copy by any program; 0
// when nothing could be put there.
std::uint32_t copyClipToClipboard(const juce::String& text, const std::vector<std::uint8_t>& midi, const juce::File& midiFile);

// The clipboard's sequence number now (0 where the system has no such clipboard).
std::uint32_t clipboardSequence();

// The bytes a list of files travels as, on the clipboard and in a drag (CF_HDROP: a DROPFILES header,
// then the full paths). Empty where the system has no such format.
std::vector<std::uint8_t> fileListBytes(const juce::StringArray& paths);

// What the clipboard holds as a Standard MIDI File, from any program: FL Studio's piano roll puts its notes
// there (File > Copy to MIDI clipboard), and so do Zederia's own copies. Whether there is one, without
// reading it; and as copied files (for the tests).
std::vector<std::uint8_t> midiOnClipboard();
bool midiWaiting();
juce::StringArray filesOnClipboard();

} // namespace zui

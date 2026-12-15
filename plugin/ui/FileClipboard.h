// Files on the system clipboard, as Explorer's Copy puts them there: a host that takes pasted
// files, or a folder, takes them (the clip player's Copy to DAW).
#pragma once

#include <juce_core/juce_core.h>

namespace zui {

// Replaces what the clipboard holds with the files (full paths). False when the clipboard could
// not be opened or the system has no such clipboard.
bool copyFilesToClipboard(const juce::StringArray& paths);

// The files the clipboard holds as copied files, if any (for tests).
juce::StringArray filesOnClipboard();

} // namespace zui

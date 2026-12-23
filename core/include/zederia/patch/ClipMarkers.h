// The markers of a clip: names for places in it ("Chorus"), shown as tags under the piano roll's ruler.
// They change nothing that plays. The interface, MIDI files and the agents' tools all add, name and
// order them here, so a marker is numbered and kept the same way wherever it comes from.
#pragma once

#include "zederia/patch/Patch.h"

#include <string>
#include <string_view>

namespace zed {

// What a new marker says until it is given a text: its number, "1" for the first, "2" for the second.
// One more than the clip has, or the next number that none of them says (after one was removed).
std::string nextMarkerText(const Clip& clip);

// A marker's text as it is kept: one line of UTF-8. Control characters become spaces, the spaces around
// it go, and a longer one is cut at kMaxMarkerText bytes, between two characters. Bytes that are no
// UTF-8 (older MIDI files) are read as Latin-1.
std::string markerText(std::string_view text);

// Adds a marker, numbered when `text` is blank. Returns its place in the clip's list, which stays in the
// order of the beats, or -1 when the clip has kMaxClipMarkers already.
int addMarker(Clip& clip, double beat, std::string_view text = {});
// Moves marker `index` to `beat` and returns its place in the list from then on.
int moveMarker(Clip& clip, int index, double beat);
// Gives marker `index` another text. A blank one gives it a number again.
void renameMarker(Clip& clip, int index, std::string_view text);

// Markers read from elsewhere, as the functions above keep them: in order, their texts clean, those
// without one numbered by their place, and at most kMaxClipMarkers (the first ones).
void tidyMarkers(Clip& clip);

} // namespace zed

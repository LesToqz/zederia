// Counts in what the interface says: "1 note", "2 notes".
#pragma once

#include <juce_core/juce_core.h>

inline juce::String counted(int n, const char* thing) { return juce::String(n) + " " + thing + (n == 1 ? "" : "s"); }

// The clip on its way into a host: its copies on the clipboard (ui/FileClipboard.h).
#include "ui/FileClipboard.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <catch2/catch_test_macros.hpp>

#ifdef _WIN32

namespace {

juce::File midiFile(const juce::String& name, const std::vector<std::uint8_t>& bytes) {
    const juce::File file = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("Zederia tests").getChildFile(name);
    file.getParentDirectory().createDirectory();
    REQUIRE(file.replaceWithData(bytes.data(), bytes.size()));
    return file;
}

const std::vector<std::uint8_t> kMidi = {'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0x03, 0xC0, 'M', 'T', 'r', 'k', 0, 0, 0, 4, 0, 0xFF, 0x2F, 0};

} // namespace

TEST_CASE("clipboard: a copied clip is text, a Standard MIDI File and a file at once, until the next copy", "[editor][host][clip]") {
    const juce::File file = midiFile("Steps.mid", kMidi);
    const std::uint32_t sequence = zui::copyClipToClipboard("zederia clip text", kMidi, file);
    REQUIRE(sequence != 0);
    CHECK(sequence == zui::clipboardSequence());
    CHECK(juce::SystemClipboard::getTextFromClipboard() == "zederia clip text");
    CHECK(zui::midiOnClipboard() == kMidi);
    CHECK(zui::filesOnClipboard() == juce::StringArray{file.getFullPathName()});
    // Any later copy, by any program, is a new clipboard.
    juce::SystemClipboard::copyTextToClipboard("something else");
    CHECK(zui::clipboardSequence() != sequence);
    CHECK(zui::midiOnClipboard().empty());
    CHECK(zui::filesOnClipboard().isEmpty());
}

#endif

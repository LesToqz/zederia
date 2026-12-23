// The clip on its way into a host: its copies on the clipboard (ui/FileClipboard.h), and FL Studio's
// piano roll as Zederia reaches it from inside FL Studio (ui/HostPianoRoll.h). A stand-in of FL's
// windows takes the place of FL Studio: the same classes and titles, the piano roll a drop target as
// FL's is.
#include "FakeFlStudio.h"
#include "ui/FileClipboard.h"
#include "ui/HostPianoRoll.h"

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

TEST_CASE("clipboard: a copied clip is text, a Standard MIDI File and a file at once, until the next copy", "[editor][host][clip][clipboard]") {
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

TEST_CASE("piano roll: FL Studio's piano roll is the open window of its class and title", "[editor][host][clip]") {
    CHECK(zui::pianoroll::isPianoRoll("TEventEditForm", "Piano roll -"));
    CHECK(zui::pianoroll::isPianoRoll("TEventEditForm", "Piano roll - Zederia"));
    CHECK_FALSE(zui::pianoroll::isPianoRoll("TEventEditForm", "Playlist - Arrangement"));
    CHECK_FALSE(zui::pianoroll::isPianoRoll("TPluginForm", "Piano roll -"));

    ztest::FakeFlStudio fl;
    REQUIRE(fl.ready());
    CHECK(zui::pianoroll::open() == fl.roll);
    // The window with the keyboard is the piano roll itself, or a part of it; the playlist is not.
    CHECK(zui::pianoroll::containing(fl.roll) == fl.roll);
    CHECK(zui::pianoroll::containing(fl.scroller) == fl.roll);
    CHECK(zui::pianoroll::containing(fl.playlist) == nullptr);
    CHECK(zui::pianoroll::containing(fl.main) == nullptr);
    CHECK(zui::pianoroll::containing(nullptr) == nullptr);
    // Closed (FL hides it): not open.
    ShowWindow(fl.roll, SW_HIDE);
    CHECK(zui::pianoroll::open() == nullptr);
    ShowWindow(fl.roll, SW_SHOWNA);
    CHECK(zui::pianoroll::open() == fl.roll);
}

TEST_CASE("piano roll: a plug-in finds FL Studio's frame around it and asks FL for the selected channel's piano roll", "[editor][host][clip]") {
    ztest::FakeFlStudio fl;
    REQUIRE(fl.ready());
    // The plug-in's own window, as FL's wrapper holds it inside the frame.
    const HWND inside = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, 100, 100, fl.pluginForm, nullptr, GetModuleHandleW(nullptr), nullptr);
    REQUIRE(inside != nullptr);
    CHECK(zui::pianoroll::pluginFrame(inside) == fl.pluginForm);
    CHECK(zui::pianoroll::pluginFrame(fl.pluginForm) == fl.pluginForm);
    CHECK(zui::pianoroll::pluginFrame(fl.roll) == nullptr);
    CHECK(zui::pianoroll::pluginFrame(nullptr) == nullptr);
    // F7, pressed and let go, through the frame's message queue.
    REQUIRE(zui::pianoroll::showSelectedChannel(fl.pluginForm));
    CHECK(ztest::FakeFlStudio::postedF7(fl.pluginForm) == 1);
    CHECK_FALSE(zui::pianoroll::showSelectedChannel(nullptr));
    DestroyWindow(inside);
}

TEST_CASE("piano roll: a MIDI file is dropped on the start of the note grid, as a drag of it ends", "[editor][host][clip]") {
    ztest::FakeFlStudio fl;
    REQUIRE(fl.ready());
    const juce::File file = midiFile("Lead Melody.mid", kMidi);
    const ULONG references = fl.target.references; // the target's own, and the system's while registered

    REQUIRE(zui::pianoroll::drop(fl.roll, file));
    CHECK(fl.target.entered == 1);
    CHECK(fl.target.over == 1);
    CHECK(fl.target.drops == 1);
    CHECK(fl.target.left == 0);
    CHECK(fl.target.files == juce::StringArray{file.getFullPathName()});
    CHECK(fl.target.dropKeys == 0); // the button is up when a drop comes
    // On the grid's first column of pixels (where the scroll bar along its top starts, right of the
    // keyboard), halfway down its rows.
    const RECT scroller = ztest::FakeFlStudio::rect(fl.scroller), rows = ztest::FakeFlStudio::rect(fl.rows);
    CHECK(fl.target.at.x == scroller.left + 1);
    CHECK(fl.target.at.y == (rows.top + rows.bottom) / 2);
    CHECK(fl.target.references == references); // every reference taken was given back

    // A piano roll that refuses the file: the drag leaves it, and nothing is dropped.
    fl.target.accept = false;
    CHECK_FALSE(zui::pianoroll::drop(fl.roll, file));
    CHECK(fl.target.drops == 1);
    CHECK(fl.target.left == 1);
    fl.target.accept = true;

    // No file, no window, or a window that takes no drops: nothing.
    CHECK_FALSE(zui::pianoroll::drop(fl.roll, file.getSiblingFile("missing.mid")));
    CHECK_FALSE(zui::pianoroll::drop(nullptr, file));
    CHECK_FALSE(zui::pianoroll::drop(fl.playlist, file));
    CHECK(fl.target.drops == 1);
}

#endif

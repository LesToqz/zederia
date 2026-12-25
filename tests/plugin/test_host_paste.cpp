// The clip on its way into a host: its copies on the clipboard (ui/FileClipboard.h), and FL Studio's
// piano roll as Zederia reaches it from inside FL Studio (ui/HostPianoRoll.h). A stand-in of FL's
// windows takes the place of FL Studio: the same classes and titles, the piano roll a drop target as
// FL's is.
#include "FakeFlStudio.h"
#include "ui/FileClipboard.h"
#include "ui/HostPianoRoll.h"
#include "zederia/midi/MidiFile.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <catch2/catch_test_macros.hpp>

#include <tuple>

#ifdef _WIN32

namespace {

// Each test has a name of its own: tests run beside each other.
juce::File midiFile(const juce::String& name, const std::vector<std::uint8_t>& bytes) {
    const juce::File file = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("Zederia tests").getChildFile(name);
    file.getParentDirectory().createDirectory();
    REQUIRE(file.replaceWithData(bytes.data(), bytes.size()));
    return file;
}

const std::vector<std::uint8_t> kMidi = {'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0x03, 0xC0, 'M', 'T', 'r', 'k', 0, 0, 0, 4, 0, 0xFF, 0x2F, 0};

// The MIDI file of a clip of these keys, a beat each.
std::vector<std::uint8_t> notesFile(const std::vector<int>& keys) {
    zed::Clip clip;
    clip.bars = 2;
    for (std::size_t i = 0; i < keys.size(); ++i)
        clip.notes.push_back({static_cast<double>(i), 1.0, keys[i], 0.8});
    return zed::midi::clipToFile(clip);
}

// Adds the notes and waits for what came of it: how FL took them, or "refused".
juce::String added(ztest::FakeFlStudio& fl, const juce::File& file) {
    juce::StringArray said;
    const bool taken = zui::pianoroll::addNotes(fl.roll, file, [&said](zui::pianoroll::Taken how) {
        said.add(how == zui::pianoroll::Taken::Added ? "added" : how == zui::pianoroll::Taken::Asked ? "asked" : "unasked");
    });
    for (int round = 0; round < 40 && said.isEmpty() && taken; ++round)
        ztest::pumpMessages();
    ztest::pumpMessages(); // said once, never again
    return taken ? said.joinIntoString(" ") : juce::String("refused") + said.joinIntoString(" ");
}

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

    CHECK(added(fl, file) == "unasked"); // a file of one track: FL opens no import window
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
    CHECK(added(fl, file) == "refused");
    CHECK(fl.target.drops == 1);
    CHECK(fl.target.left == 1);
    fl.target.accept = true;

    // No file, no window, or a window that takes no drops: nothing.
    CHECK(added(fl, file.getSiblingFile("missing.mid")) == "refused");
    CHECK_FALSE(zui::pianoroll::addNotes(nullptr, file, {}));
    CHECK_FALSE(zui::pianoroll::addNotes(fl.playlist, file, {}));
    CHECK(fl.target.drops == 1);
}

TEST_CASE("piano roll: a clip's notes are added to those FL Studio's pattern has", "[editor][host][clip]") {
    // A dropped MIDI file replaced every note of the channel in the pattern: Copy to DAW and Ctrl+V took a
    // melody away. FL blends only through its import window, which opens for a file of several tracks.
    ztest::FakeFlStudio fl;
    REQUIRE(fl.ready());
    using Keys = std::vector<int>;
    const auto riff = notesFile({60, 64, 67});
    const juce::File one = midiFile("Added, one track.mid", riff), two = midiFile("Added.mid", zed::midi::withEmptyTrack(riff));

    fl.pattern = {72, 74};
    CHECK(added(fl, two) == "added");
    CHECK(fl.pattern == Keys{72, 74, 60, 64, 67});
    CHECK(fl.importOpened == 1);
    CHECK_FALSE(fl.importOpen());
    CHECK(fl.signatureMarkers == 0); // no 4/4 marker is left in the pattern
    CHECK(IsWindowEnabled(fl.main) != 0);
    // Again, and in an empty pattern.
    CHECK(added(fl, two) == "added");
    CHECK(fl.pattern == Keys{72, 74, 60, 64, 67, 60, 64, 67});
    fl.pattern.clear();
    CHECK(added(fl, two) == "added");
    CHECK(fl.pattern == Keys{60, 64, 67});

    // FL itself takes a file of one track without its window, over what is there; that is said.
    fl.pattern = {72, 74};
    CHECK(added(fl, one) == "unasked");
    CHECK(fl.pattern == Keys{60, 64, 67});
    CHECK(fl.importOpened == 3);
}

TEST_CASE("piano roll: an import window of FL Studio that is not known stays for the person to answer", "[editor][host][clip]") {
    using Keys = std::vector<int>;
    using Looks = ztest::FakeFlStudio::Looks;
    const juce::File file = midiFile("Asked.mid", zed::midi::withEmptyTrack(notesFile({60, 64})));
    // Another size (a version with more in it), or lamps that look otherwise, which may be a window that is
    // not drawn yet and has some seconds: nothing is pressed in it. The person switches blending on, or not,
    // and accepts it.
    for (const auto& [looks, blends, after] : {std::tuple{Looks::Taller, true, DWORD{700}}, std::tuple{Looks::Dark, false, DWORD{4500}}}) {
        ztest::FakeFlStudio fl;
        REQUIRE(fl.ready());
        fl.pattern = {72, 74};
        fl.importLooks = looks;
        fl.personAfter = after; // once Zederia has left it to them
        fl.personBlends = blends;
        CHECK(added(fl, file) == "asked");
        CHECK(fl.importOpened == 1);
        CHECK(fl.pattern == (blends ? Keys{72, 74, 60, 64} : Keys{60, 64}));
        // The next one is under way as usual.
        fl.importLooks = Looks::Known;
        fl.personAfter = 0;
        fl.pattern = {72, 74};
        CHECK(added(fl, file) == "added");
        CHECK(fl.pattern == Keys{72, 74, 60, 64});
    }
}

TEST_CASE("piano roll: one file at a time, though FL Studio runs its message loop inside a drop", "[editor][host][clip]") {
    ztest::FakeFlStudio fl;
    REQUIRE(fl.ready());
    using Keys = std::vector<int>;
    const juce::File file = midiFile("One at a time.mid", zed::midi::withEmptyTrack(notesFile({60, 64})));
    fl.pattern = {72};
    fl.target.loopInDrop = 150;
    bool tried = false, taken = false;
    juce::MessageManager::callAsync([&] { // waits in the queue, and runs inside the drop below
        tried = true;
        taken = zui::pianoroll::addNotes(fl.roll, file, {});
    });
    CHECK(added(fl, file) == "added");
    CHECK(tried);
    CHECK_FALSE(taken);
    CHECK(fl.target.drops == 1);
    CHECK(fl.pattern == Keys{72, 60, 64});
}

#endif

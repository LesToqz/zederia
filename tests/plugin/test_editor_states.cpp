// The interface's states (the interface review): a module that is off looks off in grayscale and
// follows host automation; the wavetable view's own 3D / 2D control; keys that travel the same for
// the mouse, the computer keys and MIDI; page tabs that screen readers announce as selected and
// that the arrow keys move; the dock's open graph apart from the routing selection; and each page's
// empty and selected states (FX, MOD, TABLE, PLAY, LIBRARY, AGENT). Snapshots of the states go to
// build/<preset>/snapshots/states.
#include "../support/TestUtil.h"
#include "FakeFlStudio.h"
#include "PluginEditor.h"
#include "PluginProcessor.h"
#include "Prefs.h"
#include "Session.h"
#include "AgentLink.h"
#include "ui/AgentPage.h"
#include "ui/Audit.h"
#include "ui/Dock.h"
#include "ui/FileClipboard.h"
#include "ui/FxPage.h"
#include "ui/HostKeys.h"
#include "ui/LibraryPage.h"
#include "ui/ModPage.h"
#include "ui/PlayPage.h"
#include "ui/SynthPage.h"
#include "ui/TablePage.h"
#include "zederia/audio/WavFile.h"
#include "zederia/link/Link.h"
#include "zederia/midi/MidiFile.h"
#include "zederia/patch/PatchIO.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <juce_gui_basics/native/juce_WindowsHooks_windows.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstring>
#include <iterator>
#include <map>
#include <set>

using namespace zed;
using zedtest::idx;

namespace {

const bool kPrefsRedirected = [] {
    Prefs::useFile(juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("zederia_test_states_settings_" + juce::Uuid().toString() + ".json"));
    return true;
}();

juce::File statesFolder() { return juce::File(juce::String(ZED_SNAPSHOT_DIR)).getChildFile("states"); }

struct Rig {
    ZederiaProcessor processor;
    juce::AudioBuffer<float> buffer{2, 512};
    juce::MidiBuffer midi;
    std::unique_ptr<juce::AudioProcessorEditor> base;
    ZederiaEditor* editor = nullptr;
    juce::File userFolder;

    explicit Rig(const char* patch = nullptr, bool withLibrary = false, bool insideHost = false) {
        processor.setInsideHost(insideHost); // as a plug-in format would set it
        (void)kPrefsRedirected;
        processor.setPlayConfigDetails(0, 2, 48000.0, 512);
        processor.prepareToPlay(48000.0, 512);
        midi.ensureSize(4096);
        userFolder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("zederia_test_states_" + juce::Uuid().toString());
        userFolder.createDirectory();
        if (withLibrary) {
            const auto presets = userFolder.getChildFile("Presets").getChildFile("Tests");
            presets.createDirectory();
            for (const char* name : {"bass", "pad", "pluck"})
                presets.getChildFile(juce::String(name) + ".zpreset")
                    .replaceWithText(juce::String::fromUTF8(zedtest::readText(zedtest::dataPath(std::string("patches/") + name + ".zpreset")).c_str()));
        }
        processor.setContentFolders("", userFolder.getFullPathName().toStdString());
        if (patch != nullptr) {
            REQUIRE(processor.loadPatchJson(zedtest::readText(zedtest::dataPath(std::string("patches/") + patch))).ok());
            processor.session().resetHistory("Opened");
        }
        base.reset(processor.createEditor());
        editor = dynamic_cast<ZederiaEditor*>(base.get());
        REQUIRE(editor != nullptr);
    }
    ~Rig() {
        base.reset();
        if (userFolder.isDirectory())
            userFolder.deleteRecursively();
    }
    void frames(int n) {
        for (int i = 0; i < n; ++i) {
            buffer.clear();
            processor.processBlock(buffer, midi);
            midi.clear();
            editor->tickFrame();
        }
    }
    zui::Context& ctx() { return editor->context(); }
    // A snapshot with the automatic checks: none may find anything.
    void snapshot(const juce::String& name) {
        frames(2);
        std::vector<zui::Finding> findings;
        const auto image = zui::renderSnapshot(*editor, &findings);
        for (auto& f : zui::checkLayout(*editor))
            findings.push_back(f);
        zui::writePng(image, statesFolder().getChildFile(name + ".png"));
        for (const auto& f : findings)
            UNSCOPED_INFO(name << ": " << f.kind << ": " << f.where << ": " << f.detail);
        CHECK(findings.empty());
    }
};

template <class T>
void collect(juce::Component& root, std::vector<T*>& out) {
    for (auto* child : root.getChildren()) {
        if (auto* t = dynamic_cast<T*>(child))
            out.push_back(t);
        collect(*child, out);
    }
}

template <class T>
std::vector<T*> all(juce::Component& root) {
    std::vector<T*> out;
    collect(root, out);
    return out;
}

template <class T>
T* visibleWithParam(juce::Component& root, const char* id) {
    for (auto* w : all<T>(root))
        if (w->param() == idx(id) && zui::visibleWithin(*w, root.getTopLevelComponent()))
            return w;
    return nullptr;
}

zui::Card* cardWithPower(juce::Component& root, const char* id) {
    for (auto* c : all<zui::Card>(root))
        if (c->powerSwitch != nullptr && c->powerSwitch->param() == idx(id))
            return c;
    return nullptr;
}

zui::WavetableView* tableView(juce::Component& root, int osc) {
    for (auto* v : all<zui::WavetableView>(root))
        if (v->osc() == osc)
            return v;
    return nullptr;
}

juce::MouseEvent mouse(juce::Component& c, juce::Point<float> at, juce::ModifierKeys mods = {}) {
    const auto now = juce::Time::getCurrentTime();
    return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), at, mods, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, &c, &c, now, at, now, 1, false);
}

// A drag from `from`, now at `to`, of the left button or with other ones.
juce::MouseEvent dragged(juce::Component& c, juce::Point<float> from, juce::Point<float> to, int mods = juce::ModifierKeys::leftButtonModifier) {
    const auto now = juce::Time::getCurrentTime();
    return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), to, juce::ModifierKeys(mods), 1.0f, 0.0f, 0.0f,
                            0.0f, 0.0f, &c, &c, now, from, now, 1, true);
}

// The luminance of a pixel (Rec. 709 weights), 0..1: what a grayscale view shows.
double luminance(juce::Colour c) { return (0.2126 * c.getRed() + 0.7152 * c.getGreen() + 0.0722 * c.getBlue()) / 255.0; }

// The brightest pixel of an area of an image: a lit trace shows as a high peak.
double peakLuminance(const juce::Image& image, juce::Rectangle<int> area) {
    double peak = 0.0;
    area = area.getIntersection(image.getBounds());
    for (int y = area.getY(); y < area.getBottom(); ++y)
        for (int x = area.getX(); x < area.getRight(); ++x)
            peak = std::max(peak, luminance(image.getPixelAt(x, y)));
    return peak;
}

} // namespace

TEST_CASE("editor: the output monitor compares a held trace without changing the patch", "[editor][output-monitor]") {
    Rig rig;
    auto& scope = rig.editor->output().scope;
    const auto monitors = all<zui::OutputMonitor>(*rig.editor);
    REQUIRE(monitors.size() == 1);
    auto& monitor = *monitors.front();
    const auto patch = rig.processor.patchJson(true);
    rig.frames(3);
    CHECK_FALSE(scope.hasSignal());
    const juce::KeyPress enter(juce::KeyPress::returnKey);
    CHECK(scope.keyPressed(enter));
    CHECK(monitor.isVisible());
    zui::Button *capture = nullptr, *clear = nullptr, *zoom = nullptr;
    for (auto* button : all<zui::Button>(monitor)) {
        if (button->getTitle() == "Capture reference") capture = button;
        if (button->getTitle() == "Clear reference") clear = button;
        if (button->getTitle() == "4x zoom") zoom = button;
    }
    REQUIRE(capture != nullptr);
    REQUIRE(clear != nullptr);
    REQUIRE(zoom != nullptr);
    CHECK_FALSE(capture->isEnabled());
    rig.midi.addEvent(juce::MidiMessage::noteOn(1, 48, 0.9f), 0);
    rig.frames(10);
    REQUIRE(capture->isEnabled());
    CHECK(capture->keyPressed(enter));
    REQUIRE(scope.hasReference());
    const auto heldPeak = scope.peakText(true);
    CHECK(heldPeak == scope.peakText(false));
    rig.midi.addEvent(juce::MidiMessage::noteOff(1, 48), 0);
    rig.midi.addEvent(juce::MidiMessage::noteOn(1, 60, 0.6f), 0);
    rig.frames(12);
    CHECK(zoom->keyPressed(enter));
    CHECK(zoom->toggled());
    rig.snapshot("output_reference");
    CHECK(scope.peakText(true) == heldPeak);
    rig.editor->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
    CHECK_FALSE(monitor.isVisible());
    rig.editor->showPage(ZederiaEditor::Table);
    scope.onClick();
    CHECK(monitor.isVisible());
    CHECK(scope.hasReference());
    CHECK(clear->keyPressed(enter));
    CHECK_FALSE(scope.hasReference());
    CHECK_FALSE(clear->isEnabled());
    monitor.close.onClick();
    CHECK_FALSE(monitor.isVisible());
    CHECK(rig.processor.patchJson(true) == patch);
}

TEST_CASE("editor: a module that is off reads as off without colour, stays editable and follows host automation", "[editor][power]") {
    Rig rig; // Init: OSC 1 on, OSC 2 and 3 off, both filters off
    rig.editor->showPage(ZederiaEditor::Synth);
    rig.frames(3);
    auto* view1 = tableView(*rig.editor, 0);
    auto* view2 = tableView(*rig.editor, 1);
    REQUIRE(view1 != nullptr);
    REQUIRE(view2 != nullptr);
    CHECK(view1->drawnActive());
    CHECK_FALSE(view2->drawnActive());
    auto* card2 = cardWithPower(*rig.editor, "osc2.on");
    REQUIRE(card2 != nullptr);
    CHECK(card2->bypassed());
    CHECK_FALSE(cardWithPower(*rig.editor, "osc1.on")->bypassed());
    auto* level2 = visibleWithParam<zui::Knob>(*rig.editor, "osc2.level");
    auto* level1 = visibleWithParam<zui::Knob>(*rig.editor, "osc1.level");
    REQUIRE(level2 != nullptr);
    REQUIRE(level1 != nullptr);
    CHECK(level2->bypassed());
    CHECK_FALSE(level1->bypassed());
    auto* cutoff = visibleWithParam<zui::Knob>(*rig.editor, "filter1.cutoff");
    REQUIRE(cutoff != nullptr);
    CHECK(cutoff->bypassed());

    // In grayscale the oscillator that sounds is the one with the bright trace.
    auto image = zui::renderSnapshot(*rig.editor);
    const auto areaOf = [&](juce::Component& c) { return rig.editor->getLocalArea(&c, c.getLocalBounds()).reduced(8, 22); };
    const double lit = peakLuminance(image, areaOf(*view1)), off = peakLuminance(image, areaOf(*view2));
    INFO("peak luminance, on " << lit << ", off " << off);
    CHECK(lit > 0.9);
    CHECK(off < 0.65);

    // A bypassed module stays editable.
    const double before = rig.processor.plainValue(idx("osc2.level"));
    CHECK(level2->keyPressed(juce::KeyPress(juce::KeyPress::upKey)));
    CHECK(rig.processor.plainValue(idx("osc2.level")) > before);

    // Host automation switches OSC 2 on: the display, the header and the controls follow with the
    // table and position unchanged.
    auto* host = rig.processor.hostParameter(idx("osc2.on"));
    REQUIRE(host != nullptr);
    host->setValueNotifyingHost(1.0f);
    rig.frames(3);
    CHECK(view2->drawnActive());
    CHECK_FALSE(card2->bypassed());
    CHECK_FALSE(level2->bypassed());
    image = zui::renderSnapshot(*rig.editor);
    CHECK(peakLuminance(image, areaOf(*view2)) > 0.9);
    host->setValueNotifyingHost(0.0f);
    rig.frames(3);
    CHECK_FALSE(view2->drawnActive());
    CHECK(level2->bypassed());
}

TEST_CASE("editor: the wavetable view switches 3D and 2D with a control of its own and keeps the Table view through Classic", "[editor][wavetable]") {
    Rig rig;
    rig.editor->showPage(ZederiaEditor::Synth);
    rig.frames(2);
    auto* view = tableView(*rig.editor, 0);
    REQUIRE(view != nullptr);
    auto& button = view->viewButton();
    CHECK(button.isVisible());
    CHECK(button.getWantsKeyboardFocus());
    CHECK(button.getTitle().contains("3D"));
    CHECK(view->showing3d());
    // A click on the plot changes nothing; the control does, and the keyboard reaches it.
    view->mouseDown(mouse(*view, view->getLocalBounds().getCentre().toFloat()));
    CHECK(view->showing3d());
    CHECK(button.keyPressed(juce::KeyPress(juce::KeyPress::returnKey)));
    CHECK_FALSE(view->show3d);
    CHECK(button.text() == "2D");
    CHECK(button.keyPressed(juce::KeyPress(juce::KeyPress::spaceKey)));
    CHECK(view->show3d);
    // Table -> Classic -> Table: Classic draws its cycle and hides the control; a click on the
    // Classic plot does nothing; Table comes back in the view it had.
    rig.processor.session().setValue(idx("osc1.engine"), 1.0);
    rig.frames(2);
    CHECK_FALSE(view->showing3d());
    CHECK_FALSE(button.isVisible());
    view->mouseDown(mouse(*view, view->getLocalBounds().getCentre().toFloat()));
    rig.processor.session().setValue(idx("osc1.engine"), 0.0);
    rig.frames(2);
    CHECK(view->showing3d());
    CHECK(button.isVisible());
    // The same round trip from 2D.
    view->setShow3d(false);
    rig.processor.session().setValue(idx("osc1.engine"), 1.0);
    rig.frames(2);
    rig.processor.session().setValue(idx("osc1.engine"), 0.0);
    rig.frames(2);
    CHECK_FALSE(view->show3d);
    CHECK(button.text() == "2D");
    // Position and Level keep their places in Table and Classic.
    auto* level = visibleWithParam<zui::Knob>(*rig.editor, "osc1.level");
    REQUIRE(level != nullptr);
    const auto tableLevel = level->getBoundsInParent();
    const auto tablePosition = visibleWithParam<zui::Knob>(*rig.editor, "osc1.position")->getBoundsInParent();
    rig.processor.session().setValue(idx("osc1.engine"), 1.0);
    rig.frames(2);
    CHECK(level->getBoundsInParent() == tableLevel);
    auto* shape = visibleWithParam<zui::Knob>(*rig.editor, "osc1.classic.shape");
    REQUIRE(shape != nullptr);
    CHECK(shape->getBoundsInParent() == tablePosition);
    rig.snapshot("synth_osc1_classic");
    rig.processor.session().setValue(idx("osc1.engine"), 0.0);
    rig.frames(2);
}

TEST_CASE("editor: keys go down the same for the mouse, the computer keys and MIDI, and come back up", "[editor][keys][travel]") {
    Rig rig;
    rig.frames(2);
    auto& piano = rig.editor->keyboardLayer().piano();
    std::set<int> keysDown;
    bool buttonDown = false;
    piano.keyIsDown = [&](int code) { return keysDown.count(code) != 0; };
    piano.mouseIsDown = [&] { return buttonDown; };
    const auto centre = [&](int note) { return piano.keyBounds(note).getCentre().translated(0.0f, piano.isBlack(note) ? 0.0f : 20.0f); };
    // A black key repaints its shadow too: the area reaches below the key.
    CHECK(piano.paintArea(61).getBottom() > piano.keyBounds(61).getBottom() + 4.0f);
    CHECK(piano.paintArea(61).contains(piano.keyBounds(61).getSmallestIntegerContainer()));
    // The mouse.
    buttonDown = true;
    piano.mouseDown(mouse(piano, centre(60)));
    rig.frames(2);
    CHECK(piano.shownDown(60));
    // The computer keys: X plays D of the keys' octave; held with the mouse's C a neighbouring
    // white key; S plays the black key between them.
    rig.ctx().prefs.computerKeys = true;
    piano.setOctave(4); // Z is C4 (60)
    keysDown.insert('S');
    CHECK(rig.editor->keyPressed(juce::KeyPress('s')));
    rig.frames(2);
    CHECK(piano.shownDown(61));
    CHECK(piano.shownDown(60)); // a white key and the black key beside it, held together
    // MIDI from the host.
    rig.midi.addEvent(juce::MidiMessage::noteOn(1, 67, 0.8f), 0);
    rig.frames(2);
    CHECK(piano.shownDown(67));
    std::vector<zui::Finding> none;
    zui::writePng(zui::renderSnapshot(*rig.editor, &none), statesFolder().getChildFile("keys_held_mouse_computer_midi.png"));
    // Each comes back up: the mouse dragged off the keys, the computer key let go, the MIDI note off.
    piano.mouseDrag(mouse(piano, {-30.0f, 10.0f}, juce::ModifierKeys::leftButtonModifier));
    piano.mouseUp(mouse(piano, {-30.0f, 10.0f}));
    buttonDown = false;
    keysDown.clear();
    rig.editor->keyStateChanged(false);
    rig.midi.addEvent(juce::MidiMessage::noteOff(1, 67), 0);
    rig.frames(3);
    CHECK_FALSE(piano.shownDown(60));
    CHECK_FALSE(piano.shownDown(61));
    CHECK_FALSE(piano.shownDown(67));
    CHECK(piano.heldCount() == 0);
}

TEST_CASE("editor: page tabs are announced as selected, move with the arrow keys, and look apart from a module's tabs", "[editor][tabs][access]") {
    Rig rig;
    rig.editor->showPage(ZederiaEditor::Synth);
    rig.frames(1);
    zui::TabStrip* pages = nullptr;
    for (auto* t : all<zui::TabStrip>(*rig.editor))
        if (t->large)
            pages = t;
    REQUIRE(pages != nullptr);
    const auto state = [&](int i) { return pages->tab(i).createAccessibilityHandler()->getCurrentState(); };
    REQUIRE(pages->tab(0).createAccessibilityHandler()->getRole() == juce::AccessibilityRole::radioButton);
    CHECK(state(0).isChecked());
    CHECK_FALSE(state(1).isChecked());
    // Right on the SYNTH tab (where Tab brings the keyboard) shows FX, Left on FX goes back; Left on
    // the first tab stays there.
    CHECK(pages->tab(0).keyPressed(juce::KeyPress(juce::KeyPress::rightKey)));
    CHECK(rig.editor->currentPage() == ZederiaEditor::Fx);
    CHECK(state(1).isChecked());
    CHECK_FALSE(state(0).isChecked());
    CHECK(pages->tab(1).keyPressed(juce::KeyPress(juce::KeyPress::leftKey)));
    CHECK(rig.editor->currentPage() == ZederiaEditor::Synth);
    CHECK(pages->tab(0).keyPressed(juce::KeyPress(juce::KeyPress::leftKey)));
    CHECK(rig.editor->currentPage() == ZederiaEditor::Synth);
    // An arrow with Ctrl is not the tabs' (the editor's shortcuts and the computer keys keep it).
    CHECK_FALSE(pages->tab(0).keyPressed(juce::KeyPress(juce::KeyPress::rightKey, juce::ModifierKeys::ctrlModifier, 0)));
    // Enter on a tab shows its page (keyboard), and the selection follows pages shown from code.
    CHECK(pages->tab(1).keyPressed(juce::KeyPress(juce::KeyPress::returnKey)));
    CHECK(rig.editor->currentPage() == ZederiaEditor::Fx);
    CHECK(state(1).isChecked());
    rig.editor->showPage(ZederiaEditor::Synth);
    CHECK(state(0).isChecked());
    CHECK_FALSE(state(1).isChecked());
    // A module's tabs are a set of their own, also announced.
    zui::TabStrip* local = nullptr;
    for (auto* t : all<zui::TabStrip>(rig.editor->page(ZederiaEditor::Synth)))
        if (!t->large && zui::visibleWithin(*t, rig.editor))
            local = t;
    REQUIRE(local != nullptr);
    CHECK(local->tab(local->selected()).createAccessibilityHandler()->getCurrentState().isChecked());
}

TEST_CASE("editor: inside a host no click takes the keyboard except in a text field", "[editor][focus][host]") {
    // Inside FL Studio a click on a knob or a preset arrow used to take the keyboard, so Space no
    // longer started the song until the user clicked the host.
    {
        Rig standalone; // the Standalone and the tests: a click takes the keyboard, as before
        CHECK(standalone.editor->getMouseClickGrabsKeyboardFocus());
        int taking = 0;
        for (auto* w : all<zui::Widget>(*standalone.editor))
            taking += w->getWantsKeyboardFocus() && w->getMouseClickGrabsKeyboardFocus() ? 1 : 0;
        CHECK(taking > 0);
    }
    Rig rig(nullptr, true, true);
    CHECK_FALSE(rig.editor->getMouseClickGrabsKeyboardFocus());
    int widgets = 0, fields = 0;
    for (int page = 0; page < ZederiaEditor::NumPages; ++page) {
        rig.editor->showPage(page);
        rig.frames(1);
        for (auto* w : all<zui::Widget>(*rig.editor)) {
            INFO("page " << page << ": " << w->getTitle());
            CHECK_FALSE(w->getMouseClickGrabsKeyboardFocus());
            ++widgets;
        }
        for (auto* t : all<juce::TextEditor>(*rig.editor)) {
            INFO("page " << page << ": " << t->getTitle());
            CHECK(t->getMouseClickGrabsKeyboardFocus()); // typing a name or a search still works
            ++fields;
        }
    }
    CHECK(widgets > 100);
    CHECK(fields > 0);
}

TEST_CASE("editor: inside a host Up and Down step through the presets, in the Library list on that page", "[editor][host][library]") {
    Rig rig(nullptr, true, true);
    const auto current = [&] { return rig.processor.session().currentPreset().getFileNameWithoutExtension(); };
    // Elsewhere: by name, as the arrows beside the preset name (bass, pad, pluck).
    rig.editor->showPage(ZederiaEditor::Synth);
    rig.editor->browsePreset(1);
    CHECK(current() == "bass");
    rig.editor->browsePreset(1);
    CHECK(current() == "pad");
    rig.editor->browsePreset(-1);
    CHECK(current() == "bass");
    // On the Library page: the list's next and previous rows, selected and loaded.
    rig.editor->showPage(ZederiaEditor::Library);
    rig.frames(1);
    auto* library = dynamic_cast<zui::LibraryPage*>(&rig.editor->page(ZederiaEditor::Library));
    REQUIRE(library != nullptr);
    REQUIRE(library->resultCount() == 3);
    library->table().deselectAllRows();
    rig.editor->browsePreset(1);
    const auto first = current();
    CHECK(library->table().getSelectedRow() == 0);
    rig.editor->browsePreset(1);
    CHECK(library->table().getSelectedRow() == 1);
    CHECK(current() != first);
    rig.editor->browsePreset(-1);
    CHECK(library->table().getSelectedRow() == 0);
    CHECK(current() == first);
    rig.editor->browsePreset(-1); // the first row stays
    CHECK(library->table().getSelectedRow() == 0);
}

TEST_CASE("editor: the focus outline is for the keyboard, not for a click, code run by a click or the window coming back", "[editor][focus]") {
    // The focus callbacks as the framework calls them (no window here, and no key held while this runs).
    zui::Button button("Copy prompt");
    juce::Component& part = button;
    // Code moves the focus after a click (Copy prompt keeps it, the setup panel gives it to its first
    // tab, Client setup takes it back when the panel closes): no outline.
    part.focusGained(juce::Component::focusChangedDirectly);
    CHECK_FALSE(button.focusCueShown());
    // Tab brings it: the outline.
    part.focusLost(juce::Component::focusChangedByTabKey);
    part.focusGained(juce::Component::focusChangedByTabKey);
    CHECK(button.focusCueShown());
    // The window goes behind another one (taken away as by a click, nothing focused) and comes back:
    // the outline is as it was.
    part.focusLost(juce::Component::focusChangedByMouseClick);
    part.focusGained(juce::Component::focusChangedDirectly);
    CHECK(button.focusCueShown());
    // A click: no outline, and still none when the window comes back afterwards (a clicked piano roll).
    part.focusGained(juce::Component::focusChangedByMouseClick);
    CHECK_FALSE(button.focusCueShown());
    part.focusLost(juce::Component::focusChangedByMouseClick);
    part.focusGained(juce::Component::focusChangedDirectly);
    CHECK_FALSE(button.focusCueShown());
    // Code that moves the focus to another part and later back (not the window): judged afresh.
    part.focusGained(juce::Component::focusChangedByTabKey);
    part.focusLost(juce::Component::focusChangedDirectly);
    part.focusGained(juce::Component::focusChangedDirectly);
    CHECK_FALSE(button.focusCueShown());
}

TEST_CASE("editor: the dock's open graph keeps its name and tab while the routing selection changes", "[editor][dock][modulation]") {
    Rig rig;
    rig.editor->showPage(ZederiaEditor::Synth);
    rig.frames(1);
    std::map<juce::String, zui::DragChip*> chips;
    for (auto* c : all<zui::DragChip>(*rig.editor))
        chips[c->source()] = c;
    REQUIRE(chips.count("lfo2") == 1);
    // Open LFO 2: its chip is the open tab, the card says LFO 2, and it is chosen for routing.
    chips["lfo2"]->mouseUp(mouse(*chips["lfo2"], {5.0f, 5.0f}));
    rig.frames(1);
    auto& dock = rig.editor->dock();
    CHECK(dock.selected() == "lfo2");
    CHECK(chips["lfo2"]->isOpen());
    CHECK(rig.ctx().selectedSource == "lfo2");
    CHECK(dock.shownTitle() == "LFO 2");
    // A second click clears the routing selection; the graph stays LFO 2.
    chips["lfo2"]->mouseUp(mouse(*chips["lfo2"], {5.0f, 5.0f}));
    CHECK(rig.ctx().selectedSource.isEmpty());
    CHECK(dock.selected() == "lfo2");
    CHECK(chips["lfo2"]->isOpen());
    // Another source dropped on a control: that route is the one being edited, the graph is still LFO 2.
    auto* cutoff = visibleWithParam<zui::Knob>(*rig.editor, "filter1.cutoff");
    REQUIRE(cutoff != nullptr);
    cutoff->itemDropped(juce::DragAndDropTarget::SourceDetails("mod:env2", nullptr, {}));
    rig.frames(2);
    CHECK(rig.ctx().selectedSource == "env2");
    CHECK(dock.selected() == "lfo2");
    CHECK(chips["lfo2"]->isOpen());
    CHECK_FALSE(chips["env2"]->isOpen());
    REQUIRE(cutoff->arcs().size() == 1);
    CHECK(cutoff->arcs()[0].selected);
    // No chip draws in its source's colour along its edges: no ring around the routing selection
    // (Env 2) or the open tab (LFO 2), no bar under a macro that is not at zero.
    rig.processor.session().setValue(idx("macro1.value"), 0.3);
    rig.frames(3);
    REQUIRE(chips.count("macro1") == 1);
    const auto image = zui::renderSnapshot(*rig.editor);
    const auto edgeInk = [&](zui::DragChip& chip) {
        const juce::Colour ink = rig.ctx().sourceColour(chip.source());
        const auto box = rig.editor->getLocalArea(&chip, chip.getLocalBounds());
        int count = 0;
        for (int y = box.getY(); y < box.getBottom(); ++y)
            for (int x = box.getX(); x < box.getRight(); ++x) {
                if (box.reduced(3).contains(x, y))
                    continue; // the dot and the grip inside may wear the colour
                const auto p = image.getPixelAt(x, y);
                if (std::abs(p.getRed() - ink.getRed()) + std::abs(p.getGreen() - ink.getGreen()) + std::abs(p.getBlue() - ink.getBlue()) < 90)
                    ++count;
            }
        return count;
    };
    CHECK(edgeInk(*chips["env2"]) == 0);
    CHECK(edgeInk(*chips["lfo2"]) == 0);
    CHECK(edgeInk(*chips["macro1"]) == 0);
    rig.snapshot("dock_lfo2_open_env2_routing");
}

TEST_CASE("editor: the FX rack offers its first empty position, and a lane's list and strips agree", "[editor][fx]") {
    Rig rig;
    rig.editor->showPage(ZederiaEditor::Fx);
    auto& fx = dynamic_cast<zui::FxPage&>(rig.editor->page(ZederiaEditor::Fx));
    fx.select(1, 0); // Lane B, empty
    rig.frames(2);
    std::vector<zui::Button*> adds;
    for (auto* b : all<zui::Button>(fx))
        if (b->getTitle().startsWith("Add an effect at") && zui::visibleWithin(*b, rig.editor))
            adds.push_back(b);
    REQUIRE(adds.size() == 1);
    CHECK(adds[0]->getTitle() == "Add an effect at B1 of Lane B");
    rig.snapshot("fx_lane_b_empty");
    // Add two effects to Lane B, reorder and bypass one: the chain's row and the rack's strip say the same.
    REQUIRE(fx.insertEffect(1, 0, 0));
    REQUIRE(fx.insertEffect(1, 1, 1));
    rig.frames(2);
    REQUIRE(fx.slotCount(1) == 2);
    const int first = fx.slotType(1, 0), second = fx.slotType(1, 1);
    REQUIRE(fx.moveEffect(1, 1, 1, 0));
    rig.frames(2);
    CHECK(fx.slotType(1, 0) == second);
    CHECK(fx.slotType(1, 1) == first);
    rig.processor.session().setValue(Registry::get().fxSlotOn(1, 0), 0.0);
    rig.frames(2);
    adds.clear();
    for (auto* b : all<zui::Button>(fx))
        if (b->getTitle().startsWith("Add an effect at") && zui::visibleWithin(*b, rig.editor))
            adds.push_back(b);
    REQUIRE(adds.size() == 1);
    CHECK(adds[0]->getTitle() == "Add an effect at B3 of Lane B");
    // Both the strip's power and its controls read off; the row and the strip use the one switch.
    std::vector<zui::Toggle*> powers;
    for (auto* t : all<zui::Toggle>(fx))
        if (t->param() == Registry::get().fxSlotOn(1, 0) && zui::visibleWithin(*t, rig.editor))
            powers.push_back(t);
    REQUIRE(powers.size() == 1);
    CHECK(powers[0]->value() < 0.5);
    for (auto* k : all<zui::Knob>(fx))
        if (k->param() == Registry::get().fxSlotMix(1, 0))
            CHECK(k->bypassed());
    rig.snapshot("fx_lane_b_two_effects_first_bypassed");
    rig.processor.session().undo();
    rig.frames(2);
    CHECK(rig.processor.plainValue(Registry::get().fxSlotOn(1, 0)) >= 0.5);
}

TEST_CASE("editor: Lock rack shows the lock wherever it is set, and Replace with is one step", "[editor][fx]") {
    Rig rig;
    rig.editor->showPage(ZederiaEditor::Fx);
    auto& fx = dynamic_cast<zui::FxPage&>(rig.editor->page(ZederiaEditor::Fx));
    auto& session = rig.processor.session();
    rig.frames(2);
    zui::Button* lock = nullptr;
    for (auto* b : all<zui::Button>(fx))
        if (b->text() == "Lock rack")
            lock = b;
    REQUIRE(lock != nullptr);
    CHECK_FALSE(lock->toggled());
    // Set in the menu (or by a project): the button is lit, so a click on it unlocks what it shows.
    rig.processor.setRackLocked(true);
    session.sendChangeMessage();
    rig.frames(1);
    CHECK(lock->toggled());
    lock->onClick();
    CHECK_FALSE(rig.processor.rackLocked());
    rig.frames(1);
    CHECK_FALSE(lock->toggled());
    rig.processor.setRackLocked(true);
    juce::MemoryBlock project;
    rig.processor.getStateInformation(project);
    rig.processor.setRackLocked(false);
    rig.frames(1);
    REQUIRE_FALSE(lock->toggled());
    rig.processor.setStateInformation(project.getData(), static_cast<int>(project.getSize()));
    rig.frames(1);
    CHECK(lock->toggled());
    rig.processor.setRackLocked(false);

    // Replacing an effect took two undos, with an empty slot between them.
    const auto type = [](const char* id) { return Registry::get().effectIndex(id); };
    REQUIRE(fx.insertEffect(0, 0, type("drive")));
    REQUIRE(fx.insertEffect(0, 1, type("reverb")));
    rig.frames(2);
    session.setValue(Registry::get().fxSlotMix(0, 0), 0.4);
    REQUIRE(session.addRoute("lfo1", Registry::get().fxSlotMix(0, 0), 0.3) == 0);
    const Patch before = rig.processor.snapshot();
    const int step = session.history().current();
    REQUIRE(fx.replaceEffect(0, 0, type("chorus")));
    rig.frames(2);
    CHECK(session.history().current() == step + 1);
    CHECK(session.history().undoLabel() == "Replace Drive with Chorus in Lane A");
    CHECK(fx.slotType(0, 0) == type("chorus"));
    CHECK(fx.slotType(0, 1) == type("reverb"));
    CHECK(fx.slotCount(0) == 2);
    REQUIRE(session.undo());
    rig.frames(2);
    CHECK(rig.processor.snapshot() == before);
    REQUIRE(session.redo());
    CHECK(fx.slotType(0, 0) == type("chorus"));
    // In a full lane too.
    while (fx.slotCount(0) < zed::kNumFxSlots)
        REQUIRE(fx.insertEffect(0, fx.slotCount(0), type("utility")));
    REQUIRE(fx.replaceEffect(0, zed::kNumFxSlots - 1, type("delay")));
    CHECK(fx.slotCount(0) == zed::kNumFxSlots);
    CHECK(fx.slotType(0, zed::kNumFxSlots - 1) == type("delay"));
}

TEST_CASE("editor: an effect's row in the chain offers what its help says, presets too", "[editor][fx][menu]") {
    Rig rig;
    rig.editor->showPage(ZederiaEditor::Fx);
    auto& fx = dynamic_cast<zui::FxPage&>(rig.editor->page(ZederiaEditor::Fx));
    REQUIRE(fx.insertEffect(0, 0, Registry::get().effectIndex("chorus")));
    rig.frames(2);
    zui::Widget* row = nullptr;
    for (auto* w : all<zui::Widget>(fx))
        if (w->getTitle().contains("Lane A slot 1: Chorus"))
            row = w;
    REQUIRE(row != nullptr);
    row->mouseDown(mouse(*row, row->getLocalBounds().getCentre().toFloat(), juce::ModifierKeys::rightButtonModifier));
    auto* menu = juce::Component::getCurrentlyModalComponent();
    REQUIRE(menu != nullptr);
    juce::StringArray items;
    const std::function<void(juce::Component&)> read = [&](juce::Component& c) {
        if (auto* handler = c.getAccessibilityHandler())
            items.add(handler->getTitle());
        for (auto* child : c.getChildren())
            read(*child);
    };
    read(*menu);
    juce::PopupMenu::dismissAllActiveMenus();
    ztest::pumpMessages();
    INFO(items.joinIntoString(", "));
    for (const char* item : {"Edit", "Move to", "Replace with", "Save effect preset...", "Load effect preset", "Copy effect", "Paste effect here", "Remove"})
        CHECK(items.contains(item));
}

TEST_CASE("editor: the MOD page's actions follow the routes, the search and the selection", "[editor][mod]") {
    Rig rig;
    rig.editor->showPage(ZederiaEditor::Mod);
    auto& mod = dynamic_cast<zui::ModPage&>(rig.editor->page(ZederiaEditor::Mod));
    rig.frames(2);
    // No routes: Add route is the one action; nothing to select, replace, mute or remove; no inspector.
    CHECK(mod.addButton().accentStyle);
    CHECK(mod.addButton().isEnabled());
    for (auto* b : {&mod.replaceButton(), &mod.muteButton(), &mod.removeButton(), &mod.selectAllButton()})
        CHECK_FALSE(b->isEnabled());
    CHECK_FALSE(mod.inspectorShown());
    rig.snapshot("mod_no_routes");
    rig.processor.session().addRoute("lfo1", idx("filter1.cutoff"), 0.4);
    rig.processor.session().addRoute("env2", idx("osc1.position"), 0.3);
    rig.frames(2);
    CHECK(mod.selectAllButton().isEnabled());
    CHECK_FALSE(mod.removeButton().isEnabled());
    // A search that matches nothing: nothing to select, Clear search beside the message.
    mod.setSearch("reverb");
    rig.frames(1);
    CHECK(mod.shownRoutes().empty());
    CHECK_FALSE(mod.selectAllButton().isEnabled());
    CHECK(mod.clearSearchButton().isVisible());
    rig.snapshot("mod_search_no_match");
    mod.clearSearchButton().onClick();
    CHECK(mod.shownRoutes().size() == 2);
    CHECK_FALSE(mod.clearSearchButton().isVisible());
    // One checked row: the bulk actions apply to it.
    mod.setSelected(0, true);
    CHECK(mod.removeButton().isEnabled());
    CHECK(mod.muteButton().text() == "Mute selected");
    // Several: the actions say how many; Select all checks the rows on show, again clears them.
    mod.setSelected(1, true);
    CHECK(mod.muteButton().text() == "Mute 2 selected");
    CHECK(mod.selectAllButton().text() == "Clear selection");
    mod.selectAllButton().onClick();
    CHECK(mod.selectedRoutes().empty());
    CHECK_FALSE(mod.removeButton().isEnabled());
    mod.setSearch("lfo");
    mod.selectAllButton().onClick();
    CHECK(mod.selectedRoutes() == std::vector<int>{0}); // only the routes the search shows
    mod.setSearch("");
    // The inspector shows for a focused route only.
    mod.focusRoute(1);
    CHECK(mod.inspectorShown());
    rig.snapshot("mod_two_routes_focused");
    mod.muteButton().onClick();
    CHECK(rig.processor.routes()[0].mute);
}

TEST_CASE("editor: a tick on the MOD page stays with its route when others come and go", "[editor][mod]") {
    // Ticks were kept by place: when a route above went, each moved on to the next route, and Remove
    // selected then removed one that was never ticked.
    Rig rig;
    rig.editor->showPage(ZederiaEditor::Mod);
    auto& mod = dynamic_cast<zui::ModPage&>(rig.editor->page(ZederiaEditor::Mod));
    auto& session = rig.processor.session();
    const auto& reg = Registry::get();
    session.addRoute("lfo1", idx("filter1.cutoff"), 0.4);
    session.addRoute("env2", idx("osc1.position"), 0.3);
    session.addRoute("macro1", idx("osc1.fine"), 0.2);
    session.addRoute("macro2", idx("osc2.position"), 0.1);
    rig.frames(2);
    using S = std::vector<std::string>;
    const auto sources = [&] {
        S out;
        for (const auto& r : rig.processor.routes())
            out.push_back(r.source);
        return out;
    };
    // The ticked routes by their source: what the bulk actions take, and what the rows' boxes show.
    const auto ticked = [&] {
        S out, shown;
        const S names = sources();
        for (const int r : mod.selectedRoutes())
            out.push_back(names.at(static_cast<std::size_t>(r)));
        for (std::size_t r = 0; r < names.size(); ++r)
            for (auto* b : all<zui::Button>(mod))
                if (b->getTitle() == "Select route " + juce::String(static_cast<int>(r) + 1) && b->toggled())
                    shown.push_back(names[r]);
        CHECK(shown == out);
        return out;
    };
    REQUIRE(sources() == S{"lfo1", "env2", "macro1", "macro2"});
    mod.setSelected(1, true);
    mod.setSelected(3, true);
    REQUIRE(ticked() == S{"env2", "macro2"});

    // The first route goes, comes back with an undo and goes again: the ticks stay where they were set.
    session.removeRoute(0);
    rig.frames(2);
    CHECK(ticked() == S{"env2", "macro2"});
    session.undo();
    rig.frames(2);
    CHECK(ticked() == S{"env2", "macro2"});
    session.redo();
    rig.frames(2);
    CHECK(ticked() == S{"env2", "macro2"});
    // So does the route in the inspector.
    mod.focusRoute(2);
    session.removeRoute(1); // Macro 1, which has no tick
    rig.frames(2);
    CHECK(rig.ctx().focusRoute == 1);
    CHECK(ticked() == S{"env2", "macro2"});
    // A ticked route that goes itself takes its tick along, and comes back without one.
    session.removeRoute(0);
    rig.frames(2);
    CHECK(ticked() == S{"macro2"});
    CHECK(mod.removeButton().text() == "Remove selected");
    session.undo();
    rig.frames(2);
    CHECK(sources() == S{"env2", "macro2"});
    CHECK(ticked() == S{"macro2"});

    // An effect that leaves the rack takes its routes with it.
    const auto chorus = reg.effectIndex("chorus");
    session.edit("Add Chorus", [&](Patch& p) { return p.insertFxSlot(0, 0, chorus); });
    session.addRoute("lfo3", reg.fxSlotMix(0, 0), 0.2);
    session.addRoute("lfo4", idx("osc3.position"), 0.2);
    rig.frames(2);
    REQUIRE(sources() == S{"env2", "macro2", "lfo3", "lfo4"});
    mod.setSelected(3, true);
    session.edit("Remove Chorus", [&](Patch& p) { return p.removeFxSlot(0, 0); });
    rig.frames(2);
    CHECK(sources() == S{"env2", "macro2", "lfo4"});
    CHECK(ticked() == S{"macro2", "lfo4"});

    // An agent sends the whole patch back as text: the routes it left alone are the same routes.
    auto edited = loadPatch(savePatch(rig.processor.snapshot())).patch;
    keepRouteIds(edited, rig.processor.snapshot()); // as the agent link does
    edited.set("filter1.cutoff", 500.0);
    REQUIRE(session.applyAgentState("agent: edit", "agent", edited, false));
    rig.frames(2);
    CHECK(ticked() == S{"macro2", "lfo4"});
    // Remove selected removes the ticked routes and no other.
    mod.removeButton().onClick();
    rig.frames(2);
    CHECK(sources() == S{"env2"});
    CHECK(ticked().empty());
    CHECK_FALSE(mod.removeButton().isEnabled());

    // Another sound has other routes: no tick carries over, not even to the same route of the same preset.
    REQUIRE(rig.processor.loadPatchJson(zedtest::readText(zedtest::dataPath("patches/bass.zpreset"))).ok());
    rig.frames(2);
    REQUIRE_FALSE(rig.processor.routes().empty());
    CHECK(ticked().empty());
    mod.setSelected(0, true);
    REQUIRE(rig.processor.loadPatchJson(zedtest::readText(zedtest::dataPath("patches/bass.zpreset"))).ok());
    rig.frames(2);
    CHECK(ticked().empty());
}

TEST_CASE("editor: the workshop keeps the frame and the drawing shape in view through a stroke and its undo", "[editor][table]") {
    Rig rig;
    rig.editor->showPage(ZederiaEditor::Table);
    auto& table = dynamic_cast<zui::TablePage&>(rig.editor->page(ZederiaEditor::Table));
    rig.frames(1);
    // The common shapes are named for screen readers; the rarer ones sit in one labelled selector.
    const auto buttons = table.toolButtons();
    REQUIRE(buttons.size() == 10);
    for (auto* b : buttons)
        CHECK(b->getTitle().isNotEmpty());
    CHECK(buttons[3]->getTitle() == "Draw: Ramp up");
    CHECK(buttons[7]->getTitle() == "More shapes");
    CHECK(buttons[8]->latch); // Snap
    CHECK(buttons[8]->toggled());
    CHECK(buttons[9]->text() == "Grid 16");
    const auto beforeRulerDrag = table.table().frames[0];
    auto& wave = table.waveEditor();
    wave.mouseDown(mouse(wave, {40.0f, static_cast<float>(wave.getHeight() - 2)}));
    wave.mouseDrag(mouse(wave, {120.0f, 80.0f}));
    wave.mouseUp(mouse(wave, {120.0f, 80.0f}));
    CHECK(table.table().frames[0] == beforeRulerDrag);
    table.setFrame(1);
    buttons[3]->onClick(); // Ramp up
    CHECK(table.toolName() == "Ramp up");
    CHECK(buttons[3]->toggled());
    CHECK_FALSE(buttons[0]->toggled());
    const zed::Frame before = table.table().frames[1];
    table.apply("Draw on frame 2", [](zed::Wavetable& t) {
        zed::drawSegment(t.frames[1], 0.0, 0.5, zed::DrawShape::RampUp, -1.0f, 1.0f);
        return true;
    });
    rig.frames(1);
    CHECK(table.table().frames[1] != before);
    CHECK(table.frame() == 1);
    rig.snapshot("table_frame2_ramp");
    rig.processor.session().undo();
    rig.frames(2);
    CHECK(table.table().frames[1] == before);
    CHECK(table.frame() == 1);
    CHECK(table.toolName() == "Ramp up");
    CHECK(buttons[3]->toggled());
    // A shape from the selector seats the selector and names it.
    table.setTool("Arch up");
    CHECK(buttons[7]->toggled());
    CHECK(buttons[7]->text() == "Arch up");
    CHECK_FALSE(buttons[3]->toggled());
}

#ifdef _WIN32
TEST_CASE("editor: the workshop works on the frames picked with Ctrl and leaves those between them", "[editor][table]") {
    // Frames picked with Ctrl counted as the whole run from the first to the last: Delete, Crop, Duplicate,
    // Process and the formula took the frames between them too, which were not selected.
    Rig rig;
    rig.editor->showPage(ZederiaEditor::Table);
    auto& table = dynamic_cast<zui::TablePage&>(rig.editor->page(ZederiaEditor::Table));
    auto& session = rig.processor.session();
    auto five = std::make_shared<zed::Wavetable>();
    for (int f = 1; f <= 5; ++f) { // each frame a level of its own, 0.1 to 0.5, to tell them apart
        five->frames.emplace_back();
        five->frames.back().fill(static_cast<float>(f) * 0.1f);
    }
    table.replaceTable(five, "Five frames");
    rig.frames(2);
    using V = std::vector<int>;
    using Picked = std::set<int>;
    const auto levels = [&] {
        V out;
        for (const auto& f : table.table().frames)
            out.push_back(juce::roundToInt(f[0] * 10.0f));
        return out;
    };
    const auto undo = [&] {
        REQUIRE(session.undo());
        rig.frames(2);
        REQUIRE(levels() == V{1, 2, 3, 4, 5});
    };
    juce::Component* strip = nullptr;
    for (auto* w : all<zui::Widget>(table))
        if (w->getTitle() == "Frames")
            strip = w;
    REQUIRE(strip != nullptr);
    // A click on one frame, then Ctrl and a click on another.
    const auto pick = [&](int first, int second) {
        for (const auto& [frame, mods] : {std::pair{first, 0}, std::pair{second, static_cast<int>(juce::ModifierKeys::ctrlModifier)}}) {
            const juce::Point<float> at(static_cast<float>(frame * strip->getWidth() / static_cast<int>(table.table().size()) + 20), 20.0f);
            strip->mouseDown(mouse(*strip, at, juce::ModifierKeys(mods | juce::ModifierKeys::leftButtonModifier)));
            strip->mouseUp(mouse(*strip, at, juce::ModifierKeys(mods)));
        }
        REQUIRE(table.selection() == Picked{first, second});
    };
    const auto button = [&](const juce::String& text) {
        for (auto* b : all<zui::Button>(table))
            if (b->text() == text)
                return b;
        return static_cast<zui::Button*>(nullptr);
    };
    const auto press = [&](const juce::String& text) {
        auto* b = button(text);
        REQUIRE(b != nullptr);
        b->onClick();
        rig.frames(2);
    };
    REQUIRE(levels() == V{1, 2, 3, 4, 5});

    pick(0, 2);
    press("Delete");
    CHECK(levels() == V{2, 4, 5});
    CHECK(table.selection().size() == 1); // no other frame is left selected in their places
    undo();
    pick(3, 1);
    CHECK(strip->keyPressed(juce::KeyPress(juce::KeyPress::deleteKey)));
    rig.frames(2);
    CHECK(levels() == V{1, 3, 5});
    CHECK(table.selection().size() == 1);
    undo();
    pick(4, 1);
    press("Crop");
    CHECK(levels() == V{2, 5});
    undo();
    // A copy follows its frame, and the same frames stay selected.
    pick(0, 2);
    press("Duplicate");
    CHECK(levels() == V{1, 1, 2, 3, 3, 4, 5});
    CHECK(table.selection() == Picked{0, 3});
    undo();
    // Frames next to each other are copied as one run, as before.
    table.setFrame(1);
    table.setFrame(2, true);
    press("Duplicate");
    CHECK(levels() == V{1, 2, 3, 2, 3, 4, 5});
    CHECK(table.selection() == Picked{1, 2});
    undo();

    // Process > Flip polarity, the menu's fourth action.
    pick(0, 2);
    button("Process")->onClick();
    auto* menu = juce::Component::getCurrentlyModalComponent();
    REQUIRE(menu != nullptr);
    for (int i = 0; i < 4; ++i)
        menu->keyPressed(juce::KeyPress(juce::KeyPress::downKey));
    menu->keyPressed(juce::KeyPress(juce::KeyPress::returnKey));
    ztest::pumpMessages();
    rig.frames(2);
    CHECK(zui::str(session.history().label(session.history().current())).startsWith("Flip polarity"));
    CHECK(levels() == V{-1, 2, -3, 4, 5});
    undo();

    // The formula, on the selection: it writes its frames at full level.
    pick(1, 4);
    for (auto* field : all<zui::TextField>(table))
        if (field->getTitle() == "Formula")
            field->setText("0.7", false);
    press("All frames"); // to This frame
    press("This frame"); // to Selection
    press("Apply");
    CHECK(levels() == V{1, 10, 3, 4, 10});
    undo();
}

TEST_CASE("editor: an audition in the import wizard leaves the patch and its undo steps alone", "[editor][table][import]") {
    // The table that was auditioned went into the undo step before the import, so going back past
    // "Left to Osc 1, right to Osc 2" never brought back the table Osc 1 had.
    Rig rig;
    rig.editor->showPage(ZederiaEditor::Table);
    auto& table = dynamic_cast<zui::TablePage&>(rig.editor->page(ZederiaEditor::Table));
    auto& session = rig.processor.session();
    rig.frames(2);
    // A stereo file: four saw frames left, two cycles of a sine in each right.
    zed::WavData wav;
    wav.channels.assign(2, std::vector<float>(4 * zed::kFrameSize));
    for (std::size_t i = 0; i < wav.channels[0].size(); ++i) {
        const double x = static_cast<double>(i % zed::kFrameSize) / zed::kFrameSize;
        wav.channels[0][i] = static_cast<float>(1.0 - 2.0 * x);
        wav.channels[1][i] = static_cast<float>(std::sin(4.0 * 3.14159265358979 * x));
    }
    const juce::File file = rig.userFolder.getChildFile("Stereo.wav");
    const auto bytes = zed::encodeWavData(wav, zed::WavSampleFormat::Float32);
    REQUIRE(file.replaceWithData(bytes.data(), bytes.size()));
    const auto press = [&](const char* text) {
        for (auto* b : all<zui::Button>(table.importWizard()))
            if (b->text() == text) {
                b->onClick();
                return;
            }
        FAIL("no button " << text);
    };
    const auto settled = [&] {
        for (int i = 0; i < 400 && rig.processor.tableBuildPending(); ++i)
            juce::Thread::sleep(5);
        REQUIRE_FALSE(rig.processor.tableBuildPending());
        rig.frames(2);
    };
    const auto plays = [&](int osc) { return rig.processor.engine().table(osc) != nullptr ? rig.processor.engine().table(osc)->hash() : 0; };
    const Patch start = rig.processor.snapshot();
    const auto own = plays(0), second = plays(1);
    const int steps = session.history().size();

    // Auditioned: it sounds, and is in no undo step, project or edit.
    REQUIRE(table.showImport(file));
    press("Audition");
    settled();
    CHECK(plays(0) != own);
    CHECK(rig.processor.snapshot() == start);
    CHECK(session.history().size() == steps);
    CHECK_FALSE(session.modified());
    // Cancel: the oscillator plays its own table, which is still the one it names (not a copy in the patch).
    press("Cancel");
    settled();
    CHECK(plays(0) == own);
    CHECK(rig.processor.snapshot() == start);

    // Auditioned, another control turned meanwhile, then both channels kept: every step back is as it was.
    REQUIRE(table.showImport(file));
    press("Audition");
    settled();
    session.setValue(idx("osc1.level"), -17.0);
    const Patch turned = rig.processor.snapshot();
    press("Left to Osc 1, right to Osc 2");
    settled();
    const Patch imported = rig.processor.snapshot();
    REQUIRE(imported.tableData[0]);
    REQUIRE(imported.tableData[1]);
    CHECK(plays(0) != own);
    CHECK(plays(1) != second);
    CHECK(plays(0) != plays(1));
    REQUIRE(session.undo());
    settled();
    CHECK(rig.processor.snapshot() == turned);
    CHECK(plays(0) == own);
    CHECK(plays(1) == second);
    REQUIRE(session.undo());
    CHECK(rig.processor.snapshot() == start);
    REQUIRE(session.redo());
    REQUIRE(session.redo());
    settled();
    CHECK(rig.processor.snapshot() == imported);
    REQUIRE(session.jumpTo(0));
    settled();

    // Commit after an audition, one step.
    REQUIRE(table.showImport(file));
    press("Audition");
    settled();
    const int before = session.history().current();
    press("Commit");
    settled();
    CHECK(session.history().current() == before + 1);
    CHECK(rig.processor.snapshot().tableData[0]);
    REQUIRE(session.undo());
    settled();
    CHECK(rig.processor.snapshot() == start);
    CHECK(plays(0) == own);

    // Auditioned in Osc 1, then Osc 2 chosen at the page's top, and cancelled: each plays its own.
    REQUIRE(table.showImport(file));
    press("Audition");
    settled();
    table.setOsc(1);
    press("Cancel");
    settled();
    CHECK(plays(0) == own);
    CHECK(plays(1) == second);
    CHECK(rig.processor.snapshot() == start);
    // The window closed with an audition open.
    table.setOsc(0);
    REQUIRE(table.showImport(file));
    press("Audition");
    settled();
    REQUIRE(plays(0) != own);
    rig.base.reset();
    CHECK(plays(0) == own);
    CHECK(rig.processor.snapshot() == start);
}

TEST_CASE("editor: the import wizard's parts stand clear of each other", "[editor][table][import]") {
    // The box for the cycle's length lay over the right end of "Snap to zero crossings".
    Rig rig;
    rig.editor->showPage(ZederiaEditor::Table);
    auto& table = dynamic_cast<zui::TablePage&>(rig.editor->page(ZederiaEditor::Table));
    table.showImport();
    rig.frames(2);
    auto& wizard = table.importWizard();
    int parts = 0;
    for (auto* a : wizard.getChildren()) {
        if (!a->isVisible())
            continue;
        ++parts;
        INFO(a->getTitle() << " " << a->getBounds().toString());
        CHECK(wizard.getLocalBounds().contains(a->getBounds()));
        for (auto* b : wizard.getChildren())
            if (b != a && b->isVisible()) {
                INFO(b->getTitle() << " " << b->getBounds().toString());
                CHECK_FALSE(a->getBounds().intersects(b->getBounds()));
            }
    }
    CHECK(parts > 15);
    rig.snapshot("table_import");
}

TEST_CASE("editor: the workshop's menus open at their buttons", "[editor][table][menu]") {
    // They opened at the bottom left of the page, and Thin's under Reverse.
    Rig rig;
    rig.editor->showPage(ZederiaEditor::Table);
    auto& table = dynamic_cast<zui::TablePage&>(rig.editor->page(ZederiaEditor::Table));
    rig.frames(2);
    const auto menuOf = [&](const std::function<void()>& open) {
        open();
        auto* menu = juce::Component::getCurrentlyModalComponent();
        REQUIRE(menu != nullptr);
        const auto at = menu->getScreenBounds();
        juce::PopupMenu::dismissAllActiveMenus();
        ztest::pumpMessages();
        CHECK(juce::Component::getCurrentlyModalComponent() == nullptr);
        return at;
    };
    for (auto* tabs : all<zui::TabStrip>(table))
        if (tabs->getTitle() == "Workshop views")
            tabs->setSelected(2); // the formula view, for its Formulas button
    rig.frames(1);
    int tried = 0;
    for (const char* text : {"Export", "Morph", "Process", "Sort", "Resynth", "Thin", "Formulas"})
        for (auto* b : all<zui::Button>(table))
            if (b->text() == text) {
                INFO(text);
                const auto button = b->getScreenBounds();
                const auto menu = menuOf(b->onClick);
                // Against the button, below or above it, and beginning over it or ending there.
                CHECK((std::abs(menu.getY() - button.getBottom()) < 12 || std::abs(menu.getBottom() - button.getY()) < 12));
                CHECK(menu.getX() < button.getRight());
                CHECK(menu.getRight() > button.getX());
                ++tried;
            }
    CHECK(tried == 7);
}

// Where this program looks up GetAsyncKeyState, by which JUCE asks Windows whether a key is down.
extern "C" SHORT(WINAPI* __imp_GetAsyncKeyState)(int);

namespace {
// Presses keys in a window as a person does: Windows' messages for each key going down and coming up, and
// the key down in between. While one of these exists JUCE is told of its key instead of the keyboard's, so
// that nothing is typed elsewhere and whoever is at the computer does not disturb the test.
class Typist {
public:
    Typist() { answerWith(&isDown); }
    ~Typist() { answerWith(windows_); }
    Typist(const Typist&) = delete;
    Typist& operator=(const Typist&) = delete;
    void press(juce::Component& window, int key) const {
        REQUIRE(window.getPeer() != nullptr);
        const auto handle = static_cast<HWND>(window.getPeer()->getNativeHandle());
        const LPARAM scan = static_cast<LPARAM>(MapVirtualKeyW(static_cast<UINT>(key), MAPVK_VK_TO_VSC)) << 16;
        down_ = key;
        PostMessageW(handle, WM_KEYDOWN, static_cast<WPARAM>(key), scan | 1);
        dispatch();
        down_ = 0;
        PostMessageW(handle, WM_KEYUP, static_cast<WPARAM>(key), scan | static_cast<LPARAM>(0xC0000001));
        dispatch();
    }

private:
    static void dispatch() {
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
    static SHORT WINAPI isDown(int key) { return static_cast<SHORT>(key == down_ ? 0x8000 : 0); }
    static void answerWith(SHORT(WINAPI* function)(int)) {
        DWORD before = 0;
        VirtualProtect(&__imp_GetAsyncKeyState, sizeof(function), PAGE_READWRITE, &before);
        __imp_GetAsyncKeyState = function;
        VirtualProtect(&__imp_GetAsyncKeyState, sizeof(function), before, &before);
    }
    static inline int down_ = 0;
    SHORT(WINAPI* windows_)(int) = __imp_GetAsyncKeyState;
};
} // namespace

TEST_CASE("editor: every dialog that asks for a name takes what is typed at once, and Enter", "[editor][focus][dialog]") {
    // The first button had the keyboard: what was typed went nowhere, and Enter kept the old name.
    // Inside a host JUCE takes the keys from the host's message loop first, by a hook, and handles those
    // for a text box in another way: there Enter and Escape did nothing unless let go at once.
    const bool insideHost = GENERATE(false, true);
    INFO((insideHost ? "inside a host" : "in a window of its own"));
    const auto hook = insideHost ? std::make_unique<juce::detail::WindowsHooks>() : nullptr;
    const Typist typist;
    Rig rig;
    const auto presets = rig.userFolder.getChildFile("Presets").getChildFile("User Presets");
    const auto window = [] { return dynamic_cast<juce::AlertWindow*>(juce::Component::getCurrentlyModalComponent()); };
    const auto check = [&](const juce::String& title, const std::function<void()>& open) {
        INFO(title);
        open();
        ztest::pumpMessages(); // opened and settled, as when a person types
        REQUIRE(window() != nullptr);
        CHECK(window()->getName() == title);
        auto* box = window()->getTextEditor("name");
        REQUIRE(box != nullptr);
        CHECK(box->hasKeyboardFocus(false));
        CHECK(box->getText().isNotEmpty());
        CHECK(box->getHighlightedText() == box->getText());
    };
    // Types over what is selected and presses a key that closes the dialog.
    const auto typeAnd = [&](int last) {
        for (const char key : {'G', 'R', 'O', 'W', 'L'})
            typist.press(*window(), key);
        CHECK(window()->getTextEditorContents("name").equalsIgnoreCase("growl")); // Caps Lock may be on
        typist.press(*window(), last);
        ztest::pumpMessages();
        const bool closed = window() == nullptr;
        CHECK(closed);
        if (!closed) { // out of the way of the next one
            window()->exitModalState(0);
            ztest::pumpMessages();
        }
    };
    const auto click = [&](juce::Component& in, const juce::String& text) {
        return [&in, text] {
            for (auto* b : all<zui::Button>(in))
                if (b->text() == text) {
                    b->onClick();
                    return;
                }
            FAIL("no button " << text);
        };
    };
    rig.editor->showPage(ZederiaEditor::Table);
    check("Save table", click(rig.editor->page(ZederiaEditor::Table), "Save table"));
    typeAnd(VK_ESCAPE);
    CHECK(!rig.userFolder.getChildFile("Wavetables").getChildFile("growl.wav").exists());
    check("Save table", click(rig.editor->page(ZederiaEditor::Table), "Save table"));
    typeAnd(VK_RETURN);
    CHECK(rig.userFolder.getChildFile("Wavetables").getChildFile("growl.wav").existsAsFile());
    rig.editor->showPage(ZederiaEditor::Library);
    check("New folder", click(rig.editor->page(ZederiaEditor::Library), "New folder"));
    typeAnd(VK_RETURN);
    CHECK(presets.getChildFile("growl").isDirectory());
    check("Save preset", [&] { rig.editor->keyPressed(juce::KeyPress('s', juce::ModifierKeys::commandModifier, 0)); });
    typeAnd(VK_RETURN);
    CHECK(presets.getChildFile("growl.zpreset").existsAsFile());
    CHECK(rig.processor.session().currentPreset() == presets.getChildFile("growl.zpreset"));
    // Rename macro, by a double-click on the macro in the dock.
    rig.editor->showPage(ZederiaEditor::Synth);
    rig.frames(2);
    int renamed = 0;
    for (auto* chip : all<zui::DragChip>(*rig.editor)) {
        if (chip->source() != "macro3" || !chip->onDoubleClick)
            continue;
        check("Rename macro", chip->onDoubleClick);
        typeAnd(VK_RETURN);
        CHECK(juce::String(rig.processor.macroNames()[2]).equalsIgnoreCase("growl")); // Caps Lock may be on
        ++renamed;
    }
    CHECK(renamed > 0);
    CHECK(rig.processor.session().history().undoLabel() == "Rename macro 3");
}

TEST_CASE("editor: the frames as files ask before they replace files of those names", "[editor][table][export]") {
    Rig rig;
    rig.editor->showPage(ZederiaEditor::Table);
    auto& table = dynamic_cast<zui::TablePage&>(rig.editor->page(ZederiaEditor::Table));
    juce::String told;
    rig.ctx().notify = [&told](const juce::String& words) { told = words; };
    const juce::File folder = rig.userFolder.getChildFile("Cycles");
    folder.createDirectory();
    table.setFrame(0);
    table.setFrame(2, false, true); // the first and the third
    const auto window = [] { return dynamic_cast<juce::AlertWindow*>(juce::Component::getCurrentlyModalComponent()); };
    table.exportFrames(folder);
    CHECK(window() == nullptr);
    CHECK(folder.getNumberOfChildFiles(juce::File::findFiles) == 2);
    CHECK(told.startsWith("2 files written to "));
    const auto files = folder.findChildFiles(juce::File::findFiles, false);
    REQUIRE(files.size() == 2);
    REQUIRE(files[0].replaceWithText("mine"));
    told.clear();
    table.exportFrames(folder);
    ztest::pumpMessages(); // the question opens a moment later
    REQUIRE(window() != nullptr);
    CHECK(window()->getName() == "Replace files");
    CHECK(files[0].loadFileAsString() == "mine");
    window()->exitModalState(0);
    ztest::pumpMessages();
    CHECK(files[0].loadFileAsString() == "mine");
    CHECK(told.isEmpty());
    table.exportFrames(folder);
    ztest::pumpMessages();
    REQUIRE(window() != nullptr);
    window()->exitModalState(1);
    ztest::pumpMessages();
    CHECK(files[0].loadFileAsString() != "mine");
    table.setFrame(1);
    REQUIRE(files[1].deleteFile());
    REQUIRE(files[0].deleteFile());
    table.exportFrames(folder);
    CHECK(told.startsWith("1 file written to "));
}

TEST_CASE("editor: Save table asks before it replaces a table of that name", "[editor][table]") {
    // It wrote over a table of the same name without a word: the other table was gone, and every
    // oscillator and preset that used it played the new one.
    Rig rig;
    rig.editor->showPage(ZederiaEditor::Table);
    auto& table = dynamic_cast<zui::TablePage&>(rig.editor->page(ZederiaEditor::Table));
    rig.frames(2);
    zui::Button* save = nullptr;
    for (auto* b : all<zui::Button>(table))
        if (b->text() == "Save table")
            save = b;
    REQUIRE(save != nullptr);
    const auto window = [] { return dynamic_cast<juce::AlertWindow*>(juce::Component::getCurrentlyModalComponent()); };
    const auto answer = [&](int result) {
        REQUIRE(window() != nullptr);
        window()->exitModalState(result);
        ztest::pumpMessages();
        rig.frames(2);
    };
    const auto saveAs = [&](const juce::String& name) {
        save->onClick();
        REQUIRE(window() != nullptr);
        REQUIRE(window()->getTextEditor("name") != nullptr);
        window()->getTextEditor("name")->setText(name);
        answer(1);
    };
    const juce::File file = rig.userFolder.getChildFile("Wavetables").getChildFile("Growl.wav");
    const auto bytes = [&] {
        juce::MemoryBlock data;
        file.loadFileAsData(data);
        return data;
    };
    const auto osc = [&](int o) {
        const Patch p = rig.processor.snapshot();
        return p.tables[static_cast<std::size_t>(o)] + (p.tableData[static_cast<std::size_t>(o)] ? " edited" : "");
    };
    const auto thin = [](zed::Wavetable& t) { return zed::thinFrames(t, 2); };

    // A new name: saved at once, and the oscillator plays it by that name.
    saveAs("Growl");
    CHECK(window() == nullptr);
    REQUIRE(file.existsAsFile());
    CHECK(osc(0) == "user:Growl");
    const auto first = bytes();

    // Another oscillator's table under that name (Windows does not tell capitals apart): asked first.
    table.setOsc(1);
    table.apply("Thin frames", thin);
    REQUIRE(osc(1) == " edited");
    saveAs("growl");
    REQUIRE(window() != nullptr);
    CHECK(window()->getName() == "Replace table");
    CHECK(bytes() == first);
    answer(0); // Cancel: the file and the oscillator stay as they were
    CHECK(window() == nullptr);
    CHECK(bytes() == first);
    CHECK(osc(1) == " edited");
    saveAs("Growl");
    REQUIRE(window() != nullptr);
    const auto hash = [&](int o) { return rig.processor.engine().table(o)->hash(); };
    const auto playedBefore = hash(0);
    answer(1); // Replace
    CHECK(window() == nullptr);
    CHECK(bytes() != first);
    CHECK(osc(1) == "user:Growl");
    // Osc 1, which plays Growl by name, plays the new one at once, not first when the project opens again.
    CHECK(osc(0) == "user:Growl");
    CHECK(hash(0) != playedBefore);
    CHECK(hash(0) == hash(1));

    // The first oscillator's own table, edited and saved under its name again: other sounds may use it.
    const auto second = bytes();
    table.setOsc(0);
    table.apply("Thin frames", [](zed::Wavetable& t) { return zed::thinFrames(t, 3); });
    saveAs("Growl");
    REQUIRE(window() != nullptr);
    CHECK(bytes() == second);
    answer(1);
    CHECK(bytes() != second);
}
#endif

TEST_CASE("editor: the step lane shows the stored pattern neutral, its bypass, and the step that sounds", "[editor][play]") {
    Rig rig("arp_fx.zpreset"); // its arpeggiator is on
    rig.editor->showPage(ZederiaEditor::Play);
    auto& play = dynamic_cast<zui::PlayPage&>(rig.editor->page(ZederiaEditor::Play));
    rig.frames(2);
    // Stopped: no key held, no step lit.
    CHECK(rig.processor.engine().arpStep() < 0);
    rig.snapshot("play_arp_stopped");
    // Running: a held chord plays the lane; the step that sounded is the one marked.
    rig.midi.addEvent(juce::MidiMessage::noteOn(1, 60, 0.8f), 0);
    rig.midi.addEvent(juce::MidiMessage::noteOn(1, 64, 0.8f), 0);
    rig.frames(12);
    const int playing = rig.processor.engine().arpStep();
    CHECK(playing >= 0);
    CHECK(playing < static_cast<int>(rig.processor.plainValue(idx("arp.steps"))));
    rig.snapshot("play_arp_running");
    // Bypassed: the header says so, nothing is marked, the pattern can still be edited.
    rig.processor.session().setValue(idx("arp.on"), 0.0);
    rig.frames(4);
    CHECK(rig.processor.engine().arpStep() < 0);
    auto* arp = cardWithPower(play, "arp.on");
    REQUIRE(arp != nullptr);
    CHECK(arp->bypassed());
    auto& lane = play.stepLane();
    lane.grabKeyboardFocus();
    zed::ArpPattern before;
    rig.processor.readDocument([&](const zed::Patch& p) { before = p.arpPatterns[0]; });
    lane.keyPressed(juce::KeyPress(juce::KeyPress::downKey)); // lowers the focused step's velocity
    zed::ArpPattern after;
    rig.processor.readDocument([&](const zed::Patch& p) { after = p.arpPatterns[0]; });
    CHECK(after.step(0).velocity < before.step(0).velocity);
    rig.snapshot("play_arp_bypassed");
    rig.midi.addEvent(juce::MidiMessage::noteOff(1, 60), 0);
    rig.midi.addEvent(juce::MidiMessage::noteOff(1, 64), 0);
    rig.frames(2);
}

TEST_CASE("editor: the library says what is empty, with the action beside it, and shows its tools for a selection", "[editor][library]") {
    {
        Rig empty(nullptr, false); // no presets at all
        empty.editor->showPage(ZederiaEditor::Library);
        auto& lib = dynamic_cast<zui::LibraryPage&>(empty.editor->page(ZederiaEditor::Library));
        lib.rescan();
        CHECK(lib.emptyState() == zui::LibraryPage::Empty::Library);
        REQUIRE(lib.emptyAction() != nullptr);
        CHECK(lib.emptyAction()->text() == "Import pack");
        CHECK(lib.emptyMessage().startsWith("No presets yet"));
        CHECK_FALSE(lib.selectionToolsShown());
        empty.snapshot("library_empty");
        // The message is in front of the list: its pixels are not the list's background.
        empty.frames(1);
    }
    Rig rig(nullptr, true);
    rig.editor->showPage(ZederiaEditor::Library);
    auto& lib = dynamic_cast<zui::LibraryPage&>(rig.editor->page(ZederiaEditor::Library));
    lib.rescan();
    REQUIRE(lib.resultCount() == 3);
    CHECK(lib.emptyState() == zui::LibraryPage::Empty::None);
    CHECK(lib.emptyAction() == nullptr);
    CHECK_FALSE(lib.selectionToolsShown());
    // An empty folder.
    lib.setFolder("Bass");
    CHECK(lib.emptyState() == zui::LibraryPage::Empty::Folder);
    CHECK(lib.emptyAction()->text() == "Show all presets");
    rig.snapshot("library_empty_folder");
    lib.emptyAction()->onClick();
    CHECK(lib.folder().isEmpty());
    CHECK(lib.resultCount() == 3);
    // A search with no match.
    lib.setQuery("type:choir");
    CHECK(lib.emptyState() == zui::LibraryPage::Empty::Search);
    CHECK(lib.emptyAction()->text() == "Clear search");
    rig.snapshot("library_no_match");
    lib.emptyAction()->onClick();
    CHECK(lib.resultCount() == 3);
    // A selection shows the tools that edit it.
    lib.selectRow(0);
    CHECK(lib.selectionToolsShown());
    rig.snapshot("library_selected");
}

TEST_CASE("editor: the AGENT page's permissions are checkboxes for every agent, and the link switch is not the setup action", "[editor][agent]") {
    Rig rig;
    rig.editor->showPage(ZederiaEditor::Agent);
    rig.frames(2);
    auto& agent = rig.editor->page(ZederiaEditor::Agent);
    std::vector<zui::Button*> checkboxes, switches;
    zui::Button* setup = nullptr;
    for (auto* b : all<zui::Button>(agent)) {
        if (!zui::visibleWithin(*b, rig.editor))
            continue;
        if (b->checkbox)
            checkboxes.push_back(b);
        if (b->switchStyle)
            switches.push_back(b);
        if (b->text() == "Client setup")
            setup = b;
    }
    // Six saved permissions, readable with the link off: each a checkbox announcing its state.
    CHECK_FALSE(rig.processor.agentLink().enabled());
    REQUIRE(checkboxes.size() == 6);
    const auto saved = zed::link::loadPermissions();
    const bool values[] = {saved.readPatch, saved.editPatch, saved.writeZederia, saved.writeElsewhere, saved.audition, saved.readSamples};
    for (std::size_t i = 0; i < 6; ++i) {
        const auto handler = checkboxes[i]->createAccessibilityHandler();
        CHECK(handler->getRole() == juce::AccessibilityRole::toggleButton);
        CHECK(handler->getCurrentState().isCheckable());
        CHECK(handler->getCurrentState().isChecked() == values[i]);
    }
    // The link: a switch with its state beside it. Setup: an action that only opens the panel.
    REQUIRE(switches.size() == 1);
    CHECK(switches[0]->text() == "This instance: off");
    REQUIRE(setup != nullptr);
    CHECK_FALSE(setup->switchStyle);
    CHECK_FALSE(setup->accentStyle);
    setup->onClick();
    CHECK(dynamic_cast<zui::AgentPage&>(agent).connectShown());
    CHECK_FALSE(rig.processor.agentLink().enabled()); // opening setup switched nothing on
    dynamic_cast<zui::AgentPage&>(agent).showConnect(false);
    rig.snapshot("agent_link_off");
}

namespace {

// A clip of `notes` sixteenths across `bars` bars, one note a step, in slot 1.
zed::Clip steps(int bars, int notes, double tempo = 120.0) {
    zed::Clip c;
    c.name = "Steps";
    c.bars = bars;
    c.tempo = tempo;
    for (int i = 0; i < notes; ++i)
        c.notes.push_back({i * 0.25, 0.2, 48 + (i * 7) % 24, 0.5 + 0.4 * ((i % 4) / 3.0)});
    return c;
}

zui::Widget* widgetTitled(juce::Component& root, const juce::String& title) {
    for (auto* w : all<zui::Widget>(root))
        if (w->getTitle() == title)
            return w;
    return nullptr;
}

} // namespace

TEST_CASE("editor: the clip player opens to full screen over the dock and the keyboard, and comes back", "[editor][play][fullscreen]") {
    for (const bool host : {false, true}) {
        INFO((host ? "inside a host" : "Standalone"));
        Rig rig("arp_fx.zpreset", false, host);
        rig.processor.session().edit("A clip", [](zed::Patch& p) {
            p.clips[0] = steps(2, 32);
            return true;
        });
        rig.editor->showPage(ZederiaEditor::Play);
        rig.frames(2);
        auto* play = dynamic_cast<zui::PlayPage*>(&rig.editor->page(ZederiaEditor::Play));
        REQUIRE(play != nullptr);
        const auto pageArea = rig.editor->pageArea();
        CHECK(play->getBounds() == pageArea);
        CHECK(rig.editor->dock().isVisible());
        CHECK(rig.editor->keyboardLayer().isVisible());
        play->setFullScreen(true);
        rig.frames(2);
        CHECK(play->fullScreen());
        CHECK_FALSE(rig.editor->dock().isVisible());
        CHECK_FALSE(rig.editor->keyboardLayer().isVisible());
        CHECK(play->getY() == pageArea.getY());
        CHECK(play->getBottom() == pageArea.getBottom() + zui::kDockHeight + zui::kKeyboardHeight);
        CHECK(play->clipCard().getBounds() == play->getLocalBounds());
        // Sync only where a host gives a tempo to follow.
        auto* sync = visibleWithParam<zui::Toggle>(*rig.editor, "clip.sync");
        CHECK((sync != nullptr) == host);
        // Clean at every scale and at the larger text sizes.
        const juce::String where = host ? "_host" : "";
        for (const int scale : {100, 150, 200}) {
            rig.editor->setScalePercent(scale);
            rig.snapshot("play_full_" + juce::String(scale) + where);
        }
        rig.editor->setScalePercent(100);
        for (const int size : {150, 120}) {
            rig.ctx().prefs.textSize = size;
            rig.editor->applyTheme();
            rig.snapshot("play_full_100_text" + juce::String(size) + where);
        }
        // Another page brings the dock and the keyboard back; the PLAY page keeps its full screen.
        rig.editor->showPage(ZederiaEditor::Synth);
        rig.frames(1);
        CHECK(rig.editor->dock().isVisible());
        CHECK(rig.editor->keyboardLayer().isVisible());
        rig.editor->showPage(ZederiaEditor::Play);
        rig.frames(1);
        CHECK_FALSE(rig.editor->dock().isVisible());
        // The editor opens again as it was left (a host closes one before it opens another).
        rig.base.reset();
        rig.base.reset(rig.processor.createEditor());
        rig.editor = dynamic_cast<ZederiaEditor*>(rig.base.get());
        REQUIRE(rig.editor != nullptr);
        rig.frames(2);
        CHECK(rig.editor->currentPage() == ZederiaEditor::Play);
        play = dynamic_cast<zui::PlayPage*>(&rig.editor->page(ZederiaEditor::Play));
        REQUIRE(play != nullptr);
        CHECK(play->fullScreen());
        CHECK_FALSE(rig.editor->dock().isVisible());
        // Escape comes back (after closing what is open over the page first).
        rig.editor->showPalette();
        CHECK(rig.editor->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)));
        CHECK(play->fullScreen());
        CHECK(rig.editor->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)));
        rig.frames(1);
        CHECK_FALSE(play->fullScreen());
        CHECK(rig.editor->dock().isVisible());
        CHECK(rig.editor->keyboardLayer().isVisible());
        CHECK(play->getBounds() == rig.editor->pageArea());
        rig.snapshot("play_after_full" + where);
    }
}

TEST_CASE("editor: a playing clip repaints a strip about its playhead, and nothing while paused or stopped", "[editor][play][fullscreen][frames]") {
    Rig rig;
    rig.processor.session().edit("A clip", [](zed::Patch& p) {
        p.clips[0] = steps(4, 64);
        return true;
    });
    rig.editor->showPage(ZederiaEditor::Play);
    auto& play = dynamic_cast<zui::PlayPage&>(rig.editor->page(ZederiaEditor::Play));
    play.setFullScreen(true);
    rig.frames(30);
    // The header's meter and scope move with the sound (and its release after Pause and Stop) as on
    // every page: what counts here is what the page repaints.
    const auto pageArea = rig.editor->getLocalArea(&play, play.getLocalBounds());
    const auto onPage = [&](std::vector<juce::Rectangle<int>> dirty) {
        std::erase_if(dirty, [&](const juce::Rectangle<int>& r) { return !pageArea.intersects(r); });
        return dirty;
    };
    const auto quiet = [&] {
        for (int i = 0; i < 6; ++i) {
            rig.buffer.clear();
            rig.processor.processBlock(rig.buffer, rig.midi);
            const auto dirty = onPage(rig.editor->tickFrame());
            for (const auto& r : dirty)
                UNSCOPED_INFO("repainted " << r.toString());
            CHECK(dirty.empty());
        }
    };
    quiet(); // stopped
    play.togglePlay();
    rig.frames(2);
    REQUIRE(rig.processor.engine().clipPlaying());
    // Playing: each frame a narrow strip where the playhead was and is, and the keys that change.
    const auto& roll = play.pianoRoll();
    const auto rollArea = rig.editor->getLocalArea(&roll, roll.getLocalBounds());
    long long area = 0;
    int frames = 0, moved = 0;
    for (int f = 0; f < 40; ++f) {
        for (int b = 0; b < 3; ++b) { // about 32 ms of sound between frames
            rig.buffer.clear();
            rig.processor.processBlock(rig.buffer, rig.midi);
        }
        const auto dirty = onPage(rig.editor->tickFrame());
        ++frames;
        moved += dirty.empty() ? 0 : 1;
        for (const auto& r : dirty) {
            area += static_cast<long long>(r.getWidth()) * r.getHeight();
            CHECK(rollArea.contains(r)); // the roll, nothing else on the page
        }
    }
    CHECK(moved > frames / 2);
    const long long rollPixels = static_cast<long long>(roll.getWidth()) * roll.getHeight();
    INFO("repainted " << area / frames << " px a frame of the roll's " << rollPixels);
    CHECK(area / frames < rollPixels / 20);
    // Pressed again it stops, as FL Studio's Space does: the playhead goes back to its marker, and then
    // nothing repaints. Play starts from the marker again, not from where it stopped.
    const double reached = rig.processor.engine().clipPosition();
    CHECK(reached > 0.5);
    play.togglePlay();
    rig.frames(2);
    CHECK_FALSE(rig.processor.engine().clipPlaying());
    CHECK_FALSE(rig.processor.engine().clipPaused());
    CHECK(rig.processor.engine().clipPosition() < 0.0);
    quiet();
    play.togglePlay();
    rig.frames(1);
    CHECK(rig.processor.engine().clipPlaying());
    CHECK(rig.processor.engine().clipPosition() < 0.1);
    play.stopPlay();
    rig.frames(2);
    CHECK(rig.processor.engine().clipPosition() < 0.0);
    quiet();
}

TEST_CASE("editor: the playhead marker moves with a click or a drag in the ruler, and Play starts from it", "[editor][play][fullscreen]") {
    for (const bool full : {true, false}) {
        Rig rig;
        rig.processor.session().edit("A clip", [](zed::Patch& p) {
            p.clips[0] = steps(4, 64);
            return true;
        });
        rig.editor->showPage(ZederiaEditor::Play);
        auto& play = dynamic_cast<zui::PlayPage&>(rig.editor->page(ZederiaEditor::Play));
        play.setFullScreen(full);
        rig.frames(3);
        auto& roll = play.pianoRoll();
        // The ruler is the strip over the rows: in full screen under the overview, on the page the bar
        // numbers. Its x for a beat comes from the roll's own mapping, read back through a click.
        const float rulerY = full ? 4.0f + 20.0f + 9.0f : 4.0f + 8.0f;
        const auto pressAt = [&](float x, juce::ModifierKeys mods = {}) {
            roll.mouseDown(mouse(roll, {x, rulerY}, mods.withFlags(juce::ModifierKeys::leftButtonModifier)));
            roll.mouseUp(mouse(roll, {x, rulerY}, mods));
        };
        INFO((full ? "full screen" : "on the page"));
        // A click well into the clip: the marker comes there, on the snap's grid (a sixteenth).
        pressAt(roll.getWidth() * 0.5f);
        rig.frames(1);
        double marker = 0.0;
        {
            play.togglePlay();
            rig.frames(1);
            REQUIRE(rig.processor.engine().clipPlaying());
            marker = rig.processor.engine().clipPosition();
            play.togglePlay();
            rig.frames(1);
        }
        CHECK(marker > 2.0);
        CHECK(marker < 14.0);
        // Play again starts from the same marker, not from where it stopped.
        play.togglePlay();
        rig.frames(1);
        CHECK(std::abs(rig.processor.engine().clipPosition() - marker) < 0.05);
        // A drag in the ruler while it plays takes the run along.
        roll.mouseDown(mouse(roll, {roll.getWidth() * 0.5f, rulerY}, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier)));
        roll.mouseDrag(mouse(roll, {roll.getWidth() * 0.25f, rulerY}, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier)));
        roll.mouseUp(mouse(roll, {roll.getWidth() * 0.25f, rulerY}));
        rig.frames(1);
        CHECK(rig.processor.engine().clipPlaying());
        CHECK(rig.processor.engine().clipPosition() < marker - 1.0);
        play.togglePlay();
        rig.frames(1);
        CHECK_FALSE(rig.processor.engine().clipPlaying());
        // Stop with nothing playing puts the marker back at the start.
        play.stopPlay();
        play.togglePlay();
        rig.frames(1);
        CHECK(rig.processor.engine().clipPosition() < 0.05);
        play.stopPlay();
        rig.frames(1);
    }
}

TEST_CASE("editor: full screen sets the clip's tempo and length, plays with Alt, and copies clips", "[editor][play][fullscreen][clipboard]") {
    Rig rig;
    rig.processor.session().edit("A clip", [](zed::Patch& p) {
        p.clips[0] = steps(1, 8, 140.0);
        return true;
    });
    rig.editor->showPage(ZederiaEditor::Play);
    auto& play = dynamic_cast<zui::PlayPage&>(rig.editor->page(ZederiaEditor::Play));
    play.setFullScreen(true);
    rig.frames(2);
    // BPM: the wheel steps it, a typed value sets it; each is a step to undo.
    auto* bpm = widgetTitled(play, "BPM");
    REQUIRE(bpm != nullptr);
    CHECK(zui::visibleWithin(*bpm, rig.editor));
    juce::MouseWheelDetails up{};
    up.deltaY = 0.25f;
    bpm->mouseWheelMove(mouse(*bpm, {20.0f, 20.0f}), up);
    CHECK(rig.processor.clip(0).tempo == 141.0);
    auto handler = bpm->createAccessibilityHandler();
    REQUIRE(handler->getValueInterface() != nullptr);
    CHECK(handler->getValueInterface()->getCurrentValueAsString() == "141");
    handler->getValueInterface()->setValueAsString("92.5");
    CHECK(rig.processor.clip(0).tempo == 92.5);
    rig.processor.session().undo();
    CHECK(rig.processor.clip(0).tempo == 141.0);
    rig.processor.session().undo();
    CHECK(rig.processor.clip(0).tempo == 140.0);
    // The tempo goes out with the MIDI file.
    const auto file = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("zederia_test_full_" + juce::Uuid().toString() + ".mid");
    REQUIRE(play.exportClipFile(file));
    {
        juce::MemoryBlock data;
        REQUIRE(file.loadFileAsData(data));
        zed::Clip read;
        std::string error;
        REQUIRE(zed::midi::clipFromFile(std::span(static_cast<const std::uint8_t*>(data.getData()), data.getSize()), read, error));
        CHECK(read.tempo == Catch::Approx(140.0).margin(0.01));
    }
    file.deleteFile();
    // Bars: longer, and a note drawn after the end makes the clip longer still.
    auto* bars = widgetTitled(play, "Bars");
    REQUIRE(bars != nullptr);
    bars->mouseWheelMove(mouse(*bars, {60.0f, 10.0f}), up);
    CHECK(rig.processor.clip(0).bars == 2.0);
    // Alt pressed and let go plays and stops the clip; Alt with a click does not.
    rig.editor->modifierKeysChanged(juce::ModifierKeys(juce::ModifierKeys::altModifier));
    rig.editor->modifierKeysChanged(juce::ModifierKeys());
    rig.frames(2);
    CHECK(rig.processor.engine().clipPlaying());
    rig.editor->modifierKeysChanged(juce::ModifierKeys(juce::ModifierKeys::altModifier));
    rig.editor->modifierKeysChanged(juce::ModifierKeys());
    rig.frames(2);
    CHECK_FALSE(rig.processor.engine().clipPlaying());
    rig.editor->modifierKeysChanged(juce::ModifierKeys(juce::ModifierKeys::altModifier));
    rig.editor->mouseDown(mouse(*bpm, {5.0f, 5.0f}, juce::ModifierKeys(juce::ModifierKeys::altModifier | juce::ModifierKeys::leftButtonModifier)));
    rig.editor->modifierKeysChanged(juce::ModifierKeys());
    rig.frames(2);
    CHECK_FALSE(rig.processor.engine().clipPlaying());
    // Copy clip and Paste clip carry a clip to another slot. The clipboard holds the clip for hosts as
    // well, as a Standard MIDI File and as its MIDI file; Copy to DAW puts it there the same way.
    auto* copy = dynamic_cast<zui::Button*>(widgetTitled(play, "Copy clip"));
    auto* paste = dynamic_cast<zui::Button*>(widgetTitled(play, "Paste clip"));
    REQUIRE(copy != nullptr);
    REQUIRE(paste != nullptr);
    copy->onClick();
    CHECK(zui::midiOnClipboard() == rig.processor.exportClip(0));
    CHECK(zui::filesOnClipboard().size() == 1);
    rig.processor.session().setValue(idx("clip.slot"), 3);
    rig.frames(1);
    CHECK(rig.processor.clip(2).notes.empty());
    paste->onClick();
    CHECK(rig.processor.clip(2).notes == rig.processor.clip(0).notes);
    CHECK(rig.processor.clip(2).tempo == rig.processor.clip(0).tempo);
    juce::String message;
    REQUIRE(play.copyClipForHost(message));
    const auto files = zui::filesOnClipboard();
    REQUIRE(files.size() == 1);
    CHECK(files[0].endsWithIgnoreCase("Steps.mid"));
    CHECK(juce::File(files[0]).existsAsFile());
    CHECK(zui::midiOnClipboard() == rig.processor.exportClip(2));
    CHECK(rig.processor.session().clipboardClass() == "clip"); // Paste clip reads it too
#ifdef _WIN32
    // Inside FL Studio with its piano roll open, Copy to DAW drops the clip's MIDI file there.
    {
        ztest::FakeFlStudio fl;
        REQUIRE(fl.ready());
        juce::String told;
        rig.ctx().notify = [&told](const juce::String& words) { told = words; };
        const auto dropped = [&](int drops) { // waits for that many drops, and a while for one too many
            for (int round = 0; round < 40 && fl.target.drops < drops; ++round)
                ztest::pumpMessages();
            for (int round = 0; round < 10; ++round)
                ztest::pumpMessages();
            return fl.target.drops == drops;
        };
        // The pattern has notes: the clip's come beside them, every time.
        std::vector<int> pattern = {31, 33};
        fl.pattern = pattern;
        const auto withClip = [&] {
            for (const auto& n : rig.processor.clip(2).notes)
                pattern.push_back(n.key);
            return pattern;
        };
        const juce::String notes = "(" + juce::String(static_cast<int>(rig.processor.clip(2).notes.size())) + " notes)";
        REQUIRE(play.copyClipForHost(message));
        CHECK(message.contains("FL Studio's piano roll"));
        CHECK(dropped(1));
        REQUIRE(fl.target.files.size() == 1);
        CHECK(fl.target.files[0].endsWithIgnoreCase("Steps.mid"));
        CHECK(fl.pattern == withClip());
        CHECK(told == "Added clip 3 to FL Studio's piano roll " + notes + ".");
        CHECK(zui::midiOnClipboard() == rig.processor.exportClip(2)); // on the clipboard as well, as a host reads it
        REQUIRE(zui::filesOnClipboard().size() == 1);
        juce::MemoryBlock copied;
        REQUIRE(juce::File(zui::filesOnClipboard()[0]).loadFileAsData(copied));
        CHECK(copied.getSize() == rig.processor.exportClip(2).size());

        // Copy clip, then Ctrl+V in FL's piano roll: the copy is dropped there, from the message loop.
        REQUIRE(play.copyClip(message));
        CHECK(play.hostClipboardKey('V', fl.scroller));
        CHECK(fl.target.drops == 1);
        CHECK(dropped(2));
        REQUIRE(fl.target.files.size() == 1);
        CHECK(fl.target.files[0].endsWithIgnoreCase("Steps.mid"));
        CHECK(fl.pattern == withClip());
        CHECK(told == "Added clip 3 to FL Studio's piano roll " + notes + ".");
        // Elsewhere in FL Studio its own paste stays; in the piano roll again, pasted again.
        CHECK_FALSE(play.hostClipboardKey('V', fl.playlist));
        CHECK(play.hostClipboardKey('V', fl.roll));
        CHECK(dropped(3));
        CHECK(fl.pattern == withClip());
        // Notes copied in FL's piano roll: Ctrl+V pastes those, FL's own.
        CHECK_FALSE(play.hostClipboardKey('C', fl.roll));
        CHECK_FALSE(play.hostClipboardKey('V', fl.roll));
        // A later copy by any program: the clipboard no longer holds the clip.
        REQUIRE(play.copyClip(message));
        juce::SystemClipboard::copyTextToClipboard("something else");
        CHECK_FALSE(play.hostClipboardKey('V', fl.roll));
        ztest::pumpMessages();
        CHECK(fl.target.drops == 3);

        // Zederia's window in FL's frame, as FL holds a plug-in: Copy to DAW asks FL for the piano roll
        // of the selected channel (Zederia's own, which the click selected) with F7, and drops the clip
        // there once FL shows it, not on whatever channel the piano roll showed before.
        rig.editor->addToDesktop(0, fl.pluginForm);
        REQUIRE(rig.editor->getPeer() != nullptr);
        // FL runs its message loop while it takes the drop: the drop still comes once, and nothing
        // runs twice (a timer firing inside itself crashed FL Studio here).
        fl.target.loopInDrop = 400;
        REQUIRE(play.copyClipForHost(message));
        CHECK(message.contains("this channel's piano roll"));
        CHECK(ztest::FakeFlStudio::postedF7(fl.pluginForm) == 1);
        CHECK(fl.target.drops == 3); // not yet: FL shows the piano roll first
        CHECK(dropped(4));
        REQUIRE(fl.target.files.size() == 1);
        CHECK(fl.target.files[0].endsWithIgnoreCase("Steps.mid"));
        CHECK(fl.pattern == withClip());
        CHECK(told == "Added clip 3 to this channel's piano roll " + notes + ".");
        // Copy clip and Ctrl+V in FL's piano roll, FL's loop running in the drop: one drop.
        REQUIRE(play.copyClip(message));
        CHECK(play.hostClipboardKey('V', fl.roll));
        CHECK(dropped(5));
        CHECK(fl.pattern == withClip());
        fl.target.loopInDrop = 0;
        // An import window Zederia does not know stays open, and the help line says what to do in it.
        fl.importLooks = ztest::FakeFlStudio::Looks::Taller;
        fl.personAfter = 700;
        CHECK(play.hostClipboardKey('V', fl.roll));
        CHECK(dropped(6));
        CHECK(told.contains("Blend with existing data"));
        CHECK(fl.pattern == withClip());
        rig.editor->removeFromDesktop();
    }
#endif
    // An empty slot has nothing to copy.
    rig.processor.session().setValue(idx("clip.slot"), 8);
    rig.frames(1);
    CHECK_FALSE(play.copyClipForHost(message));
    // The keyboard beside the rows plays the key clicked, and lets go with the button.
    auto& roll = play.pianoRoll();
    roll.mouseDown(mouse(roll, {20.0f, roll.getHeight() * 0.5f}));
    bool held = false;
    for (int k = 0; k < 128; ++k)
        held = held || rig.processor.keyboardState().isNoteOnForChannels(0xffff, k);
    CHECK(held);
    roll.mouseUp(mouse(roll, {20.0f, roll.getHeight() * 0.5f}));
    for (int k = 0; k < 128; ++k)
        CHECK_FALSE(rig.processor.keyboardState().isNoteOnForChannels(0xffff, k));
    // A single click on empty space adds a note (in the empty slot 8): one undo step. A
    // double-click there adds just one; the right button removes notes.
    rig.frames(2);
    const juce::Point<float> spot(roll.getWidth() * 0.4f, roll.getHeight() * 0.35f);
    roll.mouseDown(mouse(roll, spot));
    roll.mouseUp(mouse(roll, spot));
    REQUIRE(rig.processor.clip(7).notes.size() == 1);
    CHECK(rig.processor.session().history().undoLabel().rfind("Add note", 0) == 0);
    const juce::Point<float> other(roll.getWidth() * 0.6f, roll.getHeight() * 0.25f);
    roll.mouseDown(mouse(roll, other));
    roll.mouseUp(mouse(roll, other));
    roll.mouseDown(mouse(roll, other));
    roll.mouseUp(mouse(roll, other));
    roll.mouseDoubleClick(mouse(roll, other));
    CHECK(rig.processor.clip(7).notes.size() == 2);
    roll.mouseDown(mouse(roll, spot, juce::ModifierKeys(juce::ModifierKeys::rightButtonModifier)));
    roll.mouseUp(mouse(roll, spot, juce::ModifierKeys(juce::ModifierKeys::rightButtonModifier)));
    CHECK(rig.processor.clip(7).notes.size() == 1);
    rig.processor.session().undo();
    CHECK(rig.processor.clip(7).notes.size() == 2);
    play.stopPlay();
    rig.frames(2);
}

TEST_CASE("editor: the piano roll's vertical zoom makes the keys taller or shorter and keeps the notes in view", "[editor][play][fullscreen][zoom]") {
    Rig rig;
    rig.processor.session().edit("A clip", [](zed::Patch& p) {
        p.clips[0] = steps(1, 0);
        for (const int key : {96, 93, 89, 84}) // high notes, near the top of the view once it is scrolled there
            p.clips[0].notes.push_back({static_cast<double>(96 - key) / 4.0, 0.5, key, 0.8});
        return true;
    });
    rig.editor->showPage(ZederiaEditor::Play);
    auto* play = dynamic_cast<zui::PlayPage*>(&rig.editor->page(ZederiaEditor::Play));
    rig.frames(2);
    auto* zoom = widgetTitled(*play, "Vertical zoom");
    REQUIRE(zoom != nullptr);
    CHECK_FALSE(zui::visibleWithin(*zoom, rig.editor)); // the page's small roll always shows the whole clip
    play->setFullScreen(true);
    rig.frames(3);
    CHECK(zui::visibleWithin(*zoom, rig.editor));
    CHECK(zoom->getWidth() >= 16);
    CHECK_FALSE(zoom->getMouseClickGrabsKeyboardFocus()); // the roll keeps its selection's keys
    auto* roll = &play->pianoRoll();
    CHECK(zoom->getRight() == roll->getWidth() - 4); // at the top right, over the scroll bar, as in FL Studio
    CHECK(zoom->getY() == 4);
    // A click there reaches it, not the roll under it or a part over it (asked of the page: the editor
    // itself is not visible without a window).
    CHECK(play->getComponentAt(play->getLocalPoint(zoom, zoom->getLocalBounds().getCentre())) == zoom);

    const auto height = [&] { return zoom->createAccessibilityHandler()->getValueInterface()->getCurrentValue(); };
    // The key at `y` of the rows, read off the keyboard beside them.
    const auto keyAt = [&](float y) {
        int found = -1;
        roll->mouseDown(mouse(*roll, {20.0f, y}));
        for (int k = 0; k < 128; ++k)
            if (rig.processor.keyboardState().isNoteOnForChannels(0xffff, k))
                found = k;
        roll->mouseUp(mouse(*roll, {20.0f, y}));
        return found;
    };
    const auto top = [&] { return static_cast<float>(zoom->getBottom()) + 20.0f; }; // the strip of markers lies between
    const auto bottom = [&] { return static_cast<float>(roll->getHeight()) - 4.0f - 96.0f - 8.0f; }; // the velocity lane and its splitter
    const auto allInView = [&] { return keyAt(top() + 1.0f) >= 96 && keyAt(bottom() - 1.0f) <= 84; };
    const juce::Point<float> grip(static_cast<float>(zoom->getWidth()) * 0.5f, static_cast<float>(zoom->getHeight()) * 0.5f);
    const auto dragUp = [&](float px) {
        zoom->mouseDown(mouse(*zoom, grip));
        for (const float part : {0.3f, 0.7f, 1.0f})
            zoom->mouseDrag(dragged(*zoom, grip, grip.translated(0.0f, -px * part)));
        zoom->mouseUp(mouse(*zoom, grip.translated(0.0f, -px)));
        rig.frames(1);
    };
    CHECK(height() == 18.0);
    CHECK(allInView());
    // A drag up makes the rows taller, by as much as the drag; down again brings the same height back.
    dragUp(80.0f);
    CHECK(height() == 36.0);
    CHECK(keyAt(top() + 100.0f) - keyAt(top() + 100.0f + 36.0f) == 1); // the rows are as tall as it says
    CHECK(keyAt(top() + 100.0f) - keyAt(top() + 100.0f + 360.0f) == 10);
    CHECK(allInView());
    rig.snapshot("play_full_tall_rows");
    dragUp(-80.0f);
    CHECK(height() == 18.0);
    CHECK(allInView());
    // It stops at both ends.
    dragUp(-900.0f);
    CHECK(height() == 6.0);
    CHECK(allInView());
    rig.snapshot("play_full_short_rows");
    dragUp(900.0f);
    CHECK(height() == 64.0);
    CHECK(std::abs(keyAt((top() + bottom()) * 0.5f) - 90) <= 1); // too tall for all four: their middle is the view's
    rig.snapshot("play_full_tallest_rows");
    // Scrolled until the highest note is at the very top, a taller size does not push it out.
    zoom->createAccessibilityHandler()->getValueInterface()->setValue(24.0);
    CHECK(height() == 24.0);
    juce::MouseWheelDetails wheel{};
    wheel.deltaY = -120.0f * 0.5f / 256.0f; // one notch towards the lower keys: two rows at this size
    for (int i = 0; i < 40 && keyAt(top() + 1.0f) > 97; ++i)
        roll->mouseWheelMove(mouse(*roll, {400.0f, top() + 100.0f}), wheel);
    const int highest = keyAt(top() + 1.0f);
    CHECK((highest == 96 || highest == 97));
    dragUp(40.0f);
    CHECK(height() == 34.0);
    CHECK(allInView());

    // Alt+wheel over the rows, and Ctrl+wheel over the keys, zoom around the pointer: the key under it
    // stays there. Ctrl+wheel over the rows zooms in time and leaves them.
    wheel.deltaY = 120.0f * 0.5f / 256.0f;
    const juce::Point<float> spot(500.0f, top() + 217.0f), onKeys(20.0f, top() + 217.0f);
    const int under = keyAt(spot.y);
    double before = height();
    roll->mouseWheelMove(mouse(*roll, spot, juce::ModifierKeys(juce::ModifierKeys::altModifier)), wheel);
    CHECK(height() > before);
    CHECK(keyAt(spot.y) == under);
    before = height();
    roll->mouseWheelMove(mouse(*roll, onKeys, juce::ModifierKeys(juce::ModifierKeys::commandModifier)), wheel);
    CHECK(height() > before);
    CHECK(keyAt(spot.y) == under);
    before = height();
    roll->mouseWheelMove(mouse(*roll, spot, juce::ModifierKeys(juce::ModifierKeys::commandModifier)), wheel);
    CHECK(height() == before);
    // One notch is felt at every size, the wheel over the zoom key works too, and a fine wheel's small
    // steps add up.
    zoom->keyPressed(juce::KeyPress(juce::KeyPress::homeKey));
    CHECK(height() == 6.0);
    zoom->mouseWheelMove(mouse(*zoom, grip), wheel);
    CHECK(height() == 7.0);
    juce::MouseWheelDetails fine{};
    fine.deltaY = wheel.deltaY / 8.0f;
    for (int i = 0; i < 8; ++i)
        zoom->mouseWheelMove(mouse(*zoom, grip), fine);
    CHECK(height() == 8.0);

    // The keyboard: the arrows a pixel, four with Shift, Home and End to the ends, Enter fits.
    CHECK(zoom->keyPressed(juce::KeyPress(juce::KeyPress::upKey)));
    CHECK(height() == 9.0);
    CHECK(zoom->keyPressed(juce::KeyPress(juce::KeyPress::upKey, juce::ModifierKeys::shiftModifier, 0)));
    CHECK(height() == 13.0);
    CHECK(zoom->keyPressed(juce::KeyPress(juce::KeyPress::downKey)));
    CHECK(height() == 12.0);
    CHECK(zoom->keyPressed(juce::KeyPress(juce::KeyPress::endKey)));
    CHECK(height() == 64.0);
    CHECK_FALSE(zoom->keyPressed(juce::KeyPress(juce::KeyPress::spaceKey))); // Space is the transport's
    // Fitted (Enter, or a double-click): the notes fill the view with a row to spare each way, and on
    // rows no taller than read well.
    CHECK(zoom->keyPressed(juce::KeyPress(juce::KeyPress::returnKey)));
    const double fitted = std::floor(static_cast<double>(bottom() - top()) / 15.0); // 84 to 96 and a row each way
    CHECK(height() == std::min(36.0, fitted));
    CHECK(allInView());
    zoom->keyPressed(juce::KeyPress(juce::KeyPress::endKey));
    zoom->mouseDoubleClick(mouse(*zoom, grip));
    CHECK(height() == std::min(36.0, fitted));

    // The size stays with the page: the window opens again with it.
    zoom->keyPressed(juce::KeyPress(juce::KeyPress::homeKey));
    for (int i = 0; i < 6; ++i)
        zoom->keyPressed(juce::KeyPress(juce::KeyPress::upKey, juce::ModifierKeys::shiftModifier, 0));
    CHECK(height() == 30.0);
    rig.base.reset();
    rig.base.reset(rig.processor.createEditor());
    rig.editor = dynamic_cast<ZederiaEditor*>(rig.base.get());
    REQUIRE(rig.editor != nullptr);
    rig.frames(3);
    play = dynamic_cast<zui::PlayPage*>(&rig.editor->page(ZederiaEditor::Play));
    REQUIRE(play != nullptr);
    roll = &play->pianoRoll();
    zoom = widgetTitled(*play, "Vertical zoom");
    REQUIRE(zoom != nullptr);
    CHECK(height() == 30.0);
    CHECK(allInView());
    // Nothing of it touched the clip or the undo history.
    CHECK(rig.processor.clip(0).notes.size() == 4);
    CHECK(rig.processor.session().history().undoLabel() == "A clip");
}

TEST_CASE("editor: the middle button moves the piano roll's view both ways and never edits, as in FL Studio", "[editor][play][fullscreen][pan]") {
    Rig rig;
    rig.processor.session().edit("A clip", [](zed::Patch& p) {
        p.clips[0] = steps(2, 32);
        return true;
    });
    rig.editor->showPage(ZederiaEditor::Play);
    auto& play = dynamic_cast<zui::PlayPage&>(rig.editor->page(ZederiaEditor::Play));
    auto& roll = play.pianoRoll();
    const auto before = rig.processor.clip(0);
    constexpr int middle = juce::ModifierKeys::middleButtonModifier;
    const auto hold = [&](juce::Point<float> from, std::vector<juce::Point<float>> through, int mods) {
        roll.mouseDown(mouse(roll, from, juce::ModifierKeys(mods)));
        for (const auto& to : through)
            roll.mouseDrag(dragged(roll, from, to, mods));
    };
    // On the page the whole clip shows: a middle click does nothing there (it added a note).
    rig.frames(2);
    const juce::Point<float> small(300.0f, 60.0f);
    hold(small, {small.translated(40.0f, 30.0f)}, middle);
    roll.mouseUp(mouse(roll, small, juce::ModifierKeys(middle)));
    roll.mouseDoubleClick(mouse(roll, small, juce::ModifierKeys(middle)));
    CHECK(rig.processor.clip(0) == before);

    play.setFullScreen(true);
    rig.frames(3);
    const juce::Point<float> from(700.0f, 300.0f);
    const auto at = [&](juce::Point<float> p) { // the note's name and place there, whatever lies on it
        const float top = p.y;
        roll.mouseMove(mouse(roll, {p.x, top}));
        return play.pointerText();
    };
    const auto start = at(from);
    // What is under the hand stays under it, wherever the drag goes, and the hand shows.
    hold(from, {from.translated(-120.0f, 0.0f), from.translated(-260.0f, 90.0f)}, middle);
    CHECK(roll.getMouseCursor() == juce::MouseCursor(juce::MouseCursor::DraggingHandCursor));
    CHECK(at(from.translated(-260.0f, 90.0f)) == start);
    CHECK_FALSE(at(from) == start);
    rig.snapshot("play_full_panned");
    // Back to where it was; past the clip's start it stops, and the button's release lets go.
    roll.mouseDrag(dragged(roll, from, from, middle));
    CHECK(at(from) == start);
    roll.mouseDrag(dragged(roll, from, from.translated(500.0f, 0.0f), middle));
    CHECK(at(from) == start); // the view was at the start of the clip already
    roll.mouseUp(mouse(roll, from, juce::ModifierKeys(middle)));
    const auto rested = at(from);
    roll.mouseDrag(dragged(roll, from, from.translated(-200.0f, 0.0f), middle));
    CHECK(at(from) == rested);
    // Three bars past the end and no further.
    hold(from, {from.translated(-9000.0f, 0.0f)}, middle);
    roll.mouseUp(mouse(roll, from, juce::ModifierKeys(middle)));
    roll.mouseMove(mouse(roll, {69.0f, 300.0f}));
    CHECK(play.pointerText().endsWith(" 6.1.1"));
    hold(from, {from.translated(9000.0f, 0.0f)}, middle);
    roll.mouseUp(mouse(roll, from, juce::ModifierKeys(middle)));
    CHECK(at(from) == start);
    // The ruler and the velocity lane take hold of the view too: the playhead and the velocities stay.
    for (const float y : {33.0f, static_cast<float>(roll.getHeight()) - 40.0f}) {
        hold({700.0f, y}, {{560.0f, y}}, middle);
        CHECK_FALSE(at(from) == start);
        roll.mouseDrag(dragged(roll, {700.0f, y}, {700.0f, y}, middle));
        roll.mouseUp(mouse(roll, {700.0f, y}, juce::ModifierKeys(middle)));
        CHECK(at(from) == start);
    }
    CHECK(play.playhead() == 0.0);
    // Shift with the right button is the same hand; the right button alone still removes notes.
    const int shiftRight = juce::ModifierKeys::rightButtonModifier | juce::ModifierKeys::shiftModifier;
    hold(from, {from.translated(-150.0f, 60.0f)}, shiftRight);
    CHECK(at(from.translated(-150.0f, 60.0f)) == start);
    roll.mouseDrag(dragged(roll, from, from, shiftRight));
    roll.mouseUp(mouse(roll, from, juce::ModifierKeys(shiftRight)));
    // Over the keys a drag up makes them taller around the key pressed.
    auto* zoom = widgetTitled(play, "Vertical zoom");
    REQUIRE(zoom != nullptr);
    const auto height = [&] { return zoom->createAccessibilityHandler()->getValueInterface()->getCurrentValue(); };
    const juce::Point<float> key(20.0f, 260.0f);
    const auto named = [&] {
        roll.mouseMove(mouse(roll, key));
        return play.pointerText();
    };
    const auto pressed = named();
    const double was = height();
    hold(key, {key.translated(0.0f, -80.0f)}, middle);
    CHECK(height() == 2.0 * was);
    CHECK(named() == pressed);
    for (int k = 0; k < 128; ++k) // and plays nothing
        CHECK_FALSE(rig.processor.keyboardState().isNoteOnForChannels(0xffff, k));
    roll.mouseUp(mouse(roll, key, juce::ModifierKeys(middle)));
    // None of it touched the clip or the undo history.
    CHECK(rig.processor.clip(0) == before);
    CHECK(rig.processor.session().history().undoLabel() == "A clip");
}

namespace {

// The clip player with a clip, and where things are in its piano roll: the ruler, the strip of markers
// under it, and the beats across them, as two free clicks (Alt) in the ruler tell.
struct MarkerRig {
    Rig rig;
    zui::PlayPage* play = nullptr;
    juce::Component* roll = nullptr;
    float rulerY, stripY, firstX;
    float scale = 1.0f, origin = 0.0f; // pixels a beat takes, and beat 0

    explicit MarkerRig(bool full, zed::Clip clip = steps(4, 40), bool insideHost = false)
        : rig(nullptr, false, insideHost), rulerY(full ? 34.0f : 12.0f), stripY(full ? 54.0f : 29.0f), firstX(full ? 68.0f : 56.0f) {
        rig.processor.session().edit("A clip", [&](zed::Patch& p) {
            p.clips[0] = clip;
            return true;
        });
        rig.editor->showPage(ZederiaEditor::Play);
        play = dynamic_cast<zui::PlayPage*>(&rig.editor->page(ZederiaEditor::Play));
        play->setFullScreen(full);
        rig.frames(3);
        roll = &play->pianoRoll();
        measure();
    }
    void measure() {
        const auto beatAt = [&](float px) {
            click({px, rulerY}, juce::ModifierKeys::leftButtonModifier | juce::ModifierKeys::altModifier);
            return play->playhead();
        };
        const double was = play->playhead(), a = beatAt(200.0f), b = beatAt(700.0f);
        play->setPlayhead(was);
        scale = static_cast<float>(500.0 / (b - a));
        origin = 200.0f - static_cast<float>(a) * scale;
    }
    float x(double beat) const { return origin + static_cast<float>(beat) * scale; }
    void click(juce::Point<float> p, int mods = juce::ModifierKeys::leftButtonModifier) {
        roll->mouseDown(mouse(*roll, p, juce::ModifierKeys(mods)));
        roll->mouseUp(mouse(*roll, p));
    }
    void drag(juce::Point<float> from, juce::Point<float> to, int mods = juce::ModifierKeys::leftButtonModifier) {
        roll->mouseDown(mouse(*roll, from, juce::ModifierKeys(mods)));
        roll->mouseDrag(dragged(*roll, from, from.translated((to.x - from.x) * 0.5f, 0.0f), mods));
        roll->mouseDrag(dragged(*roll, from, to, mods));
        roll->mouseUp(mouse(*roll, to));
    }
    void doubleClick(juce::Point<float> p) {
        click(p);
        click(p);
        roll->mouseDoubleClick(mouse(*roll, p, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier)));
    }
    bool key(int code, int mods = 0) { return roll->keyPressed(juce::KeyPress(code, juce::ModifierKeys(mods), 0)); }
    juce::TextEditor* typing() {
        const auto boxes = all<juce::TextEditor>(*roll);
        return boxes.empty() ? nullptr : boxes.front();
    }
    zed::Clip clip() const { return rig.processor.clip(0); }
    // "1@4 2@8": what the markers say and where they are.
    std::string markers() const {
        std::string out;
        for (const auto& m : clip().markers)
            out += (out.empty() ? "" : " ") + m.text + "@" + juce::String(m.beat).toStdString();
        return out;
    }
    std::string undo() { return rig.processor.session().history().undoLabel(); }
};

} // namespace

TEST_CASE("editor: a click in the strip under the ruler adds a marker with its number, a drag moves it", "[editor][play][markers]") {
    for (const bool full : {true, false}) {
        INFO((full ? "full screen" : "on the page"));
        MarkerRig r(full);
        const auto notes = r.clip().notes;
        // The first says 1, the second 2, the third 3, wherever they go; each is one undo step.
        r.click({r.x(4.0) + 2.0f, r.stripY}); // to the line beside it
        CHECK(r.markers() == "1@4");
        CHECK(r.undo() == "Add marker 1");
        r.click({r.x(8.0) - 2.0f, r.stripY});
        r.click({r.x(0.0) + 1.0f, r.stripY});
        CHECK(r.markers() == "3@0 1@4 2@8");
        CHECK(r.undo() == "Add marker 3");
        // A click on one, or beside it where its line is the nearest, adds no other and is no step.
        r.click({r.x(4.0), r.stripY});
        r.click({r.x(8.0) + 12.0f, r.stripY}); // on its label
        r.click({r.x(8.0) - 3.0f, r.stripY});
        CHECK(r.markers() == "3@0 1@4 2@8");
        CHECK(r.undo() == "Add marker 3");
        // A drag moves it, along the lines; the notes, the clip's length and the playhead stay.
        r.drag({r.x(4.0) + 1.0f, r.stripY}, {r.x(6.0) + 3.0f, r.stripY});
        CHECK(r.markers() == "3@0 1@6 2@8");
        CHECK(r.undo() == "Move marker");
        r.drag({r.x(6.0), r.stripY}, {r.x(10.0), r.stripY + 200.0f}); // past another, the pointer anywhere
        CHECK(r.markers() == "3@0 2@8 1@10");
        CHECK(r.clip().notes == notes);
        CHECK(r.clip().bars == 4.0);
        CHECK(r.play->playhead() == 0.0);
        // Before the start there is no place.
        r.drag({r.x(10.0), r.stripY}, {-400.0f, r.stripY});
        CHECK(r.markers() == "3@0 1@0 2@8");
        r.rig.processor.session().undo();
        r.rig.frames(2);
        CHECK(r.markers() == "3@0 2@8 1@10");
        // A shaky click moves nothing; Alt lets go of the lines.
        r.drag({r.x(8.0), r.stripY}, {r.x(8.0) + 2.0f, r.stripY + 1.0f}, juce::ModifierKeys::leftButtonModifier | juce::ModifierKeys::altModifier);
        CHECK(r.markers() == "3@0 2@8 1@10");
        r.drag({r.x(8.0), r.stripY}, {r.x(8.55), r.stripY}, juce::ModifierKeys::leftButtonModifier | juce::ModifierKeys::altModifier);
        CHECK(std::abs(r.clip().markers[1].beat - 8.55) < 0.05);
        // A press that drags on places the new one: one step.
        const int steps = r.rig.processor.session().history().current();
        r.drag({r.x(12.0), r.stripY}, {r.x(14.0), r.stripY});
        CHECK(r.clip().markers.back() == zed::ClipMarker{14.0, "4"});
        CHECK(r.rig.processor.session().history().current() == steps + 1);
        CHECK(r.undo() == "Add marker 4");
        r.rig.snapshot(full ? "play_full_markers" : "play_markers");
        // The corner says where it is, and where a click would add one.
        r.roll->mouseMove(mouse(*r.roll, {r.x(14.0), r.stripY}));
        CHECK(r.play->pointerText() == "4.3.1 Marker");
        r.roll->mouseMove(mouse(*r.roll, {r.x(6.0), r.stripY}));
        CHECK(r.play->pointerText() == "2.3.1 Marker");
        r.rig.snapshot(full ? "play_full_marker_next" : "play_marker_next"); // the tag a click would add, faint
        CHECK(r.clip().markers.size() == 4); // looking adds nothing
        r.roll->mouseExit(mouse(*r.roll, {0.0f, 0.0f}));
        CHECK(r.play->pointerText() == "1.1.1 Playhead");
    }
}

TEST_CASE("editor: far out, markers go to the lines that show, and the wide snap's when it is wider", "[editor][play][markers]") {
    MarkerRig r(true, steps(64, 1));
    CHECK(r.scale < 7.0f); // a beat's lines are too close to show: the bars' do
    r.click({r.x(9.0), r.stripY});
    CHECK(r.markers() == "1@8");
    // A clip that repeats its notes at 1/1 takes markers there too.
    MarkerRig close(true);
    auto* snap = widgetTitled(*close.play, "Snap");
    REQUIRE(snap != nullptr);
    nlohmann::json state;
    close.play->saveState(state);
    state["clip_snap"] = 4.0;
    close.play->loadState(state);
    close.rig.frames(3);
    close.measure();
    close.click({close.x(9.5), close.stripY});
    CHECK(close.markers() == "1@8");
    state["clip_snap"] = 0.0; // no snap: where the click is
    close.play->loadState(state);
    close.rig.frames(3);
    close.measure();
    close.click({close.x(3.3), close.stripY});
    CHECK(std::abs(close.clip().markers.front().beat - 3.3) < 0.03);
}

TEST_CASE("editor: a double-click on a marker types its name", "[editor][play][markers]") {
    for (const bool full : {true, false}) {
        INFO((full ? "full screen" : "on the page"));
        MarkerRig r(full);
        r.click({r.x(4.0), r.stripY});
        r.doubleClick({r.x(4.0) + 1.0f, r.stripY});
        REQUIRE(r.typing() != nullptr);
        CHECK(r.typing()->getText() == "1");
        CHECK(r.typing()->getHighlightedText() == "1"); // typing replaces the number
        r.rig.snapshot(full ? "play_full_marker_name" : "play_marker_name");
        r.typing()->setText("main song", false);
        r.typing()->onReturnKey();
        CHECK(r.typing() == nullptr);
        CHECK(r.markers() == "main song@4");
        CHECK(r.undo() == "Rename marker 1");
        // The next one still counts on.
        r.click({r.x(8.0), r.stripY});
        CHECK(r.markers() == "main song@4 2@8");
        // Escape leaves the name; the focus going, as by a click elsewhere, takes what was typed.
        r.doubleClick({r.x(4.0) + 1.0f, r.stripY});
        REQUIRE(r.typing() != nullptr);
        r.typing()->setText("no", false);
        r.typing()->onEscapeKey();
        CHECK(r.markers() == "main song@4 2@8");
        r.doubleClick({r.x(8.0) + 1.0f, r.stripY});
        r.typing()->setText("drop", false);
        r.typing()->onFocusLost();
        CHECK(r.markers() == "main song@4 drop@8");
        // A press elsewhere in the roll takes it before anything else: a drag that follows keeps the name.
        r.doubleClick({r.x(8.0) + 1.0f, r.stripY});
        r.typing()->setText("break", false);
        r.drag({r.x(4.0), r.stripY}, {r.x(5.0), r.stripY});
        CHECK(r.typing() == nullptr);
        CHECK(r.markers() == "main song@5 break@8");
        // A cleared name gives the number back.
        r.doubleClick({r.x(8.0) + 1.0f, r.stripY});
        r.typing()->setText("  ", false);
        r.typing()->onReturnKey();
        CHECK(r.markers() == "main song@5 2@8");
        // A double-click on an empty place adds one and asks for its name at once.
        r.doubleClick({r.x(12.0) + 1.0f, r.stripY});
        CHECK(r.markers() == "main song@5 2@8 3@12");
        REQUIRE(r.typing() != nullptr);
        CHECK(r.typing()->getText() == "3");
        // It takes as much as a marker holds: 128 bytes, a letter whole or not at all.
        juce::String letters;
        for (int i = 0; i < 60; ++i)
            letters += juce::String::charToString(0x0baa); // three bytes each
        r.typing()->insertTextAtCaret(letters + "\n");
        CHECK(r.typing()->getText().length() == 42);
        r.typing()->onReturnKey();
        CHECK(r.clip().markers.back().text.size() == 126);
        // While one is typed the marker may go (an undo, an agent): then there is nothing to name.
        r.doubleClick({r.x(8.0) + 1.0f, r.stripY});
        r.rig.processor.session().edit("Agent: no markers", [](zed::Patch& p) {
            p.clips[0].markers.clear();
            return true;
        });
        r.rig.frames(2);
        REQUIRE(r.typing() != nullptr);
        r.typing()->setText("late", false);
        r.typing()->onReturnKey();
        CHECK(r.markers().empty());
        CHECK(r.undo() == "Agent: no markers");
    }
}

TEST_CASE("editor: a marker is chosen like a note: the keys move, name and delete it, and leave the notes", "[editor][play][markers]") {
    MarkerRig r(true);
    const auto notes = r.clip().notes;
    // Ctrl+T adds one at the playhead, Ctrl+Left and Right go from one to the next.
    CHECK(r.key('T', juce::ModifierKeys::ctrlModifier));
    CHECK(r.markers() == "1@0");
    r.play->setPlayhead(6.0);
    CHECK(r.key('T', juce::ModifierKeys::ctrlModifier));
    CHECK(r.key('T', juce::ModifierKeys::ctrlModifier)); // there is one there: no second one
    CHECK(r.markers() == "1@0 2@6");
    r.click({r.x(12.0), r.stripY});
    r.play->setPlayhead(0.0);
    CHECK(r.key(juce::KeyPress::rightKey, juce::ModifierKeys::ctrlModifier));
    CHECK(r.play->playhead() == 6.0);
    CHECK(r.key(juce::KeyPress::rightKey, juce::ModifierKeys::ctrlModifier));
    CHECK(r.key(juce::KeyPress::rightKey, juce::ModifierKeys::ctrlModifier)); // the last: it stays
    CHECK(r.play->playhead() == 12.0);
    CHECK(r.key(juce::KeyPress::leftKey, juce::ModifierKeys::ctrlModifier));
    CHECK(r.play->playhead() == 6.0);
    // The one it came to is chosen: the arrows move it, in one step for a run of them.
    const int before = r.rig.processor.session().history().current();
    CHECK(r.key(juce::KeyPress::rightKey));
    CHECK(r.key(juce::KeyPress::rightKey));
    CHECK(r.markers() == "1@0 2@6.5 3@12");
    CHECK(r.key(juce::KeyPress::leftKey, juce::ModifierKeys::shiftModifier)); // a bar
    CHECK(r.markers() == "1@0 2@2.5 3@12");
    CHECK(r.rig.processor.session().history().current() == before + 1);
    CHECK(r.undo() == "Move marker");
    // F2 types its name, Enter too.
    for (const int code : {juce::KeyPress::F2Key, juce::KeyPress::returnKey}) {
        CHECK(r.key(code));
        REQUIRE(r.typing() != nullptr);
        CHECK(r.typing()->getText() == "2");
        r.typing()->onEscapeKey();
    }
    // Delete takes the marker, not a note; then nothing is chosen, and the keys are the notes' again.
    CHECK(r.key(juce::KeyPress::deleteKey));
    CHECK(r.markers() == "1@0 3@12");
    CHECK(r.undo() == "Delete marker 2");
    CHECK_FALSE(r.key(juce::KeyPress::deleteKey));
    CHECK_FALSE(r.key(juce::KeyPress::F2Key));
    CHECK(r.clip().notes == notes);
    // Choosing notes lets go of the marker, and the other way round.
    r.click({r.x(12.0), r.stripY});
    CHECK(r.key('A', juce::ModifierKeys::ctrlModifier));
    CHECK(r.key(juce::KeyPress::rightKey));
    CHECK(r.clip().notes != notes);
    CHECK(r.markers() == "1@0 3@12");
    r.click({r.x(12.0), r.stripY});
    CHECK(r.key(juce::KeyPress::deleteKey));
    CHECK(r.clip().notes.size() == notes.size());
    CHECK(r.markers() == "1@0");
    r.click({r.x(0.0), r.stripY});
    CHECK(r.key(juce::KeyPress::escapeKey));
    CHECK_FALSE(r.key(juce::KeyPress::deleteKey));
    // Undo and redo, from the roll's own keys.
    CHECK(r.key('Z', juce::ModifierKeys::ctrlModifier));
    CHECK(r.markers() == "1@0 3@12");
    CHECK(r.key('Y', juce::ModifierKeys::ctrlModifier));
    CHECK(r.markers() == "1@0");
    // A hidden end: going to a marker out of view brings it in.
    r.rig.processor.session().edit("Far", [](zed::Patch& p) {
        p.clips[0].markers = {{40.0, "Far"}}; // six bars after the clip's end
        return true;
    });
    r.rig.frames(2);
    CHECK(r.key(juce::KeyPress::rightKey, juce::ModifierKeys::ctrlModifier));
    r.rig.frames(2);
    CHECK(r.play->playhead() == 40.0);
    r.measure();
    CHECK(r.x(40.0) > r.firstX);
    CHECK(r.x(40.0) < static_cast<float>(r.roll->getWidth()));
    r.rig.snapshot("play_full_marker_far");
}

TEST_CASE("editor: the key beside the strip adds a marker at the playhead, or where the clip plays", "[editor][play][markers]") {
    for (const bool full : {true, false}) {
        INFO((full ? "full screen" : "on the page"));
        MarkerRig r(full);
        auto* add = dynamic_cast<zui::Button*>(widgetTitled(*r.play, "Add marker"));
        REQUIRE(add != nullptr);
        CHECK(add->isShowing() == r.roll->isShowing());
        CHECK(add->isVisible());
        CHECK_FALSE(add->helpText.isEmpty());
        juce::String told;
        r.rig.ctx().notify = [&told](const juce::String& words) { told = words; };
        r.play->setPlayhead(8.0);
        add->onClick();
        CHECK(r.markers() == "1@8");
        CHECK(told.startsWith("Added marker 1 at 3.1.1"));
        add->onClick(); // once is enough at one place
        CHECK(r.markers() == "1@8");
        CHECK(told.contains("already"));
        // The new one is chosen: Delete takes it back.
        CHECK(r.key(juce::KeyPress::deleteKey));
        CHECK(r.markers().empty());
        // While the clip plays it marks the line the clip is at.
        r.play->setPlayhead(2.0);
        r.play->togglePlay();
        r.rig.frames(48); // 512 samples each: a second and a bit, two beats at 120
        const double at = r.rig.processor.engine().clipPosition();
        add->onClick();
        REQUIRE(r.clip().markers.size() == 1);
        CHECK(std::abs(r.clip().markers[0].beat - at) <= 0.126);
        CHECK(r.clip().markers[0].beat * 4.0 == std::round(r.clip().markers[0].beat * 4.0));
        CHECK(r.rig.processor.engine().clipPlaying()); // and plays on
        r.play->togglePlay();
        r.rig.frames(1);
        // A clip takes 128.
        r.rig.processor.session().edit("Many", [](zed::Patch& p) {
            p.clips[0].markers.clear();
            for (int i = 0; i < zed::kMaxClipMarkers; ++i)
                p.clips[0].markers.push_back({i * 0.125, "m"});
            return true;
        });
        r.rig.frames(2);
        r.play->setPlayhead(15.99);
        add->onClick();
        CHECK(told.contains("128"));
        r.click({r.x(15.99), r.stripY}, juce::ModifierKeys::leftButtonModifier | juce::ModifierKeys::altModifier);
        CHECK(r.clip().markers.size() == static_cast<std::size_t>(zed::kMaxClipMarkers));
        r.rig.snapshot(full ? "play_full_markers_many" : "play_markers_many");
    }
}

TEST_CASE("editor: a right click on a marker, in the strip or in the ruler opens the markers' menu", "[editor][play][markers]") {
    MarkerRig r(true);
    const auto items = [&](juce::Point<float> p) {
        juce::StringArray names;
        auto menu = r.play->markerMenu(p);
        for (juce::PopupMenu::MenuItemIterator it(menu); it.next();)
            if (!it.getItem().isSeparator && !it.getItem().isSectionHeader)
                names.add(it.getItem().text + (it.getItem().isEnabled ? "" : " (off)"));
        return names.joinIntoString("|").toStdString();
    };
    const auto choose = [&](juce::Point<float> p, const char* name) {
        auto menu = r.play->markerMenu(p);
        for (juce::PopupMenu::MenuItemIterator it(menu); it.next();)
            if (it.getItem().text == name) {
                it.getItem().action();
                return true;
            }
        return false;
    };
    CHECK(items({r.x(4.0), r.stripY}) == "Add a marker here");
    CHECK(items({r.x(4.0), r.rulerY}) == "Add a marker here"); // the timestamps themselves
    CHECK(choose({r.x(4.0) + 2.0f, r.rulerY}, "Add a marker here"));
    CHECK(r.markers() == "1@4");
    CHECK(items({r.x(4.0), r.stripY}) == "Rename|Put the playhead here|Delete");
    CHECK(items({r.x(9.0), r.stripY}) == "Add a marker here|Delete all markers");
    CHECK(choose({r.x(9.0), r.stripY}, "Add a marker here"));
    CHECK(items({r.x(4.0), r.rulerY}) == "Rename|Put the playhead here|Delete|Delete all markers");
    CHECK(choose({r.x(9.0), r.stripY}, "Put the playhead here"));
    CHECK(r.play->playhead() == 9.0);
    CHECK(choose({r.x(4.0), r.stripY}, "Rename"));
    REQUIRE(r.typing() != nullptr);
    r.typing()->setText("Verse", false);
    r.typing()->onReturnKey();
    CHECK(r.markers() == "Verse@4 2@9");
    CHECK(choose({r.x(9.0), r.stripY}, "Delete"));
    CHECK(r.markers() == "Verse@4");
    r.click({r.x(9.0), r.stripY});
    CHECK(choose({r.x(6.0), r.stripY}, "Delete all markers"));
    CHECK(r.markers().empty());
    CHECK(r.undo() == "Delete all markers");
    r.rig.processor.session().undo();
    CHECK(r.markers() == "Verse@4 2@9");
    // A plain click in the ruler is the playhead's, on a marker's line too.
    r.click({r.x(4.0), r.rulerY});
    CHECK(r.play->playhead() == 4.0);
    CHECK(r.markers() == "Verse@4 2@9");
}

TEST_CASE("editor: a marker shows its flag at its place, its name as far as the next one, and in the overview", "[editor][play][markers]") {
    for (const bool full : {true, false})
        for (const int text : {100, 150}) {
            INFO((full ? "full screen" : "on the page") << ", text " << text << " %");
            auto clip = steps(4, 40);
            clip.markers = {{0.0, "Intro"}, {4.0, "a name much longer than the room up to the next marker, which is close"}, {5.0, "x"},
                            {5.0, "same place"}, {5.25, "3"}, {8.0, juce::String::fromUTF8("\xe0\xae\xaa\xe0\xae\xbe\xe0\xae\x9f\xe0\xae\xb2\xe0\xaf\x8d").toStdString()},
                            {15.9, "End"}, {16.0, "The end"}, {18.0, "late"}};
            MarkerRig r(full, clip);
            r.rig.ctx().prefs.textSize = text;
            r.rig.editor->applyTheme();
            CHECK(zui::textScale() == static_cast<float>(text) / 100.0f);
            r.rig.snapshot(juce::String(full ? "play_full" : "play") + "_markers_crowded_" + juce::String(text));
            const auto image = zui::renderSnapshot(*r.roll, nullptr);
            const auto pixel = [&](float x, float y) { return image.getPixelAt(juce::roundToInt(x), juce::roundToInt(y)); };
            const auto alike = [](juce::Colour a, juce::Colour b) {
                return std::abs(a.getRed() - b.getRed()) + std::abs(a.getGreen() - b.getGreen()) + std::abs(a.getBlue() - b.getBlue()) < 40;
            };
            const auto cream = zui::theme().control;
            for (const double beat : {4.0, 5.25, 8.0}) {
                CHECK(alike(pixel(r.x(beat), r.stripY - 2.0f), cream)); // the flag's plate
                CHECK_FALSE(alike(pixel(r.x(beat) - 5.0f, r.stripY + (full ? 7.0f : 5.0f)), cream)); // cut to a point below
            }
            CHECK(alike(pixel(r.x(0.0) + 4.0f, r.stripY - 2.0f), cream)); // whole at the start, half of it over the keys' column
            CHECK(alike(pixel(r.firstX - 3.0f, r.stripY - 2.0f), cream));
            r.rig.ctx().prefs.textSize = 100;
            r.rig.editor->applyTheme();
        }
}

TEST_CASE("editor: markers go with the clip: Copy clip, Export MIDI and Import MIDI, and stay out of what a host pastes", "[editor][play][markers][host][clipboard]") {
    auto clip = steps(4, 8);
    clip.markers = {{0.0, "Verse"}, {8.0, "2"}};
    MarkerRig r(true, clip);
    // To another slot, whole.
    juce::String message;
    REQUIRE(r.play->copyClip(message));
    const auto pasted = zui::midiOnClipboard();
    auto plain = clip;
    plain.markers.clear();
    CHECK(pasted == zed::midi::clipToFile(plain)); // the notes alone, as before there were markers
    r.rig.processor.session().edit("Slot 3", [](zed::Patch& p) { return p.set("clip.slot", 3.0); });
    r.rig.frames(2);
    REQUIRE(r.play->pasteClip(message));
    CHECK(r.rig.processor.clip(2).markers == clip.markers);
    // The file the user saves has them, the one dragged to the host does not.
    const auto file = r.rig.userFolder.getChildFile("markers.mid");
    REQUIRE(r.play->exportClipFile(file));
    const auto read = [&] {
        juce::MemoryBlock data;
        zed::Clip out;
        std::string error;
        REQUIRE(file.loadFileAsData(data));
        REQUIRE(zed::midi::clipFromFile(std::span(static_cast<const std::uint8_t*>(data.getData()), data.getSize()), out, error));
        return out;
    };
    CHECK(read().markers == clip.markers);
    r.rig.processor.session().edit("Slot 5", [](zed::Patch& p) { return p.set("clip.slot", 5.0); });
    r.rig.frames(2);
    REQUIRE(r.play->importClipFile(file, message));
    CHECK(r.rig.processor.clip(4).markers == clip.markers);
    REQUIRE(r.play->exportClipFile(file, false));
    CHECK(read().markers.empty());
    // A slot with markers and no notes says so.
    r.rig.processor.session().edit("Only markers", [&](zed::Patch& p) {
        p.clips[4] = {};
        p.clips[4].markers = {{0.0, "Intro"}, {8.0, "Drop"}};
        return true;
    });
    r.rig.frames(2);
    bool said = false;
    for (auto* caption : all<zui::Caption>(*r.play))
        said = said || caption->text() == "No notes, 2 markers";
    CHECK(said);
}

TEST_CASE("editor: the piano roll says which note and place are under the pointer, and where the playhead stands", "[editor][play][fullscreen]") {
    for (const bool full : {true, false}) {
        INFO((full ? "full screen" : "on the page"));
        Rig rig;
        rig.processor.session().edit("A clip", [](zed::Patch& p) {
            p.clips[0] = steps(1, 0);
            p.clips[0].notes.push_back({1.0, 1.5, 64, 0.8});
            return true;
        });
        rig.editor->showPage(ZederiaEditor::Play);
        auto& play = dynamic_cast<zui::PlayPage&>(rig.editor->page(ZederiaEditor::Play));
        play.setFullScreen(full);
        rig.frames(4);
        auto& roll = play.pianoRoll();
        const auto pageArea = rig.editor->getLocalArea(&play, play.getLocalBounds());
        const auto repainted = [&] { // in the roll's coordinates, by the next frame; of the page alone
            std::vector<juce::Rectangle<int>> out;
            for (const auto& r : rig.editor->tickFrame())
                if (pageArea.intersects(r))
                    out.push_back(roll.getLocalArea(rig.editor, r));
            return out;
        };
        const float left = full ? 68.0f : 56.0f; // where the rows start, beside the keys
        const float beat = (static_cast<float>(roll.getWidth()) - 4.0f - (full ? 18.0f : 0.0f) - left) / (full ? 4.5f : 4.0f);
        // With the pointer elsewhere: the playhead, at the clip's start and then where it is put.
        CHECK(play.pointerText() == "1.1.1 Playhead");
        CHECK(repainted().empty());
        play.setPlayhead(2.75);
        CHECK(play.pointerText() == "1.3.4 Playhead");
        rig.frames(1);
        // The note itself, found by looking down its column: its name and its start, wherever on it.
        float y = 50.0f;
        const float x = left + beat * 1.9f;
        for (; y < static_cast<float>(roll.getHeight()); y += 1.0f) {
            roll.mouseMove(mouse(roll, {x, y}));
            if (play.pointerText() == zui::keyName(64) + " 1.2.1")
                break;
        }
        REQUIRE(y < static_cast<float>(roll.getHeight()));
        y += 1.0f; // a note takes a click a pixel beside it: on its own row from here
        // Its words are all that changed since the frame before, and nothing once they are drawn.
        const auto dirty = repainted();
        REQUIRE(dirty.size() == 1);
        CHECK(dirty[0].getRight() <= juce::roundToInt(left));
        CHECK(dirty[0].getBottom() <= 44);
        CHECK(repainted().empty());
        // Beside it on the same row, where a click adds a note: on the snap's grid.
        roll.mouseMove(mouse(roll, {left + beat * 3.3f, y + 1.0f}));
        CHECK(play.pointerText() == zui::keyName(64) + " 1.4.2");
        // Moved, the note says where it goes; stretched, how long it gets.
        roll.mouseDown(mouse(roll, {x, y + 1.0f}));
        roll.mouseDrag(dragged(roll, {x, y + 1.0f}, {x + beat, y + 1.0f}));
        CHECK(play.pointerText() == zui::keyName(64) + " 1.3.1");
        roll.mouseUp(mouse(roll, {x + beat, y + 1.0f}));
        CHECK(rig.processor.clip(0).notes[0].start == Catch::Approx(2.0));
        const juce::Point<float> edge(left + beat * 3.5f - 3.0f, y + 1.0f);
        roll.mouseMove(mouse(roll, edge));
        roll.mouseDown(mouse(roll, edge));
        roll.mouseDrag(dragged(roll, edge, edge.translated(-beat * 0.5f, 0.0f)));
        CHECK(play.pointerText() == zui::keyName(64) + " 1 beat");
        roll.mouseUp(mouse(roll, edge.translated(-beat * 0.5f, 0.0f)));
        CHECK(rig.processor.clip(0).notes[0].length == Catch::Approx(1.0));
        // In the velocity lane the level, which is what a press sets: the stem's head comes to the pointer.
        const float floor = static_cast<float>(roll.getHeight()) - 4.0f, room = (full ? 96.0f : 40.0f) - 7.0f;
        const juce::Point<float> half(left + beat * 2.2f, floor - room * 0.5f);
        roll.mouseDown(mouse(roll, half));
        CHECK(play.pointerText() == "64 Velocity");
        roll.mouseUp(mouse(roll, half));
        CHECK(rig.processor.clip(0).notes[0].velocity == Catch::Approx(0.5).margin(0.005));
        rig.snapshot(juce::String("play_pointer_") + (full ? "full" : "page"));
        roll.mouseExit(mouse(roll, half));
        CHECK(play.pointerText() == "1.3.4 Playhead");
        // While the clip plays the corner counts along.
        play.setPlayhead(0.0);
        play.togglePlay();
        rig.frames(2);
        CHECK(play.pointerText() == "1.1.1 Playing");
        rig.frames(60); // 1.3 beats at 120
        CHECK(play.pointerText().startsWith("1.2."));
        CHECK(play.pointerText().endsWith("Playing"));
        play.stopPlay();
        rig.frames(2);
        CHECK(play.pointerText() == "1.1.1 Playhead");
    }
}

TEST_CASE("editor: what the piano roll says of the pointer stays true when the notes change under it", "[editor][play][fullscreen]") {
    Rig rig;
    rig.processor.session().edit("A clip", [](zed::Patch& p) {
        p.clips[0] = steps(1, 0);
        p.clips[0].notes.push_back({1.0, 1.0, 64, 0.8});
        p.clips[0].notes.push_back({3.0, 0.5, 67, 0.8});
        return true;
    });
    rig.editor->showPage(ZederiaEditor::Play);
    auto& play = dynamic_cast<zui::PlayPage&>(rig.editor->page(ZederiaEditor::Play));
    play.setFullScreen(true);
    rig.frames(3);
    auto& roll = play.pianoRoll();
    const float x = 68.0f + (static_cast<float>(roll.getWidth()) - 90.0f) / 4.5f * 1.6f;
    float y = 50.0f;
    for (; y < static_cast<float>(roll.getHeight()); y += 2.0f) {
        roll.mouseMove(mouse(roll, {x, y}));
        if (play.pointerText() == zui::keyName(64) + " 1.2.1")
            break;
    }
    REQUIRE(y < static_cast<float>(roll.getHeight()));
    y += 4.0f; // well inside the row
    // The first note goes with Delete while the pointer stays on it: the other note, now the first of the
    // clip, is not what is under the pointer; a place to add one is. Undo brings the note back there.
    roll.mouseDown(mouse(roll, {x, y}));
    roll.mouseUp(mouse(roll, {x, y}));
    CHECK(roll.keyPressed(juce::KeyPress(juce::KeyPress::deleteKey)));
    REQUIRE(rig.processor.clip(0).notes.size() == 1);
    rig.frames(1);
    CHECK(play.pointerText() == zui::keyName(64) + " 1.2.3");
    rig.processor.session().undo();
    rig.frames(1);
    CHECK(play.pointerText() == zui::keyName(64) + " 1.2.1");
}

TEST_CASE("editor: the clip slots mark the ones that hold clips, and the one that plays", "[editor][play][fullscreen]") {
    Rig rig;
    rig.processor.session().edit("Clips", [](zed::Patch& p) {
        p.clips[0] = steps(2, 8);
        p.clips[4] = steps(1, 1);
        return true;
    });
    rig.editor->showPage(ZederiaEditor::Play);
    auto& play = dynamic_cast<zui::PlayPage&>(rig.editor->page(ZederiaEditor::Play));
    rig.frames(2);
    auto* slots = visibleWithParam<zui::Segmented>(*rig.editor, "clip.slot");
    REQUIRE(slots != nullptr);
    REQUIRE(slots->markOf);
    const auto marks = [&] {
        rig.frames(1);
        juce::String out;
        for (int i = 0; i < 8; ++i)
            out << slots->markOf(i);
        return out;
    };
    CHECK(marks() == "10001000");
    // The clip player has no power switch any more: nothing of it is drawn as off.
    CHECK_FALSE(slots->bypassed());
    auto* loop = visibleWithParam<zui::Toggle>(*rig.editor, "clip.loop");
    REQUIRE(loop != nullptr);
    CHECK_FALSE(loop->bypassed());
    // The line under them says what the chosen slot holds, and follows an edit.
    const auto says = [&](const juce::String& text) {
        rig.frames(1);
        for (auto* c : all<zui::Caption>(play.clipCard()))
            if (c->text() == text)
                return true;
        return false;
    };
    CHECK(says("Steps, 2 bars, 8 notes"));
    // The clip that plays has its mark lit.
    play.togglePlay();
    rig.frames(2);
    CHECK(marks() == "20001000");
    play.stopPlay();
    rig.frames(2);
    CHECK(marks() == "10001000");
    // A note drawn in an empty slot marks it, and taking it back clears the mark.
    rig.processor.session().setValue(idx("clip.slot"), 3);
    CHECK(says("This slot is empty."));
    auto& roll = play.pianoRoll();
    const juce::Point<float> spot(static_cast<float>(roll.getWidth()) * 0.5f, static_cast<float>(roll.getHeight()) * 0.4f);
    roll.mouseDown(mouse(roll, spot));
    roll.mouseUp(mouse(roll, spot));
    CHECK(marks() == "10101000");
    CHECK(says("Clip 3, 1 bar, 1 note"));
    rig.processor.session().undo();
    CHECK(marks() == "10001000");
}

TEST_CASE("editor: the clip player's controls stand in named groups that keep their full names for screen readers", "[editor][play][fullscreen]") {
    Rig rig(nullptr, false, true); // inside a host: Sync shows too
    rig.editor->showPage(ZederiaEditor::Play);
    auto& play = dynamic_cast<zui::PlayPage&>(rig.editor->page(ZederiaEditor::Play));
    rig.frames(2);
    // On the page Copy to DAW is at hand beside Drag to host, and the piano roll has the card's height.
    auto* toHost = widgetTitled(play, "Copy to DAW");
    REQUIRE(toHost != nullptr);
    CHECK(zui::visibleWithin(*toHost, rig.editor));
    auto* slots = visibleWithParam<zui::Segmented>(*rig.editor, "clip.slot");
    REQUIRE(slots != nullptr);
    CHECK(play.pianoRoll().getY() == slots->getY());
    const int onPage = play.pianoRoll().getHeight();
    CHECK(onPage >= play.clipCard().getHeight() - 28 - 12);
    play.setFullScreen(true);
    rig.frames(2);
    CHECK(play.pianoRoll().getY() <= 28 + 6 + 90); // the controls take two rows and their names
    // Short words under a group's name; the whole name for a screen reader.
    for (const auto& [title, text] : {std::pair{"Copy notes", "Copy"}, std::pair{"Paste notes", "Paste"}, std::pair{"Copy clip", "Copy"}, std::pair{"Paste clip", "Paste"},
                                      std::pair{"Clear clip", "Clear"}, std::pair{"Snap", "Snap 1/16"}}) {
        INFO(title);
        auto* button = dynamic_cast<zui::Button*>(widgetTitled(play, title));
        REQUIRE(button != nullptr);
        CHECK(button->text() == text);
        CHECK(zui::visibleWithin(*button, rig.editor));
        CHECK(button->getBottom() < play.pianoRoll().getY());
    }
    play.setFullScreen(false);
    rig.frames(2);
    auto* clear = dynamic_cast<zui::Button*>(widgetTitled(play, "Clear clip"));
    REQUIRE(clear != nullptr);
    CHECK(clear->text() == "Clear clip");
    CHECK(play.pianoRoll().getHeight() == onPage);
}

TEST_CASE("editor: a double-click on the overview shows the whole clip again", "[editor][play][fullscreen][zoom]") {
    Rig rig;
    rig.processor.session().edit("A clip", [](zed::Patch& p) {
        p.clips[0] = steps(8, 128);
        return true;
    });
    rig.editor->showPage(ZederiaEditor::Play);
    auto& play = dynamic_cast<zui::PlayPage&>(rig.editor->page(ZederiaEditor::Play));
    play.setFullScreen(true);
    rig.frames(3);
    auto& roll = play.pianoRoll();
    // The place at the right end of the rows tells how far the view reaches.
    const juce::Point<float> rightEnd(static_cast<float>(roll.getWidth()) - 30.0f, 100.0f);
    const auto barAt = [&] {
        roll.mouseMove(mouse(roll, rightEnd));
        return play.pointerText().fromFirstOccurrenceOf(" ", false, false).getIntValue();
    };
    const int whole = barAt();
    CHECK(whole >= 8);
    juce::MouseWheelDetails in{};
    in.deltaY = 0.5f;
    for (int i = 0; i < 4; ++i)
        roll.mouseWheelMove(mouse(roll, {80.0f, 60.0f}, juce::ModifierKeys(juce::ModifierKeys::commandModifier)), in);
    CHECK(barAt() <= 2);
    const juce::Point<float> overview(200.0f, 14.0f);
    roll.mouseDown(mouse(roll, overview));
    roll.mouseUp(mouse(roll, overview));
    roll.mouseDoubleClick(mouse(roll, overview));
    CHECK(barAt() >= 8);
    // Two quick clicks on an arrow at its end step two bars and leave the zoom alone.
    for (int i = 0; i < 4; ++i)
        roll.mouseWheelMove(mouse(roll, {80.0f, 60.0f}, juce::ModifierKeys(juce::ModifierKeys::commandModifier)), in);
    const int before = barAt();
    const juce::Point<float> arrow(static_cast<float>(roll.getWidth()) - 4.0f - 18.0f - 6.0f, 14.0f);
    for (int i = 0; i < 2; ++i) {
        roll.mouseDown(mouse(roll, arrow));
        roll.mouseUp(mouse(roll, arrow));
    }
    roll.mouseDoubleClick(mouse(roll, arrow));
    CHECK(barAt() == before + 2);
    CHECK(rig.processor.clip(0).notes.size() == 128);
}

TEST_CASE("editor: a clip grows for notes past its end and shrinks back as they go, not below the length set", "[editor][play][fullscreen]") {
    Rig rig;
    rig.processor.session().edit("Clips", [](zed::Patch& p) {
        p.clips[0] = steps(2, 4); // notes in the first beat, two bars set for it
        p.clips[0].minBars = 2.0;
        p.clips[1] = steps(19, 4); // an older clip, grown to 19 bars by notes since removed: no length set
        return true;
    });
    rig.editor->showPage(ZederiaEditor::Play);
    auto& play = dynamic_cast<zui::PlayPage&>(rig.editor->page(ZederiaEditor::Play));
    play.setFullScreen(true);
    rig.frames(3);
    auto& roll = play.pianoRoll();
    const int ctrl = juce::ModifierKeys::commandModifier;
    const auto key = [&](int code, int mods = 0) { return roll.keyPressed(juce::KeyPress(code, juce::ModifierKeys(mods), 0)); };
    // Notes pasted on bar 6 make the clip 6 bars; cut again, it is back to its two.
    CHECK(key('a', ctrl));
    CHECK(key('c', ctrl));
    play.setPlayhead(20.0);
    CHECK(key('v', ctrl));
    CHECK(rig.processor.clip(0).bars == 6.0);
    CHECK(key('x', ctrl));
    CHECK(rig.processor.clip(0).notes.size() == 4);
    CHECK(rig.processor.clip(0).bars == 2.0);
    CHECK(rig.processor.clip(0).minBars == 2.0);
    // The older clip fits its notes at its next edit: one bar.
    rig.processor.session().setValue(idx("clip.slot"), 2);
    rig.frames(2);
    CHECK(rig.processor.clip(1).bars == 19.0);
    CHECK(key('a', ctrl));
    CHECK(key(juce::KeyPress::rightKey));
    CHECK(rig.processor.clip(1).bars == 1.0);
    // Bars sets the length kept: an edit after it leaves the clip that long.
    auto* bars = widgetTitled(play, "Bars");
    REQUIRE(bars != nullptr);
    juce::MouseWheelDetails up{};
    up.deltaY = 0.25f;
    bars->mouseWheelMove(mouse(*bars, {60.0f, 10.0f}), up);
    CHECK(rig.processor.clip(1).bars == 2.0);
    CHECK(rig.processor.clip(1).minBars == 2.0);
    CHECK(key(juce::KeyPress::leftKey));
    CHECK(rig.processor.clip(1).bars == 2.0);
    // Undo brings back the length with the notes.
    rig.processor.session().undo();
    CHECK(rig.processor.clip(1).notes[0].start == Catch::Approx(0.25));
}

TEST_CASE("editor: the piano roll copies, cuts and duplicates notes, and pastes them at the playhead", "[editor][play][fullscreen][clipboard]") {
    Rig rig;
    rig.processor.session().edit("A clip", [](zed::Patch& p) {
        p.clips[0] = steps(1, 4); // four notes in the first beat, one bar
        return true;
    });
    rig.editor->showPage(ZederiaEditor::Play);
    auto& play = dynamic_cast<zui::PlayPage&>(rig.editor->page(ZederiaEditor::Play));
    play.setFullScreen(true);
    rig.frames(3);
    auto& roll = play.pianoRoll();
    const int ctrl = juce::ModifierKeys::commandModifier;
    const auto key = [&](int code, int mods = 0) { return roll.keyPressed(juce::KeyPress(code, juce::ModifierKeys(mods), 0)); };
    const auto clip = [&] { return rig.processor.clip(0); };
    const auto original = clip();
    // Ctrl+A, Ctrl+C, the playhead on bar 2 (past the end), Ctrl+V: the notes there, the clip a bar
    // longer, the pasted notes selected; one undo step takes it back.
    CHECK(key('a', ctrl));
    CHECK(key('c', ctrl));
    play.setPlayhead(4.0);
    CHECK(play.playhead() == 4.0);
    CHECK(key('v', ctrl));
    auto c = clip();
    REQUIRE(c.notes.size() == 8);
    CHECK(c.bars == 2.0);
    for (std::size_t i = 0; i < 4; ++i) {
        CHECK(c.notes[i + 4].start == Catch::Approx(original.notes[i].start + 4.0));
        CHECK(c.notes[i + 4].key == original.notes[i].key);
        CHECK(c.notes[i + 4].velocity == original.notes[i].velocity);
    }
    rig.processor.session().undo();
    CHECK(clip() == original);
    // Ctrl+B: the selection again a whole bar on.
    CHECK(key('a', ctrl));
    CHECK(key('b', ctrl));
    c = clip();
    REQUIRE(c.notes.size() == 8);
    CHECK(c.notes[4].start == Catch::Approx(original.notes[0].start + 4.0));
    CHECK(c.bars == 2.0);
    rig.processor.session().undo();
    CHECK(clip() == original);
    // Ctrl+X cuts the notes; Ctrl+V at the start brings them back.
    CHECK(key('a', ctrl));
    CHECK(key('x', ctrl));
    CHECK(clip().notes.empty());
    play.setPlayhead(0.0);
    CHECK(key('v', ctrl));
    CHECK(clip().notes == original.notes);
    // Delete removes the selected (pasted) notes, and the selection with them: then it does nothing.
    CHECK(key(juce::KeyPress::deleteKey));
    CHECK(clip().notes.empty());
    rig.processor.session().undo();
    CHECK_FALSE(key(juce::KeyPress::deleteKey));
    // Copy notes and Paste notes carry notes to another slot (the clipboard is the process's).
    juce::String message;
    CHECK(play.copyNotes(message));
    CHECK(message.contains("Copied 4 notes"));
    rig.processor.session().setValue(idx("clip.slot"), 2);
    rig.frames(2);
    CHECK(play.playhead() == 0.0); // another clip plays from its start
    CHECK(play.pasteNotes(message));
    CHECK(message.contains("Pasted 4 notes"));
    CHECK(rig.processor.clip(1).notes == original.notes);
    // Inside a host the keys come from the keyboard hook: the roll takes them, and acts from the
    // message loop; Space is not one of them.
    CHECK(play.rollKey('A', true, false, false));
    CHECK(play.rollKey('C', true, false, false));
    play.setPlayhead(8.0);
    CHECK(play.rollKey('V', true, false, false));
    CHECK_FALSE(play.rollKey(juce::KeyPress::spaceKey, false, false, false));
    CHECK(rig.processor.clip(1).notes.size() == 4);
#ifdef _WIN32
    ztest::pumpMessages();
    CHECK(rig.processor.clip(1).notes.size() == 8);
    CHECK(rig.processor.clip(1).notes.back().start >= 8.0);
    // Ctrl+Z undoes the paste and Ctrl+Shift+Z or Ctrl+Y redoes it: inside a host these come from the
    // keyboard hook too, so the host's own undo (FL Studio's) does not take them. A held Ctrl+Z steps
    // on with each repeat, as in the Standalone.
    const auto notesAfter = [&](int code, bool shift, bool repeat = false) {
        CHECK(play.rollKey(code, true, shift, repeat));
        ztest::pumpMessages();
        return rig.processor.clip(1).notes.size();
    };
    CHECK(notesAfter('Z', false) == 4);
    CHECK(notesAfter('Z', true) == 8);
    CHECK(notesAfter('Z', false) == 4);
    CHECK(notesAfter('Y', false) == 8);
    CHECK(notesAfter('Z', false) == 4);
    CHECK(notesAfter('Z', false, true) == 0); // held: the paste into this slot before it goes too
    CHECK(notesAfter('Y', false) == 4);
    // From the roll's own keyboard focus (the Standalone) the same.
    CHECK(key('y', ctrl));
    CHECK(rig.processor.clip(1).notes.size() == 8);
    CHECK(key('z', ctrl));
    CHECK(rig.processor.clip(1).notes.size() == 4);
    CHECK(key('z', ctrl | juce::ModifierKeys::shiftModifier));
    CHECK(rig.processor.clip(1).notes.size() == 8);
#endif
}

namespace {
// A host's transport, as its play head tells a plug-in.
struct HostTransport final : juce::AudioPlayHead {
    bool playing = false;
    juce::Optional<PositionInfo> getPosition() const override {
        PositionInfo info;
        info.setIsPlaying(playing);
        info.setBpm(120.0);
        info.setPpqPosition(0.0);
        return info;
    }
};
} // namespace

TEST_CASE("editor: the clip player and the host's transport play one at a time", "[editor][play][fullscreen][host]") {
    Rig rig(nullptr, false, true); // inside a host
    rig.processor.session().edit("A clip", [](zed::Patch& p) {
        p.clips[0] = steps(4, 64);
        return true;
    });
    HostTransport host;
    rig.processor.setPlayHead(&host);
    rig.editor->showPage(ZederiaEditor::Play);
    auto& play = dynamic_cast<zui::PlayPage&>(rig.editor->page(ZederiaEditor::Play));
    rig.frames(2);
    auto& engine = rig.processor.engine();
    // The host plays: Play (and Alt, which presses it) does not start the clip.
    host.playing = true;
    rig.frames(2);
    REQUIRE(rig.processor.hostPlaying());
    play.togglePlay();
    rig.frames(2);
    CHECK_FALSE(engine.clipPlaying());
    // The host stops: Play plays; the host starting again stops the clip.
    host.playing = false;
    rig.frames(2);
    play.togglePlay();
    rig.frames(2);
    CHECK(engine.clipPlaying());
    host.playing = true;
    rig.frames(2);
    CHECK_FALSE(engine.clipPlaying());
#ifdef _WIN32
    // While the clip plays, Space stops it and the host never gets it (its transport stays put);
    // with nothing playing, Space is the host's.
    host.playing = false;
    rig.frames(2);
    play.togglePlay();
    rig.frames(2);
    REQUIRE(engine.clipPlaying());
    REQUIRE(zui::PresetKeys::hooked());
    CHECK(zui::PresetKeys::hookKey(VK_SPACE, 0x00000001));
    CHECK(zui::PresetKeys::hookKey(VK_SPACE, static_cast<std::int64_t>(0xC0000001)));
    rig.frames(2);
    CHECK_FALSE(engine.clipPlaying());
    CHECK_FALSE(zui::PresetKeys::hookKey(VK_SPACE, 0x00000001));
    CHECK_FALSE(zui::PresetKeys::hookKey(VK_SPACE, static_cast<std::int64_t>(0xC0000001)));
#endif
    rig.processor.setPlayHead(nullptr);
}

#ifdef _WIN32
namespace {
// What FL Studio 2026 puts on the clipboard for three notes in bar 2 (File > Copy to MIDI clipboard): B6, G#6
// and F6 as FL names them, a beat apart, half a beat long, at 130 BPM.
const std::vector<std::uint8_t> kFromFl = {
    0x4d, 0x54, 0x68, 0x64, 0, 0, 0, 6, 0, 1, 0, 2, 0, 0x60, 0x4d, 0x54, 0x72, 0x6b, 0, 0, 0, 0x13, 0, 0xff, 0x51, 3, 7, 0x0a, 0xe2, 0, 0xff,
    0x58, 4, 4, 2, 0x18, 8, 0, 0xff, 0x2f, 0, 0x4d, 0x54, 0x72, 0x6b, 0, 0, 0, 0x2b, 0, 0xff, 3, 0x0a, 0x38, 0x30, 0x38, 0x20, 0x4b, 0x69, 0x63,
    0x6b, 0x20, 0x31, 0x83, 0x48, 0x90, 0x53, 0x64, 0x30, 0x80, 0x53, 0x40, 0x30, 0x90, 0x50, 0x64, 0x30, 0x80, 0x50, 0x40, 0x30, 0x90, 0x4d, 0x64,
    0x30, 0x80, 0x4d, 0x40, 0, 0xff, 0x2f, 0};
} // namespace

TEST_CASE("editor: notes copied in FL Studio's piano roll paste into the clip player", "[editor][play][fullscreen][host][flpaste][clipboard]") {
    Rig rig(nullptr, false, true);
    rig.editor->showPage(ZederiaEditor::Play);
    auto& play = dynamic_cast<zui::PlayPage&>(rig.editor->page(ZederiaEditor::Play));
    play.setFullScreen(true);
    rig.frames(3);
    ztest::FakeFlStudio fl;
    REQUIRE(fl.ready());
    fl.midi = kFromFl;
    juce::SystemClipboard::copyTextToClipboard("nothing to paste");
    const auto settle = [] {
        for (int i = 0; i < 12; ++i)
            ztest::pumpMessages();
    };
    const auto empty = [&] {
        rig.processor.session().edit("Empty", [](zed::Patch& p) {
            p.clips[0] = {};
            return true;
        });
        rig.frames(1);
    };
    const auto fromFl = [&](double at) { // the three notes, from beat `at`
        const auto notes = rig.processor.clip(0).notes;
        REQUIRE(notes.size() == 3);
        const int keys[] = {83, 80, 77};
        for (std::size_t i = 0; i < 3; ++i) {
            CHECK(notes[i].key == keys[i]);
            CHECK(notes[i].start == Catch::Approx(at + 0.75 + static_cast<double>(i)));
            CHECK(notes[i].length == Catch::Approx(0.5));
            CHECK(notes[i].velocity == Catch::Approx(100.0 / 127.0));
        }
    };
    juce::String message;
    // Ctrl+C in FL's piano roll (the keyboard hook tells the editor), Ctrl+V in Zederia's: Zederia has FL
    // choose Copy to MIDI clipboard, and the notes come to the playhead, in the place they had in their bar.
    CHECK_FALSE(rig.editor->hostClipboardKey('C', fl.scroller)); // FL gets its Ctrl+C as always
    CHECK(fl.menuOpened == 0);                                   // and nothing happens until a paste
    CHECK(play.rollKey('V', true, false, false));
    settle();
    CHECK(fl.menuOpened == 1);
    CHECK(fl.menuKeys == std::vector<int>{VK_DOWN, VK_RIGHT, VK_UP, VK_UP, VK_RETURN});
    CHECK(fl.chosen == 6);
    CHECK(fl.openMenus() == 0);
    fromFl(0.0);
    CHECK(rig.processor.session().history().undoLabel() == "Paste notes"); // one step to undo
    rig.processor.session().undo();
    CHECK(rig.processor.clip(0).notes.empty());
    // Again at bar 3: from the clipboard now, without FL's menu.
    play.setPlayhead(8.0);
    REQUIRE(play.pasteNotes(message));
    CHECK(message.contains("Pasted 3 notes"));
    CHECK(fl.menuOpened == 1);
    fromFl(8.0);
    // Notes copied in Zederia after that are the latest copy; and FL's again after another Ctrl+C there.
    play.setPlayhead(0.0);
    REQUIRE(play.copyNotes(message));
    empty();
    REQUIRE(play.pasteNotes(message));
    CHECK(rig.processor.clip(0).notes[0].start == Catch::Approx(0.0)); // Zederia's own start on the playhead
    CHECK(fl.menuOpened == 1);
    empty();
    rig.editor->hostClipboardKey('C', fl.roll);
    // Paste clip takes FL's notes as a whole clip, with their tempo and name.
    auto* paste = dynamic_cast<zui::Button*>(widgetTitled(play, "Paste clip"));
    REQUIRE(paste != nullptr);
    paste->onClick();
    settle();
    CHECK(fl.menuOpened == 2);
    fromFl(4.0); // bar 2, where they are in FL
    CHECK(rig.processor.clip(0).bars == 2.0);
    CHECK(rig.processor.clip(0).tempo == Catch::Approx(130.0).margin(0.01));
    CHECK(rig.processor.clip(0).name == "808 Kick 1");

    // A menu of another shape (another version of FL): Zederia closes it and chooses nothing.
    empty();
    const auto before = rig.processor.clip(0);
    fl.menuKeys.clear();
    fl.chosen = -1;
    fl.fileMenuHeight = 247; // an item more
    rig.editor->hostClipboardKey('C', fl.roll);
    CHECK(play.pasteNotes(message));
    settle();
    CHECK(fl.chosen == -1);
    CHECK(fl.openMenus() == 0);
    CHECK(fl.menuKeys == std::vector<int>{VK_DOWN, VK_RIGHT, VK_ESCAPE, VK_ESCAPE});
    CHECK(rig.processor.clip(0) == before);
    CHECK(rig.editor->helpStrip().showingMessage());
    fl.fileMenuHeight = 222;
    // Choosing the item by hand then works: the clipboard has a later copy, and FL is not asked.
    REQUIRE(zui::copyClipToClipboard("", kFromFl, {}) != 0);
    const int opened = fl.menuOpened;
    REQUIRE(play.pasteNotes(message));
    CHECK(fl.menuOpened == opened);
    fromFl(0.0);
    // The piano roll closed since the copy, and notes cut there: Zederia says what to do.
    empty();
    juce::SystemClipboard::copyTextToClipboard("nothing to paste");
    rig.editor->hostClipboardKey('C', fl.roll);
    ShowWindow(fl.roll, SW_HIDE);
    CHECK_FALSE(play.pasteNotes(message));
    CHECK(message.contains("Open FL Studio's piano roll"));
    ShowWindow(fl.roll, SW_SHOWNA);
    rig.editor->hostClipboardKey('X', fl.roll);
    CHECK_FALSE(play.pasteNotes(message));
    CHECK(message.contains("cut"));
    // Ctrl+C elsewhere in FL is no copy of notes.
    rig.editor->hostClipboardKey('C', fl.playlist);
    CHECK_FALSE(play.pasteNotes(message));
    CHECK(message.contains("cut"));
    CHECK(rig.processor.clip(0).notes.empty());
    CHECK(fl.menuOpened == opened);
}
#endif

#ifdef _WIN32
TEST_CASE("editor: inside FL Studio, Ctrl+V in its piano roll pastes the clip Copy clip copied", "[editor][play][fullscreen][host][clipboard]") {
    Rig rig(nullptr, false, true); // inside a host: the keyboard hook is in place
    REQUIRE(zui::PresetKeys::hooked());
    rig.processor.session().edit("A clip", [](zed::Patch& p) {
        p.clips[0] = steps(1, 8, 140.0);
        return true;
    });
    rig.editor->showPage(ZederiaEditor::Play);
    auto& play = dynamic_cast<zui::PlayPage&>(rig.editor->page(ZederiaEditor::Play));
    rig.frames(2);
    ztest::FakeFlStudio fl;
    REQUIRE(fl.ready());
    juce::String message;
    REQUIRE(play.copyClip(message));

    // The user presses Ctrl+V with FL's piano roll in front: the host never sees the V.
    SetFocus(fl.roll);
    REQUIRE(GetFocus() == fl.roll);
    BYTE saved[256] = {}, held[256] = {};
    GetKeyboardState(saved);
    std::copy(std::begin(saved), std::end(saved), std::begin(held));
    held[VK_CONTROL] = held[VK_LCONTROL] = 0x80;
    SetKeyboardState(held);
    const bool pressTaken = zui::PresetKeys::hookKey('V', 0x00000001);
    const bool releaseTaken = zui::PresetKeys::hookKey('V', static_cast<std::int64_t>(0xC0000001));
    SetKeyboardState(saved);
    CHECK(pressTaken);
    CHECK(releaseTaken);
    ztest::pumpMessages();
    CHECK(fl.target.drops == 1);
    REQUIRE(fl.target.files.size() == 1);
    CHECK(fl.target.files[0].endsWithIgnoreCase("Steps.mid"));
    juce::MemoryBlock dropped;
    REQUIRE(juce::File(fl.target.files[0]).loadFileAsData(dropped));
    const auto clipFile = midi::withEmptyTrack(rig.processor.exportClip(0)); // so that FL asks, and adds the notes
    CHECK(dropped.getSize() == clipFile.size());
    CHECK(std::memcmp(dropped.getData(), clipFile.data(), clipFile.size()) == 0);
}
#endif

#ifdef _WIN32
TEST_CASE("editor: inside FL Studio its dropdowns and right-click menus stay open", "[editor][focus][host][menu]") {
    // In FL Studio the dropdowns (Quality, a filter's type, an effect's mode) and the right-click menu
    // of an effect in the chain closed as they opened: FL gives a plug-in's window the keyboard when
    // it is clicked, and the editor gave it straight back to FL, from under the open menu.
    Rig rig(nullptr, false, true); // inside a host
    ztest::FakeFlStudio fl;
    REQUIRE(fl.ready());
    rig.editor->addToDesktop(0, fl.pluginForm);
    rig.editor->setVisible(true);
    REQUIRE(rig.editor->getPeer() != nullptr);
    const auto window = static_cast<HWND>(rig.editor->getPeer()->getNativeHandle());

    // A click on `control` as FL delivers it, then what each of the editor's frames does inside a
    // host: whether its menu is still open, over a window that kept the keyboard. (Checked before the
    // message loop runs: JUCE's menus close themselves when another program is in front, as the tests
    // run, whereas FL Studio is in front when its user clicks.)
    const auto staysOpen = [&](juce::Component& control, juce::ModifierKeys mods) {
        SetFocus(window); // FL gives a plug-in's window the keyboard when it is clicked
        REQUIRE(GetFocus() == window);
        const auto at = control.getLocalBounds().getCentre().toFloat();
        control.mouseDown(mouse(control, at, mods));     // it opens its menu
        rig.editor->mouseDown(mouse(control, at, mods)); // the editor hears the click
        auto* menu = juce::Component::getCurrentlyModalComponent();
        zui::giveKeysToHost(*rig.editor);
        const bool open = menu != nullptr && juce::Component::getCurrentlyModalComponent() == menu && GetFocus() == window;
        juce::PopupMenu::dismissAllActiveMenus();
        ztest::pumpMessages();
        CHECK(juce::Component::getCurrentlyModalComponent() == nullptr);
        return open;
    };

    rig.editor->showPage(ZederiaEditor::Synth);
    rig.frames(2);
    auto* quality = visibleWithParam<zui::ChoiceBox>(*rig.editor, "global.quality");
    REQUIRE(quality != nullptr);
    CHECK(staysOpen(*quality, {}));
    auto* filterType = visibleWithParam<zui::ChoiceBox>(*rig.editor, "filter1.type");
    REQUIRE(filterType != nullptr);
    CHECK(staysOpen(*filterType, {}));

    // A Chorus in Lane A and a Reverb in Master: a right-click on each in the chain.
    rig.editor->showPage(ZederiaEditor::Fx);
    auto& fx = dynamic_cast<zui::FxPage&>(rig.editor->page(ZederiaEditor::Fx));
    const auto typeOf = [](const char* id) {
        const auto types = Registry::get().effectTypes();
        for (std::size_t i = 0; i < types.size(); ++i)
            if (types[i].id == id)
                return static_cast<int>(i);
        return -1;
    };
    REQUIRE(fx.insertEffect(0, 0, typeOf("chorus")));
    REQUIRE(fx.insertEffect(2, 0, typeOf("reverb")));
    const auto rowOf = [&](const char* title) -> zui::Widget* {
        rig.frames(2);
        for (auto* w : all<zui::Widget>(fx))
            if (w->getTitle().contains(title) && zui::visibleWithin(*w, rig.editor))
                return w;
        return nullptr;
    };
    fx.select(0, 0);
    auto* chorusRow = rowOf("Lane A slot 1: Chorus");
    REQUIRE(chorusRow != nullptr);
    CHECK(staysOpen(*chorusRow, juce::ModifierKeys::rightButtonModifier));
    fx.select(2, 0);
    auto* reverbRow = rowOf("Master slot 1: Reverb");
    REQUIRE(reverbRow != nullptr);
    CHECK(staysOpen(*reverbRow, juce::ModifierKeys::rightButtonModifier));

    // Every dropdown on every page (on FX with Lane A's Chorus shown, then the Master lane's Reverb),
    // and the right-click menu of a knob on each page.
    std::set<juce::Component*> tried;
    int knobs = 0;
    const auto sweep = [&](int page, const juce::String& where) {
        rig.frames(2);
        for (auto* c : all<zui::ChoiceBox>(*rig.editor)) {
            if (tried.count(c) > 0 || !c->isEnabled() || !zui::visibleWithin(*c, rig.editor))
                continue;
            tried.insert(c);
            INFO(where << ": " << c->getTitle());
            CHECK(staysOpen(*c, {}));
        }
        for (auto* k : all<zui::Knob>(rig.editor->page(page)))
            if (k->isEnabled() && zui::visibleWithin(*k, rig.editor)) {
                INFO(where << ": right-click on " << k->getTitle());
                CHECK(staysOpen(*k, juce::ModifierKeys::rightButtonModifier));
                ++knobs;
                break;
            }
    };
    for (int page = 0; page < ZederiaEditor::NumPages; ++page) {
        rig.editor->showPage(page);
        if (page == ZederiaEditor::Fx)
            fx.select(0, 0);
        sweep(page, "page " + juce::String(page));
    }
    rig.editor->showPage(ZederiaEditor::Fx);
    fx.select(2, 0);
    sweep(ZederiaEditor::Fx, "FX, Master lane");
    CHECK(tried.size() >= 12);
    CHECK(knobs >= 4);

    // With every menu closed, the keyboard is FL's again within a frame.
    SetFocus(window);
    ztest::pumpMessages();
    CHECK(GetFocus() != window);
    rig.editor->removeFromDesktop();
}
#endif

TEST_CASE("editor: notes are named as the host names them, so a C8 here is a C8 in FL Studio's piano roll", "[editor][play][host]") {
    // The report: a C7 in the clip player came into FL Studio's piano roll as C8 after Copy to DAW,
    // Copy clip or Drag to host. It was the same note (MIDI 96); FL Studio calls middle C (note 60)
    // C5 where Zederia called it C4.
    struct Restore {
        ~Restore() { zui::setMiddleCOctave(0); }
    } restore;
    CHECK(zui::middleCOctave() == 4); // the test program is no host: as the Standalone, agents and the analysis
    CHECK(zui::keyName(60) == "C4");
    CHECK(zui::keyName(96) == "C7");
    zui::setMiddleCOctave(5); // FL Studio
    CHECK(zui::keyName(60) == "C5");
    CHECK(zui::keyName(96) == "C8");
    CHECK(zui::keyName(106) == "A#8");
    CHECK(zui::keyName(0) == "C0");
    CHECK(zui::keyName(127) == "G10");
    CHECK(zui::octaveName(3) == 4); // the computer keys' Z on note 48
    zui::setMiddleCOctave(3); // Ableton Live, Bitwig Studio, Cubase, Nuendo, Studio One, Logic
    CHECK(zui::keyName(60) == "C3");
    CHECK(zui::keyName(0) == "C-2");
    CHECK(zui::octaveName(3) == 2);
    zui::setMiddleCOctave(7); // not a convention: the host's again
    CHECK(zui::middleCOctave() == 4);

    // Inside FL Studio the piano roll names the notes it adds, and the keyboard its octave, by FL's names.
    zui::setMiddleCOctave(5);
    Rig rig(nullptr, false, true);
    rig.editor->showPage(ZederiaEditor::Play);
    auto& play = dynamic_cast<zui::PlayPage&>(rig.editor->page(ZederiaEditor::Play));
    rig.processor.session().setValue(idx("clip.slot"), 8); // an empty slot
    rig.frames(2);
    auto& roll = play.pianoRoll();
    const juce::Point<float> spot(roll.getWidth() * 0.4f, roll.getHeight() * 0.35f);
    roll.mouseDown(mouse(roll, spot));
    roll.mouseUp(mouse(roll, spot));
    REQUIRE(rig.processor.clip(7).notes.size() == 1);
    const int key = rig.processor.clip(7).notes[0].key;
    CHECK(rig.processor.session().history().undoLabel() == ("Add note " + zui::keyName(key)).toStdString());
    CHECK(zui::keyName(key).endsWith(juce::String(key / 12))); // FL's octave: one above Zederia's own C4 = 60
    rig.ctx().prefs.keysOctave = 3;
    rig.editor->keyboardLayer().refresh();
    zui::Widget* octave = nullptr;
    for (auto* w : all<zui::Widget>(*rig.editor))
        if (w->getTitle().startsWith("Computer keys: Z plays"))
            octave = w;
    REQUIRE(octave != nullptr);
    CHECK(octave->getTitle() == "Computer keys: Z plays C4, Q plays C5");
    auto* caption = dynamic_cast<zui::Caption*>(octave);
    REQUIRE(caption != nullptr);
    CHECK(caption->text() == "Oct 4");
}

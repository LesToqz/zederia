#include "PlayPage.h"

#include "ContentMenu.h"
#include "FileClipboard.h"
#include "HostPianoRoll.h"
#include "NoteClipboard.h"

#include "zederia/midi/MidiFile.h"
#include "zederia/params/ValueText.h"
#include "zederia/patch/ClipMarkers.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <limits>
#include <optional>

namespace zui {

namespace {

const zed::Registry& reg() { return zed::Registry::get(); }
int idx(const char* id) { return reg().indexOf(id); }

bool isBlackKey(int key) {
    const int pc = ((key % 12) + 12) % 12;
    return pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10;
}

// Note names (keyName, in Widgets) are the host's: middle C is C5 inside FL Studio, so a note keeps
// its name when the clip goes to FL's piano roll.

// A whole number without decimals, others with up to two: "140", "92.5".
juce::String numberText(double v) {
    const double r = std::round(v * 100.0) / 100.0;
    if (std::abs(r - std::round(r)) < 1.0e-9)
        return juce::String(static_cast<long long>(std::llround(r)));
    juce::String s(r, 2);
    while (s.endsWithChar('0'))
        s = s.dropLastCharacters(1);
    return s;
}

// The snap choices: a note value in quarter notes (0: none).
struct SnapChoice {
    const char* name;
    double beats;
};
constexpr SnapChoice kSnaps[] = {{"1/1", 4.0},  {"1/2", 2.0},         {"1/4", 1.0},          {"1/8", 0.5},  {"1/16", 0.25},
                                 {"1/32", 0.125}, {"1/8T", 1.0 / 3.0}, {"1/16T", 1.0 / 6.0}, {"None", 0.0}};

juce::String snapName(double beats) {
    for (const auto& s : kSnaps)
        if (std::abs(s.beats - beats) < 1.0e-9)
            return s.name;
    return numberText(beats);
}

} // namespace

// --- The arpeggiator's step lane ------------------------------------------------------------------------

class StepLane final : public Widget {
public:
    StepLane(Context& ctx, PlayPage& page) : ctx_(ctx), page_(page) {
        setWantsKeyboardFocus(true);
        keepsClickFocus = true; // arrow keys move between steps
        setTitle("Step lane");
        setHelp("Step lane", "Each step: click the top cell for on, tie or rest; drag the bar for velocity; drag the lower cells for transposition and ratchets. Arrow keys move, Space changes the state.");
        family = Family::Play;
    }
    zed::ArpPattern pattern() const {
        zed::ArpPattern p;
        ctx_.processor.readDocument([&](const zed::Patch& d) { p = d.arpPatterns[static_cast<std::size_t>(page_.patternSlot())]; });
        return p;
    }
    int steps() const { return static_cast<int>(ctx_.processor.plainValue(idx("arp.steps"))); }
    bool arpOn() const { return ctx_.processor.plainValue(idx("arp.on")) >= 0.5; }
    int playing() const { return playing_; }
    bool tick() override {
        const int s = steps(), slot = page_.patternSlot();
        const int rate = static_cast<int>(ctx_.processor.plainValue(idx("arp.rate")));
        const int playing = ctx_.processor.engine().arpStep();
        const bool on = arpOn();
        if (s != shownSteps_ || slot != shownSlot_ || rate != shownRate_ || playing != playing_ || on != onShown_) {
            shownSteps_ = s;
            shownSlot_ = slot;
            shownRate_ = rate;
            playing_ = playing;
            onShown_ = on;
            return true;
        }
        return false;
    }
    struct Rows {
        juce::Rectangle<float> state, velocity, transpose, ratchet;
    };
    Rows rows() const {
        auto area = getLocalBounds().toFloat().reduced(4.0f);
        area.removeFromLeft(70.0f);
        Rows r;
        r.state = area.removeFromTop(22.0f);
        area.removeFromTop(4.0f);
        r.ratchet = area.removeFromBottom(20.0f);
        area.removeFromBottom(4.0f);
        r.transpose = area.removeFromBottom(20.0f);
        area.removeFromBottom(4.0f);
        r.velocity = area;
        return r;
    }
    void draw(juce::Graphics& g) override {
        const Theme& t = theme();
        drawWell(g, getLocalBounds().toFloat());
        const auto r = rows();
        const auto labels = getLocalBounds().toFloat().reduced(8.0f, 4.0f).withWidth(62.0f);
        drawText(g, "Step", labels.withY(r.state.getY()).withHeight(r.state.getHeight()), kTextSmall, t.textDim);
        drawText(g, "Velocity", labels.withY(r.velocity.getCentreY() - 7.0f).withHeight(14.0f), kTextSmall, t.textDim);
        drawText(g, "Transpose", labels.withY(r.transpose.getY()).withHeight(r.transpose.getHeight()), kTextSmall, t.textDim);
        drawText(g, "Ratchet", labels.withY(r.ratchet.getY()).withHeight(r.ratchet.getHeight()), kTextSmall, t.textDim);
        const auto p = editing_ ? live_ : pattern();
        const int n = juce::jmax(1, steps());
        const float w = r.state.getWidth() / static_cast<float>(n);
        const bool on = arpOn();
        const auto& rates = zed::tempoDivisions();
        const int rate = juce::jlimit(0, static_cast<int>(rates.size()) - 1, static_cast<int>(ctx_.processor.plainValue(idx("arp.rate"))));
        const double stepBeats = zed::divisionInBeats(rates[static_cast<std::size_t>(rate)]);
        const float beatWidth = w / static_cast<float>(stepBeats);
        // Place guides in quarter notes. Triplet and dotted divisions can put a guide inside
        // a step, and a short pattern can stop halfway through a beat.
        for (int beat = 0; beat < static_cast<int>(std::ceil(n * stepBeats)); ++beat) {
            const float x = r.velocity.getX() + beatWidth * static_cast<float>(beat);
            const float width = std::min(beatWidth, r.velocity.getRight() - x);
            if (width <= 0.0f || beatWidth < 7.0f) break;
            if ((beat & 1) == 0) {
                g.setColour(t.displayGrid.withAlpha(0.26f));
                g.fillRect(x, r.velocity.getY(), width, r.velocity.getHeight());
            }
            g.setColour(t.lineStrong);
            g.drawVerticalLine(juce::roundToInt(x), r.velocity.getY(), r.velocity.getBottom());
        }
        for (float fraction : {0.25f, 0.5f, 0.75f}) {
            g.setColour(t.displayGrid);
            g.drawHorizontalLine(juce::roundToInt(r.velocity.getY() + r.velocity.getHeight() * fraction), r.velocity.getX(), r.velocity.getRight());
        }
        for (int i = 0; i < n; ++i) {
            const auto s = p.step(i);
            const float x = r.state.getX() + w * static_cast<float>(i);
            const bool focused = i == focusStep_ && showsFocus();
            const bool current = on && i == playing_;
            const bool strikes = s.state == zed::StepState::On;
            auto cell = juce::Rectangle<float>(x + 1.0f, r.state.getY(), w - 2.0f, r.state.getHeight());
            g.setColour(current ? t.lamp : strikes ? (on ? t.raised : t.panel) : t.display);
            g.fillRect(cell);
            g.setColour(current ? t.lamp.brighter(0.3f) : strikes ? t.lineStrong : t.displayGrid);
            g.fillRect(cell.withHeight(1.0f));
            if (s.state == zed::StepState::Tie) {
                g.setColour(t.lineStrong);
                g.drawRect(cell, 1.0f);
            }
            if (focused) {
                g.setColour(t.focus);
                g.drawRoundedRectangle(cell, 2.0f, 1.5f);
            }
            if (w > 16.0f)
                drawText(g, s.state == zed::StepState::On ? juce::String(i + 1) : s.state == zed::StepState::Tie ? "tie" : juce::String::fromUTF8("\xe2\x80\x93"), cell,
                         kTextSmall, current ? t.bg : on && strikes ? t.text : t.textDim, juce::Justification::centred,
                         s.state != zed::StepState::Rest);
            const float capWidth = juce::jlimit(3.0f, 26.0f, w * 0.58f);
            const float h = (r.velocity.getHeight() - 2.0f) * static_cast<float>(s.velocity);
            const auto bar = juce::Rectangle<float>(x + (w - capWidth) * 0.5f, r.velocity.getBottom() - 2.0f - h, capWidth, h + 2.0f);
            const auto ink = current ? t.lamp : t.control;
            g.setColour(ink.withAlpha(!strikes ? 0.08f : on ? 0.38f : 0.2f));
            g.fillRect(bar);
            g.setColour(ink.withAlpha(!strikes ? 0.35f : on ? 1.0f : 0.62f));
            g.fillRect(bar.withHeight(strikes ? 2.0f : 1.0f));
            const auto tcell = juce::Rectangle<float>(x + 1.0f, r.transpose.getY(), w - 2.0f, r.transpose.getHeight());
            g.setColour(t.raised);
            g.fillRect(tcell);
            if (w > 16.0f)
                drawText(g, s.transpose == 0 ? juce::String("0") : (s.transpose > 0 ? "+" : "") + juce::String(s.transpose), tcell, kTextSmall,
                         s.transpose == 0 ? t.textDim : t.text, juce::Justification::centred);
            const auto rcell = juce::Rectangle<float>(x + 1.0f, r.ratchet.getY(), w - 2.0f, r.ratchet.getHeight());
            g.setColour(t.raised);
            g.fillRect(rcell);
            if (w > 16.0f)
                drawText(g, juce::String(s.ratchet) + "x", rcell, kTextSmall, s.ratchet > 1 ? t.text : t.textDim, juce::Justification::centred);
        }
        drawFocus(g, getLocalBounds().toFloat());
    }
    int stepAt(float x) const {
        const auto r = rows();
        return juce::jlimit(0, juce::jmax(1, steps()) - 1, static_cast<int>((x - r.state.getX()) / r.state.getWidth() * static_cast<float>(juce::jmax(1, steps()))));
    }
    static void ensure(zed::ArpPattern& p, int i) {
        while (static_cast<int>(p.steps.size()) <= i && p.steps.size() < static_cast<std::size_t>(zed::kMaxArpSteps))
            p.steps.push_back({});
    }
    void mouseDown(const juce::MouseEvent& e) override {
        grabKeyboardFocus();
        live_ = pattern();
        editing_ = true;
        const auto r = rows();
        const int i = stepAt(e.position.x);
        focusStep_ = i;
        ensure(live_, i);
        auto& s = live_.steps[static_cast<std::size_t>(i)];
        if (r.state.contains(e.position)) {
            s.state = s.state == zed::StepState::On ? zed::StepState::Tie : s.state == zed::StepState::Tie ? zed::StepState::Rest : zed::StepState::On;
            region_ = 0;
        } else if (r.ratchet.contains(e.position)) {
            s.ratchet = s.ratchet % 4 + 1;
            region_ = 3;
        } else if (r.transpose.contains(e.position)) {
            region_ = 2;
            startTranspose_ = s.transpose;
        } else {
            region_ = 1;
        }
        mouseDrag(e);
    }
    void mouseDrag(const juce::MouseEvent& e) override {
        if (!editing_)
            return;
        const auto r = rows();
        const int i = stepAt(e.position.x);
        ensure(live_, i);
        auto& s = live_.steps[static_cast<std::size_t>(i)];
        if (region_ == 1)
            s.velocity = juce::jlimit(0.0, 1.0, static_cast<double>((r.velocity.getBottom() - e.position.y) / r.velocity.getHeight()));
        else if (region_ == 2)
            s.transpose = juce::jlimit(-24, 24, startTranspose_ - e.getDistanceFromDragStartY() / 6);
        ctx_.processor.setArpPatternLive(page_.patternSlot(), live_);
        repaint();
    }
    void mouseUp(const juce::MouseEvent&) override {
        if (!editing_)
            return;
        editing_ = false;
        static const char* names[] = {"Step state", "Step velocity", "Step transposition", "Step ratchet"};
        ctx_.session.commit(juce::String(names[region_]) + ", pattern " + juce::String(page_.patternSlot() + 1));
    }
    bool keyPressed(const juce::KeyPress& key) override {
        const int n = juce::jmax(1, steps());
        if (key == juce::KeyPress::rightKey) { focusStep_ = (focusStep_ + 1) % n; repaint(); return true; }
        if (key == juce::KeyPress::leftKey) { focusStep_ = (focusStep_ + n - 1) % n; repaint(); return true; }
        if (key == juce::KeyPress::spaceKey || key == juce::KeyPress::upKey || key == juce::KeyPress::downKey) {
            auto p = pattern();
            ensure(p, focusStep_);
            auto& s = p.steps[static_cast<std::size_t>(focusStep_)];
            if (key == juce::KeyPress::spaceKey)
                s.state = s.state == zed::StepState::On ? zed::StepState::Tie : s.state == zed::StepState::Tie ? zed::StepState::Rest : zed::StepState::On;
            else
                s.velocity = juce::jlimit(0.0, 1.0, s.velocity + (key == juce::KeyPress::upKey ? 0.1 : -0.1));
            ctx_.session.edit("Step " + juce::String(focusStep_ + 1), [&](zed::Patch& d) {
                d.arpPatterns[static_cast<std::size_t>(page_.patternSlot())] = p;
                return true;
            });
            repaint();
            return true;
        }
        return false;
    }

private:
    Context& ctx_;
    PlayPage& page_;
    zed::ArpPattern live_;
    bool editing_ = false;
    int region_ = 0, startTranspose_ = 0, focusStep_ = 0, shownSteps_ = -1, shownSlot_ = -1, playing_ = -1;
    int shownRate_ = -1;
    bool onShown_ = false;
};

// --- Chord memory ----------------------------------------------------------------------------------------

class ChordEditor final : public Widget {
public:
    explicit ChordEditor(Context& ctx) : ctx_(ctx) {
        setWantsKeyboardFocus(true);
        keepsClickFocus = true;
        setTitle("Chord notes");
        setHelp("Chord notes", "The chord one key plays: click semitones above the key (0 is the key itself). Arrow keys move, Space toggles.");
        family = Family::Play;
    }
    std::vector<int> notes() const {
        std::vector<int> n;
        ctx_.processor.readDocument([&](const zed::Patch& p) { n = p.chordNotes; });
        return n;
    }
    void draw(juce::Graphics& g) override {
        const Theme& t = theme();
        const auto area = getLocalBounds().toFloat();
        drawWell(g, area);
        const auto n = notes();
        const auto inner = area.reduced(6.0f, 4.0f);
        const float w = inner.getWidth() / 25.0f;
        static const bool black[12] = {false, true, false, true, false, false, true, false, true, false, true, false};
        for (int s = 0; s <= 24; ++s) {
            const auto cell = juce::Rectangle<float>(inner.getX() + w * static_cast<float>(s), inner.getY(), w - 1.0f, inner.getHeight() - 14.0f);
            const bool on = std::find(n.begin(), n.end(), s) != n.end();
            g.setColour(on ? t.control : black[s % 12] ? t.sunken : t.raised); // a note of the chord: a lit key
            g.fillRoundedRectangle(cell, 2.0f);
            if (s == focus_ && showsFocus()) {
                g.setColour(t.focus);
                g.drawRoundedRectangle(cell, 2.0f, 1.5f);
            }
            if (s % 12 == 0 || s == 4 || s == 7 || s == 16 || s == 19)
                drawText(g, juce::String(s), juce::Rectangle<float>(cell.getX() - 4.0f, inner.getBottom() - 13.0f, w + 8.0f, 13.0f), kTextSmall, t.textDim,
                         juce::Justification::centred);
        }
    }
    void toggle(int s) {
        auto n = notes();
        const auto it = std::find(n.begin(), n.end(), s);
        if (it != n.end()) {
            if (n.size() > 1)
                n.erase(it);
        } else if (n.size() < static_cast<std::size_t>(zed::kMaxChordNotes)) {
            n.push_back(s);
            std::sort(n.begin(), n.end());
        }
        ctx_.session.edit("Chord notes", [&](zed::Patch& p) {
            p.chordNotes = n;
            return true;
        });
        repaint();
    }
    void mouseDown(const juce::MouseEvent& e) override {
        grabKeyboardFocus();
        const auto inner = getLocalBounds().toFloat().reduced(6.0f, 4.0f);
        focus_ = juce::jlimit(0, 24, static_cast<int>((e.position.x - inner.getX()) / (inner.getWidth() / 25.0f)));
        toggle(focus_);
    }
    bool keyPressed(const juce::KeyPress& key) override {
        if (key == juce::KeyPress::rightKey) { focus_ = juce::jmin(24, focus_ + 1); repaint(); return true; }
        if (key == juce::KeyPress::leftKey) { focus_ = juce::jmax(0, focus_ - 1); repaint(); return true; }
        if (key == juce::KeyPress::spaceKey) { toggle(focus_); return true; }
        return false;
    }

private:
    Context& ctx_;
    int focus_ = 0;
};

// --- The clip's tempo and length -----------------------------------------------------------------------------

// A number of the clip in the chosen slot, its tempo or its length in bars: drag up or down, turn the
// wheel or use the arrow keys (Shift for fine steps), or double-click to type it. A drag is one undo
// step, and so are wheel turns and key presses in a row.
class ClipNumber final : public Widget {
public:
    enum class Field { Tempo, Bars };
    ClipNumber(Context& ctx, PlayPage& page, Field field) : ctx_(ctx), page_(page), field_(field) {
        setWantsKeyboardFocus(true);
        family = Family::Play;
        if (field_ == Field::Tempo) {
            setTitle("BPM");
            setHelp("BPM", "The clip's own tempo: Play uses it without a host tempo, or with Sync off. It goes out with the MIDI file. Drag, "
                           "wheel or double-click to type.");
        } else {
            setTitle("Bars");
            setHelp("Bars", "The clip's length: the piano roll grows it for notes past the end and shrinks it back, not below this. Drag, wheel "
                            "or double-click to type.");
        }
    }
    bool large = false; // a window of its own, with a large figure

    double value() const {
        const auto& c = page_.clip();
        return field_ == Field::Tempo ? c.tempo : c.bars;
    }
    double lowest() const { return field_ == Field::Tempo ? 20.0 : 0.25; }
    double highest() const { return field_ == Field::Tempo ? 999.0 : 256.0; }
    juce::String text() const { return numberText(value()); }
    // The host's tempo leads: Sync is on and the host gave one.
    bool followsHost() const { return field_ == Field::Tempo && ctx_.processor.plainValue(syncParam_) >= 0.5 && ctx_.processor.hostTempoKnown(); }

    bool tick() override {
        const double v = value();
        const bool follows = followsHost();
        if (v == shown_ && follows == followsShown_)
            return false;
        shown_ = v;
        followsShown_ = follows;
        return true;
    }
    void draw(juce::Graphics& g) override {
        const Theme& t = theme();
        auto area = getLocalBounds().toFloat();
        const bool over = isMouseOverOrDragging();
        const bool follows = followsHost();
        if (large) {
            drawWell(g, area);
            if (over) {
                g.setColour(t.control.withAlpha(0.65f));
                g.drawRect(area.reduced(0.5f), 1.0f);
            }
            auto inner = area.reduced(8.0f, 4.0f);
            const auto legend = inner.removeFromTop(14.0f);
            drawText(g, getTitle(), legend, kTextSmall, t.textDim);
            if (follows) // the clip follows the host's tempo now: its own is kept for later
                drawText(g, "host", legend, kTextSmall, t.lamp, juce::Justification::centredRight);
            const juce::String v = text();
            drawText(g, v, inner, fittingSize(v, inner.getWidth(), 24.0f, true), follows ? t.textFaint : t.displayLine, juce::Justification::centred, true);
        } else {
            const juce::String name = getTitle();
            drawText(g, name, area.removeFromLeft(std::min(textWidth(name, kTextSmall) + 8.0f, area.getWidth() * 0.5f)), kTextSmall, t.textDim);
            const auto box = area.withSizeKeepingCentre(area.getWidth(), std::min(area.getHeight(), 22.0f));
            drawWell(g, box);
            if (over) {
                g.setColour(t.control.withAlpha(0.65f));
                g.drawRect(box.reduced(0.5f), 1.0f);
            }
            drawText(g, text(), box.reduced(4.0f, 0.0f), kTextBody, t.text, juce::Justification::centred);
        }
        drawFocus(g, getLocalBounds().toFloat());
    }

    void mouseEnter(const juce::MouseEvent&) override { repaint(); }
    void mouseExit(const juce::MouseEvent&) override { repaint(); }
    void mouseDown(const juce::MouseEvent& e) override {
        if (e.mods.isPopupMenu())
            return;
        dragStart_ = value();
        before_ = page_.clip();
        dragging_ = true;
        repaint();
    }
    void mouseDrag(const juce::MouseEvent& e) override {
        if (!dragging_)
            return;
        const bool fine = e.mods.isShiftDown();
        const double unit = field_ == Field::Tempo ? (fine ? 0.1 : 1.0) : (fine ? 0.25 : 1.0);
        const double perPixel = field_ == Field::Tempo ? (fine ? 0.05 : 0.5) : (fine ? 0.03 : 0.125);
        const double v = dragStart_ - static_cast<double>(e.getDistanceFromDragStartY()) * perPixel;
        set(std::round(v / unit) * unit, Commit::Live);
    }
    void mouseUp(const juce::MouseEvent&) override {
        if (!dragging_)
            return;
        dragging_ = false;
        if (page_.clip() != before_)
            ctx_.session.commit(label());
        repaint();
    }
    void mouseDoubleClick(const juce::MouseEvent&) override { showTypeIn(); }
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override {
        if (w.deltaY == 0.0f) {
            Component::mouseWheelMove(e, w);
            return;
        }
        step(w.deltaY > 0.0f ? 1 : -1, e.mods.isShiftDown());
    }
    bool keyPressed(const juce::KeyPress& key) override {
        const int code = key.getKeyCode();
        if (code == juce::KeyPress::upKey || code == juce::KeyPress::downKey) {
            step(code == juce::KeyPress::upKey ? 1 : -1, key.getModifiers().isShiftDown());
            return true;
        }
        if (code == juce::KeyPress::returnKey) {
            showTypeIn();
            return true;
        }
        return false;
    }
    std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override {
        // The value as shown, and typed values, for screen readers.
        class Value final : public juce::AccessibilityValueInterface {
        public:
            explicit Value(ClipNumber& n) : n_(n) {}
            bool isReadOnly() const override { return false; }
            double getCurrentValue() const override { return n_.value(); }
            juce::String getCurrentValueAsString() const override { return n_.text(); }
            void setValue(double v) override { n_.type(v); }
            void setValueAsString(const juce::String& s) override { n_.type(s.getDoubleValue()); }
            AccessibleValueRange getRange() const override { return AccessibleValueRange({n_.lowest(), n_.highest()}, n_.isTempo() ? 1.0 : 0.25); }

        private:
            ClipNumber& n_;
        };
        return std::make_unique<juce::AccessibilityHandler>(*this, juce::AccessibilityRole::slider, juce::AccessibilityActions{},
                                                            juce::AccessibilityHandler::Interfaces{std::make_unique<Value>(*this)});
    }
    bool isTempo() const { return field_ == Field::Tempo; }
    // A typed value: one undo step.
    void type(double v) { set(v, Commit::Step); }

private:
    enum class Commit { Live, Merge, Step }; // while dragging; wheel turns and keys in a row; one step
    juce::String label() const { return (field_ == Field::Tempo ? "Clip tempo, clip " : "Clip length, clip ") + juce::String(page_.clipSlot() + 1); }
    void step(int direction, bool fine) {
        const double unit = field_ == Field::Tempo ? (fine ? 0.1 : 1.0) : (fine ? 0.25 : 1.0);
        set(std::round((value() + unit * direction) / unit) * unit, Commit::Merge);
    }
    void set(double v, Commit how) {
        v = juce::jlimit(lowest(), highest(), v);
        const int slot = page_.clipSlot();
        zed::Clip c = page_.clip();
        double& field = field_ == Field::Tempo ? c.tempo : c.bars;
        if (field == v)
            return;
        field = v;
        if (field_ == Field::Bars)
            c.minBars = v; // the length set: the piano roll does not shorten the clip past it
        if (how == Commit::Step) {
            ctx_.session.edit(label(), [&](zed::Patch& p) {
                p.clips[static_cast<std::size_t>(slot)] = c;
                return true;
            });
        } else {
            ctx_.processor.setClipLive(slot, c);
            if (how == Commit::Merge)
                ctx_.session.commit(label(), label());
        }
        repaint();
    }
    void showTypeIn() {
        typeIn_ = std::make_unique<juce::TextEditor>("value");
        auto& editor = *typeIn_;
        editor.setTitle("Type the clip's " + juce::String(isTempo() ? "tempo" : "length in bars"));
        editor.setFont(font(kTextBody));
        editor.setJustification(juce::Justification::centred);
        editor.setText(text(), false);
        editor.selectAll();
        editor.setBounds(getLocalBounds().withSizeKeepingCentre(getWidth(), juce::jmin(getHeight(), 22)));
        addAndMakeVisible(editor);
        editor.grabKeyboardFocus();
        const auto close = [this](bool accept) {
            if (typeIn_ == nullptr)
                return;
            const juce::String typed = typeIn_->getText();
            juce::MessageManager::callAsync([safe = juce::Component::SafePointer<ClipNumber>(this)] {
                if (safe != nullptr)
                    safe->typeIn_.reset();
            });
            if (accept && typed.containsAnyOf("0123456789"))
                type(typed.retainCharacters("0123456789.").getDoubleValue());
            grabKeyboardFocus();
        };
        editor.onReturnKey = [close] { close(true); };
        editor.onEscapeKey = [close] { close(false); };
        editor.onFocusLost = [close] { close(false); };
    }

    Context& ctx_;
    PlayPage& page_;
    Field field_;
    int syncParam_ = idx("clip.sync");
    double shown_ = -1.0, dragStart_ = 0.0;
    bool followsShown_ = false, dragging_ = false;
    zed::Clip before_;
    std::unique_ptr<juce::TextEditor> typeIn_;
};

// --- Piano roll --------------------------------------------------------------------------------------------
//
// The clip in the chosen slot. On the page it shows the whole clip, fitted to its room. In full screen
// it is an editor that scrolls and zooms: across the top an overview of the clip with the view's window
// in it and a ruler; beside the rows a keyboard that plays the key clicked; a scroll bar for the keys;
// under a splitter a velocity lane. While the clip plays, a playhead runs over it. Under the ruler, on the
// page too, lie the clip's markers: tags that name places in it.
//
// It paints only what is asked for: while a clip plays, a frame repaints a strip around the playhead
// (and the keys that start or stop sounding), and each part checks the area being painted first.

namespace {
// Work to do after `ms`, from the message loop as a message of its own, never inside a juce::Timer's
// callback. FL Studio runs its message loop while it takes a dropped file, and a callAfterDelay whose
// callback runs that loop fires again inside itself and is deleted twice: FL crashed on Copy to DAW.
void afterDelay(int ms, std::function<void()> work) {
    juce::Timer::callAfterDelay(ms, [work = std::move(work)]() mutable {
        if (work != nullptr)
            juce::MessageManager::callAsync(std::exchange(work, nullptr));
    });
}

constexpr float kRollInset = 4.0f;
constexpr float kKeysWidth = 64.0f, kScrollWidth = 18.0f, kOverviewHeight = 20.0f, kRulerHeight = 20.0f, kSplitHeight = 8.0f;
// The page's small roll: keys long enough for a C's name on its front, clear of the black keys.
constexpr float kCompactKeys = 52.0f, kCompactRuler = 17.0f, kCompactLane = 40.0f;
// The strip of markers under the ruler. A marker's flag points down at its place, so half of it lies before
// that: at the clip's start it reaches that far into the column of the keys.
constexpr float kMarkerStrip = 20.0f, kCompactMarkers = 16.0f, kHalfFlag = 5.0f;
constexpr float kWidestTag = 200.0f, kCompactTag = 120.0f;
constexpr float kArrow = 14.0f; // the step arrows at the ends of the scroll bars
constexpr double kMostPixelsPerBeat = 480.0;
constexpr float kFewestRowPixels = 6.0f, kMostRowPixels = 64.0f, kLeastLane = 44.0f;
constexpr double kWheelNotch = 120.0 * 0.5 / 256.0; // the framework's deltaY for one notch of a wheel

// A place in a clip as its ruler counts: bar, beat and sixteenth, each from 1 ("2.3.1").
juce::String placeText(double beat, int beatsPerBar) {
    const auto sixteenths = static_cast<int>(std::floor(std::max(0.0, beat) * 4.0 + 1.0e-6));
    const int bar = std::max(1, beatsPerBar) * 4;
    return juce::String(sixteenths / bar + 1) + "." + juce::String(sixteenths % bar / 4 + 1) + "." + juce::String(sixteenths % 4 + 1);
}

// A marker's flag: a small plate with a point below, on the middle of `box`.
juce::Path flagPath(juce::Rectangle<float> box) {
    juce::Path path;
    const float shoulder = box.getBottom() - box.getWidth() * 0.5f;
    path.startNewSubPath(box.getTopLeft());
    path.lineTo(box.getTopRight());
    path.lineTo(box.getRight(), shoulder);
    path.lineTo(box.getCentreX(), box.getBottom());
    path.lineTo(box.getX(), shoulder);
    path.closeSubPath();
    return path;
}

// As much of a text as `width` holds, with an ellipsis where that is not all of it; nothing where not even
// a letter fits.
juce::String cutToFit(const juce::String& text, float size, float width) {
    if (textWidth(text, size) <= width)
        return text;
    const auto cut = [&text](int letters) { return text.substring(0, letters).trimEnd() + juce::String::charToString(0x2026); };
    int fits = 0, most = text.length() - 1;
    while (fits < most) {
        const int letters = (fits + most + 1) / 2;
        if (textWidth(cut(letters), size) <= width)
            fits = letters;
        else
            most = letters - 1;
    }
    return fits > 0 ? cut(fits) : juce::String();
}

// What a marker's name takes: as many bytes as a marker holds, on one line.
class MarkerTextFilter final : public juce::TextEditor::InputFilter {
public:
    juce::String filterNewText(juce::TextEditor& editor, const juce::String& typed) override {
        auto room = static_cast<int>(zed::kMaxMarkerText) - static_cast<int>(editor.getText().getNumBytesAsUTF8()) +
                    static_cast<int>(editor.getHighlightedText().getNumBytesAsUTF8());
        juce::String out;
        for (auto p = typed.getCharPointer(); !p.isEmpty();) {
            const auto letter = juce::String::charToString(p.getAndAdvance());
            room -= static_cast<int>(letter.getNumBytesAsUTF8());
            if (room < 0)
                break;
            out += letter;
        }
        return out.replaceCharacters("\r\n\t", "   ");
    }
};
} // namespace

// The key at the start of the strip of markers: it adds one at the playhead. Flat on the glass, as the
// lane's name below is; on the page, where the keys are narrower, a small flag stands for the word.
class MarkerKey final : public Button {
public:
    MarkerKey() : Button("Marker", Glyph::Plus) {
        setMouseClickGrabsKeyboardFocus(false); // a click leaves the keyboard with the piano roll
        setTitle("Add marker");
        family = Family::Play;
    }
    bool word = true;

    void draw(juce::Graphics& g) override {
        const Theme& t = theme();
        const auto area = getLocalBounds().toFloat();
        const auto ink = isMouseOver() ? t.text : t.textDim;
        g.setColour(ink);
        g.fillPath(glyphPath(Glyph::Plus, area.withTrimmedLeft(5.0f).withWidth(8.0f).withSizeKeepingCentre(8.0f, 8.0f)));
        if (word)
            drawText(g, text(), area.withTrimmedLeft(17.0f), kTextSmall, ink);
        else
            g.fillPath(flagPath(area.withTrimmedLeft(17.0f).withWidth(kHalfFlag * 2.0f + 1.0f).withSizeKeepingCentre(kHalfFlag * 2.0f + 1.0f, 11.0f)));
        drawFocus(g, area);
    }
};

// The piano roll's vertical zoom: a small key above the scroll bar, where FL Studio's piano roll has
// its own. Drag it up or down and the keys and their rows grow or shrink; the wheel over it and the
// arrow keys do the same, and a double-click (or Enter) fits the clip's notes to the view. The bar on
// it is as long as the keys are tall, from a dot to nearly the whole control.
class RowZoom final : public Widget {
public:
    RowZoom() {
        setWantsKeyboardFocus(true);
        setMouseClickGrabsKeyboardFocus(false); // a click leaves the keyboard with the piano roll and its selected notes
        setTitle("Vertical zoom");
        setHelp("Vertical zoom", "Drag up or down to make the keys and their rows taller or shorter (Alt+wheel over the rows does too). "
                                 "Double-click fits the clip's notes.");
        setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
        family = Family::Play;
    }
    std::function<float()> height;           // of a row, in pixels
    std::function<void(float)> onHeight;     // a height from the keys or a screen reader
    std::function<void()> onPress;           // a drag starts
    std::function<void(double)> onDrag;      // the height as a factor of the one the drag started from
    std::function<void(float)> onWheel;      // the wheel's deltaY
    std::function<void()> onFit;

    bool hasVisibleLabel() const override { return false; } // its place and its bar say what it is, as in FL Studio
    void draw(juce::Graphics& g) override {
        const Theme& t = theme();
        const auto area = getLocalBounds().toFloat().reduced(0.5f);
        drawPanel(g, area, pressed_ ? t.sunken : isMouseOver() ? t.raised.brighter(0.12f) : t.raised);
        g.setColour(t.textDim);
        g.fillPath(glyphPath(Glyph::ChevronUp, area.withHeight(9.0f).withSizeKeepingCentre(7.0f, 7.0f)));
        g.fillPath(glyphPath(Glyph::ChevronDown, area.withTop(area.getBottom() - 9.0f).withSizeKeepingCentre(7.0f, 7.0f)));
        const float share = std::log(row() / kFewestRowPixels) / std::log(kMostRowPixels / kFewestRowPixels);
        const float longest = area.getHeight() - 20.0f;
        g.setColour(t.control);
        g.fillRect(juce::Rectangle<float>(4.0f, std::round(3.0f + (longest - 3.0f) * juce::jlimit(0.0f, 1.0f, share))).withCentre(area.getCentre()));
        drawFocus(g, getLocalBounds().toFloat());
    }

    void mouseEnter(const juce::MouseEvent&) override { repaint(); }
    void mouseExit(const juce::MouseEvent&) override { repaint(); }
    void mouseDown(const juce::MouseEvent& e) override {
        if (e.mods.isPopupMenu())
            return;
        pressed_ = true;
        if (onPress)
            onPress();
        repaint();
    }
    void mouseDrag(const juce::MouseEvent& e) override {
        if (pressed_ && onDrag)
            onDrag(factor(e.getDistanceFromDragStartY()));
    }
    // Twice the height for each 80 px up, half of it for each 80 px down: a drag feels the same on short
    // rows and on tall ones.
    static double factor(int dragged) { return std::pow(2.0, -static_cast<double>(dragged) / 80.0); }
    void mouseUp(const juce::MouseEvent&) override {
        pressed_ = false;
        repaint();
    }
    void mouseDoubleClick(const juce::MouseEvent& e) override {
        if (!e.mods.isPopupMenu() && onFit)
            onFit();
    }
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override {
        if (w.deltaY == 0.0f || !onWheel)
            Component::mouseWheelMove(e, w);
        else
            onWheel(w.deltaY);
    }
    bool keyPressed(const juce::KeyPress& key) override {
        const int code = key.getKeyCode();
        const float step = key.getModifiers().isShiftDown() ? 4.0f : 1.0f;
        if (code == juce::KeyPress::upKey || code == juce::KeyPress::rightKey) set(row() + step);
        else if (code == juce::KeyPress::downKey || code == juce::KeyPress::leftKey) set(row() - step);
        else if (code == juce::KeyPress::homeKey) set(kFewestRowPixels);
        else if (code == juce::KeyPress::endKey) set(kMostRowPixels);
        else if (code == juce::KeyPress::returnKey) { if (onFit) onFit(); }
        else
            return false;
        return true;
    }
    std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override {
        class Value final : public juce::AccessibilityValueInterface {
        public:
            explicit Value(RowZoom& z) : z_(z) {}
            bool isReadOnly() const override { return false; }
            double getCurrentValue() const override { return static_cast<double>(z_.row()); }
            juce::String getCurrentValueAsString() const override { return numberText(getCurrentValue()) + " pixels"; }
            void setValue(double v) override { z_.set(static_cast<float>(v)); }
            void setValueAsString(const juce::String& s) override { z_.set(s.getFloatValue()); }
            AccessibleValueRange getRange() const override {
                return AccessibleValueRange({static_cast<double>(kFewestRowPixels), static_cast<double>(kMostRowPixels)}, 1.0);
            }

        private:
            RowZoom& z_;
        };
        return std::make_unique<juce::AccessibilityHandler>(*this, juce::AccessibilityRole::slider, juce::AccessibilityActions{},
                                                            juce::AccessibilityHandler::Interfaces{std::make_unique<Value>(*this)});
    }

private:
    float row() const { return height ? height() : kFewestRowPixels; }
    void set(float h) {
        if (onHeight)
            onHeight(juce::jlimit(kFewestRowPixels, kMostRowPixels, h));
    }
    bool pressed_ = false;
};

class PianoRoll final : public Widget {
public:
    PianoRoll(Context& ctx, PlayPage& page) : ctx_(ctx), page_(page) {
        setWantsKeyboardFocus(true);
        keepsClickFocus = true; // Delete removes the selected notes; the arrow keys move them
        setTitle("Piano roll");
        family = Family::Play;
        setOpaque(true);
        zoom_.height = [this] { return rowH; };
        zoom_.onPress = [this] { zoomFrom_ = heldNotes(); };
        zoom_.onDrag = [this](double factor) { sizeRows(zoomFrom_, static_cast<float>(static_cast<double>(zoomFrom_.height) * factor)); };
        zoom_.onHeight = [this](float height) { sizeRows(heldNotes(), height); };
        zoom_.onWheel = [this](float delta) { wheelRows(delta, {}); };
        zoom_.onFit = [this] { fitRows(); };
        addChildComponent(zoom_);
        // Inside a host Ctrl+T is the host's.
        addMarker_.setHelp("Add marker", juce::String("Adds a marker at the playhead") + (ctx.processor.insideHost() ? "" : " (Ctrl+T)") +
                                             ": a numbered tag for a place in the clip. Double-click a tag to type its name.");
        addMarker_.onClick = [this] {
            if (!addMarker_.hasKeyboardFocus(false))
                grabKeyboardFocus(); // the keys work on the new marker next
            addMarkerAtPlayhead();
        };
        addAndMakeVisible(addMarker_);
        setFull(false);
    }
    ~PianoRoll() override {
        if (auditionKey_ >= 0) // the page is going: only the note ends
            ctx_.processor.keyboardState().noteOff(1, auditionKey_, 0.0f);
    }

    double grid = 0.25; // the snap, in quarter notes (a sixteenth); 0: none
    std::function<void()> onGrid; // the snap was set: the button that names it follows
    std::set<int> selected;
    // The playhead marker, as in FL Studio: where Play starts, in beats. The yellow line shows it while
    // nothing plays; a click or a drag in the ruler moves it (and a run of Play with it).
    // It may stand after the clip's end, as FL Studio's does (Play comes round from there in a loop,
    // and pasted notes make the clip longer), up to the longest a clip gets.
    double startBeat() const { return startBeat_; }
    void setStartBeat(double beat) {
        const double last = 256.0 * std::max(1, page_.clip().beatsPerBar) - (grid > 0.0 ? grid : 1.0 / 16.0);
        startBeat_ = juce::jlimit(0.0, last, beat);
    }
    // Full screen's view: the pixels a row takes, the velocity lane's height (both kept with the
    // page), the beat at the left edge, the pixels a beat takes and the key boundary at the top edge.
    float rowH = 18.0f, laneH = 96.0f;
    double viewBeat = 0.0, pxPerBeat = 64.0, topKey = 84.0;

    bool full() const { return full_; }
    void setFull(bool on) {
        full_ = on;
        endNaming(true);
        zoom_.setVisible(on);
        addMarker_.word = on;
        setHelp("Piano roll", notesHelp());
        fitPending_ = on;
        resized();
        repaint();
    }
    juce::String notesHelp() const {
        return full_ ? "Click adds a note, dragging places it; drag a note to move it, its right edge to stretch it. Right-click removes; "
                       "Ctrl+drag selects; the middle button moves the view."
                     : "Click adds a note; drag to move, the right edge for length, the lower strip for velocity. Right-click removes; "
                       "Ctrl+drag selects.";
    }
    // What the help strip says: about the part of the roll under the pointer.
    void showHelpFor(juce::Point<float> p) {
        juce::String text = notesHelp();
        const auto a = areas();
        if (a.ruler.contains(p)) {
            text = full_ ? "Click or drag to place the playhead: Play starts and Ctrl+V pastes there. Ctrl+wheel zooms in time; the wheel here moves along."
                         : "Click or drag to place the playhead: Play starts and Ctrl+V pastes there.";
        } else if (a.markers.contains(p) || tagAt(p) >= 0) {
            text = "Click to add a marker, a numbered tag. Drag a marker to move it, double-click it to type its name, right-click it for more.";
        } else if (full_) {
            if (a.overview.contains(p))
                text = "The whole clip: drag the window to move along it, its edges to zoom; a double-click shows all of it, the arrows step a bar.";
            else if (a.keys.contains(p))
                text = "Click a key to hear it. The wheel scrolls the rows; Alt+wheel, or a middle-button drag up or down, makes the keys taller or shorter.";
            else if (a.lane.contains(p) || a.laneLabel.contains(p))
                text = "Drag across notes to set how loud they play: the selected ones, when there are any.";
            else if (a.scroll.contains(p))
                text = "Drag to scroll through the keys; the arrows step through them. The small key above makes the keys taller or shorter.";
            else if (a.split.contains(p))
                text = "Drag to make the velocity lane taller or shorter.";
        }
        if (text != helpText)
            setHelp("Piano roll", text);
    }
    void setGrid(double beats) {
        grid = std::max(0.0, beats);
        if (onGrid)
            onGrid();
        repaint();
    }
    void openSnapMenu(juce::Component& button) {
        juce::PopupMenu menu;
        menu.addSectionHeader("Snap");
        for (const auto& s : kSnaps)
            menu.addItem(s.name, true, std::abs(s.beats - grid) < 1.0e-9, [this, beats = s.beats] { setGrid(beats); });
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&button));
    }

    // --- Geometry ---------------------------------------------------------------------------------------
    struct Areas {
        juce::Rectangle<float> corner, overview, ruler, zoom, addMarker, markers, keys, grid, scroll, split, laneLabel, lane;
    };
    Areas areas() const {
        Areas a;
        auto r = getLocalBounds().toFloat().reduced(kRollInset);
        if (!full_) {
            a.ruler = r.removeFromTop(kCompactRuler);
            a.corner = a.ruler.removeFromLeft(kCompactKeys);
            a.markers = r.removeFromTop(kCompactMarkers);
            a.addMarker = a.markers.removeFromLeft(kCompactKeys);
            a.lane = r.removeFromBottom(kCompactLane);
            a.laneLabel = a.lane.removeFromLeft(kCompactKeys);
            r.removeFromBottom(4.0f);
            a.keys = r.removeFromLeft(kCompactKeys);
            a.grid = r;
            return a;
        }
        auto top = r.removeFromTop(kOverviewHeight + kRulerHeight);
        a.corner = top.removeFromLeft(kKeysWidth);
        a.zoom = top.removeFromRight(kScrollWidth);
        a.overview = top.removeFromTop(kOverviewHeight);
        a.ruler = top;
        a.markers = r.removeFromTop(kMarkerStrip);
        a.addMarker = a.markers.removeFromLeft(kKeysWidth);
        a.markers.removeFromRight(kScrollWidth);
        const float lane = juce::jlimit(kLeastLane, std::max(kLeastLane, (r.getHeight() - kSplitHeight) * 0.5f), laneH);
        auto bottom = r.removeFromBottom(lane);
        a.split = r.removeFromBottom(kSplitHeight);
        a.laneLabel = bottom.removeFromLeft(kKeysWidth);
        bottom.removeFromRight(kScrollWidth);
        a.lane = bottom;
        a.keys = r.removeFromLeft(kKeysWidth);
        a.scroll = r.removeFromRight(kScrollWidth);
        a.grid = r;
        return a;
    }
    // Beats and keys to the rows' pixels and back.
    struct Map {
        juce::Rectangle<float> grid;
        double beat0 = 0.0, pxPerBeat = 1.0, topKey = 72.0;
        float rowH = 10.0f;
        float x(double b) const { return grid.getX() + static_cast<float>((b - beat0) * pxPerBeat); }
        double beat(float px) const { return beat0 + static_cast<double>(px - grid.getX()) / pxPerBeat; }
        float y(int k) const { return grid.getY() + static_cast<float>((topKey - static_cast<double>(k) - 1.0) * static_cast<double>(rowH)); }
        // The key whose row `py` is in, a row's first pixel included.
        int key(float py) const { return static_cast<int>(std::ceil(topKey - static_cast<double>(py - grid.getY()) / static_cast<double>(rowH) - 1.0e-9)) - 1; }
        // A row from its top to its bottom, on whole pixels (the small roll's rows are not whole ones).
        juce::Range<float> row(int k) const { return {std::round(y(k)), std::round(y(k - 1))}; }
    };
    // Full screen: the view. On the page: the clip fitted, its keys and its whole length.
    Map mapFor(const zed::Clip& c) const {
        Map m;
        m.grid = areas().grid;
        if (full_) {
            m.beat0 = viewBeat;
            m.pxPerBeat = pxPerBeat;
            m.topKey = topKey;
            m.rowH = rowH;
            return m;
        }
        int low = 0, high = 0;
        range(c, low, high);
        m.rowH = m.grid.getHeight() / static_cast<float>(high - low + 1);
        m.topKey = high + 1;
        m.pxPerBeat = static_cast<double>(m.grid.getWidth()) / std::max(1.0, c.lengthBeats());
        return m;
    }
    void range(const zed::Clip& c, int& low, int& high) const {
        low = 48;
        high = 72;
        for (const auto& n : c.notes) {
            low = std::min(low, n.key - 2);
            high = std::max(high, n.key + 2);
        }
        if (high - low < 24)
            high = low + 24;
    }
    // A note fills its row but for the line under it, and ends a pixel early: notes a semitone apart and
    // notes that follow each other stay apart.
    static juce::Rectangle<float> noteBox(const zed::ClipNote& n, const Map& m) {
        const float x0 = std::round(m.x(n.start)), x1 = std::round(m.x(n.start + n.length));
        const auto row = m.row(n.key);
        return {x0, row.getStart(), std::max(3.0f, x1 - x0 - 1.0f), std::max(1.0f, row.getLength() - 1.0f)};
    }
    // The velocity lane's scale: a stem's head stands from the lane's floor to just under its top.
    static float laneRoom(const Areas& a) { return a.lane.getHeight() - 7.0f; }
    static double levelAt(const Areas& a, float y) { return juce::jlimit(0.01, 1.0, static_cast<double>((a.lane.getBottom() - y) / laneRoom(a))); }
    const zed::Clip& shownClip() const { return editing_ ? live_ : page_.clip(); }
    int noteAt(juce::Point<float> p, bool& edge) const {
        const auto& c = shownClip();
        const auto m = mapFor(c);
        if (!m.grid.expanded(0.0f, 1.0f).contains(p))
            return -1;
        for (int i = static_cast<int>(c.notes.size()) - 1; i >= 0; --i) {
            const auto box = noteBox(c.notes[static_cast<std::size_t>(i)], m);
            if (box.expanded(0.0f, 1.0f).contains(p)) {
                edge = p.x > box.getRight() - std::min(5.0f, box.getWidth() * 0.4f);
                return i;
            }
        }
        return -1;
    }

    // --- What is under the pointer -----------------------------------------------------------------------
    // A key (over the rows or the keyboard), a place in the clip, a note and whether its right edge, a
    // level in the velocity lane; a marker, or the place where a click adds one.
    struct Under {
        int key = -1, note = -1, marker = -1;
        double beat = -1.0, level = -1.0, newMarker = -1.0;
        bool edge = false;
    };
    Under underAt(juce::Point<float> p) const {
        Under u;
        const auto a = areas();
        const auto m = mapFor(shownClip());
        if (a.grid.contains(p) || a.keys.contains(p))
            u.key = juce::jlimit(0, 127, m.key(p.y));
        if (a.grid.contains(p)) {
            u.note = noteAt(p, u.edge);
            u.beat = std::max(0.0, m.beat(p.x));
        } else if (a.lane.contains(p)) {
            u.level = levelAt(a, p.y);
        } else if (u.marker = markerToGrab(p); u.marker < 0 && a.markers.contains(p) && hasRoomForMarker(shownClip())) {
            u.newMarker = markerBeat(p.x, juce::ModifierKeys::currentModifiers.isAltDown());
        }
        return u;
    }
    void lookAt(juce::Point<float> p) {
        pointer_ = p;
        setUnder(underAt(p));
    }
    // The key it names and the notes it lights repaint; the corner follows with the next frame.
    void setUnder(const Under& now) {
        const Under before = std::exchange(under_, now);
        if (now.key != before.key)
            for (const int k : {before.key, now.key})
                if (k >= 0)
                    repaint(keyArea(k));
        if (now.note != before.note || now.edge != before.edge) {
            const auto& c = shownClip();
            const auto a = areas();
            const auto m = mapFor(c);
            for (const int i : {before.note, now.note})
                if (i >= 0 && i < static_cast<int>(c.notes.size())) {
                    const auto box = noteBox(c.notes[static_cast<std::size_t>(i)], m).expanded(1.0f);
                    repaint(box.getIntersection(a.grid).getSmallestIntegerContainer());
                    repaint(box.withY(a.lane.getY()).withHeight(a.lane.getHeight()).expanded(6.0f, 0.0f).getIntersection(a.lane).getSmallestIntegerContainer());
                }
        }
        if (now.marker != before.marker || now.newMarker != before.newMarker)
            repaint(markerArea(areas()).getSmallestIntegerContainer());
    }
    // The corner's two lines, the second one smaller; in the lamp's colour while the clip plays.
    struct Readout {
        juce::String top, bottom;
        bool lamp = false;
        bool operator==(const Readout&) const = default;
    };
    Readout readout() const {
        const auto& c = shownClip();
        const auto place = [&c](double beat) { return placeText(beat, c.beatsPerBar); };
        const auto noted = [&c](int i) { return i >= 0 && i < static_cast<int>(c.notes.size()); };
        if (editing_ && (mode_ == Mode::Move || mode_ == Mode::Length) && noted(grabbed_)) {
            const auto& n = c.notes[static_cast<std::size_t>(grabbed_)];
            return {keyName(n.key), mode_ == Mode::Move ? place(n.start) : numberText(n.length) + (n.length == 1.0 ? " beat" : " beats")};
        }
        if (mode_ == Mode::Marker && marker_.has_value())
            return {place(marker_->beat), "Marker"};
        if (under_.newMarker >= 0.0 || (under_.marker >= 0 && under_.marker < static_cast<int>(c.markers.size())))
            return {place(under_.newMarker >= 0.0 ? under_.newMarker : c.markers[static_cast<std::size_t>(under_.marker)].beat), "Marker"};
        if (under_.level >= 0.0)
            return {juce::String(juce::roundToInt(under_.level * 127.0)), "Velocity"};
        if (noted(under_.note))
            return {keyName(c.notes[static_cast<std::size_t>(under_.note)].key), place(c.notes[static_cast<std::size_t>(under_.note)].start)};
        if (under_.key >= 0) // where a click adds a note
            return {keyName(under_.key), under_.beat < 0.0 ? "Note " + juce::String(under_.key)
                                                           : place(grid > 0.0 ? std::floor(under_.beat / grid + 1.0e-6) * grid : under_.beat)};
        const bool playing = playRunning_ && lastPosition_ >= 0.0;
        return {place(playing ? lastPosition_ : startBeat_), playing ? "Playing" : "Playhead", playing};
    }

    // --- Full screen's view ----------------------------------------------------------------------------
    // How much the overview shows: the clip and a bar after it, and as far as the view has gone.
    double extent(const zed::Clip& c) const {
        const double visible = static_cast<double>(areas().grid.getWidth()) / pxPerBeat;
        return std::max(std::max(c.lengthBeats(), 1.0) + std::max(1, c.beatsPerBar), viewBeat + visible);
    }
    // The last beat the view may start at: a few bars after the clip's end, to go on writing there, or
    // after its last marker, which may stand further on.
    static double lastViewBeat(const zed::Clip& c) {
        const double end = std::max(c.lengthBeats(), c.markers.empty() ? 1.0 : std::max(1.0, c.markers.back().beat));
        return end + 3.0 * std::max(1, c.beatsPerBar);
    }
    double rowsInView(const Areas& a) const { return static_cast<double>(a.grid.getHeight()) / static_cast<double>(rowH); }
    double clampZoom(double ppb) const {
        const auto& c = page_.clip();
        const double width = std::max(1.0, static_cast<double>(areas().grid.getWidth()));
        const double least = std::max(0.5, width / (std::max(c.lengthBeats(), 1.0) + std::max(1, c.beatsPerBar)));
        return juce::jlimit(std::min(least, kMostPixelsPerBeat), kMostPixelsPerBeat, ppb);
    }
    void clampView() {
        const auto a = areas();
        if (!full_ || a.grid.getWidth() < 2.0f || a.grid.getHeight() < 2.0f)
            return;
        rowH = std::round(juce::jlimit(kFewestRowPixels, kMostRowPixels, rowH));
        const double rows = rowsInView(a);
        // The top edge on a whole pixel of a row: drawn sharp, and tall rows scroll smoothly.
        const double px = static_cast<double>(rowH);
        topKey = juce::jlimit(std::min(rows, 128.0), 128.0, std::round(topKey * px) / px);
        pxPerBeat = clampZoom(pxPerBeat);
        viewBeat = juce::jlimit(0.0, lastViewBeat(page_.clip()), viewBeat);
        playX_ = playheadX(playRunning_ ? lastPosition_ : startBeat_);
    }
    // The whole clip across the view.
    void fitTime() {
        pxPerBeat = clampZoom(static_cast<double>(areas().grid.getWidth()) / (std::max(page_.clip().lengthBeats(), 1.0) + 0.5));
        viewBeat = 0.0;
    }
    // The same, its notes in the middle of the rows.
    void fitView() {
        const auto a = areas();
        if (a.grid.getWidth() < 10.0f || a.grid.getHeight() < 10.0f)
            return;
        fitPending_ = false;
        const auto& c = page_.clip();
        fitTime();
        int low = 60, high = 72;
        if (!c.notes.empty()) {
            low = 127;
            high = 0;
            for (const auto& n : c.notes) {
                low = std::min(low, n.key);
                high = std::max(high, n.key);
            }
        }
        topKey = std::floor((low + high + 1) * 0.5 + rowsInView(a) * 0.5);
        clampView();
    }
    void zoomTime(double factor, float anchorX) {
        const auto a = areas();
        const double anchor = viewBeat + static_cast<double>(anchorX - a.grid.getX()) / pxPerBeat;
        pxPerBeat = clampZoom(pxPerBeat * factor);
        viewBeat = anchor - static_cast<double>(anchorX - a.grid.getX()) / pxPerBeat;
        clampView();
        repaint();
    }
    // What stays in place while the rows change height: a boundary between keys, `offset` pixels under
    // the top edge; and the notes from `low` to `high` that stay in view, when there are any.
    struct Held {
        double key = 66.0, offset = 0.0;
        int low = 128, high = -1;
        float height = 18.0f; // the rows' then
    };
    // For the zoom key, which says nothing about where to look: the notes in view (the selected ones,
    // when some of them are), or without any the middle of the view.
    Held heldNotes() const {
        const auto a = areas();
        const auto& c = page_.clip();
        const auto m = mapFor(c);
        Held held, chosen;
        for (int i = 0; i < static_cast<int>(c.notes.size()); ++i) {
            const auto& n = c.notes[static_cast<std::size_t>(i)];
            if (!noteBox(n, m).intersects(a.grid))
                continue;
            for (Held* h : {&held, selected.count(i) > 0 ? &chosen : nullptr})
                if (h != nullptr) {
                    h->low = std::min(h->low, n.key);
                    h->high = std::max(h->high, n.key);
                }
        }
        if (chosen.high >= 0)
            held = chosen;
        const double middle = static_cast<double>(a.grid.getHeight()) * 0.5;
        held.key = held.high >= 0 ? (held.low + held.high + 1) * 0.5 : topKey - middle / static_cast<double>(rowH);
        held.offset = held.high >= 0 ? (topKey - held.key) * static_cast<double>(rowH) : middle;
        held.height = rowH;
        return held;
    }
    // Around the pointer at `y`: the key there stays there.
    Held heldAt(float y) const {
        const auto a = areas();
        Held held;
        held.offset = static_cast<double>(juce::jlimit(0.0f, a.grid.getHeight(), y - a.grid.getY()));
        held.key = topKey - held.offset / static_cast<double>(rowH);
        held.height = rowH;
        return held;
    }
    void sizeRows(const Held& held, float height) {
        const auto a = areas();
        rowWheel_ = 0.0;
        rowH = std::round(juce::jlimit(kFewestRowPixels, kMostRowPixels, height));
        topKey = held.key + held.offset / static_cast<double>(rowH);
        if (held.high >= 0) { // the notes stay in view while they fit, and in its middle once they do not
            const double rows = rowsInView(a);
            const double highest = held.low + rows, lowest = held.high + 1.0;
            topKey = lowest <= highest ? juce::jlimit(lowest, highest, topKey) : held.key + rows * 0.5;
        }
        clampView();
        repaint();
    }
    // Alt+wheel (or Ctrl+wheel over the keys): about a sixth taller or shorter a notch, a pixel at
    // least, around the pointer at `y`; without one around the notes, as the zoom key.
    void wheelRows(float delta, std::optional<float> y) {
        constexpr double kNotch = 1.16;
        rowWheel_ += static_cast<double>(delta) / kWheelNotch;
        const float height = static_cast<float>(static_cast<double>(rowH) * std::pow(kNotch, rowWheel_));
        const float next = std::round(juce::jlimit(kFewestRowPixels, kMostRowPixels, height));
        if (next == rowH) { // a fine wheel's small steps add up; at either end nothing is owed
            if (height <= kFewestRowPixels || height >= kMostRowPixels)
                rowWheel_ = 0.0;
            return;
        }
        // What rounding to a whole pixel gave or took stays owed, so many small steps come to the same as
        // one notch.
        const double owed = rowWheel_ - std::log(static_cast<double>(next / rowH)) / std::log(kNotch);
        sizeRows(y.has_value() ? heldAt(*y) : heldNotes(), next);
        rowWheel_ = owed;
    }
    // The clip's notes from the top of the view to its bottom, with a row to spare each way: as tall as
    // that allows, within what reads well.
    void fitRows() {
        const auto a = areas();
        const auto& c = page_.clip();
        int low = 128, high = -1;
        for (const auto& n : c.notes) {
            low = std::min(low, n.key);
            high = std::max(high, n.key);
        }
        if (high < 0) { // no notes: the size it opens with
            low = 60;
            high = 72;
            rowH = 18.0f;
        } else {
            rowH = std::floor(juce::jlimit(kFewestRowPixels, 36.0f, a.grid.getHeight() / static_cast<float>(high - low + 3)));
        }
        topKey = (low + high + 1) * 0.5 + rowsInView(a) * 0.5;
        clampView();
        repaint();
    }
    // What the view shows, and views to show, in the clip's own terms (for agents): a stretch of it across the
    // view, and the keys whose rows are whole in it.
    struct Shown {
        double fromBeat = 0.0, toBeat = 0.0;
        int lowKey = 0, highKey = 0;
        float rowHeight = 0.0f;
    };
    Shown shown() const {
        const auto m = mapFor(page_.clip());
        const double rows = static_cast<double>(m.grid.getHeight()) / static_cast<double>(m.rowH);
        return {m.beat(m.grid.getX()), m.beat(m.grid.getRight()), juce::jlimit(0, 127, static_cast<int>(std::ceil(m.topKey - rows - 1.0e-6))),
                juce::jlimit(0, 127, static_cast<int>(std::floor(m.topKey + 1.0e-6)) - 1), m.rowH};
    }
    void showBeats(double from, double to) {
        pxPerBeat = clampZoom(static_cast<double>(areas().grid.getWidth()) / std::max(0.25, to - from));
        viewBeat = from;
        clampView();
        repaint();
    }
    void showKeys(int low, int high) {
        const auto a = areas();
        rowH = std::floor(juce::jlimit(kFewestRowPixels, kMostRowPixels, a.grid.getHeight() / static_cast<float>(high - low + 1)));
        topKey = (low + high + 1) * 0.5 + rowsInView(a) * 0.5;
        clampView();
        repaint();
    }
    void showRowHeight(float height) { sizeRows(heldNotes(), height); }
    // Another slot's clip, or full screen just opened: the view fits it. True when it did, or the clip is another.
    bool followClip() {
        const int slot = page_.clipSlot();
        const bool newSlot = slot != shownSlot_;
        if (newSlot) {
            shownSlot_ = slot;
            endNaming(false);
            selected.clear();
            marker_.reset();
            startBeat_ = 0.0; // another clip plays from its start
        }
        if (!full_ || !(fitPending_ || newSlot))
            return newSlot;
        fitPending_ = true;
        fitView();
        return true;
    }
    // How many rows a notch of the wheel or an arrow of the scroll bar moves: about 54 px.
    int rowsAStep() const { return std::max(1, juce::roundToInt(54.0f / rowH)); }
    void scrollRows(int rows) {
        topKey += rows;
        clampView();
        repaint();
    }
    void stepBars(int bars) {
        viewBeat += bars * std::max(1, page_.clip().beatsPerBar);
        clampView();
        repaint();
    }

    // --- Frames ------------------------------------------------------------------------------------------
    bool tick() override {
        dirty_.clear();
        bool all = followClip(); // full screen opens, and each clip shows, fitted to the view
        const auto& c = page_.clip();
        auto& engine = ctx_.processor.engine();
        const double position = engine.clipPosition();
        lastPosition_ = position;
        // Play's run takes the view along, a page at a time.
        if (full_ && position >= 0.0 && engine.clipPlaying() && !isMouseButtonDown()) {
            const double visible = static_cast<double>(areas().grid.getWidth()) / pxPerBeat;
            if (position < viewBeat || position > viewBeat + visible) {
                const double bar = std::max(1, c.beatsPerBar);
                viewBeat = std::floor(position / bar) * bar;
                clampView();
                all = true;
            }
        }
        // The playhead: where the clip is while something plays it, and otherwise the marker Play
        // starts from. The strip it leaves and the one it comes to.
        const bool running = position >= 0.0 && !engine.clipPaused();
        const int x = playheadX(running ? position : startBeat_);
        if (x != playX_ || running != playRunning_) {
            if (playX_ >= 0)
                dirty_.add(playStrip(playX_));
            if (x >= 0)
                dirty_.add(playStrip(x));
            playX_ = x;
            playRunning_ = running;
        }
        // The keys of the notes under the playhead light up beside the rows.
        if (full_) {
            std::bitset<128> now;
            if (position >= 0.0 && !engine.clipPaused())
                for (const auto& n : c.notes)
                    if (n.start <= position && position < n.start + n.length)
                        now.set(static_cast<std::size_t>(juce::jlimit(0, 127, n.key)));
            if (now != sounding_) {
                const auto changed = now ^ sounding_;
                for (int k = 0; k < 128; ++k)
                    if (changed.test(static_cast<std::size_t>(k)))
                        dirty_.add(keyArea(k));
                sounding_ = now;
            }
        }
        // A key played on the keyboard ends with the button, also when the host kept the release.
        if (auditionKey_ >= 0 && !juce::ModifierKeys::getCurrentModifiersRealtime().isAnyMouseButtonDown())
            releaseKey();
        // Notes and rows may have moved under a pointer that stays put: an undo, a Delete, the view
        // following Play.
        if (mode_ == Mode::None && (under_.key >= 0 || under_.level >= 0.0 || under_.marker >= 0 || under_.newMarker >= 0.0))
            lookAt(pointer_);
        if (naming_ != nullptr)
            placeNaming(); // on its marker, wherever the view goes
        // The corner's words, when they change.
        if (const auto now = readout(); !(now == shownReadout_)) {
            shownReadout_ = now;
            dirty_.add(areas().corner.getSmallestIntegerContainer());
        }
        if (all) {
            dirty_.clear();
            dirty_.add(getLocalBounds());
        }
        return !dirty_.isEmpty();
    }
    juce::RectangleList<int> dirtyArea() override { return dirty_; }
    int playheadX(double position) const {
        if (position < 0.0)
            return -1;
        const auto m = mapFor(shownClip());
        const float x = m.x(position);
        return x >= m.grid.getX() - 0.5f && x <= m.grid.getRight() + 0.5f ? juce::roundToInt(x) : -1;
    }
    juce::Rectangle<int> playStrip(int x) const {
        const auto a = areas();
        const int top = static_cast<int>(std::floor(a.ruler.getY())) - 1, bottom = static_cast<int>(std::ceil(a.lane.getBottom())) + 1;
        return juce::Rectangle<int>(x - 6, top, 13, bottom - top).getIntersection(getLocalBounds());
    }
    juce::Rectangle<int> keyArea(int key) const {
        // A white key reaches half a row into the black keys' rows beside it, and a black key casts
        // its shadows onto the white keys: the rows either side go too.
        const auto a = areas();
        const auto m = mapFor(shownClip());
        return juce::Rectangle<float>(a.keys.getX(), m.y(key) - m.rowH - 1.0f, a.keys.getWidth(), m.rowH * 3.0f + 2.0f)
            .getIntersection(a.keys)
            .getSmallestIntegerContainer();
    }

    // --- Painting -------------------------------------------------------------------------------------
    void resized() override {
        const auto a = areas();
        // Clear of the flag of a marker at the clip's start.
        addMarker_.setBounds(a.addMarker.withTrimmedRight(kHalfFlag + 2.0f).getSmallestIntegerContainer());
        if (!full_)
            return;
        zoom_.setBounds(a.zoom.getSmallestIntegerContainer());
        // A view to fit waits for the next frame, when the page has its full-screen room.
        if (!fitPending_)
            clampView();
    }
    void draw(juce::Graphics& g) override {
        // The page's small roll and full screen are drawn alike; full screen adds the parts that move
        // and size its view.
        const auto& c = shownClip();
        const auto a = areas();
        const auto m = mapFor(c);
        const auto dirty = g.getClipBounds().toFloat();
        const double length = std::max(c.lengthBeats(), 1.0 / 16.0);
        const int beatsPerBar = juce::jmax(1, c.beatsPerBar);
        drawWell(g, getLocalBounds().toFloat());
        if (dirty.intersects(a.corner))
            drawCorner(g, a);
        if (dirty.intersects(a.ruler))
            drawRuler(g, a, m, length, beatsPerBar);
        if (dirty.intersects(markerArea(a)))
            drawMarkers(g, a, c, m, length, beatsPerBar);
        if (dirty.intersects(a.keys))
            drawKeys(g, a, m);
        if (dirty.intersects(a.grid))
            drawRows(g, a, c, m, length, beatsPerBar);
        if (dirty.intersects(a.lane) || dirty.intersects(a.laneLabel))
            drawLane(g, a, c, m, length, beatsPerBar);
        if (full_) {
            if (dirty.intersects(a.overview))
                drawOverview(g, a, c, length);
            if (dirty.intersects(a.scroll))
                drawScroll(g, a);
            if (dirty.intersects(a.split))
                drawSplit(g, a);
        }
        if (!marquee_.isEmpty()) {
            const Theme& t = theme();
            g.setColour(t.focus.withAlpha(0.12f));
            g.fillRect(marquee_);
            g.setColour(t.focus.withAlpha(0.8f));
            g.drawRect(marquee_, 1.0f);
        }
        if (playX_ >= 0) { // the playhead, softer as the marker of where Play starts
            const Theme& t = theme();
            const float x = static_cast<float>(playX_), top = a.ruler.getY();
            g.setColour(playRunning_ ? t.lamp : t.lamp.withAlpha(0.7f));
            g.fillRect(x - 1.0f, top, 2.0f, a.lane.getBottom() - top);
            juce::Path head;
            head.addTriangle(x - 5.0f, top, x + 5.0f, top, x, top + 7.0f);
            g.fillPath(head);
        }
        drawFocus(g, getLocalBounds().toFloat());
    }

    // From one vertical line to the next: the finest of the snap, beats, bars and groups of bars that keeps
    // them 7 px apart.
    double lineStep(const Map& m, int beatsPerBar) const {
        const double bar = static_cast<double>(std::max(1, beatsPerBar));
        for (const double s : {grid > 0.0 ? std::min(grid, 1.0) : 0.25, 1.0, bar, bar * 2.0, bar * 4.0, bar * 8.0, bar * 16.0})
            if (s * m.pxPerBeat >= 7.0)
                return s;
        return bar * 64.0;
    }
    // The vertical lines from beat `b0` to `b1`. `kind`: 2 a bar, 1 a beat, 0 finer.
    template <class F>
    void eachLine(const Map& m, double b0, double b1, int beatsPerBar, F&& f) const {
        const double bar = static_cast<double>(std::max(1, beatsPerBar)), step = lineStep(m, beatsPerBar);
        const auto whole = [](double b, double unit) { return std::abs(b / unit - std::round(b / unit)) < 1.0e-6; };
        for (auto i = static_cast<long long>(std::floor(std::max(0.0, b0) / step));; ++i) {
            const double b = static_cast<double>(i) * step;
            if (b > b1)
                break;
            f(std::round(m.x(b)), b, whole(b, bar) ? 2 : whole(b, 1.0) ? 1 : 0);
        }
    }

    void drawEmptyHint(juce::Graphics& g, juce::Rectangle<float> area) {
        const Theme& t = theme();
        const juce::String hint = "Click to add a note, or drop a MIDI file here.";
        const auto caption = area.withSizeKeepingCentre(juce::jmin(area.getWidth(), textWidth(hint, kTextBody) + 20.0f), 24.0f);
        g.setColour(t.display);
        g.fillRect(caption);
        drawText(g, hint, caption.reduced(4.0f, 0.0f), kTextBody, t.textDim, juce::Justification::centred);
    }

    // The grid's inks: the white keys' rows a step lighter than the black keys', so the keyboard's
    // pattern runs on across the rows, and lines that stand back from bars to beats to steps.
    struct Inks {
        juce::Colour white, black, seam, octave, bar, beat, step;
    };
    static Inks inks() {
        const Theme& t = theme();
        return {t.display.interpolatedWith(t.raised, 0.45f), t.display.interpolatedWith(t.raised, 0.06f), t.display.withAlpha(0.6f), t.lineStrong.withAlpha(0.65f),
                t.lineStrong, t.displayGrid.interpolatedWith(t.lineStrong, 0.32f), t.displayGrid};
    }
    // Two lines on the glass over the keys: the note and the place under the pointer (or of the note
    // being moved, or the length it is stretched to), a level in the velocity lane, and otherwise where
    // the playhead stands. The small roll has room for the first line.
    void drawCorner(juce::Graphics& g, const Areas& a) const {
        const Theme& t = theme();
        const auto r = readout();
        auto box = a.corner.withTrimmedLeft(5.0f).withTrimmedRight(4.0f);
        const auto ink = r.lamp ? t.lamp : t.displayLine;
        if (!full_) {
            drawText(g, r.top, box, kTextSmall, ink, juce::Justification::centredLeft, true);
            return;
        }
        box.reduce(0.0f, 2.0f);
        const auto top = box.removeFromTop(std::round(box.getHeight() * 0.54f));
        drawText(g, r.top, top, fittingSize(r.top, top.getWidth(), kTextTitle, true), ink, juce::Justification::centredLeft, true);
        drawText(g, r.bottom, box, kTextSmall, t.textDim);
    }
    void drawSplit(juce::Graphics& g, const Areas& a) const {
        const Theme& t = theme();
        g.setColour(t.panel.darker(0.25f));
        g.fillRect(a.split);
        g.setColour(mode_ == Mode::Split ? t.text : t.lineStrong);
        for (int i = -2; i <= 2; ++i)
            g.fillEllipse(a.split.getCentreX() + static_cast<float>(i) * 6.0f - 1.5f, a.split.getCentreY() - 1.5f, 3.0f, 3.0f);
    }
    void drawOverview(juce::Graphics& g, const Areas& a, const zed::Clip& c, double length) {
        const Theme& t = theme();
        const auto o = a.overview;
        g.setColour(t.sunken);
        g.fillRect(o);
        g.setColour(t.textDim);
        g.fillPath(glyphPath(Glyph::Prev, o.withWidth(kArrow).withSizeKeepingCentre(8.0f, 8.0f)));
        g.fillPath(glyphPath(Glyph::Next, o.withTrimmedLeft(o.getWidth() - kArrow).withSizeKeepingCentre(8.0f, 8.0f)));
        const auto track = overviewTrack(a);
        const double ext = extent(c);
        const auto across = [&](double beat) { return track.getX() + track.getWidth() * static_cast<float>(beat / ext); };
        // The clip in miniature: where its notes are, and where it ends.
        if (!c.notes.empty()) {
            int low = 127, high = 0;
            for (const auto& n : c.notes) {
                low = std::min(low, n.key);
                high = std::max(high, n.key);
            }
            const float span = static_cast<float>(std::max(high - low, 11));
            g.setColour(t.control.withAlpha(0.55f));
            for (const auto& n : c.notes) {
                const float x0 = across(n.start);
                const float y = track.getBottom() - 3.0f - (track.getHeight() - 6.0f) * static_cast<float>(n.key - low) / span;
                g.fillRect(x0, y - 1.0f, std::max(1.0f, across(n.start + n.length) - x0), 2.0f);
            }
        }
        const float end = across(length);
        g.setColour(t.bg.withAlpha(0.5f));
        g.fillRect(juce::Rectangle<float>(end, track.getY(), std::max(0.0f, track.getRight() - end), track.getHeight()));
        g.setColour(t.control); // its markers
        for (const auto& marker : c.markers)
            if (marker.beat <= ext)
                g.fillRect(std::round(across(marker.beat)), track.getY() + 1.0f, 1.0f, 5.0f);
        // The view's window, its edges to pull for zoom.
        const auto window = overviewWindow(a, ext);
        g.setColour(t.selection.withAlpha(0.5f));
        g.fillRect(window);
        g.setColour(mode_ == Mode::Window || mode_ == Mode::WindowStart || mode_ == Mode::WindowEnd ? t.control : t.lineStrong);
        g.drawRect(window, 1.0f);
        g.setColour(t.textDim);
        g.fillRect(window.withWidth(2.0f));
        g.fillRect(window.withTrimmedLeft(window.getWidth() - 2.0f));
    }
    void drawRuler(juce::Graphics& g, const Areas& a, const Map& m, double length, int beatsPerBar) {
        const Theme& t = theme();
        const auto r = a.ruler;
        juce::Graphics::ScopedSaveState state(g);
        g.reduceClipRegion(r.getSmallestIntegerContainer());
        g.setColour(t.sunken);
        g.fillRect(r);
        const auto dirty = g.getClipBounds().toFloat();
        // The clip's own stretch: a raised strip, as long as the clip is.
        const float start = std::max(r.getX(), std::round(m.x(0.0))), end = std::round(m.x(length)), stop = std::min(r.getRight(), end);
        if (stop > start) {
            g.setColour(t.raised);
            g.fillRect(start, r.getY(), stop - start, r.getHeight());
            g.setColour(t.text.withAlpha(0.09f));
            g.fillRect(start, r.getY(), stop - start, 1.0f);
        }
        // Bar numbers at least as far apart as the widest needs; the beats between them ("2.3") where
        // there is room for those too.
        const float beatPx = static_cast<float>(m.pxPerBeat), barPx = beatPx * static_cast<float>(beatsPerBar);
        const bool beats = beatPx >= textWidth("88.8", kTextSmall) + 14.0f;
        const float need = textWidth("888", kTextSmall, true) + 10.0f;
        int stride = 1;
        while (barPx * static_cast<float>(stride) < need && stride < 4096)
            stride *= 2;
        const float room = (beats ? beatPx : barPx * static_cast<float>(stride)) - 8.0f;
        // From a label left of the area being painted: its text may reach into it.
        eachLine(m, m.beat(dirty.getX() - room - 8.0f), m.beat(dirty.getRight()), beatsPerBar, [&](float x, double b, int kind) {
            const float h = kind == 2 ? r.getHeight() : kind == 1 ? std::round(r.getHeight() * (beats ? 0.6f : 0.4f)) : 4.0f;
            g.setColour(kind == 2 ? t.lineStrong : t.lineStrong.withAlpha(kind == 1 ? 0.8f : 0.45f));
            g.fillRect(x, r.getBottom() - h, 1.0f, h);
            const int bar = static_cast<int>(std::floor(b / beatsPerBar + 1.0e-6));
            if (kind == 0 || (kind == 1 && !beats) || (kind == 2 && bar % stride != 0))
                return;
            const juce::String text = kind == 2 ? juce::String(bar + 1) : juce::String(bar + 1) + "." + juce::String(juce::roundToInt(b) % beatsPerBar + 1);
            const auto box = juce::Rectangle<float>(x + 5.0f, r.getY(), std::min(room, r.getRight() - x - 6.0f), r.getHeight());
            if (textWidth(text, kTextSmall, kind == 2) <= box.getWidth()) // none cut off at the right end
                drawText(g, text, box, kTextSmall, b >= length ? t.textFaint : kind == 2 ? t.text : t.textDim, juce::Justification::centredLeft, kind == 2);
        });
        // The clip's end, flagged.
        if (end > r.getX() && end <= r.getRight()) {
            g.setColour(t.textDim);
            g.fillRect(end, r.getY(), 1.0f, r.getHeight());
            juce::Path flag;
            flag.addTriangle(end, r.getY(), end - 7.0f, r.getY(), end, r.getY() + 7.0f);
            g.fillPath(flag);
        }
        g.setColour(t.bg);
        g.fillRect(r.getX(), r.getBottom() - 1.0f, r.getWidth(), 1.0f);
    }
    // --- Markers -----------------------------------------------------------------------------------------
    // The strip under the ruler, and to its left as far as a flag at the clip's start reaches.
    static juce::Rectangle<float> markerArea(const Areas& a) { return a.markers.withLeft(a.markers.getX() - kHalfFlag); }
    static bool hasRoomForMarker(const zed::Clip& c) { return static_cast<int>(c.markers.size()) < zed::kMaxClipMarkers; }
    // A marker as it shows: the flag, its point on the marker's place, and beside it a label with its text,
    // as far as the next marker leaves room.
    struct Tag {
        int marker = -1;
        juce::Rectangle<float> flag, label;
        juce::String text;
        bool holds(juce::Point<float> p) const { return flag.contains(p) || (!label.isEmpty() && label.withLeft(flag.getX()).contains(p)); }
    };
    static juce::Rectangle<float> flagAt(const Areas& a, float x) {
        return {x - kHalfFlag, a.markers.getY() + 3.0f, kHalfFlag * 2.0f + 1.0f, a.markers.getHeight() - 5.0f};
    }
    // Beside its flag, for a text `width` px long; on the page as tall as the strip allows.
    juce::Rectangle<float> labelAt(const Areas& a, const juce::Rectangle<float>& flag, float width) const {
        const float top = full_ ? 2.0f : 1.0f;
        return {flag.getRight() + 1.0f, a.markers.getY() + top, std::round(width) + 9.0f, a.markers.getHeight() - top - 2.0f};
    }
    std::vector<Tag> tags(const zed::Clip& c, const Areas& a, const Map& m) const {
        std::vector<Tag> out;
        const float widest = full_ ? kWidestTag : kCompactTag;
        for (std::size_t i = 0; i < c.markers.size(); ++i) {
            const float x = std::round(m.x(c.markers[i].beat));
            if (x + kHalfFlag + widest < a.markers.getX() || x - kHalfFlag > a.markers.getRight())
                continue;
            Tag tag;
            tag.marker = static_cast<int>(i);
            tag.flag = flagAt(a, x);
            const float left = tag.flag.getRight() + 1.0f;
            const float next = i + 1 < c.markers.size() ? std::round(m.x(c.markers[i + 1].beat)) - kHalfFlag - 1.0f : left + widest;
            const float most = std::min(widest, next - left) - 9.0f; // for the text
            const auto whole = str(c.markers[i].text);
            if (most >= 5.0f) // measured at the size the layout is made for, as notes' names are
                tag.text = textWidth(whole, kTextSmall / textScale()) <= most ? whole : cutToFit(whole, kTextSmall / textScale(), most);
            if (tag.text.isNotEmpty())
                tag.label = labelAt(a, tag.flag, std::min(most, textWidth(tag.text, kTextSmall)));
            out.push_back(std::move(tag));
        }
        return out;
    }
    void drawMarkers(juce::Graphics& g, const Areas& a, const zed::Clip& c, const Map& m, double length, int beatsPerBar) {
        const Theme& t = theme();
        const auto strip = a.markers;
        juce::Graphics::ScopedSaveState state(g);
        g.reduceClipRegion(markerArea(a).getSmallestIntegerContainer());
        const auto dirty = g.getClipBounds().toFloat();
        g.setColour(t.sunken);
        g.fillRect(strip);
        const float start = std::max(strip.getX(), std::round(m.x(0.0))), stop = std::min(strip.getRight(), std::round(m.x(length)));
        if (stop > start) {
            g.setColour(t.raised.withAlpha(0.45f));
            g.fillRect(start, strip.getY(), stop - start, strip.getHeight());
        }
        eachLine(m, m.beat(dirty.getX()), m.beat(dirty.getRight()), beatsPerBar, [&](float x, double, int kind) {
            if (kind != 2)
                return;
            g.setColour(t.lineStrong.withAlpha(0.35f));
            g.fillRect(x, strip.getY(), 1.0f, strip.getHeight());
        });
        g.setColour(t.bg);
        g.fillRect(strip.getX(), strip.getBottom() - 1.0f, strip.getWidth(), 1.0f);
        if (c.markers.empty() && under_.newMarker < 0.0)
            drawText(g, "Click here to add a marker", strip.withTrimmedLeft(9.0f), kTextSmall, t.textFaint);
        auto all = tags(c, a, m);
        const int chosen = chosenMarker(c);
        if (naming_ != nullptr) // its text is in the box over it
            for (auto& tag : all)
                if (c.markers[static_cast<std::size_t>(tag.marker)] == named_)
                    tag.label = {};
        for (const bool front : {false, true}) // the chosen one over the others
            for (const auto& tag : all)
                if ((tag.marker == chosen) == front && (dirty.intersects(tag.flag) || dirty.intersects(tag.label)))
                    drawTag(g, tag, front, tag.marker == under_.marker, c.markers[static_cast<std::size_t>(tag.marker)].beat > length + 1.0e-9);
        // Where a click adds one: the tag it will be.
        if (mode_ == Mode::None && under_.newMarker >= 0.0) {
            Tag tag;
            tag.flag = flagAt(a, std::round(m.x(under_.newMarker)));
            tag.text = str(zed::nextMarkerText(c));
            tag.label = labelAt(a, tag.flag, textWidth(tag.text, kTextSmall));
            g.beginTransparencyLayer(0.5f);
            drawTag(g, tag, false, false, false);
            g.endTransparencyLayer();
        }
    }
    void drawTag(juce::Graphics& g, const Tag& tag, bool chosen, bool over, bool late) const {
        const Theme& t = theme();
        const float ink = late ? 0.55f : 1.0f; // after the clip's end, as the bar numbers there
        const auto flag = chosen ? t.focus : t.control;
        g.setColour((over ? flag.brighter(0.14f) : flag).withMultipliedAlpha(ink));
        g.fillPath(flagPath(tag.flag));
        if (tag.label.isEmpty())
            return;
        const auto face = chosen ? t.focus : t.raised.brighter(over ? 0.3f : 0.16f);
        drawPanel(g, tag.label, face.withMultipliedAlpha(ink));
        const auto row = juce::Rectangle<float>(tag.label.getX() + 4.0f, areas().markers.getY(), tag.label.getWidth() - 7.0f, areas().markers.getHeight() - 1.0f);
        drawText(g, tag.text, row, kTextSmall, (chosen ? t.bg : t.text).withMultipliedAlpha(ink));
    }
    // From each marker a thin line down its place, so the notes that start there show it.
    void drawMarkerLines(juce::Graphics& g, juce::Rectangle<float> area, const zed::Clip& c, const Map& m) const {
        const Theme& t = theme();
        const int chosen = chosenMarker(c);
        for (std::size_t i = 0; i < c.markers.size(); ++i) {
            const float x = std::round(m.x(c.markers[i].beat));
            if (x < area.getX() || x > area.getRight())
                continue;
            g.setColour(static_cast<int>(i) == chosen ? t.focus.withAlpha(0.6f) : t.control.withAlpha(0.3f));
            g.fillRect(x, area.getY(), 1.0f, area.getHeight());
        }
    }
    void drawKeys(juce::Graphics& g, const Areas& a, const Map& m) {
        const Theme& t = theme();
        juce::Graphics::ScopedSaveState state(g);
        g.reduceClipRegion(a.keys.getSmallestIntegerContainer());
        const auto dirty = g.getClipBounds().toFloat();
        // Zederia's keyboard, the one under the dock, on its side: the keys' rear under the left
        // edge, their lit front lips towards the rows. A key that sounds, or the one clicked, goes
        // down as a held key does there, rather than lighting up.
        g.setColour(t.display); // the keybed in the seams between the keys, the well the dock's keys sit in
        g.fillRect(a.keys);
        // Two keys more each way: a white key reaches half a row into the black keys' rows beside
        // it, and a C's name past its row.
        const int top = juce::jlimit(0, 127, m.key(dirty.getY()) + 2), bottom = juce::jlimit(0, 127, m.key(dirty.getBottom()) - 2);
        const float length = a.keys.getWidth(), blackLength = std::round(length * 0.6f);
        const auto down = [this](int k) { return k == auditionKey_ || sounding_.test(static_cast<std::size_t>(k)); };
        // A key is drawn in its own frame (across it from its low edge up, along it from the rear),
        // then turned a quarter so that its low edge lies at `low`.
        const auto onItsSide = [&a](float low) { return juce::AffineTransform(0.0f, 1.0f, a.keys.getX(), -1.0f, 0.0f, low); };
        for (int k = bottom; k <= top; ++k) {
            if (isBlackKey(k))
                continue;
            // From the middle of the black key's row below it (or its own row's edge) to the
            // middle of the one above.
            const float low = m.y(k) + m.rowH * (isBlackKey(k - 1) ? 1.5f : 1.0f);
            const float high = m.y(k) - m.rowH * (isBlackKey(k + 1) ? 0.5f : 0.0f);
            juce::Graphics::ScopedSaveState turned(g);
            g.addTransform(onItsSide(low));
            drawWhiteKey(g, juce::Rectangle<float>(0.0f, 0.0f, low - high, length).reduced(0.5f, 0.0f), down(k));
        }
        for (int k = bottom; k <= top; ++k) {
            if (!isBlackKey(k))
                continue;
            juce::Graphics::ScopedSaveState turned(g);
            g.addTransform(onItsSide(m.y(k) + m.rowH));
            drawBlackKey(g, juce::Rectangle<float>(0.5f, 0.0f, std::max(1.0f, m.rowH - 1.0f), blackLength), down(k));
        }
        // Each C's name near its front, on the face, so it travels with the key: level with its row, and
        // larger on tall rows. On rows too short for the letters (the page's small roll) it stands on a
        // plate of its own in the middle of the key's face, clear of the seams beside it.
        const auto front = [&](int k) { return a.keys.getRight() - (down(k) ? kWhiteLipDown : kWhiteLip) - 3.0f; };
        const float size = juce::jlimit(kTextSmall, kTextTitle, m.rowH * 0.42f);
        if (m.rowH * 12.0f >= 16.0f) {
            for (int k = bottom; k <= top; ++k) {
                if (k % 12 != 0)
                    continue;
                const bool level = m.rowH >= 12.0f;
                const float h = level ? m.rowH : 12.0f, middle = m.y(k) + m.rowH * (level ? 0.5f : 0.25f);
                auto box = juce::Rectangle<float>(a.keys.getX(), middle - h * 0.5f, front(k) - a.keys.getX(), h).withTrimmedLeft(blackLength * 0.5f);
                if (!level) {
                    box.setRight(box.getRight() + 2.0f);
                    g.setColour(keyIvory());
                    g.fillRect(box.withLeft(std::max(a.keys.getX() + blackLength + 1.0f, box.getRight() - textWidth(keyName(k), kTextSmall) - 2.0f)).reduced(0.0f, 1.0f));
                }
                drawText(g, keyName(k), box, size, kKeyLegend, juce::Justification::centredRight);
            }
        }
        // The key under the pointer says its name too: which row a note goes to, however far right.
        if (const int k = under_.key; k >= bottom && k <= top && k % 12 != 0 && m.rowH >= 11.0f) {
            const float middle = m.y(k) + m.rowH * 0.5f, h = std::max(m.rowH, 13.0f);
            if (isBlackKey(k))
                drawText(g, keyName(k), {a.keys.getX() + 6.0f, middle - h * 0.5f, blackLength - (down(k) ? kBlackNoseDown : kBlackNose) - 9.0f, h}, kTextSmall,
                         keyIvory(), juce::Justification::centredRight);
            else
                drawText(g, keyName(k), {a.keys.getX() + blackLength * 0.5f, middle - h * 0.5f, front(k) - a.keys.getX() - blackLength * 0.5f, h}, size,
                         kKeyLegend, juce::Justification::centredRight);
        }
        // The fallboard's shadow over the keys' rear.
        g.setGradientFill(juce::ColourGradient(juce::Colours::black.withAlpha(0.45f), a.keys.getX(), 0.0f, juce::Colours::transparentBlack,
                                               a.keys.getX() + 6.0f, 0.0f, false));
        g.fillRect(a.keys.withWidth(6.0f));
        g.setColour(t.bg);
        g.fillRect(a.keys.getRight() - 1.0f, a.keys.getY(), 1.0f, a.keys.getHeight());
    }
    void drawRows(juce::Graphics& g, const Areas& a, const zed::Clip& c, const Map& m, double length, int beatsPerBar) {
        const Theme& t = theme();
        const auto ink = inks();
        juce::Graphics::ScopedSaveState state(g);
        g.reduceClipRegion(a.grid.getSmallestIntegerContainer());
        const auto dirty = g.getClipBounds().toFloat().getIntersection(a.grid);
        g.setColour(ink.white);
        g.fillRect(dirty);
        const int top = juce::jlimit(0, 127, m.key(dirty.getY())), bottom = juce::jlimit(0, 127, m.key(dirty.getBottom() - 0.01f));
        for (int k = bottom; k <= top; ++k) {
            const auto row = m.row(k);
            if (isBlackKey(k)) {
                g.setColour(ink.black);
                g.fillRect(dirty.getX(), row.getStart(), dirty.getWidth(), row.getLength());
            }
            // Under C a stronger line: the octaves read at a glance. Under F, where two white keys meet,
            // and on rows with room for it under every other, a seam.
            const int pc = k % 12;
            if (pc == 0 || pc == 5 || m.rowH >= 10.0f) {
                g.setColour(pc == 0 ? ink.octave : ink.seam);
                g.fillRect(dirty.getX(), row.getEnd() - 1.0f, dirty.getWidth(), 1.0f);
            }
        }
        // Every second bar a shade darker.
        const double bar = static_cast<double>(beatsPerBar);
        if (bar * m.pxPerBeat >= 24.0)
            for (int i = static_cast<int>(std::floor(std::max(0.0, m.beat(dirty.getX())) / bar)); i * bar < std::min(length, m.beat(dirty.getRight())); ++i)
                if (i % 2 == 1) {
                    const float x0 = std::round(m.x(i * bar)), x1 = std::round(m.x(std::min(length, (i + 1) * bar)));
                    g.setColour(juce::Colours::black.withAlpha(0.13f));
                    g.fillRect(x0, a.grid.getY(), x1 - x0, a.grid.getHeight());
                }
        eachLine(m, m.beat(dirty.getX()), m.beat(dirty.getRight()), beatsPerBar, [&](float x, double, int kind) {
            g.setColour(kind == 2 ? ink.bar : kind == 1 ? ink.beat : ink.step);
            g.fillRect(x, a.grid.getY(), 1.0f, a.grid.getHeight());
        });
        // After the clip's end nothing plays: shaded.
        const float end = std::max(a.grid.getX(), std::round(m.x(length)));
        if (end < a.grid.getRight()) {
            g.setColour(t.bg.withAlpha(0.6f));
            g.fillRect(juce::Rectangle<float>(end, a.grid.getY(), a.grid.getRight() - end, a.grid.getHeight()));
            g.setColour(t.textFaint.withAlpha(0.7f));
            g.fillRect(end, a.grid.getY(), 1.0f, a.grid.getHeight());
        }
        drawMarkerLines(g, a.grid, c, m);
        for (const bool chosen : {false, true}) // the selected notes over the others
            for (int i = 0; i < static_cast<int>(c.notes.size()); ++i) {
                if ((selected.count(i) > 0) != chosen)
                    continue;
                const auto& n = c.notes[static_cast<std::size_t>(i)];
                const auto box = noteBox(n, m);
                if (box.intersects(dirty))
                    drawNote(g, n, box, chosen, i == under_.note, i == under_.note && under_.edge);
            }
        if (c.notes.empty())
            drawEmptyHint(g, a.grid);
    }
    // A note: a small raised key, solid, so that the grid does not show through it, and brighter the
    // louder it is. It says its name where that fits, and on tall rows it shows its velocity along its
    // foot, as FL Studio's notes do. The one under the pointer is lit a little, with a grip where a drag
    // stretches it.
    static void drawNote(juce::Graphics& g, const zed::ClipNote& n, juce::Rectangle<float> box, bool chosen, bool over, bool edge) {
        const Theme& t = theme();
        const float level = static_cast<float>(juce::jlimit(0.0, 1.0, n.velocity));
        const auto ink = chosen ? t.focus : t.control;
        auto face = t.display.interpolatedWith(ink, 0.42f + 0.54f * level);
        if (over)
            face = face.brighter(0.14f);
        if (box.getHeight() < 8.0f || box.getWidth() < 5.0f) { // too small for edges: its start in full ink
            g.setColour(face);
            g.fillRect(box);
            g.setColour(ink);
            g.fillRect(box.withWidth(std::min(2.0f, box.getWidth())));
            return;
        }
        drawPanel(g, box, face);
        const auto words = contrastRatio(face, t.bg) >= contrastRatio(face, t.text) ? t.bg : t.text;
        const bool tall = box.getHeight() >= 25.0f;
        const auto room = box.withTrimmedLeft(box.getWidth() < 40.0f ? 3.0f : 5.0f).withTrimmedRight(2.0f);
        const auto& name = keyName(n.key);
        // Where it fits at the size the layout is made for: enlarged text gives back what has no room.
        if (box.getHeight() >= 11.0f && textWidth(name, kTextSmall / textScale()) <= room.getWidth()) {
            const float size = fittingSize(name, room.getWidth(), juce::jlimit(kTextSmall, kTextTitle, box.getHeight() * 0.36f));
            drawText(g, name, tall ? room.withTrimmedTop(3.0f).withHeight(std::round(size * textScale()) + 3.0f) : room, size, words);
        }
        if (tall && box.getWidth() >= 14.0f) {
            const float h = juce::jlimit(3.0f, 6.0f, std::round(box.getHeight() * 0.1f));
            const auto track = juce::Rectangle<float>(box.getX() + 4.0f, box.getBottom() - h - 4.0f, box.getWidth() - 8.0f, h);
            g.setColour(t.bg.withAlpha(0.2f));
            g.fillRect(track);
            g.setColour(t.bg.withAlpha(0.6f));
            g.fillRect(track.withWidth(std::max(1.0f, std::round(track.getWidth() * level))));
        }
        if (edge && box.getWidth() >= 12.0f) {
            g.setColour(words.withAlpha(0.55f));
            for (const float x : {3.0f, 5.0f})
                g.fillRect(box.getRight() - x, box.getCentreY() - box.getHeight() * 0.22f, 1.0f, box.getHeight() * 0.44f);
        }
    }
    void drawLane(juce::Graphics& g, const Areas& a, const zed::Clip& c, const Map& m, double length, int beatsPerBar) {
        const Theme& t = theme();
        const auto ink = inks();
        drawText(g, "Velocity", a.laneLabel.withTrimmedLeft(5.0f).withTrimmedTop(full_ ? 5.0f : 3.0f).withHeight(16.0f), kTextSmall, t.textDim);
        juce::Graphics::ScopedSaveState state(g);
        g.reduceClipRegion(a.lane.getSmallestIntegerContainer());
        const auto dirty = g.getClipBounds().toFloat();
        const float floor = a.lane.getBottom(), room = laneRoom(a);
        g.setColour(ink.black);
        g.fillRect(a.lane);
        g.setColour(ink.step.withAlpha(0.8f));
        for (const float f : {0.5f, 1.0f})
            g.fillRect(a.lane.getX(), std::round(floor - room * f), a.lane.getWidth(), 1.0f);
        eachLine(m, m.beat(dirty.getX()), m.beat(dirty.getRight()), beatsPerBar, [&](float x, double, int kind) {
            if (kind == 0)
                return;
            g.setColour(kind == 2 ? ink.bar.withAlpha(0.7f) : ink.step);
            g.fillRect(x, a.lane.getY(), 1.0f, a.lane.getHeight());
        });
        const float end = std::max(a.lane.getX(), std::round(m.x(length)));
        if (end < a.lane.getRight()) {
            g.setColour(t.bg.withAlpha(0.6f));
            g.fillRect(juce::Rectangle<float>(end, a.lane.getY(), a.lane.getRight() - end, a.lane.getHeight()));
        }
        drawMarkerLines(g, a.lane, c, m);
        // A stem for each note, as tall as it is loud, with a head to drag and a line as long as the note
        // lasts, so notes that start together can be told apart.
        const float stem = full_ ? 3.0f : 2.0f, head = full_ ? 4.0f : 3.0f;
        for (const bool chosen : {false, true})
            for (int i = 0; i < static_cast<int>(c.notes.size()); ++i) {
                if ((selected.count(i) > 0) != chosen)
                    continue;
                const auto& n = c.notes[static_cast<std::size_t>(i)];
                const float x = std::round(m.x(n.start)), last = std::max(x + stem + 3.0f, std::round(m.x(n.start + n.length)) - 1.0f);
                if (last < dirty.getX() - 2.0f || x > dirty.getRight() + 2.0f)
                    continue;
                const float y = std::round(floor - room * static_cast<float>(n.velocity));
                const auto mark = chosen ? t.focus : t.control;
                g.setColour(mark.withAlpha(chosen ? 0.6f : 0.34f));
                g.fillRect(x, y, last - x, 1.0f);
                g.setColour(mark.withAlpha(chosen ? 0.9f : 0.62f));
                g.fillRect(x, y, stem, floor - y);
                g.setColour(i == under_.note ? mark.brighter(0.4f) : mark);
                g.fillRect(x, y - 1.0f, stem + 3.0f, head);
            }
        g.setColour(ink.bar.withAlpha(0.6f));
        g.fillRect(a.lane.getX(), floor - 1.0f, a.lane.getWidth(), 1.0f);
    }
    void drawScroll(juce::Graphics& g, const Areas& a) {
        const Theme& t = theme();
        const auto s = a.scroll;
        g.setColour(t.sunken);
        g.fillRect(s);
        g.setColour(t.textDim);
        g.fillPath(glyphPath(Glyph::ChevronUp, s.withHeight(kArrow).withSizeKeepingCentre(8.0f, 8.0f)));
        g.fillPath(glyphPath(Glyph::ChevronDown, s.withTrimmedTop(s.getHeight() - kArrow).withSizeKeepingCentre(8.0f, 8.0f)));
        const auto thumb = scrollThumb(a).reduced(3.0f, 0.0f);
        drawPanel(g, thumb, mode_ == Mode::Scroll ? t.lineStrong : t.raised.brighter(0.2f));
        g.setColour(t.textDim.withAlpha(0.7f)); // a grip
        for (const float y : {-3.0f, 0.0f, 3.0f})
            g.fillRect(juce::Rectangle<float>(6.0f, 1.0f).withCentre(thumb.getCentre().translated(0.0f, y)));
    }
    juce::Rectangle<float> overviewTrack(const Areas& a) const { return a.overview.reduced(kArrow, 2.0f); }
    juce::Rectangle<float> overviewWindow(const Areas& a, double ext) const {
        const auto track = overviewTrack(a);
        const double visible = static_cast<double>(a.grid.getWidth()) / pxPerBeat;
        const float x0 = track.getX() + track.getWidth() * static_cast<float>(viewBeat / ext);
        const float x1 = track.getX() + track.getWidth() * static_cast<float>(std::min(ext, viewBeat + visible) / ext);
        return {x0, track.getY(), std::max(6.0f, x1 - x0), track.getHeight()};
    }
    juce::Rectangle<float> scrollThumb(const Areas& a) const {
        const auto track = a.scroll.reduced(0.0f, kArrow);
        const double rows = rowsInView(a);
        const float h = std::max(16.0f, track.getHeight() * static_cast<float>(std::min(1.0, rows / 128.0)));
        const double span = std::max(1.0, 128.0 - rows);
        const float y = track.getY() + (track.getHeight() - h) * static_cast<float>(juce::jlimit(0.0, 1.0, (128.0 - topKey) / span));
        return {track.getX(), y, track.getWidth(), h};
    }

    // --- The pointer and the keys -------------------------------------------------------------------------
    void mouseExit(const juce::MouseEvent&) override { setUnder({}); }
    void mouseMove(const juce::MouseEvent& e) override {
        showHelpFor(e.position);
        lookAt(e.position);
        auto wanted = juce::MouseCursor::NormalCursor;
        const auto a = areas();
        if (a.ruler.contains(e.position))
            wanted = juce::MouseCursor::PointingHandCursor; // the playhead comes to a click here
        else if (under_.marker >= 0)
            wanted = juce::MouseCursor::DraggingHandCursor;
        else if (under_.newMarker >= 0.0)
            wanted = juce::MouseCursor::CrosshairCursor; // draws one, as over the rows
        if (full_) {
            if (a.split.contains(e.position))
                wanted = juce::MouseCursor::UpDownResizeCursor;
            else if (a.keys.contains(e.position))
                wanted = juce::MouseCursor::PointingHandCursor;
            else if (overviewTrack(a).contains(e.position)) {
                const auto window = overviewWindow(a, extent(page_.clip()));
                if (std::abs(e.position.x - window.getX()) <= 4.0f || std::abs(e.position.x - window.getRight()) <= 4.0f)
                    wanted = juce::MouseCursor::LeftRightResizeCursor;
            }
        }
        bool edge = false;
        if (a.grid.contains(e.position)) { // over a note: move or stretch it; over empty space: draw one
            if (noteAt(e.position, edge) >= 0)
                wanted = edge ? juce::MouseCursor::LeftRightResizeCursor : juce::MouseCursor::DraggingHandCursor;
            else if (!e.mods.isCtrlDown() && !e.mods.isCommandDown())
                wanted = juce::MouseCursor::CrosshairCursor;
        }
        showCursor(wanted);
    }
    void showCursor(juce::MouseCursor::StandardCursorType wanted) {
        if (wanted != cursor_) {
            cursor_ = wanted;
            setMouseCursor(wanted);
        }
    }
    // The middle button (or Shift with the right one, as in FL Studio) takes hold of the view itself: over
    // the rows, the ruler and the velocity lane a hand moves it both ways at once, and over the keys a drag
    // up or down is the vertical zoom around the key pressed. It never edits.
    static bool holdsView(const juce::MouseEvent& e, bool full) {
        return e.mods.isMiddleButtonDown() || (full && e.mods.isRightButtonDown() && e.mods.isShiftDown());
    }
    void pressView(const Areas& a, juce::Point<float> p) {
        if (!full_)
            return; // the page's small roll shows the whole clip: there is nowhere to go
        if (a.keys.contains(p)) {
            mode_ = Mode::KeyZoom;
            zoomFrom_ = heldAt(p.y);
            showCursor(juce::MouseCursor::UpDownResizeCursor);
        } else if (a.grid.contains(p) || a.ruler.contains(p) || a.markers.contains(p) || a.lane.contains(p)) {
            mode_ = Mode::Pan;
            dragBeat_ = viewBeat;
            dragTopKey_ = topKey;
            showCursor(juce::MouseCursor::DraggingHandCursor);
        }
    }
    void mouseDown(const juce::MouseEvent& e) override {
        press(e);
        follow(e);
    }
    void mouseDrag(const juce::MouseEvent& e) override {
        drag(e);
        follow(e);
    }
    // The pointer while a button is down: on the note it moves or stretches, wherever that goes.
    void follow(const juce::MouseEvent& e) {
        pointer_ = e.position;
        Under now = underAt(pointer_);
        if (editing_ && (mode_ == Mode::Move || mode_ == Mode::Length) && grabbed_ >= 0 && grabbed_ < static_cast<int>(live_.notes.size())) {
            now.key = live_.notes[static_cast<std::size_t>(grabbed_)].key;
            now.note = grabbed_;
            now.edge = mode_ == Mode::Length;
        }
        if (editing_ && mode_ == Mode::Marker) {
            now = {};
            now.marker = chosenMarker(live_);
        }
        setUnder(now);
    }
    void press(const juce::MouseEvent& e) {
        endNaming(true); // now: the focus going tells of it a moment later, when a drag may have begun
        grabKeyboardFocus();
        mode_ = Mode::None;
        adding_ = false;
        grabbed_ = -1;
        const auto a = areas();
        const auto p = e.position;
        if (holdsView(e, full_)) {
            pressView(a, p);
            return;
        }
        if (full_) {
            if (a.overview.contains(p)) {
                pressOverview(a, p);
                return;
            }
            if (a.scroll.contains(p)) {
                pressScroll(a, p);
                return;
            }
            if (a.split.contains(p)) {
                mode_ = Mode::Split;
                dragLane_ = a.lane.getHeight();
                repaint(a.split.getSmallestIntegerContainer());
                return;
            }
            if (a.keys.contains(p)) {
                mode_ = Mode::Keys;
                pressKey(mapFor(page_.clip()).key(p.y), p.x);
                return;
            }
        }
        if (a.ruler.contains(p) && !e.mods.isPopupMenu()) { // the playhead comes to the click
            mode_ = Mode::Playhead;
            placePlayhead(p.x, e.mods, true);
            return;
        }
        if (a.ruler.contains(p) || a.markers.contains(p) || tagAt(p) >= 0) {
            if (e.mods.isPopupMenu())
                openMarkerMenu(p);
            else
                pressMarker(e);
            return;
        }
        marker_.reset(); // from here on the notes: the one or the others are selected
        if (e.mods.isPopupMenu()) { // the right button removes the notes it is pressed or dragged over
            if (a.grid.contains(p)) {
                beginEdit();
                selected.clear();
                mode_ = Mode::Erase;
                drag(e);
            }
            return;
        }
        if (a.lane.contains(p)) {
            beginEdit();
            mode_ = Mode::Velocity;
            drag(e);
            return;
        }
        if (!a.grid.contains(p))
            return;
        bool edge = false;
        const int i = noteAt(p, edge);
        if (i != justAdded_)
            justAdded_ = -1;
        if (i < 0 && (e.mods.isCtrlDown() || e.mods.isCommandDown())) { // Ctrl and a drag across empty space: select
            if (!e.mods.isShiftDown())
                selected.clear();
            mode_ = Mode::Select;
            selectFrom_ = p;
            selectedBefore_ = selected;
            repaint();
            return;
        }
        if (i < 0) { // a click on empty space adds a note there; dragging on places it
            beginEdit();
            const auto m = mapFor(live_);
            const double beat = std::max(0.0, m.beat(p.x));
            zed::ClipNote n;
            n.start = grid > 0.0 ? std::floor(beat / grid) * grid : beat;
            n.key = juce::jlimit(0, 127, m.key(p.y));
            n.length = newLength_;
            n.velocity = 0.8;
            live_.notes.push_back(n);
            fitLength(live_, notesEnd(before_)); // a note drawn after the end makes the clip longer
            origin_ = live_;
            justAdded_ = static_cast<int>(live_.notes.size()) - 1;
            grabbed_ = justAdded_;
            addedAt_ = juce::Time::getMillisecondCounterHiRes();
            selected = {justAdded_}; // the new note alone: a drag places it, not the others
            adding_ = true;
            mode_ = Mode::Move;
            ctx_.processor.setClipLive(page_.clipSlot(), live_); // it sounds and shows at once; the release records it
            repaint();
            return;
        }
        if (!selected.count(i)) {
            if (!e.mods.isShiftDown())
                selected.clear();
            selected.insert(i);
        }
        beginEdit();
        grabbed_ = i;
        mode_ = edge ? Mode::Length : Mode::Move;
        repaint();
    }
    void drag(const juce::MouseEvent& e) {
        const auto a = areas();
        switch (mode_) {
        case Mode::Window:
        case Mode::WindowStart:
        case Mode::WindowEnd: dragOverview(a, e); return;
        case Mode::Scroll: dragScroll(a, e); return;
        case Mode::Split: {
            const float most = std::max(kLeastLane, (getLocalBounds().toFloat().reduced(kRollInset).getHeight() - kOverviewHeight - kRulerHeight - kMarkerStrip - kSplitHeight) * 0.5f);
            laneH = juce::jlimit(kLeastLane, most, dragLane_ - static_cast<float>(e.getDistanceFromDragStartY()));
            clampView();
            repaint();
            return;
        }
        case Mode::Pan: // what was under the hand stays under it
            viewBeat = dragBeat_ - static_cast<double>(e.getDistanceFromDragStartX()) / pxPerBeat;
            topKey = dragTopKey_ + static_cast<double>(e.getDistanceFromDragStartY()) / static_cast<double>(rowH);
            clampView();
            repaint();
            return;
        case Mode::KeyZoom:
            sizeRows(zoomFrom_, static_cast<float>(static_cast<double>(zoomFrom_.height) * RowZoom::factor(e.getDistanceFromDragStartY())));
            return;
        case Mode::Keys: pressKey(mapFor(page_.clip()).key(e.position.y), e.position.x); return;
        case Mode::Playhead: placePlayhead(e.position.x, e.mods, false); return;
        case Mode::Marker: {
            if (!editing_ || (e.getDistanceFromDragStart() < 4 && live_ == origin_))
                return; // a click that shakes does not move it
            const auto m = mapFor(origin_);
            const auto& from = origin_.markers[static_cast<std::size_t>(grabbed_)];
            live_ = origin_;
            const int at = zed::moveMarker(live_, grabbed_, markerBeat(m.x(from.beat) + static_cast<float>(e.getDistanceFromDragStartX()), e.mods.isAltDown()));
            marker_ = live_.markers[static_cast<std::size_t>(at)];
            ctx_.processor.setClipLive(page_.clipSlot(), live_);
            repaint();
            return;
        }
        case Mode::Select: {
            marquee_ = juce::Rectangle<float>(selectFrom_, e.position).getIntersection(a.grid);
            selected = selectedBefore_;
            const auto& c = page_.clip();
            const auto m = mapFor(c);
            for (int i = 0; i < static_cast<int>(c.notes.size()); ++i)
                if (noteBox(c.notes[static_cast<std::size_t>(i)], m).intersects(marquee_))
                    selected.insert(i);
            repaint();
            return;
        }
        case Mode::Erase: {
            // Hit against the clip as it was pressed, so the rows stay put while notes go.
            const auto m = mapFor(origin_);
            bool removed = false;
            for (int i = static_cast<int>(live_.notes.size()) - 1; i >= 0; --i)
                if (noteBox(live_.notes[static_cast<std::size_t>(i)], m).expanded(0.0f, 1.0f).contains(e.position)) {
                    live_.notes.erase(live_.notes.begin() + i);
                    removed = true;
                }
            if (removed) {
                fitLength(live_, notesEnd(before_)); // the last notes gone: the clip gets shorter again
                ctx_.processor.setClipLive(page_.clipSlot(), live_);
                repaint();
            }
            return;
        }
        case Mode::None: return;
        case Mode::Move:
        case Mode::Length:
        case Mode::Velocity: break;
        }
        if (!editing_)
            return;
        const auto m = mapFor(origin_);
        const double beats = 256.0 * std::max(1, origin_.beatsPerBar); // past the end the clip grows to hold the notes
        const double raw = static_cast<double>(e.getDistanceFromDragStartX()) / m.pxPerBeat;
        const double dBeats = grid > 0.0 ? std::round(raw / grid) * grid : raw;
        const int dKeys = -static_cast<int>(std::round(static_cast<double>(e.getDistanceFromDragStartY()) / static_cast<double>(m.rowH)));
        const double shortest = grid > 0.0 ? grid : 1.0 / 32.0;
        live_ = origin_;
        if (mode_ == Mode::Velocity) {
            // Paints the notes under the pointer (the selected ones only, when there are any).
            const double beat = m.beat(e.position.x);
            const double v = levelAt(a, e.position.y);
            for (int i = 0; i < static_cast<int>(live_.notes.size()); ++i) {
                auto& n = live_.notes[static_cast<std::size_t>(i)];
                if ((selected.empty() || selected.count(i) > 0) && beat >= n.start && beat < n.start + std::max(n.length, shortest))
                    n.velocity = v;
            }
            origin_ = live_; // velocity painting accumulates
        } else {
            for (const int i : selected) {
                if (i >= static_cast<int>(live_.notes.size()))
                    continue;
                auto& n = live_.notes[static_cast<std::size_t>(i)];
                const auto& o = origin_.notes[static_cast<std::size_t>(i)];
                if (mode_ == Mode::Move) {
                    n.start = juce::jlimit(0.0, std::max(0.0, beats - o.length), o.start + dBeats);
                    n.key = juce::jlimit(0, 127, o.key + dKeys);
                } else {
                    n.length = juce::jlimit(shortest, std::max(shortest, beats - o.start), o.length + dBeats);
                    newLength_ = n.length; // the next note drawn is this long
                }
            }
            fitLength(live_, notesEnd(before_));
        }
        ctx_.processor.setClipLive(page_.clipSlot(), live_);
        repaint();
    }
    void mouseUp(const juce::MouseEvent& e) override {
        release();
        mouseMove(e); // the cursor and the words for what is under the pointer now
    }
    void release() {
        const Mode was = std::exchange(mode_, Mode::None);
        if (was == Mode::Keys) {
            releaseKey();
            return;
        }
        if (was == Mode::Select) {
            marquee_ = {};
            repaint();
            return;
        }
        if (was == Mode::Marker) {
            const bool added = std::exchange(adding_, false);
            if (std::exchange(editing_, false) && live_ != before_)
                ctx_.session.commit(added && marker_.has_value() ? "Add marker " + str(marker_->text) : juce::String("Move marker"));
            return;
        }
        if (was != Mode::Move && was != Mode::Length && was != Mode::Velocity && was != Mode::Erase) {
            repaint();
            return;
        }
        if (!editing_)
            return;
        editing_ = false;
        const bool added = std::exchange(adding_, false);
        if (live_ != before_)
            ctx_.session.commit(added               ? "Add note " + keyName(live_.notes.back().key)
                                : was == Mode::Move   ? juce::String("Move notes")
                                : was == Mode::Length ? juce::String("Note length")
                                : was == Mode::Erase  ? juce::String("Delete notes")
                                                      : juce::String("Note velocity"));
    }
    void mouseDoubleClick(const juce::MouseEvent& e) override {
        if (e.mods.isMiddleButtonDown() || e.mods.isPopupMenu())
            return; // those buttons move the view and remove notes
        const auto a = areas();
        if (full_ && overviewTrack(a).contains(e.position)) {
            fitTime();
            clampView();
            repaint();
            return;
        }
        // On a marker its name, to type; on an empty place the first click added the marker.
        if (const int marker = markerToGrab(e.position); marker >= 0) {
            nameMarker(page_.clip().markers[static_cast<std::size_t>(marker)]);
            return;
        }
        if (!a.grid.contains(e.position))
            return;
        bool edge = false;
        const int hit = noteAt(e.position, edge);
        // The second click of a double-click on empty space lands on the note the first one added:
        // it stays (one note, as a double-click always made).
        if (hit >= 0 && hit == justAdded_ && juce::Time::getMillisecondCounterHiRes() - addedAt_ < 800.0)
            return;
        auto c = page_.clip();
        if (hit >= 0) { // a double-click on a note removes it
            c.notes.erase(c.notes.begin() + hit);
            selected.clear();
            justAdded_ = -1;
            commitClip(c, "Delete note");
            return;
        }
        const auto m = mapFor(c);
        const double beat = std::max(0.0, m.beat(e.position.x));
        zed::ClipNote n;
        n.start = grid > 0.0 ? std::floor(beat / grid) * grid : beat;
        n.key = juce::jlimit(0, 127, m.key(e.position.y));
        n.length = newLength_;
        n.velocity = 0.8;
        c.notes.push_back(n); // after the end it makes the clip longer (commitClip)
        selected = {static_cast<int>(c.notes.size()) - 1};
        commitClip(c, "Add note " + keyName(n.key));
    }
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override {
        if (!full_) {
            Widget::mouseWheelMove(e, w);
            return;
        }
        turnWheel(e, w);
        lookAt(e.position); // the rows moved under the pointer
    }
    void turnWheel(const juce::MouseEvent& e, const juce::MouseWheelDetails& w) {
        const auto a = areas();
        const bool ctrl = e.mods.isCommandDown() || e.mods.isCtrlDown();
        if (e.mods.isAltDown() || (ctrl && (a.keys.contains(e.position) || a.scroll.contains(e.position)))) {
            wheelRows(w.deltaY, e.position.y);
            return;
        }
        if (ctrl) {
            zoomTime(std::exp(static_cast<double>(w.deltaY) * 1.2), e.position.x);
            return;
        }
        const bool sideways = std::abs(w.deltaX) > std::abs(w.deltaY);
        if (e.mods.isShiftDown() || sideways || a.overview.contains(e.position) || a.ruler.contains(e.position) || a.markers.contains(e.position)) {
            const double visible = static_cast<double>(a.grid.getWidth()) / pxPerBeat;
            viewBeat -= static_cast<double>(sideways ? w.deltaX : w.deltaY) * visible * 0.5;
            clampView();
            repaint();
            return;
        }
        scrollWheel_ += static_cast<double>(w.deltaY) / kWheelNotch * rowsAStep();
        const double whole = std::trunc(scrollWheel_ + (scrollWheel_ > 0.0 ? 1.0e-3 : -1.0e-3));
        scrollWheel_ -= whole;
        if (whole != 0.0)
            scrollRows(static_cast<int>(whole));
    }
    bool keyPressed(const juce::KeyPress& key) override {
        const auto mods = key.getModifiers();
        return !mods.isAltDown() && editKey(key.getKeyCode(), mods.isCommandDown(), mods.isShiftDown(), true);
    }
    // The roll's editing keys, from its own keyboard focus or, inside a host, from the keyboard hook
    // (ui/HostKeys.h). With Ctrl: A selects every note, C copies, X cuts, V pastes at the playhead, B
    // duplicates, Z undoes and Shift+Z or Y redoes. Delete removes the selected notes, Escape lets go
    // of them, and the arrows move them: Up and Down a semitone (an octave with Shift), Left and Right
    // a snap step (a bar with Shift). A selected marker takes Delete, Escape, Left and Right likewise,
    // and F2 or Enter to type its name; Ctrl+T adds one at the playhead, and Ctrl+Left and Right take the
    // playhead from marker to marker. True when the key does something; with `act` false it only says so.
    bool editKey(int code, bool ctrl, bool shift, bool act) {
        const auto letter = [code](char c) { return code == c || code == c - 'a' + 'A'; };
        const auto& c = page_.clip();
        if (ctrl && (letter('z') || letter('y'))) {
            // Zederia's undo, as the editor's Ctrl+Z everywhere else: here too so that inside a host,
            // where the keyboard hook brings the roll its keys, the host's own undo does not take it.
            if (act && ((letter('y') || shift) ? ctx_.session.redo() : ctx_.session.undo())) {
                selected.clear(); // the notes may be others now
                marker_.reset();
                repaint();
            }
            return true;
        }
        if (ctrl) {
            if (letter('a')) {
                if (act) {
                    selected.clear();
                    marker_.reset();
                    for (int i = 0; i < static_cast<int>(c.notes.size()); ++i)
                        selected.insert(i);
                    repaint();
                }
                return !c.notes.empty();
            }
            if (letter('c') || letter('x'))
                return act ? say(copyNotes(letter('x')), letter('x') ? "Cut" : "Copied") : !c.notes.empty();
            if (letter('v'))
                return act ? page_.pasteAtPlayhead() : noteClipboard().latest() != NoteClipboard::Latest::Nothing;
            if (letter('b'))
                return act ? say(duplicateNotes(), "Duplicated") : !c.notes.empty();
            if (letter('t')) {
                if (act)
                    addMarkerAtPlayhead();
                return true;
            }
            if (code == juce::KeyPress::leftKey || code == juce::KeyPress::rightKey) {
                if (act)
                    stepMarkers(code == juce::KeyPress::rightKey);
                return !c.markers.empty();
            }
            return false;
        }
        if (const int chosen = chosenMarker(c); chosen >= 0)
            return editMarkerKey(code, shift, act, chosen);
        if (selected.empty())
            return false;
        if (code == juce::KeyPress::deleteKey || code == juce::KeyPress::backspaceKey) {
            if (act) {
                auto edited = c;
                std::vector<zed::ClipNote> kept;
                for (int i = 0; i < static_cast<int>(edited.notes.size()); ++i)
                    if (!selected.count(i))
                        kept.push_back(edited.notes[static_cast<std::size_t>(i)]);
                edited.notes = kept;
                selected.clear();
                commitClip(edited, "Delete notes");
            }
            return true;
        }
        const double bar = static_cast<double>(std::max(1, c.beatsPerBar));
        const double along = shift ? bar : grid > 0.0 ? grid : 0.25;
        const int octave = shift ? 12 : 1;
        if (code == juce::KeyPress::upKey) { if (act) nudge(0.0, octave); }
        else if (code == juce::KeyPress::downKey) { if (act) nudge(0.0, -octave); }
        else if (code == juce::KeyPress::rightKey) { if (act) nudge(along, 0); }
        else if (code == juce::KeyPress::leftKey) { if (act) nudge(-along, 0); }
        else if (code == juce::KeyPress::escapeKey) {
            if (act) {
                selected.clear();
                repaint();
            }
        } else
            return false;
        return true;
    }

    // --- Copy, cut, paste, duplicate ---------------------------------------------------------------------
    // The notes an edit works on: the selected ones, or every note when none is selected (as FL Studio).
    std::vector<int> chosen(const zed::Clip& c) const {
        std::vector<int> out;
        for (int i = 0; i < static_cast<int>(c.notes.size()); ++i)
            if (selected.empty() || selected.count(i) > 0)
                out.push_back(i);
        return out;
    }
    // The chosen notes to the note clipboard, from the first one's start; Cut takes them out of the
    // clip as well. How many; 0 with no notes.
    int copyNotes(bool cut) {
        auto c = page_.clip();
        const auto which = chosen(c);
        if (which.empty())
            return 0;
        double first = std::numeric_limits<double>::max();
        for (const int i : which)
            first = std::min(first, c.notes[static_cast<std::size_t>(i)].start);
        auto& board = noteClipboard();
        board.notes.clear();
        for (const int i : which) {
            auto n = c.notes[static_cast<std::size_t>(i)];
            n.start -= first;
            board.notes.push_back(n);
        }
        board.sequence = clipboardSequence();
        board.hostRoll = nullptr;
        if (cut) {
            std::vector<zed::ClipNote> kept;
            for (int i = 0; i < static_cast<int>(c.notes.size()); ++i)
                if (std::find(which.begin(), which.end(), i) == which.end())
                    kept.push_back(c.notes[static_cast<std::size_t>(i)]);
            c.notes = std::move(kept);
            selected.clear();
            commitClip(c, "Cut notes");
        }
        return static_cast<int>(board.notes.size());
    }
    // `board`'s notes at the playhead, their beat 0 on the yellow line, and selected. How many; 0 when
    // there are none or the clip has no room.
    int pasteNotes(const std::vector<zed::ClipNote>& board) {
        auto c = page_.clip();
        if (board.empty() || c.notes.size() + board.size() > static_cast<std::size_t>(zed::kMaxClipNotes))
            return 0;
        const int first = static_cast<int>(c.notes.size());
        for (auto n : board) {
            n.start += startBeat_;
            c.notes.push_back(n);
        }
        selected.clear();
        marker_.reset();
        for (int i = first; i < static_cast<int>(c.notes.size()); ++i)
            selected.insert(i);
        commitClip(c, "Paste notes"); // past the end they make the clip longer
        return static_cast<int>(board.size());
    }
    // The chosen notes again, right after themselves: a whole number of bars on (FL Studio's Ctrl+B).
    int duplicateNotes() {
        auto c = page_.clip();
        const auto which = chosen(c);
        if (which.empty() || c.notes.size() + which.size() > static_cast<std::size_t>(zed::kMaxClipNotes))
            return 0;
        double first = std::numeric_limits<double>::max(), last = 0.0;
        for (const int i : which) {
            const auto& n = c.notes[static_cast<std::size_t>(i)];
            first = std::min(first, n.start);
            last = std::max(last, n.start + n.length);
        }
        const double bar = static_cast<double>(std::max(1, c.beatsPerBar));
        const double shift = std::max(1.0, std::ceil((last - first) / bar - 1.0e-9)) * bar;
        const int at = static_cast<int>(c.notes.size());
        for (const int i : which) {
            auto n = c.notes[static_cast<std::size_t>(i)];
            n.start += shift;
            c.notes.push_back(n);
        }
        selected.clear();
        marker_.reset();
        for (int i = at; i < static_cast<int>(c.notes.size()); ++i)
            selected.insert(i);
        commitClip(c, "Duplicate notes");
        return static_cast<int>(which.size());
    }
    // Where the clip's notes end, in beats.
    static double notesEnd(const zed::Clip& c) {
        double end = 0.0;
        for (const auto& n : c.notes)
            end = std::max(end, n.start + n.length);
        return end;
    }
    // The clip's length follows its notes, as an FL Studio pattern's: an edit that takes notes past the
    // end (they ended at `endBefore`) makes it longer, by whole bars; otherwise it gets shorter again,
    // to the bar where its notes end, but not below the length set for it (minBars), and it never
    // grows here: a clip cut short on purpose, to loop its start, stays so.
    static void fitLength(zed::Clip& c, double endBefore) {
        const double bar = static_cast<double>(std::max(1, c.beatsPerBar));
        const double end = notesEnd(c);
        const double fit = std::clamp(std::ceil(end / bar - 1.0e-9), 1.0, 256.0);
        if (end > endBefore + 1.0e-9 && end > c.lengthBeats() + 1.0e-9) {
            c.bars = std::max(c.bars, fit);
            return;
        }
        const double shortest = std::max(c.minBars, fit);
        if (c.bars > shortest + 1.0e-9)
            c.bars = shortest;
    }
    // What a copy, cut, paste or duplicate did, for the help strip: "Pasted 6 notes at the playhead."
    juce::String said(int count, const juce::String& what) const {
        if (count <= 0)
            return what == "Pasted" ? "Copy some notes first (Ctrl+C), then paste them." : "The clip has no notes.";
        return what + " " + juce::String(count) + (count == 1 ? " note" : " notes") + (what == "Pasted" ? " at the playhead." : ".");
    }
    bool say(int count, const juce::String& what) {
        if (ctx_.notify)
            ctx_.notify(said(count, what));
        return count > 0;
    }
    void quantize(double step) {
        auto c = page_.clip();
        for (int i = 0; i < static_cast<int>(c.notes.size()); ++i)
            if (selected.empty() || selected.count(i))
                c.notes[static_cast<std::size_t>(i)].start = std::round(c.notes[static_cast<std::size_t>(i)].start / step) * step;
        commitClip(c, "Quantize");
    }
    // An edit of the notes as one undo step; the clip's length follows them (fitLength).
    void commitClip(zed::Clip c, const juce::String& label) {
        const int slot = page_.clipSlot();
        fitLength(c, notesEnd(page_.clip()));
        ctx_.session.edit(label, [&](zed::Patch& p) {
            p.clips[static_cast<std::size_t>(slot)] = c;
            return true;
        });
        repaint();
    }

    // The menu of the marker at `p`, or of the empty place there: over the strip of markers and the ruler.
    juce::PopupMenu markerMenu(juce::Point<float> p) {
        juce::PopupMenu menu;
        const auto& c = page_.clip();
        const auto from = [safe = juce::Component::SafePointer<PianoRoll>(this)](auto work) {
            return [safe, work] {
                if (safe != nullptr)
                    work(*safe);
            };
        };
        const int at = markerNear(p);
        if (at >= 0) {
            const auto marker = c.markers[static_cast<std::size_t>(at)];
            menu.addSectionHeader(cutToFit(str(marker.text), kTextBody, 220.0f));
            menu.addItem("Rename", from([marker](PianoRoll& roll) { roll.nameMarker(marker); }));
            menu.addItem("Put the playhead here", from([marker](PianoRoll& roll) { roll.movePlayhead(marker.beat, true); }));
            menu.addItem("Delete", from([marker](PianoRoll& roll) { roll.removeMarker(marker); }));
        } else {
            const double beat = markerBeat(p.x, false);
            menu.addItem("Add a marker here", hasRoomForMarker(c), false, from([beat](PianoRoll& roll) { roll.addMarkerAt(beat); }));
        }
        if (c.markers.size() > (at >= 0 ? 1u : 0u)) {
            menu.addSeparator();
            menu.addItem("Delete all markers", from([](PianoRoll& roll) {
                auto edited = roll.page_.clip();
                edited.markers.clear();
                roll.marker_.reset();
                roll.commitMarkers(edited, "Delete all markers");
            }));
        }
        return menu;
    }

    // The playhead at `beat`, and a run of Play with it: at a press, and as a drag moves it on.
    void movePlayhead(double beat, bool pressed) {
        const double before = startBeat_;
        setStartBeat(beat);
        auto& engine = ctx_.processor.engine();
        if (engine.clipPlaying() && (pressed || startBeat_ != before))
            engine.playClip(startBeat_);
    }
    // The chosen marker, or null.
    const zed::ClipMarker* selectedMarker() const {
        const auto& c = page_.clip();
        const int chosen = chosenMarker(c);
        return chosen >= 0 ? &c.markers[static_cast<std::size_t>(chosen)] : nullptr;
    }

private:
    enum class Mode { None, Move, Length, Velocity, Erase, Select, Window, WindowStart, WindowEnd, Scroll, Split, Keys, Playhead, Marker, Pan, KeyZoom };

    // --- Markers -----------------------------------------------------------------------------------------
    // The marker whose tag is at `p`, the chosen one and then the later ones first, as they lie; -1: none.
    int tagAt(juce::Point<float> p) const {
        const auto a = areas();
        if (!markerArea(a).contains(p))
            return -1;
        const auto& c = shownClip();
        const auto all = tags(c, a, mapFor(c));
        const int chosen = chosenMarker(c);
        int hit = -1;
        for (const auto& tag : all)
            if (tag.holds(p) && (hit != chosen || hit < 0))
                hit = tag.marker;
        return hit;
    }
    static int markerOn(const zed::Clip& c, double beat) {
        for (int i = static_cast<int>(c.markers.size()) - 1; i >= 0; --i)
            if (std::abs(c.markers[static_cast<std::size_t>(i)].beat - beat) < 1.0e-6)
                return i;
        return -1;
    }
    // The marker for `p`: the tag there, or the one that stands where a new one would go, so that no second
    // one comes on top of it. A press in the strip takes it, and the ruler's menu is about it too.
    int markerNear(juce::Point<float> p) const {
        const int hit = tagAt(p);
        return hit >= 0 ? hit : markerOn(shownClip(), markerBeat(p.x, false));
    }
    int markerToGrab(juce::Point<float> p) const { return areas().markers.contains(p) ? markerNear(p) : tagAt(p); }
    // Where a marker goes at `x`: on the nearest of the lines that show (or the snap's, when it is wider),
    // unless Alt is held or the snap is off.
    double markerBeat(float x, bool free) const {
        const auto& c = shownClip();
        const auto m = mapFor(c);
        double beat = std::max(0.0, m.beat(x));
        if (grid > 0.0 && !free) {
            const double step = std::max(grid, lineStep(m, c.beatsPerBar));
            beat = std::round(beat / step) * step;
        }
        return std::min(beat, zed::kMaxMarkerBeat);
    }
    // The chosen marker's place in the clip's list, -1 when none is or it is gone.
    int chosenMarker(const zed::Clip& c) const {
        if (!marker_.has_value())
            return -1;
        const auto at = std::find(c.markers.begin(), c.markers.end(), *marker_);
        return at != c.markers.end() ? static_cast<int>(at - c.markers.begin()) : -1;
    }
    void choose(const zed::ClipMarker& marker) {
        selected.clear();
        marker_ = marker;
        repaint();
    }
    // An edit of the markers as one undo step; the notes and the clip's length stay as they are.
    void commitMarkers(const zed::Clip& c, const juce::String& label) {
        const auto slot = static_cast<std::size_t>(page_.clipSlot());
        ctx_.session.edit(label, [&](zed::Patch& p) {
            p.clips[slot].markers = c.markers;
            return true;
        });
        repaint();
    }
    void tell(const juce::String& words) {
        if (ctx_.notify)
            ctx_.notify(words);
    }
    bool addMarkerAt(double beat) {
        auto c = page_.clip();
        if (const int there = markerOn(c, beat); there >= 0) {
            choose(c.markers[static_cast<std::size_t>(there)]);
            tell("There is a marker here already: double-click it to type its name.");
            return false;
        }
        const int added = zed::addMarker(c, beat);
        if (added < 0) {
            tell("The clip has " + juce::String(zed::kMaxClipMarkers) + " markers, as many as it takes.");
            return false;
        }
        const auto marker = c.markers[static_cast<std::size_t>(added)];
        commitMarkers(c, "Add marker " + str(marker.text));
        choose(marker);
        showBeat(marker.beat);
        return true;
    }
    // At the yellow line; while the clip plays, on the line nearest to where it is.
    void addMarkerAtPlayhead() {
        const auto& c = page_.clip();
        double beat = startBeat_;
        if (playRunning_ && lastPosition_ >= 0.0) {
            const double step = grid > 0.0 ? std::max(grid, lineStep(mapFor(c), c.beatsPerBar)) : 0.0;
            beat = step > 0.0 ? std::round(lastPosition_ / step) * step : lastPosition_;
        }
        if (addMarkerAt(beat))
            tell("Added marker " + str(marker_->text) + " at " + placeText(beat, c.beatsPerBar) + ": double-click it to type its name.");
    }
    void removeMarker(const zed::ClipMarker& marker) {
        auto c = page_.clip();
        const auto at = std::find(c.markers.begin(), c.markers.end(), marker);
        if (at == c.markers.end())
            return;
        c.markers.erase(at);
        marker_.reset();
        commitMarkers(c, "Delete marker " + str(marker.text));
    }
    // Ctrl+Left and Ctrl+Right: the playhead, and a run of Play with it, to the marker before or after it.
    void stepMarkers(bool forward) {
        const auto& c = page_.clip();
        const zed::ClipMarker* next = nullptr;
        for (const auto& marker : c.markers)
            if (forward ? marker.beat > startBeat_ + 1.0e-6 && next == nullptr : marker.beat < startBeat_ - 1.0e-6)
                next = &marker;
        if (next == nullptr)
            return;
        const auto marker = *next;
        choose(marker);
        movePlayhead(marker.beat, true);
        showBeat(marker.beat);
    }
    bool editMarkerKey(int code, bool shift, bool act, int chosen) {
        auto c = page_.clip();
        const auto marker = c.markers[static_cast<std::size_t>(chosen)];
        if (code == juce::KeyPress::deleteKey || code == juce::KeyPress::backspaceKey) {
            if (act)
                removeMarker(marker);
        } else if (code == juce::KeyPress::F2Key || code == juce::KeyPress::returnKey) {
            if (act)
                nameMarker(marker);
        } else if (code == juce::KeyPress::leftKey || code == juce::KeyPress::rightKey) {
            if (act) {
                const double along = shift ? static_cast<double>(std::max(1, c.beatsPerBar)) : grid > 0.0 ? grid : 0.25;
                const int at = zed::moveMarker(c, chosen, marker.beat + (code == juce::KeyPress::rightKey ? along : -along));
                choose(c.markers[static_cast<std::size_t>(at)]);
                ctx_.processor.setClipLive(page_.clipSlot(), c);
                ctx_.session.commit("Move marker", "nudge marker " + juce::String(page_.clipSlot()));
                showBeat(marker_->beat);
            }
        } else if (code == juce::KeyPress::escapeKey) {
            if (act) {
                marker_.reset();
                repaint();
            }
        } else {
            return false;
        }
        return true;
    }
    // A click takes the marker there, or adds one; dragging on moves it, on the lines that show.
    void pressMarker(const juce::MouseEvent& e) {
        beginEdit();
        grabbed_ = markerToGrab(e.position);
        if (grabbed_ < 0) {
            grabbed_ = zed::addMarker(live_, markerBeat(e.position.x, e.mods.isAltDown()));
            if (grabbed_ < 0) {
                editing_ = false;
                tell("The clip has " + juce::String(zed::kMaxClipMarkers) + " markers, as many as it takes.");
                return;
            }
            adding_ = true;
            origin_ = live_;
            ctx_.processor.setClipLive(page_.clipSlot(), live_);
        }
        choose(live_.markers[static_cast<std::size_t>(grabbed_)]);
        mode_ = Mode::Marker;
    }
    void openMarkerMenu(juce::Point<float> p) {
        if (const int at = markerNear(p); at >= 0)
            choose(page_.clip().markers[static_cast<std::size_t>(at)]);
        const auto spot = juce::Rectangle<float>(1.0f, 1.0f).withCentre({p.x, areas().markers.getBottom()});
        markerMenu(p).showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withTargetScreenArea(localAreaToGlobal(spot.getSmallestIntegerContainer())));
    }
    // Brings a beat into full screen's view when it is outside.
    void showBeat(double beat) {
        const double visible = static_cast<double>(areas().grid.getWidth()) / pxPerBeat;
        if (!full_ || (beat >= viewBeat && beat <= viewBeat + visible * 0.97))
            return;
        viewBeat = beat - visible * 0.25;
        clampView();
        repaint();
    }

    // Its name typed over its tag: Return or a click elsewhere takes it, Escape leaves it as it was.
    void nameMarker(const zed::ClipMarker& marker) {
        endNaming(true);
        choose(marker);
        showBeat(marker.beat);
        naming_ = std::make_unique<juce::TextEditor>("marker");
        named_ = marker;
        auto& editor = *naming_;
        editor.setTitle("Marker name");
        editor.setFont(font(kTextSmall));
        editor.setJustification(juce::Justification::centredLeft);
        editor.setBorder(juce::BorderSize<int>(0));
        editor.setIndents(4, 0);
        editor.setInputFilter(new MarkerTextFilter, true);
        editor.setText(str(marker.text), false);
        editor.selectAll();
        // They come from the message loop, a moment after the key: by then another marker may be named.
        const auto end = [this, it = naming_.get()](bool accept) {
            return [this, it, accept] {
                if (naming_.get() == it)
                    endNaming(accept);
            };
        };
        editor.onTextChange = [this] { placeNaming(); };
        editor.onReturnKey = end(true);
        editor.onEscapeKey = end(false);
        editor.onFocusLost = end(true);
        placeNaming();
        addAndMakeVisible(editor);
        editor.grabKeyboardFocus();
    }
    void placeNaming() {
        if (naming_ == nullptr)
            return;
        const auto strip = areas().markers;
        const float width = juce::jlimit(90.0f, 240.0f, textWidth(naming_->getText(), kTextSmall) + 16.0f);
        const float x = std::round(mapFor(page_.clip()).x(named_.beat)) + kHalfFlag + 2.0f;
        const auto bounds = strip.withX(juce::jlimit(strip.getX(), std::max(strip.getX(), strip.getRight() - width), x)).withWidth(width).getSmallestIntegerContainer();
        if (bounds != naming_->getBounds())
            naming_->setBounds(bounds);
    }
    void endNaming(bool accept) {
        if (naming_ == nullptr)
            return;
        // Out of the way at once; it goes when it has returned from the key that ended it.
        const std::shared_ptr<juce::TextEditor> editor(std::move(naming_));
        juce::MessageManager::callAsync([editor] {});
        const bool typing = editor->hasKeyboardFocus(true);
        removeChildComponent(editor.get());
        if (typing)
            grabKeyboardFocus();
        if (!accept)
            return;
        auto c = page_.clip();
        const auto at = std::find(c.markers.begin(), c.markers.end(), named_); // an undo or an agent may have changed them
        if (at == c.markers.end())
            return;
        const int index = static_cast<int>(at - c.markers.begin());
        zed::renameMarker(c, index, editor->getText().toStdString());
        const auto renamed = c.markers[static_cast<std::size_t>(index)];
        if (renamed == named_)
            return;
        commitMarkers(c, "Rename marker " + str(named_.text));
        if (marker_ == named_)
            marker_ = renamed;
    }

    // The playhead at the beat under `x`, on the snap's grid unless Alt is held.
    void placePlayhead(float x, const juce::ModifierKeys& mods, bool pressed) {
        double beat = std::max(0.0, mapFor(shownClip()).beat(x));
        if (grid > 0.0 && !mods.isAltDown())
            beat = std::round(beat / grid) * grid;
        movePlayhead(beat, pressed);
    }

    void beginEdit() {
        live_ = page_.clip();
        origin_ = live_;
        before_ = live_;
        editing_ = true;
    }
    void nudge(double dBeats, int dKeys) {
        auto c = page_.clip();
        const double endBefore = notesEnd(c);
        const double beats = 256.0 * std::max(1, c.beatsPerBar); // past the end the clip grows to hold them
        for (const int i : selected) {
            if (i >= static_cast<int>(c.notes.size()))
                continue;
            auto& n = c.notes[static_cast<std::size_t>(i)];
            n.start = juce::jlimit(0.0, std::max(0.0, beats - n.length), n.start + dBeats);
            n.key = juce::jlimit(0, 127, n.key + dKeys);
        }
        fitLength(c, endBefore);
        ctx_.processor.setClipLive(page_.clipSlot(), c);
        ctx_.session.commit("Move notes", "nudge notes " + juce::String(page_.clipSlot()));
        repaint();
    }
    void pressOverview(const Areas& a, juce::Point<float> p) {
        if (p.x < a.overview.getX() + kArrow) {
            stepBars(-1);
            return;
        }
        if (p.x > a.overview.getRight() - kArrow) {
            stepBars(1);
            return;
        }
        dragExtent_ = extent(page_.clip()); // the scale stays put while the window moves
        const auto window = overviewWindow(a, dragExtent_);
        if (std::abs(p.x - window.getX()) <= 4.0f)
            mode_ = Mode::WindowStart;
        else if (std::abs(p.x - window.getRight()) <= 4.0f)
            mode_ = Mode::WindowEnd;
        else {
            if (!window.contains(p)) { // the window comes to the click
                const auto track = overviewTrack(a);
                const double visible = static_cast<double>(a.grid.getWidth()) / pxPerBeat;
                viewBeat = static_cast<double>((p.x - track.getX()) / track.getWidth()) * dragExtent_ - visible * 0.5;
                clampView();
            }
            mode_ = Mode::Window;
        }
        dragBeat_ = viewBeat;
        dragZoom_ = pxPerBeat;
        repaint();
    }
    void dragOverview(const Areas& a, const juce::MouseEvent& e) {
        const auto track = overviewTrack(a);
        const double d = static_cast<double>(e.getDistanceFromDragStartX()) * dragExtent_ / static_cast<double>(std::max(1.0f, track.getWidth()));
        const double width = static_cast<double>(a.grid.getWidth());
        const double start = dragBeat_, end = dragBeat_ + width / dragZoom_;
        if (mode_ == Mode::Window) {
            viewBeat = start + d;
        } else if (mode_ == Mode::WindowStart) { // pulling an edge zooms, the other edge stays
            pxPerBeat = clampZoom(width / std::max(0.25, end - (start + d)));
            viewBeat = end - width / pxPerBeat;
        } else {
            pxPerBeat = clampZoom(width / std::max(0.25, end + d - start));
            viewBeat = start;
        }
        clampView();
        repaint();
    }
    void pressScroll(const Areas& a, juce::Point<float> p) {
        if (p.y < a.scroll.getY() + kArrow) {
            scrollRows(rowsAStep());
            return;
        }
        if (p.y > a.scroll.getBottom() - kArrow) {
            scrollRows(-rowsAStep());
            return;
        }
        const auto thumb = scrollThumb(a);
        if (!thumb.contains(p)) { // a page that way
            const int page = juce::jmax(1, static_cast<int>(rowsInView(a) * 0.9));
            scrollRows(p.y < thumb.getY() ? page : -page);
            return;
        }
        mode_ = Mode::Scroll;
        dragTopKey_ = topKey;
        repaint();
    }
    void dragScroll(const Areas& a, const juce::MouseEvent& e) {
        const auto track = a.scroll.reduced(0.0f, kArrow);
        const double rows = rowsInView(a);
        const double travel = std::max(1.0, static_cast<double>(track.getHeight() - scrollThumb(a).getHeight()));
        topKey = dragTopKey_ - static_cast<double>(e.getDistanceFromDragStartY()) * std::max(1.0, 128.0 - rows) / travel;
        clampView();
        repaint();
    }
    // The keyboard beside the rows plays the key under the pointer, louder towards its tip.
    void pressKey(int key, float x) {
        key = juce::jlimit(0, 127, key);
        if (key == auditionKey_)
            return;
        releaseKey();
        const auto a = areas();
        const float along = juce::jlimit(0.0f, 1.0f, (x - a.keys.getX()) / std::max(1.0f, a.keys.getWidth()));
        auditionKey_ = key;
        ctx_.processor.keyboardState().noteOn(1, key, 0.35f + 0.6f * along);
        repaint(keyArea(key));
    }
    void releaseKey() {
        if (auditionKey_ < 0)
            return;
        const int key = std::exchange(auditionKey_, -1);
        ctx_.processor.keyboardState().noteOff(1, key, 0.0f);
        repaint(keyArea(key));
    }

    Context& ctx_;
    PlayPage& page_;
    RowZoom zoom_;
    MarkerKey addMarker_;
    // The chosen marker, as it is in the clip. Notes are selected or a marker, not both.
    std::optional<zed::ClipMarker> marker_;
    std::unique_ptr<juce::TextEditor> naming_; // its name being typed
    zed::ClipMarker named_;                    // the marker it is typed for
    Held zoomFrom_; // where a drag of the zoom key started
    zed::Clip live_, origin_, before_;
    bool editing_ = false, full_ = false, fitPending_ = false, adding_ = false;
    int justAdded_ = -1;      // the note the last click added, for a double-click on empty space
    int grabbed_ = -1;        // the note a drag took hold of (the corner says where it goes), or the marker
    Under under_;
    juce::Point<float> pointer_; // where it was last seen
    Readout shownReadout_;
    double addedAt_ = 0.0;
    Mode mode_ = Mode::None;
    int shownSlot_ = -1, playX_ = -1, auditionKey_ = -1;
    bool playRunning_ = false; // the playhead shows a run, not where Play starts
    double lastPosition_ = -1.0, newLength_ = 0.5, startBeat_ = 0.0;
    std::bitset<128> sounding_;
    juce::RectangleList<int> dirty_;
    juce::Point<float> selectFrom_;
    std::set<int> selectedBefore_;
    juce::Rectangle<float> marquee_;
    float dragLane_ = 0.0f;
    double rowWheel_ = 0.0, scrollWheel_ = 0.0; // what the wheel still owes, in notches and in rows
    double dragExtent_ = 1.0, dragBeat_ = 0.0, dragZoom_ = 1.0, dragTopKey_ = 0.0;
    juce::MouseCursor::StandardCursorType cursor_ = juce::MouseCursor::NormalCursor;
};

// --- The page ----------------------------------------------------------------------------------------

namespace {
class Ticker final : public Widget {
public:
    explicit Ticker(std::function<bool()> f) : f_(std::move(f)) {
        setInterceptsMouseClicks(false, false);
        setAccessible(false);
    }
    bool tick() override { return f_(); }
    void draw(juce::Graphics&) override {}
    bool hasVisibleLabel() const override { return false; }

private:
    std::function<bool()> f_;
};

class LayoutCard final : public Card {
public:
    LayoutCard(juce::String title, Family f, std::function<void(juce::Rectangle<int>)> layout) : Card(std::move(title), f), layout_(std::move(layout)) {}
    void layoutBody(juce::Rectangle<int> body) override {
        groups.clear();
        if (layout_)
            layout_(body);
    }
    // Named groups of controls, as an effect's in the rack: the name over them and a groove between
    // each group and the one before it. The layout fills them in.
    struct Group {
        juce::String name;
        juce::Rectangle<int> area;
        bool groove = false; // on its left
    };
    std::vector<Group> groups;
    static constexpr int kGroupName = 18, kGroupGap = 18; // a name's row over its group; from group to group
    void draw(juce::Graphics& g) override {
        Card::draw(g);
        const Theme& t = theme();
        for (const auto& group : groups) {
            drawText(g, group.name.toUpperCase(), group.area.toFloat().withHeight(14.0f), kTextSmall, t.textFaint, juce::Justification::centredLeft, true);
            if (group.groove) {
                const juce::Rectangle<int> line(group.area.getX() - kGroupGap / 2, group.area.getY() + 2, 1, group.area.getHeight() - 2);
                g.setColour(juce::Colours::black.withAlpha(t.dark ? 0.45f : 0.15f));
                g.fillRect(line);
                g.setColour(juce::Colours::white.withAlpha(t.dark ? 0.05f : 0.4f));
                g.fillRect(line.translated(1, 0));
            }
        }
    }

private:
    std::function<void(juce::Rectangle<int>)> layout_;
};
} // namespace

PlayPage::PlayPage(Context& ctx) : Page(ctx) {
    setTitle("PLAY");
    arp_ = std::make_unique<LayoutCard>("Arpeggiator", Family::Play, [this](juce::Rectangle<int> body) {
        const int used = flow(body, arpItems_, kKnobH, 6);
        body.removeFromTop(used + 8);
        lane_->setBounds(body);
    });
    chords_ = std::make_unique<LayoutCard>("Chords and scale", Family::Play, [this](juce::Rectangle<int> body) {
        chordEditor_->setBounds(body.removeFromTop(64));
        body.removeFromTop(8);
        flow(body, chordItems_, kKnobH, 6);
    });
    clips_ = std::make_unique<LayoutCard>("Clip player", Family::Play, [this](juce::Rectangle<int> body) { layoutClips(body); });
    for (auto* card : {arp_.get(), chords_.get(), clips_.get()})
        addAndMakeVisible(*card);
    arp_->moduleId = "arp";
    chords_->moduleId = "chord";
    auto& arpOn = parts_.add<Toggle>(*arp_, ctx, "arp.on", "Arpeggiator on");
    arpOn.power = true;
    arpOn.family = Family::Play;
    arp_->powerSwitch = &arpOn;
    const auto play = [](auto& w) -> auto& {
        w.family = Family::Play;
        return w;
    };
    auto& pattern = play(parts_.add<NumberBox>(*arp_, ctx, "arp.pattern", "Pattern"));
    auto& copyPattern = parts_.add<Button>(*arp_, "Copy", Glyph::Copy);
    auto& pastePattern = parts_.add<Button>(*arp_, "Paste", Glyph::Paste);
    for (Button* b : {&copyPattern, &pastePattern})
        b->textSize = kTextSmall;
    copyPattern.setHelp("Copy pattern", "Copy this step pattern.");
    pastePattern.setHelp("Paste pattern", "Paste a copied step pattern into this slot.");
    copyPattern.onClick = [this] { ctx_.session.copyModule("arp_pattern" + juce::String(patternSlot() + 1)); };
    pastePattern.onClick = [this] {
        juce::String error;
        if (!ctx_.session.pasteModule("arp_pattern" + juce::String(patternSlot() + 1), error) && ctx_.notify)
            ctx_.notify(error);
    };
    arpItems_ = {{&play(parts_.add<ChoiceBox>(*arp_, ctx, "arp.mode", "Mode")), 108, kChoiceH}, {&play(parts_.add<NumberBox>(*arp_, ctx, "arp.octaves", "Octaves")), 58, kChoiceH},
                 {&play(parts_.add<ChoiceBox>(*arp_, ctx, "arp.rate", "Rate")), 80, kChoiceH}, {&play(parts_.add<Knob>(*arp_, ctx, "arp.gate", "Gate")), kKnobW},
                 {&play(parts_.add<Knob>(*arp_, ctx, "arp.swing", "Swing")), kKnobW}, {&play(parts_.add<Toggle>(*arp_, ctx, "arp.latch", "Latch")), 64, 22},
                 {&play(parts_.add<Toggle>(*arp_, ctx, "arp.restart", "Restart")), 80, 22}, {&play(parts_.add<NumberBox>(*arp_, ctx, "arp.steps", "Steps")), 56, kChoiceH},
                 {&pattern, 58, kChoiceH}, {&copyPattern, 64, 22}, {&pastePattern, 68, 22}};
    lane_ = std::make_unique<StepLane>(ctx, *this);
    arp_->addAndMakeVisible(*lane_);

    chordEditor_ = std::make_unique<ChordEditor>(ctx);
    chords_->addAndMakeVisible(*chordEditor_);
    auto& memory = play(parts_.add<Toggle>(*chords_, ctx, "chord.memory", "Chord memory"));
    auto& learn = parts_.add<Button>(*chords_, "Learn held keys");
    learn.textSize = kTextSmall;
    learn.setHelp("Learn held keys", "Hold a chord on the keyboard, then click: it becomes the chord memory (relative to its lowest key).");
    learn.onClick = [this] {
        std::vector<int> held;
        for (int k = 0; k < 128; ++k)
            if (ctx_.processor.keyboardState().isNoteOnForChannels(0xffff, k))
                held.push_back(k);
        if (held.empty()) {
            if (ctx_.notify)
                ctx_.notify("Hold some keys on the keyboard first.");
            return;
        }
        std::vector<int> chord;
        for (const int k : held)
            if (chord.size() < static_cast<std::size_t>(zed::kMaxChordNotes))
                chord.push_back(k - held.front());
        ctx_.session.edit("Learn chord", [&](zed::Patch& p) { p.chordNotes = chord; return true; });
        chordEditor_->repaint();
    };
    auto& lockMode = play(parts_.add<Segmented>(*chords_, ctx, "chord.lock_mode", "Lock mode"));
    lockMode.names = {"Snap", "Filter"};
    chordItems_ = {{&memory, 120, 22}, {&learn, 120, 22}, {&play(parts_.add<Toggle>(*chords_, ctx, "chord.scale_lock", "Scale lock")), 104, 22, true},
                   {&play(parts_.add<ChoiceBox>(*chords_, ctx, "chord.key", "Key")), 64, kChoiceH}, {&play(parts_.add<ChoiceBox>(*chords_, ctx, "chord.scale", "Scale")), 130, kChoiceH},
                   {&lockMode, 110, kChoiceH}, {&play(parts_.add<Knob>(*chords_, ctx, "chord.strum", "Strum")), kKnobW, 0, true},
                   {&play(parts_.add<ChoiceBox>(*chords_, ctx, "chord.strum_direction", "Direction")), 110, kChoiceH}};

    // No power switch, trigger or latch: the clip plays only from Play (and Alt), never from the
    // host's transport or notes.
    clips_->screws = false; // its left column runs to the bottom edge
    auto& slots = play(parts_.add<Segmented>(*clips_, ctx, "clip.slot", "Clip slot"));
    slots.names = {"1", "2", "3", "4", "5", "6", "7", "8"};
    slots.showLabel = false;
    slots.labelledBy = "Clip player";
    slots.markOf = [this](int i) { return !filled_.test(static_cast<std::size_t>(i)) ? 0 : i == clipSlot() && ctx_.processor.engine().clipPlaying() ? 2 : 1; };
    clipTabs_ = &slots;
    auto& import = parts_.add<Button>(*clips_, "Import MIDI", Glyph::Folder);
    auto& exportButton = parts_.add<Button>(*clips_, "Export MIDI", Glyph::Save);
    auto& drag = parts_.add<Button>(*clips_, "Drag to host", Glyph::Grip);
    auto& quantize = parts_.add<Button>(*clips_, "Quantize", Glyph::ChevronDown);
    auto& clearClip = parts_.add<Button>(*clips_, "Clear clip", Glyph::Trash);
    importButton_ = &import;
    exportButton_ = &exportButton;
    quantizeButton_ = &quantize;
    clearButton_ = &clearClip;
    for (Button* b : {&import, &exportButton, &drag, &quantize, &clearClip})
        b->textSize = kTextSmall + 0.5f;
    import.setHelp("Import MIDI", "Put a clip from the factory or your Clips folder, or any Standard MIDI File, into this clip slot (or drop a file on the page).");
    exportButton.setHelp("Export MIDI", "Save this clip as a Standard MIDI File.");
    drag.setHelp("Drag to host", "Drag from here into your host's arrangement to drop the clip as MIDI.");
    quantize.setHelp("Quantize", "Snap note starts (the selected notes, or all) to a grid.");
    import.onClick = [this, button = &import] {
        // The factory's clips and yours, or any MIDI file.
        const juce::Component::SafePointer<PlayPage> safe(this);
        const auto importFile = [safe](const juce::File& file) {
            juce::String error;
            if (safe != nullptr && file.existsAsFile() && !safe->importClipFile(file, error) && safe->ctx_.notify)
                safe->ctx_.notify(error);
        };
        juce::PopupMenu menu;
        if (addContentFiles(menu, contentSections(ctx_, "Clips"), "*.mid;*.midi", importFile) > 0)
            menu.addSeparator();
        menu.addItem("Choose a file...", [this, importFile] {
            auto chooser = std::make_shared<juce::FileChooser>("Import a MIDI file", ctx_.prefs.userContentFolder(), "*.mid;*.midi");
            chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                                 [chooser, importFile](const juce::FileChooser& fc) { importFile(fc.getResult()); });
        });
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(button));
    };
    exportButton.onClick = [this] {
        auto chooser = std::make_shared<juce::FileChooser>("Export the clip", ctx_.prefs.userContentFolder().getChildFile("Clips").getChildFile(clipFile().getFileName()), "*.mid");
        chooser->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting, [this, chooser](const juce::FileChooser& fc) {
            if (fc.getResult() != juce::File())
                exportClipFile(fc.getResult());
        });
    };
    drag.onClick = [this] {
        if (ctx_.notify)
            ctx_.notify("Press on Drag to host and drag into the host's arrangement.");
    };
    drag.addMouseListener(this, false);
    quantize.onClick = [this, &quantize] {
        juce::PopupMenu menu;
        for (const auto& [name, step] : {std::pair{"1/4", 1.0}, std::pair{"1/8", 0.5}, std::pair{"1/16", 0.25}, std::pair{"1/32", 0.125}})
            menu.addItem(name, [this, step] { roll_->quantize(step); });
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&quantize));
    };
    clearClip.onClick = [this] { roll_->commitClip({}, "Clear clip " + juce::String(clipSlot() + 1)); };
    snapButton_ = &parts_.add<Button>(*clips_, "Snap 1/16", Glyph::ChevronDown);
    snapButton_->textSize = kTextSmall + 0.5f;
    snapButton_->setTitle("Snap");
    snapButton_->setHelp("Snap", "The note value that notes snap to as they are added, moved and stretched; the grid shows it.");
    snapButton_->onClick = [this] { roll_->openSnapMenu(*snapButton_); };
    dragButton_ = &drag;
    clipInfo_ = &parts_.add<Caption>(*clips_, "", kTextSmall, true);
    loop_ = &play(parts_.add<Toggle>(*clips_, ctx, "clip.loop", "Loop"));
    midiOut_ = &play(parts_.add<Toggle>(*clips_, ctx, "global.midi_out", "MIDI out"));
    midiThru_ = &play(parts_.add<Toggle>(*clips_, ctx, "global.midi_thru", "MIDI thru"));
    // The transport and full screen, in the card's header (Play and Stop come down into the
    // controls in full screen).
    fullButton_ = &parts_.add<Button>(*clips_, "Full screen", Glyph::Expand);
    playButton_ = &parts_.add<Button>(*clips_, "", Glyph::Play);
    stopButton_ = &parts_.add<Button>(*clips_, "", Glyph::Stop);
    fullButton_->textSize = kTextSmall + 0.5f;
    fullButton_->setHelp("Full screen", "Shows the clip player over the whole window, with a large piano roll; this button or Esc comes back.");
    fullButton_->onClick = [this] { setFullScreen(!full_); };
    playButton_->setTitle("Play");
    playButton_->setTooltip("Play or pause the clip (Alt)");
    playButton_->setHelp("Play and Pause", "Plays the clip from the playhead (the yellow line), not while the host plays; again, or Alt or "
                                           "Space, stops it there.");
    playButton_->lampGlyph = true;
    playButton_->onClick = [this] { togglePlay(); };
    stopButton_->setTitle("Stop");
    stopButton_->setTooltip("Stop the clip");
    stopButton_->setHelp("Stop", "Stops the clip, and the playhead goes back to where it started; pressed again, to the clip's start.");
    stopButton_->onClick = [this] { stopPlay(); };
    clips_->headerRight = {fullButton_, stopButton_, playButton_};

    // Full screen only: the clip's tempo and length, Sync (inside a host) and copying.
    tempo_ = &parts_.add<ClipNumber>(*clips_, ctx, *this, ClipNumber::Field::Tempo);
    tempo_->large = true;
    bars_ = &parts_.add<ClipNumber>(*clips_, ctx, *this, ClipNumber::Field::Bars);
    bars_->large = true;
    sync_ = &play(parts_.add<Toggle>(*clips_, ctx, "clip.sync", "Sync"));
    copyHostButton_ = &parts_.add<Button>(*clips_, "Copy to DAW", Glyph::Export);
    copyClipButton_ = &parts_.add<Button>(*clips_, "Copy clip", Glyph::Copy);
    pasteClipButton_ = &parts_.add<Button>(*clips_, "Paste clip", Glyph::Paste);
    copyNotesButton_ = &parts_.add<Button>(*clips_, "Copy notes", Glyph::Copy);
    pasteNotesButton_ = &parts_.add<Button>(*clips_, "Paste notes", Glyph::Paste);
    for (Button* b : {copyHostButton_, copyClipButton_, pasteClipButton_, copyNotesButton_, pasteNotesButton_})
        b->textSize = kTextSmall + 0.5f;
    copyNotesButton_->setHelp("Copy notes", "Copies the selected notes, or all of them when none is selected (Ctrl+C; Ctrl+X cuts them).");
    pasteNotesButton_->setHelp("Paste notes", "Pastes the notes copied last at the playhead, the yellow line (Ctrl+V): Zederia's, or those of FL Studio's piano roll "
                                               "after Ctrl+C there. Ctrl+B duplicates the selection.");
    copyNotesButton_->onClick = [this] {
        juce::String message;
        copyNotes(message);
        if (ctx_.notify)
            ctx_.notify(message);
    };
    pasteNotesButton_->onClick = [this] { pasteAtPlayhead(); };
    copyHostButton_->setHelp("Copy to DAW", "In FL Studio, adds the clip to this channel's piano roll, opening it. Elsewhere, copies it as a MIDI "
                                            "file to paste into a host or a folder.");
    copyClipButton_->setHelp("Copy clip", "Copies this slot's clip: Paste beside it puts it in another slot or Zederia, and Ctrl+V pastes it into FL "
                                          "Studio's piano roll.");
    pasteClipButton_->setHelp("Paste clip", "Replaces this slot's clip with the one copied, or with the notes of FL Studio's piano roll after Ctrl+C there.");
    copyHostButton_->onClick = [this] {
        juce::String message;
        copyClipForHost(message);
        if (ctx_.notify)
            ctx_.notify(message);
    };
    copyClipButton_->onClick = [this] {
        juce::String message;
        copyClip(message);
        if (ctx_.notify)
            ctx_.notify(message);
    };
    pasteClipButton_->onClick = [this] {
        juce::String message;
        pasteClip(message);
        if (ctx_.notify && message.isNotEmpty())
            ctx_.notify(message);
    };
    // Under a group's name a button says only what it does; its own name stays whole for screen readers.
    for (Button* b : {copyClipButton_, copyNotesButton_})
        b->setText("Copy");
    for (Button* b : {pasteClipButton_, pasteNotesButton_})
        b->setText("Paste");
    copyClipButton_->setTitle("Copy clip");
    pasteClipButton_->setTitle("Paste clip");
    copyNotesButton_->setTitle("Copy notes");
    pasteNotesButton_->setTitle("Paste notes");
    fullOnly_ = {tempo_, bars_, sync_, copyClipButton_, pasteClipButton_, copyNotesButton_, pasteNotesButton_, snapButton_};
    for (auto* c : fullOnly_)
        c->setVisible(false);
    // On the page: what brings a clip in and out in pairs, then the switches.
    clipItems_ = {{&import, 132, 24}, {&exportButton, 132, 24}, {copyHostButton_, 132, 24}, {&drag, 132, 24}, {&quantize, 132, 24}, {&clearClip, 132, 24},
                  {loop_, 74, 22, true}, {midiOut_, 92, 22}, {midiThru_, 92, 22}};
    for (Button* b : {playButton_, stopButton_}) {
        b->glyphSize = 11.0f;
        b->setSize(28, 20);
    }
    fullButton_->setSize(104, 20);

    roll_ = std::make_unique<PianoRoll>(ctx, *this);
    clips_->addAndMakeVisible(*roll_);
    roll_->onGrid = [this] { snapButton_->setText(roll_->grid > 0.0 ? "Snap " + snapName(roll_->grid) : juce::String("Snap off")); };
    auto ticker = std::make_unique<Ticker>([this] {
        const int slot = clipSlot(), generation = ctx_.processor.stateGeneration();
        if (slot != seenSlot_ || generation != seenGeneration_) {
            seenSlot_ = slot;
            seenGeneration_ = generation;
            clipInfo_->setText(clipLine());
            std::bitset<8> filled;
            ctx_.processor.readDocument([&](const zed::Patch& p) {
                for (std::size_t i = 0; i < p.clips.size() && i < filled.size(); ++i)
                    filled.set(i, !p.clips[i].empty());
            });
            if (std::exchange(filled_, filled) != filled)
                clipTabs_->repaint();
        }
        // Play shows Pause while the clip plays.
        auto& engine = ctx_.processor.engine();
        const int state = engine.clipPlaying() ? 1 : 0;
        if (state != seenPlay_) {
            seenPlay_ = state;
            playButton_->glyph = state == 1 ? Glyph::Pause : Glyph::Play;
            playButton_->setTitle(state == 1 ? "Pause" : "Play");
            playButton_->setToggled(state == 1);
            playButton_->repaint();
            clipTabs_->repaint(); // its mark lights
        }
        return false;
    });
    ticker->setBounds(0, 0, 1, 1);
    addAndMakeVisible(*ticker);
    ticker_ = std::move(ticker);
}

PlayPage::~PlayPage() = default;

int PlayPage::clipSlot() const {
    static const int slot = idx("clip.slot");
    return juce::jlimit(0, 7, static_cast<int>(ctx_.processor.plainValue(slot)) - 1);
}
int PlayPage::patternSlot() const {
    static const int pattern = idx("arp.pattern");
    return juce::jlimit(0, 11, static_cast<int>(ctx_.processor.plainValue(pattern)) - 1);
}

const zed::Clip& PlayPage::clip() const {
    const int slot = clipSlot();
    const int generation = ctx_.processor.stateGeneration(); // read before the clip: a change between the two reads it again
    if (slot != cacheSlot_ || generation != cacheGeneration_) {
        cacheSlot_ = slot;
        cacheGeneration_ = generation;
        clipCache_ = ctx_.processor.clip(slot);
    }
    return clipCache_;
}

// The clip in a line: its name, how long it is, its key and its notes.
juce::String PlayPage::clipLine() const {
    const auto& c = clip();
    if (c.empty())
        return c.markers.empty() ? juce::String("This slot is empty.")
                                 : "No notes, " + juce::String(static_cast<int>(c.markers.size())) + (c.markers.size() == 1 ? " marker" : " markers");
    juce::StringArray parts(c.name.empty() ? "Clip " + juce::String(clipSlot() + 1) : str(c.name));
    parts.add(numberText(c.bars) + (c.bars == 1.0 ? " bar" : " bars"));
    if (!c.key.empty())
        parts.add(str(c.key));
    parts.add(juce::String(static_cast<int>(c.notes.size())) + (c.notes.size() == 1 ? " note" : " notes"));
    return parts.joinIntoString(", ");
}

// As FL Studio's Space: Play starts from the playhead marker, and pressed while the clip plays it stops
// it, the marker staying where playing began.
void PlayPage::togglePlay() {
    auto& engine = ctx_.processor.engine();
    if (engine.clipPlaying()) {
        engine.stopClip();
    } else if (ctx_.processor.hostPlaying()) { // one transport at a time: the host's plays on
        if (ctx_.notify)
            ctx_.notify(juce::String(juce::PluginHostType().isFruityLoops() ? "FL Studio" : "The host") +
                        " is playing: stop it first, then play the clip.");
    } else {
        engine.playClip(roll_->startBeat());
    }
}

// Stop goes back to the marker; pressed again, with nothing playing, it puts the marker at the start.
void PlayPage::stopPlay() {
    auto& engine = ctx_.processor.engine();
    if (engine.clipPlaying() || engine.clipPaused())
        engine.stopClip();
    else
        roll_->setStartBeat(0.0);
}

double PlayPage::playhead() const { return roll_->startBeat(); }
void PlayPage::setPlayhead(double beat) { roll_->setStartBeat(beat); }

juce::String PlayPage::pointerText() const {
    const auto r = roll_->readout();
    return r.top + " " + r.bottom;
}

bool PlayPage::copyNotes(juce::String& message, bool cut) {
    const int count = roll_->copyNotes(cut);
    message = count > 0 ? roll_->said(count, cut ? "Cut" : "Copied") + " Paste (Ctrl+V) puts them at the playhead." : roll_->said(0, "Copied");
    return count > 0;
}

bool PlayPage::pasteNotes(juce::String& message) {
    using Latest = NoteClipboard::Latest;
    switch (noteClipboard().latest()) {
    case Latest::HostCut: message = kCutInHost; return false;
    case Latest::HostRoll: return fetchHostNotes([](PlayPage& page) { page.pasteAtPlayhead(); }, message);
    case Latest::System: {
        const auto notes = clipboardMidiNotes().notes;
        if (notes.empty()) {
            message = "The clipboard's MIDI data has no notes.";
            return false;
        }
        const int count = roll_->pasteNotes(notes);
        message = count > 0 ? roll_->said(count, "Pasted") : juce::String("The clip has no room for these notes.");
        return count > 0;
    }
    case Latest::Notes:
    case Latest::Nothing: break;
    }
    const int count = roll_->pasteNotes(noteClipboard().notes);
    message = roll_->said(count, "Pasted");
    return count > 0;
}

bool PlayPage::pasteAtPlayhead() {
    juce::String message;
    const bool pasted = pasteNotes(message);
    if (ctx_.notify)
        ctx_.notify(message);
    return pasted;
}

bool PlayPage::pasteClip(juce::String& message) {
    using Latest = NoteClipboard::Latest;
    const auto latest = noteClipboard().latest();
    if (latest == Latest::HostCut) {
        message = kCutInHost;
        return false;
    }
    if (latest == Latest::HostRoll)
        return fetchHostNotes(
            [](PlayPage& page) {
                juce::String said;
                page.pasteClip(said);
                if (page.ctx_.notify && said.isNotEmpty())
                    page.ctx_.notify(said);
            },
            message);
    const int slot = clipSlot();
    const juce::String number(slot + 1);
    juce::String error;
    if (ctx_.session.pasteModule("clip" + number, error)) {
        roll_->selected.clear();
        return true;
    }
    if (!midiWaiting()) {
        message = error.isNotEmpty() ? error : juce::String("Copy a clip first.");
        return false;
    }
    const auto midi = midiOnClipboard();
    std::string problem;
    const bool ok = ctx_.session.perform("Paste MIDI into clip " + number, [&] {
        problem = ctx_.processor.importClip(slot, midi);
        return problem.empty();
    });
    message = ok ? "Pasted " + juce::String(static_cast<int>(clip().notes.size())) + " notes as clip " + number + "." : str(problem);
    if (ok)
        roll_->selected.clear();
    roll_->repaint();
    return ok;
}

void PlayPage::hostCopied(char key, void* focus) {
    if (key != 'C' && key != 'X')
        return;
    if (void* roll = pianoroll::containing(focus)) {
        auto& board = noteClipboard();
        board.hostRoll = roll;
        board.hostCut = key == 'X';
        board.hostSequence = clipboardSequence();
    }
}

// FL Studio's notes, copied there with Ctrl+C, brought to the system clipboard, and then `paste`.
bool PlayPage::fetchHostNotes(std::function<void(PlayPage&)> paste, juce::String& message) {
    const auto arrived = [safe = juce::Component::SafePointer<PlayPage>(this), paste = std::move(paste)](bool copied) {
        if (safe == nullptr)
            return;
        if (copied)
            paste(*safe);
        else if (safe->ctx_.notify)
            safe->ctx_.notify(kHostNotesRefused);
    };
    if (!zui::fetchHostNotes(this, arrived)) {
        message = kHostRollClosed;
        return false;
    }
    message = "Taking the notes from FL Studio's piano roll.";
    return true;
}

bool PlayPage::rollKey(int keyCode, bool ctrl, bool shift, bool repeat) {
    if (!roll_->editKey(keyCode, ctrl, shift, false))
        return false;
    // A held key repeats: the arrows move the notes on and undo and redo step on (as a held Ctrl+Z
    // does in the Standalone), the others act once.
    const bool arrow = keyCode == juce::KeyPress::leftKey || keyCode == juce::KeyPress::rightKey || keyCode == juce::KeyPress::upKey ||
                       keyCode == juce::KeyPress::downKey;
    const bool undoing = ctrl && (keyCode == 'Z' || keyCode == 'z' || keyCode == 'Y' || keyCode == 'y');
    if (!repeat || arrow || undoing)
        juce::MessageManager::callAsync([safe = juce::Component::SafePointer<PlayPage>(this), keyCode, ctrl, shift] {
            if (safe != nullptr)
                safe->roll_->editKey(keyCode, ctrl, shift, true);
        });
    return true;
}

void PlayPage::setFullScreen(bool on) {
    if (on == full_)
        return;
    full_ = on;
    arp_->setVisible(!on);
    chords_->setVisible(!on);
    for (auto* c : fullOnly_)
        c->setVisible(on);
    sync_->setVisible(on && ctx_.processor.insideHost()); // without a host there is no tempo to follow
    fullButton_->setText(on ? "Exit full screen" : "Full screen");
    fullButton_->glyph = on ? Glyph::Collapse : Glyph::Expand;
    fullButton_->setSize(on ? 132 : 104, 20);
    clearButton_->setText(on ? "Clear" : "Clear clip");
    clearButton_->setTitle("Clear clip");
    for (Button* b : {playButton_, stopButton_}) {
        b->glyphSize = on ? 26.0f : 11.0f;
        b->setSize(28, 20);
    }
    if (on)
        clips_->headerRight = {fullButton_};
    else
        clips_->headerRight = {fullButton_, stopButton_, playButton_};
    roll_->setFull(on);
    if (ctx_.layoutChanged)
        ctx_.layoutChanged(); // the editor gives the page the dock's and the keyboard's room, or takes it back
    resized();
    clips_->resized();
    repaint();
}

bool PlayPage::exitFullScreen() {
    if (!full_)
        return false;
    setFullScreen(false);
    return true;
}

namespace {
// Full screen's controls: two rows, and controls as tall as both.
constexpr int kRow = 24, kRowsGap = 6, kBothRows = kRow * 2 + kRowsGap;
} // namespace

void PlayPage::layoutClips(juce::Rectangle<int> body) {
    if (!full_) {
        // The slots and what works on their clip in a column, the piano roll beside it from top to bottom.
        auto column = body.removeFromLeft(270);
        body.removeFromLeft(10);
        roll_->setBounds(body);
        clipTabs_->setBounds(column.removeFromTop(24));
        column.removeFromTop(3);
        clipInfo_->setBounds(column.removeFromTop(18));
        column.removeFromTop(9);
        flow(column, clipItems_, 24, 6);
        return;
    }
    // Full screen: a band of named groups, each two rows of controls under its name: which clip, playing
    // it, then what works on its notes, on the whole clip and with the host. The piano roll has the rest.
    auto& card = static_cast<LayoutCard&>(*clips_);
    const auto band = body.removeFromTop(LayoutCard::kGroupName + kBothRows);
    body.removeFromTop(9);
    roll_->setBounds(body);
    int x = 0;
    juce::Rectangle<int> area;
    const auto group = [&](const char* name, int width) {
        area = {band.getX() + x, band.getY(), width, band.getHeight()};
        card.groups.push_back({name, area, x > 0});
        x += width + LayoutCard::kGroupGap;
        area.removeFromTop(LayoutCard::kGroupName);
    };
    // A control in the group: `left` px in, in the first row, the second or both.
    enum Row { First, Second, Both };
    const auto at = [&](juce::Component* c, int left, Row row, int width, int height = kRow) {
        const int top = row == Second ? kRow + kRowsGap : 0, room = row == Both ? kBothRows : kRow;
        c->setBounds(area.getX() + left, area.getY() + top + (room - height) / 2, width, height);
    };
    group("Slot", 264);
    at(clipTabs_, 0, First, 264);
    at(clipInfo_, 1, Second, 263);
    group("Play", 344);
    at(playButton_, 0, Both, 70, kBothRows);
    at(stopButton_, 74, Both, 50, kBothRows);
    at(loop_, 134, sync_->isVisible() ? First : Both, 62, 22);
    at(sync_, 134, Second, 62, 22);
    at(tempo_, 200, Both, 82, kBothRows);
    at(bars_, 286, Both, 58, kBothRows);
    group("Notes", 190);
    at(snapButton_, 0, First, 92);
    at(quantizeButton_, 98, First, 92);
    at(copyNotesButton_, 0, Second, 92);
    at(pasteNotesButton_, 98, Second, 92);
    group("Clip", 234);
    at(copyClipButton_, 0, First, 74);
    at(pasteClipButton_, 80, First, 74);
    at(clearButton_, 160, First, 74);
    at(importButton_, 0, Second, 114);
    at(exportButton_, 120, Second, 114);
    group("Host", 192);
    at(copyHostButton_, 0, First, 104);
    at(dragButton_, 0, Second, 104);
    at(midiOut_, 112, First, 80, 22);
    at(midiThru_, 112, Second, 80, 22);
}

juce::File PlayPage::clipFile() const {
    const auto& c = clip();
    const juce::String name = c.name.empty() ? "Zederia clip " + juce::String(clipSlot() + 1) : juce::File::createLegalFileName(str(c.name));
    const juce::File folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("Zederia clips");
    folder.createDirectory();
    return folder.getChildFile(name + ".mid");
}

bool PlayPage::putClipOnClipboard() {
    const int slot = clipSlot();
    auto midi = ctx_.processor.exportClip(slot, false); // a host takes the notes; the text beside them has the markers
    const juce::File file = clipFile();
    if (midi.empty() || !file.replaceWithData(midi.data(), midi.size()))
        return false;
    std::uint32_t sequence = 0;
    const bool copied = ctx_.session.copyModule("clip" + juce::String(slot + 1), [&](const juce::String& text) {
        sequence = copyClipToClipboard(text, midi, file);
        return sequence != 0;
    });
    if (!copied)
        return false;
    noteClipboard().hostRoll = nullptr; // this is the latest copy
    hostCopy_ = {sequence, std::move(midi), file, slot, static_cast<int>(clip().notes.size())};
    return true;
}

bool PlayPage::copyClip(juce::String& message) {
    const juce::String slot(clipSlot() + 1);
    if (clip().empty()) {
        message = "Clip " + slot + " is empty: there is nothing to copy.";
        return false;
    }
    if (!putClipOnClipboard()) {
        message = "Could not put the clip on the clipboard.";
        return false;
    }
    if (juce::PluginHostType().isFruityLoops())
        message = "Copied clip " + slot + ": press Ctrl+V in FL Studio's piano roll, or choose another slot and Paste under Clip.";
    else
        message = "Copied clip " + slot + ": choose another slot and Paste under Clip.";
    return true;
}

bool PlayPage::hostClipboardKey(char key, void* focus) {
    void* roll = pianoroll::containing(focus);
    if (roll == nullptr)
        return false;
    if (key != 'V') { // notes copied in FL's piano roll: its paste is theirs again
        hostCopy_.sequence = 0;
        return false;
    }
    if (hostCopy_.sequence == 0 || hostCopy_.sequence != clipboardSequence())
        return false; // nothing copied here, or the clipboard holds a later copy
    // Not inside the keyboard hook: from the message loop, as a click's work.
    juce::MessageManager::callAsync([safe = juce::Component::SafePointer<PlayPage>(this), roll] {
        if (safe != nullptr)
            safe->pasteInto(roll, 0);
    });
    return true;
}

void PlayPage::pasteInto(void* pianoRoll, int waitedMs) {
    // A drop comes with no keys held, as a mouse's does: the Ctrl of the Ctrl+V is let go first (a
    // moment; past that the drop comes anyway). One drop at a time.
    if (waitedMs < 1500 && (dropping_ || juce::ModifierKeys::getCurrentModifiersRealtime().isAnyModifierKeyDown())) {
        afterDelay(25, [safe = juce::Component::SafePointer<PlayPage>(this), pianoRoll, waitedMs] {
            if (safe != nullptr)
                safe->pasteInto(pianoRoll, waitedMs + 25);
        });
        return;
    }
    const juce::Component::SafePointer<PlayPage> safe(this);
    if (!dropCopy(pianoRoll, "FL Studio's piano roll") && safe != nullptr && ctx_.notify)
        ctx_.notify("FL Studio's piano roll did not take the clip: try again, or use Drag to host (FL then replaces the notes there).");
}

// The clip as it was copied (it may have changed since), added to the notes in FL Studio's piano roll
// (`where`, for the message that says so). Its file has an empty track beside the notes: FL asks how to
// import such a file, where one of a single track would replace the pattern's notes. Never while another
// drop is under way: FL runs its message loop as it takes one, and work waiting there must not drop again
// inside it.
bool PlayPage::dropCopy(void* pianoRoll, const juce::String& where) {
    const auto& copy = hostCopy_;
    const juce::File file = copy.file.getParentDirectory().getChildFile("FL Studio").getChildFile(copy.file.getFileName());
    const auto midi = zed::midi::withEmptyTrack(copy.midi);
    if (dropping_ || copy.midi.empty() || !file.getParentDirectory().createDirectory().wasOk() || !file.replaceWithData(midi.data(), midi.size()))
        return false;
    const juce::String clip = "clip " + juce::String(copy.slot + 1), notes = " (" + juce::String(copy.notes) + " notes)";
    const juce::Component::SafePointer<PlayPage> safe(this); // FL's import window may keep the call for as long as it is open
    dropping_ = true;
    const bool taken = pianoroll::addNotes(pianoRoll, file, [safe, clip, notes, where](pianoroll::Taken how) {
        if (safe == nullptr || safe->ctx_.notify == nullptr)
            return;
        safe->ctx_.notify(how == pianoroll::Taken::Added   ? "Added " + clip + " to " + where + notes + "."
                          : how == pianoroll::Taken::Asked ? "FL Studio asks how to import " + clip + ": switch on Blend with existing data to keep the notes that are there."
                                                           : "Put " + clip + " in " + where + notes + ". If notes there are gone, Ctrl+Z in FL Studio brings them back.");
    });
    if (safe != nullptr)
        safe->dropping_ = false;
    return taken;
}

bool PlayPage::copyClipForHost(juce::String& message) {
    const juce::String slot(clipSlot() + 1);
    if (clip().empty()) {
        message = "Clip " + slot + " is empty: there is nothing to copy.";
        return false;
    }
    if (!putClipOnClipboard()) {
        message = "Could not put the clip on the clipboard.";
        return false;
    }
    // FL Studio takes notes from elsewhere as a MIDI file dropped on its piano roll, and the clip goes
    // to the piano roll of Zederia's own channel: the click on Copy to DAW selected that channel (a
    // click in a plug-in's window does), and F7 shows the piano roll on the selected channel, opening
    // it or turning the open one to it. The clip is dropped there once FL shows it.
    auto* peer = getPeer();
    if (void* frame = pianoroll::pluginFrame(peer != nullptr ? peer->getNativeHandle() : nullptr)) {
        pianoroll::showSelectedChannel(frame);
        dropWhenShown("this channel's piano roll", 0);
        message = "Putting clip " + slot + " in this channel's piano roll.";
        return true;
    }
    // A piano roll open in this process without FL's frame around Zederia: the clip goes there.
    if (pianoroll::open() != nullptr) {
        dropWhenShown("FL Studio's piano roll", 0);
        message = "Putting clip " + slot + " in FL Studio's piano roll.";
        return true;
    }
    if (juce::PluginHostType().isFruityLoops())
        message = "Clip " + slot + " is on the clipboard: open FL Studio's piano roll (F7) and press Ctrl+V there.";
    else
        message = "Copied " + clipFile().getFileName() + ": paste it into your host or a folder (or use Drag to host).";
    return true;
}

// Copy to DAW in FL Studio, after F7: the clip copied (as it was then) dropped on the piano roll as soon
// as FL shows it, looking again for about a second; then the clipboard is the way left. Each look is a
// message of its own (afterDelay), and a drop under way makes the next look wait.
void PlayPage::dropWhenShown(const juce::String& where, int attempt) {
    afterDelay(attempt == 0 ? 60 : 80, [safe = juce::Component::SafePointer<PlayPage>(this), where, attempt] {
        if (safe == nullptr)
            return;
        auto& page = *safe;
        const juce::String slot(page.hostCopy_.slot + 1);
        if (!page.dropping_) {
            if (void* roll = pianoroll::open(); (roll != nullptr && page.dropCopy(roll, where)) || safe == nullptr)
                return; // dropCopy says how it went
        }
        if (attempt < 12) {
            page.dropWhenShown(where, attempt + 1);
            return;
        }
        if (page.ctx_.notify)
            page.ctx_.notify("FL Studio's piano roll did not open. Clip " + slot + " is on the clipboard: open this channel's piano roll and press Ctrl+V.");
    });
}

bool PlayPage::importClipFile(const juce::File& file, juce::String& error) {
    juce::MemoryBlock data;
    if (!file.loadFileAsData(data)) {
        error = "Could not read " + file.getFileName();
        return false;
    }
    const int slot = clipSlot();
    std::string problem;
    const bool ok = ctx_.session.perform("Import " + file.getFileName() + " into clip " + juce::String(slot + 1), [&] {
        problem = ctx_.processor.importClip(slot, std::span(static_cast<const std::uint8_t*>(data.getData()), data.getSize()));
        return problem.empty();
    });
    error = str(problem);
    roll_->repaint();
    return ok;
}

bool PlayPage::exportClipFile(const juce::File& file, bool markers) {
    const auto bytes = ctx_.processor.exportClip(clipSlot(), markers);
    return !bytes.empty() && file.replaceWithData(bytes.data(), bytes.size());
}

void PlayPage::paint(juce::Graphics&) {} // the chassis shows through

void PlayPage::resized() {
    auto area = getLocalBounds();
    if (full_) {
        clips_->setBounds(area);
        return;
    }
    constexpr int minClipHeight = 276; // includes the clip information row when the help strip is visible
    auto top = area.removeFromTop(juce::jmin(300, area.getHeight() - minClipHeight));
    chords_->setBounds(top.removeFromRight(440));
    arp_->setBounds(top);
    clips_->setBounds(area);
}

void PlayPage::saveState(nlohmann::json& state) const {
    state["clip_full_screen"] = full_;
    state["clip_rows"] = roll_->rowH;
    state["clip_lane"] = roll_->laneH;
    state["clip_snap"] = roll_->grid;
}

void PlayPage::loadState(const nlohmann::json& state) {
    try {
        roll_->rowH = state.value("clip_rows", roll_->rowH);
        roll_->laneH = state.value("clip_lane", roll_->laneH);
        roll_->setGrid(state.value("clip_snap", roll_->grid));
        setFullScreen(state.value("clip_full_screen", false));
    } catch (const std::exception&) { // a value of another kind: the defaults stay
    }
}

// For agents (AgentLink), in the clip's own terms: beats, keys as MIDI numbers.
void PlayPage::describeView(nlohmann::json& state) const {
    const auto rounded = [](double v) { return std::round(v * 1000.0) / 1000.0; };
    const auto now = roll_->shown();
    state["full_screen"] = full_;
    state["playhead"] = rounded(playhead());
    state["view"] = {{"from_beat", rounded(now.fromBeat)}, {"to_beat", rounded(now.toBeat)}, {"low_key", now.lowKey}, {"high_key", now.highKey},
                     {"row_height", rounded(static_cast<double>(now.rowHeight))}};
    state["selected_notes"] = roll_->selected;
    if (const auto* marker = roll_->selectedMarker())
        state["selected_marker"] = {{"beat", marker->beat}, {"text", marker->text}};
}

namespace {
bool scrollsOrZooms(const nlohmann::json& view) {
    return view.contains("from_beat") || view.contains("to_beat") || view.contains("low_key") || view.contains("high_key") || view.contains("row_height");
}
} // namespace

bool PlayPage::canShow(const nlohmann::json& view, std::string& error) {
    if (scrollsOrZooms(view) && !view.value("full_screen", true)) {
        error = "the small piano roll on the page always shows the whole clip: it scrolls and zooms in full screen only";
        return false;
    }
    if (view.contains("from_beat") && view.contains("to_beat") && !(view["to_beat"].get<double>() - view["from_beat"].get<double>() >= 0.25)) {
        error = "the view must be at least a sixteenth long: to_beat after from_beat";
        return false;
    }
    return true;
}

void PlayPage::showView(const nlohmann::json& view) {
    const auto has = [&view](const char* key) { return view.contains(key); };
    setFullScreen(view.value("full_screen", full_ || scrollsOrZooms(view)));
    // The slot chosen a moment ago and full screen's own first view come before the view asked for.
    roll_->followClip();
    roll_->repaint();
    if (has("row_height"))
        roll_->showRowHeight(view["row_height"].get<float>());
    if (has("low_key") && has("high_key")) {
        const int low = juce::jlimit(0, 127, view["low_key"].get<int>()), high = juce::jlimit(0, 127, view["high_key"].get<int>());
        roll_->showKeys(std::min(low, high), std::max(low, high));
    }
    if (has("from_beat") || has("to_beat")) {
        // One end alone moves the view there and keeps its zoom.
        const auto now = roll_->shown();
        const double from = view.value("from_beat", has("to_beat") ? view["to_beat"].get<double>() - (now.toBeat - now.fromBeat) : now.fromBeat);
        roll_->showBeats(from, view.value("to_beat", from + now.toBeat - now.fromBeat));
    }
    if (has("playhead"))
        roll_->movePlayhead(view["playhead"].get<double>(), true);
}

void PlayPage::mouseDrag(const juce::MouseEvent& e) {
    if (e.eventComponent != dragButton_ || e.getDistanceFromDragStart() < 6 || draggingOut_)
        return;
    draggingOut_ = true;
    const juce::File file = clipFile();
    if (exportClipFile(file, false)) // the notes, as Copy to DAW
        juce::DragAndDropContainer::performExternalDragDropOfFiles({file.getFullPathName()}, false, this, [this] { draggingOut_ = false; });
    else
        draggingOut_ = false;
}

bool PlayPage::isInterestedInFileDrag(const juce::StringArray& files) {
    for (const auto& f : files)
        if (f.endsWithIgnoreCase(".mid") || f.endsWithIgnoreCase(".midi"))
            return true;
    return false;
}

void PlayPage::filesDropped(const juce::StringArray& files, int, int) {
    for (const auto& f : files)
        if (f.endsWithIgnoreCase(".mid") || f.endsWithIgnoreCase(".midi")) {
            juce::String error;
            if (!importClipFile(juce::File(f), error) && ctx_.notify)
                ctx_.notify(error);
            return;
        }
}

void PlayPage::structureChanged() {
    if (lane_ != nullptr)
        lane_->repaint();
    if (roll_ != nullptr)
        roll_->repaint();
    if (chordEditor_ != nullptr)
        chordEditor_->repaint();
}

void PlayPage::applySimpleView() { resized(); }

bool PlayPage::reveal(const juce::String&) { return true; }

juce::Component& PlayPage::pianoRoll() { return *roll_; }
juce::PopupMenu PlayPage::markerMenu(juce::Point<float> inPianoRoll) { return roll_->markerMenu(inPianoRoll); }
juce::Component& PlayPage::stepLane() { return *lane_; }
juce::Component& PlayPage::clipCard() { return *clips_; }

} // namespace zui

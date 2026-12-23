#include "Shell.h"

#include "Brand.h"

#include "Audit.h"
#include "../AgentLink.h"

#include "zederia/Version.h"

namespace zui {

// --- TopBar ------------------------------------------------------------------------------------------

OutputPanel::OutputPanel(Context& ctx) : scope(ctx), meter(ctx) {
    setTitle("Output");
    meter.vertical = true;
    master = std::make_unique<Knob>(ctx, "global.master", "Master");
    master->valueSize = kPrimaryValueText;
    master->labelRow = 13.0f;
    master->trackInset = 2.0f;
    addAndMakeVisible(scope);
    addAndMakeVisible(meter);
    addAndMakeVisible(*master);
}

void OutputPanel::resized() {
    auto area = getLocalBounds().reduced(4, 0);
    master->setBounds(area.removeFromRight(62));
    area.removeFromRight(3);
    meter.setBounds(area.removeFromRight(15).reduced(0, 5));
    area.removeFromRight(7);
    scope.setBounds(area.reduced(0, 3));
}

Nameplate::Nameplate(Context& ctx) : ctx_(ctx), polyParam_(zed::Registry::get().indexOf("global.polyphony")),
                                      modeParam_(zed::Registry::get().indexOf("global.mode")) {
    setTitle("Zederia voices");
    setHelp("Voice allocation", "Sounding voices, including releases, and the current voice limit.");
    tick();
}

bool Nameplate::tick() {
    const int active = ctx_.processor.activeVoices();
    const int limit = ctx_.processor.plainValue(modeParam_) < 0.5 ? juce::roundToInt(ctx_.processor.plainValue(polyParam_)) : 1;
    if (active == active_ && limit == polyphony_)
        return false;
    active_ = active;
    polyphony_ = limit;
    return true;
}

void Nameplate::draw(juce::Graphics& g) {
    const auto bounds = getLocalBounds();
    const auto& t = theme();
    plate_.draw(g, *this, bounds, 0, true, [&](juce::Graphics& pg) {
        drawPanel(pg, bounds.toFloat(), t.bg);
        // The wordmark: the Z mark (plugin/brand/zederia-mark.svg), then six engraved letters drawn
        // as strokes. The mark is fitted to the inked capitals (brand::markBesideLetters) and the
        // whole word is centred on the plate.
        const brand::Wordmark word = brand::wordmark();
        const juce::Path letters = word.letters(), mark = brand::mark();
        const juce::PathStrokeType stroke = brand::wordmarkStroke();
        juce::Path inkedLetters;
        stroke.createStrokedPath(inkedLetters, letters);
        const auto fit = brand::markBesideLetters(word);
        const float wordLeft = mark.getBoundsTransformed(fit).getX(), wordRight = inkedLetters.getBounds().getRight();
        const auto place = juce::AffineTransform::translation(bounds.getCentreX() - (wordLeft + wordRight) * 0.5f, 16.0f);
        pg.setColour(t.lamp);
        pg.fillPath(mark, fit.followedBy(place));
        pg.setColour(t.text);
        pg.strokePath(letters, stroke, place);
    });
    auto readout = bounds.toFloat().reduced(14.0f, 0.0f).removeFromBottom(27.0f).withHeight(17.0f);
    drawText(g, "VOICES", readout.removeFromLeft(42.0f), kTextSmall, t.textDim, juce::Justification::centredLeft, true);
    const auto count = readout.removeFromRight(40.0f);
    drawText(g, juce::String(active_) + " / " + juce::String(polyphony_), count, kTextSmall, t.text, juce::Justification::centredRight);
    const int lit = (active_ * 8 + polyphony_ - 1) / std::max(1, polyphony_);
    for (int i = 0; i < 8; ++i) {
        g.setColour(i < lit ? t.lamp : t.line);
        g.fillRect(readout.getX() + i * 4.0f, readout.getCentreY() - 2.0f, 2.5f, 4.0f);
    }
}

TopBar::TopBar(Context& ctx) : ctx_(ctx) {
    setTitle("Top bar");
    menu.setTitle("Menu");
    menu.setHelp("Menu", "Init, open and save presets, MIDI learn and controller maps, programs, preferences, theme and size.");
    menu.setTooltip("Menu");
    prev.setTitle("Previous preset");
    prev.setTooltip("Previous preset");
    next.setTitle("Next preset");
    next.setTooltip("Next preset");
    presetName.setHelp("Preset", "The sound's name; click to open the library. A dot marks changes since it was loaded or saved.");
    save.setHelp("Save", "Save the sound as a preset (Ctrl+S).");
    history.setTitle("History");
    history.setTooltip("History: every change, by name");
    history.setHelp("History", "The list of changes; click one to go back to it. Ctrl+Z undoes, Ctrl+Shift+Z redoes.");
    abA.setHelp("Compare A", "Two versions of the sound to compare. Click the other letter to switch (Ctrl+B).");
    abB.setHelp("Compare B", "Two versions of the sound to compare. Click the other letter to switch (Ctrl+B).");
    abCopy.setHelp("Copy to other side", "Copy this side to the other side of the compare.");
    abA.toggleRole = abB.toggleRole = true;
    quality = std::make_unique<ChoiceBox>(ctx, "global.quality", "Quality");
    quality->labelAbove = false;
    quality->showLabel = false;
    quality->setHelp("Quality", "Oversampling while playing: Draft costs least, Ultra the most. Offline renders use the offline quality (preferences).");
    fxOff = std::make_unique<Toggle>(ctx, "global.fx_off", "FX off");
    cpuText.setTitle("CPU");
    agent.setTitle("Agent link");
    for (juce::Component* c : std::initializer_list<juce::Component*>{&menu, &prev, &next, &presetName, &save, &history, &abA, &abB,
                                                                       &abCopy, quality.get(), &cpuText, fxOff.get(), &agent})
        addAndMakeVisible(c);
    addChildComponent(update);
    for (Button* b : {&menu, &prev, &next, &history})
        b->ghost = true;
    presetName.ghost = true;
    presetName.textSize = kTextLarge;
    presetName.boldText = true;
    abA.onClick = [this] {
        if (ctx_.session.abSide() != 0)
            ctx_.session.switchAB();
    };
    abB.onClick = [this] {
        if (ctx_.session.abSide() != 1)
            ctx_.session.switchAB();
    };
    abCopy.onClick = [this] {
        ctx_.session.copyToOtherSide();
        if (ctx_.notify)
            ctx_.notify(ctx_.session.abSide() == 0 ? "A copied to B" : "B copied to A");
    };
    history.onClick = [this] { if (onHistory) onHistory(); };
    menu.onClick = [this] { if (onMenu) onMenu(); };
    update.onClick = [this] { if (onUpdate) onUpdate(); };
    save.onClick = [this] { if (onSavePreset) onSavePreset(); };
    presetName.onClick = [this] { if (onPresetBrowse) onPresetBrowse(); };
    prev.onClick = [this] { if (onStepPreset) onStepPreset(-1); };
    next.onClick = [this] { if (onStepPreset) onStepPreset(1); };
    showUpdate();
    refresh();
}

void TopBar::setUpdateOpen(bool open) {
    updateOpen_ = open;
    showUpdate();
}

// As quiet as the icons beside it until there is a newer version; then lit for as long as it is known.
void TopBar::showUpdate() {
    const auto* updater = ctx_.processor.updater();
    const juce::String offered = updater != nullptr ? updater->offered() : juce::String();
    const bool newer = offered.isNotEmpty();
    update.setToggled(newer || updateOpen_);
    if (offered == offered_ && update.isVisible() == (updater != nullptr))
        return;
    offered_ = offered;
    update.glyph = newer ? Glyph::Update : Glyph::Refresh;
    update.glyphSize = newer ? 14.0f : 16.0f; // the circle looks smaller than it is
    update.lampGlyph = newer;
    update.ghost = !newer;
    update.setTitle(newer ? "Update" : "Check for updates");
    if (newer)
        update.setHelp("Update", "A newer version of Zederia: what is new in it, and its installer.");
    else
        update.setHelp("Check for updates", "Asks GitHub now whether there is a newer version of Zederia.");
    update.setTooltip(newer ? "Zederia " + offered + " is available" : juce::String("Check for updates")); // after setHelp(), which sets one too
    update.setVisible(updater != nullptr);
    resized(); // the preset window makes room for it
    repaint();
}

void TopBar::refresh() {
    const juce::String name = ctx_.session.presetName() + (ctx_.session.modified() ? juce::String::fromUTF8(" \xe2\x80\xa2") : juce::String());
    presetName.setText(name);
    presetName.setTitle("Preset " + ctx_.session.presetName());
    abA.setToggled(ctx_.session.abSide() == 0);
    abB.setToggled(ctx_.session.abSide() == 1);
    abCopy.setText(ctx_.session.abSide() == 0 ? "A>B" : "B>A");
    abCopy.setTitle(ctx_.session.abSide() == 0 ? "Copy A to B" : "Copy B to A");
    agent.setText(ctx_.processor.agentLink().enabled() ? "Agent on" : "Agent off");
    repaint();
}

// The CPU readout changes at most twice a second, and only when the number it shows changes: a
// figure that changes every frame cannot be read.
bool TopBar::tick() {
    showUpdate();
    // The indicator follows the instance's Agent Link (plan 4.8: the top bar shows when it is on).
    const juce::String agentText = ctx_.processor.agentLink().enabled() ? "Agent on" : "Agent off";
    if (agentText != agent.text()) {
        agent.setText(agentText);
        agent.setTooltip(agentText == "Agent on" ? "Agent Link is on: AI agents on this computer can edit this instance (AGENT page)"
                                                 : "Agent Link is off (AGENT page)");
        return true;
    }
    const double now = juce::Time::getMillisecondCounterHiRes();
    if (now - cpuShownAt_ < 500.0)
        return false;
    const float cpu = ctx_.processor.cpuAverage();
    const juce::String text = "CPU " + juce::String(cpu, 1) + " %";
    if (text == cpuText.text())
        return false;
    cpuShownAt_ = now;
    const float peak = ctx_.processor.cpuPeak();
    cpuText.setText(text);
    cpuText.setTooltip("Audio callback time against real time: " + juce::String(cpu, 1) + " % average, " + juce::String(peak, 1) + " % peak");
    return true;
}

void TopBar::resized() {
    auto area = getLocalBounds().reduced(6, 5);
    menu.setBounds(area.removeFromLeft(28));
    area.removeFromLeft(5);
    if (update.isVisible()) {
        update.setBounds(area.removeFromLeft(28));
        area.removeFromLeft(7);
    }
    agent.setBounds(area.removeFromRight(57));
    area.removeFromRight(6);
    fxOff->setBounds(area.removeFromRight(68));
    area.removeFromRight(4);
    cpuText.setBounds(area.removeFromRight(76));
    area.removeFromRight(4);
    quality->setBounds(area.removeFromRight(82));
    area.removeFromRight(12);
    abCopy.setBounds(area.removeFromRight(40));
    area.removeFromRight(2);
    abB.setBounds(area.removeFromRight(27));
    abA.setBounds(area.removeFromRight(27));
    area.removeFromRight(8);
    history.setBounds(area.removeFromRight(26));
    save.setBounds(area.removeFromRight(60));
    area.removeFromRight(5);
    prev.setBounds(area.removeFromLeft(25));
    next.setBounds(area.removeFromRight(25));
    presetName.setBounds(area);
}

void TopBar::paint(juce::Graphics&) {} // the editor's cached header draws the plate and the preset window behind

juce::Rectangle<int> TopBar::presetWindow() const {
    return juce::Rectangle<int>(prev.getX() - 2, presetName.getY() - 1, next.getRight() - prev.getX() + 4, presetName.getHeight() + 2);
}

// --- MacroStrip --------------------------------------------------------------------------------------

MacroStrip::MacroStrip(Context& ctx) : ctx_(ctx) {
    setTitle("Macros");
    for (int m = 0; m < zed::kNumMacros; ++m) {
        auto knob = std::make_unique<Knob>(ctx, zed::Registry::get().macroValue(m), "");
        knob->small = true;
        knob->showValue = false;
        knob->showLabel = false;
        knob->labelledBy = "Macro " + juce::String(m + 1);
        knob->family = Family::Modulators;
        auto chip = std::make_unique<DragChip>(ctx, "macro" + juce::String(m + 1));
        auto name = std::make_unique<Button>("Macro " + juce::String(m + 1));
        name->ghost = true;
        name->textSize = kTextSmall;
        name->setHelp("Macro name", "Click to rename the macro.");
        name->onClick = [this, m] {
            auto editor = std::make_shared<juce::AlertWindow>("Rename macro", "A name for macro " + juce::String(m + 1), juce::MessageBoxIconType::NoIcon);
            const auto names = ctx_.processor.macroNames();
            editor->addTextEditor("name", str(names[static_cast<std::size_t>(m)]).isEmpty() ? "Macro " + juce::String(m + 1) : str(names[static_cast<std::size_t>(m)]));
            editor->addButton("Rename", 1, juce::KeyPress(juce::KeyPress::returnKey));
            editor->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
            editor->enterModalState(true, juce::ModalCallbackFunction::create([this, editor, m](int result) {
                if (result != 1)
                    return;
                const std::string text = editor->getTextEditorContents("name").substring(0, 32).toStdString();
                ctx_.session.edit("Rename macro " + juce::String(m + 1), [&](zed::Patch& p) {
                    p.macroNames[static_cast<std::size_t>(m)] = text;
                    return true;
                });
                refreshNames();
            }), false);
        };
        auto bipolar = std::make_unique<Segmented>(ctx, zed::Registry::get().macroBipolar(m), "Bipolar");
        bipolar->names = {"+", "+/-"};
        bipolar->showLabel = false;
        bipolar->labelledBy = "Macro " + juce::String(m + 1);
        bipolar->family = Family::Modulators;
        bipolar->setHelp("Macro range", "0 to 1, or -1 to 1 around the middle.");
        addAndMakeVisible(*bipolar);
        polarity.push_back(std::move(bipolar));
        addAndMakeVisible(*knob);
        addAndMakeVisible(*chip);
        addAndMakeVisible(*name);
        knobs.push_back(std::move(knob));
        chips.push_back(std::move(chip));
        names.push_back(std::move(name));
    }
    refreshNames();
}

void MacroStrip::refreshNames() {
    const auto list = ctx_.processor.macroNames();
    for (int m = 0; m < zed::kNumMacros; ++m) {
        const juce::String n = str(list[static_cast<std::size_t>(m)]);
        const juce::String shown = n.isEmpty() ? "Macro " + juce::String(m + 1) : n;
        names[static_cast<std::size_t>(m)]->setText(shown);
        names[static_cast<std::size_t>(m)]->setTitle("Rename " + shown);
        knobs[static_cast<std::size_t>(m)]->setTitle(shown);
        chips[static_cast<std::size_t>(m)]->text = shown;
        chips[static_cast<std::size_t>(m)]->setTitle(shown + " modulation source");
    }
    repaint();
}

void MacroStrip::resized() {
    auto area = getLocalBounds().reduced(8, 4);
    const int each = area.getWidth() / zed::kNumMacros;
    for (int m = 0; m < zed::kNumMacros; ++m) {
        auto cell = area.removeFromLeft(each).reduced(4, 0);
        knobs[static_cast<std::size_t>(m)]->setBounds(cell.removeFromLeft(36).withSizeKeepingCentre(36, 42));
        cell.removeFromLeft(4);
        auto top = cell.removeFromTop(20);
        polarity[static_cast<std::size_t>(m)]->setBounds(top.removeFromRight(40));
        top.removeFromRight(2);
        names[static_cast<std::size_t>(m)]->setBounds(top);
        cell.removeFromTop(2);
        chips[static_cast<std::size_t>(m)]->setBounds(cell.removeFromTop(18));
    }
}

void MacroStrip::paint(juce::Graphics& g) {
    const Theme& t = theme();
    g.setColour(t.panel);
    g.fillRect(getLocalBounds());
    g.setColour(t.line);
    g.fillRect(getLocalBounds().removeFromTop(1));
}

// --- HelpStrip ---------------------------------------------------------------------------------------

HelpStrip::HelpStrip() {
    setTitle("Help");
    setInterceptsMouseClicks(false, false);
}

void HelpStrip::show(const juce::String& title, const juce::String& text, const juce::String& value) {
    if (pinned || (title == title_ && text == text_ && value == value_))
        return;
    title_ = title;
    text_ = text;
    value_ = value;
    repaint();
}

void HelpStrip::message(const juce::String& text) {
    message_ = text;
    messageUntil_ = juce::Time::getMillisecondCounterHiRes() + 4000.0;
    if (messageOnly) { // the strip is hidden: it shows over the bottom edge while the message lasts
        setVisible(true);
        toFront(false);
    }
    repaint();
}

bool HelpStrip::tick() {
    if (message_.isNotEmpty() && juce::Time::getMillisecondCounterHiRes() > messageUntil_) {
        message_.clear();
        if (messageOnly)
            setVisible(false);
        repaint();
        return true;
    }
    return false;
}

void HelpStrip::paint(juce::Graphics& g) {
    const Theme& t = theme();
    g.setColour(t.sunken);
    g.fillRect(getLocalBounds());
    auto area = getLocalBounds().toFloat().reduced(10.0f, 0.0f);
    if (message_.isNotEmpty()) {
        drawText(g, message_, area, kTextSmall + 0.5f, t.focus);
        return;
    }
    const juce::String hint = pinned ? "Pinned (F1)" : "F1 pins this line";
    drawText(g, hint, area.removeFromRight(110.0f), kTextSmall, t.textDim, juce::Justification::centredRight);
    if (value_.isNotEmpty())
        drawText(g, value_, area.removeFromRight(120.0f), kTextSmall + 0.5f, t.text, juce::Justification::centredRight);
    if (title_.isNotEmpty()) {
        const float w = std::min(textWidth(title_, kTextSmall + 0.5f, true) + 12.0f, area.getWidth() * 0.35f);
        drawText(g, title_, area.removeFromLeft(w), kTextSmall + 0.5f, t.focus, juce::Justification::centredLeft, true);
    }
    const juce::String shown = text_.isNotEmpty() ? text_ : juce::String("Point at anything to read what it does. Ctrl+K finds any control, action or preset.");
    drawText(g, shown, area, fittingSize(shown, area.getWidth(), kTextSmall + 0.5f), t.textDim);
}

// --- HistoryPanel ------------------------------------------------------------------------------------

HistoryPanel::HistoryPanel(Context& ctx) : ctx_(ctx) {
    setTitle("History");
    markOverlay(*this);
    list.setModel(this);
    list.setRowHeight(24);
    list.setTitle("Undo history");
    addAndMakeVisible(list);
    close.setTitle("Close history");
    close.setTooltip("Close");
    close.ghost = true;
    close.setWantsKeyboardFocus(false); // Escape closes it; no focus outline when it opens
    close.onClick = [this] { if (onClose) onClose(); };
    addAndMakeVisible(close);
}

void HistoryPanel::refresh() {
    list.updateContent();
    list.selectRow(ctx_.session.history().current());
    list.scrollToEnsureRowIsOnscreen(ctx_.session.history().current());
    repaint();
}

int HistoryPanel::getNumRows() { return ctx_.session.history().size(); }

void HistoryPanel::paintListBoxItem(int row, juce::Graphics& g, int width, int height, bool) {
    const Theme& t = theme();
    const auto& h = ctx_.session.history();
    if (row < 0 || row >= h.size())
        return;
    const bool current = row == h.current();
    const bool future = row > h.current();
    if (current) {
        g.setColour(t.selection);
        g.fillRect(0, 0, width, height);
    }
    const juce::String origin = str(h.origin(row));
    const juce::String text = juce::String(row) + "  " + str(h.label(row)) + (origin.isNotEmpty() ? "  (" + origin + ")" : juce::String());
    drawText(g, text, juce::Rectangle<float>(8.0f, 0.0f, static_cast<float>(width) - 16.0f, static_cast<float>(height)),
             fittingSize(text, static_cast<float>(width) - 16.0f, kTextSmall + 0.5f), future ? t.textFaint : t.text);
}

void HistoryPanel::listBoxItemClicked(int row, const juce::MouseEvent&) {
    ctx_.session.jumpTo(row);
    refresh();
}

void HistoryPanel::returnKeyPressed(int row) {
    ctx_.session.jumpTo(row);
    refresh();
}

void HistoryPanel::resized() {
    auto area = getLocalBounds().reduced(8);
    auto top = area.removeFromTop(24);
    close.setBounds(top.removeFromRight(24));
    area.removeFromTop(4);
    list.setBounds(area);
}

void HistoryPanel::paint(juce::Graphics& g) {
    const Theme& t = theme();
    drawPanel(g, getLocalBounds().toFloat(), t.raised);
    g.setColour(t.lineStrong);
    g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(0.5f), t.radius, 1.0f);
    const auto& h = ctx_.session.history();
    drawText(g, "HISTORY  " + juce::String(h.size() - 1) + " changes" + (h.dropped() > 0 ? ", oldest dropped" : ""),
             getLocalBounds().reduced(10, 8).removeFromTop(24).toFloat(), kTextSmall + 0.5f, t.text, juce::Justification::centredLeft, true);
}

// --- UpdatePanel -------------------------------------------------------------------------------------

namespace {

using Step = Updater::Step;

constexpr int kUpdateHeading = 24, kUpdateLines = 3, kUpdateButtons = 28, kUpdateGap = 14;

int updateLineHeight() { return juce::roundToInt(std::ceil(font(kTextBody).getHeight())) + 2; }

// A text as lines that fit a width, broken at its spaces.
juce::StringArray linesOf(const juce::String& text, float width, float size) {
    juce::StringArray lines;
    for (const juce::String& word : juce::StringArray::fromTokens(text, " ", {})) {
        const juce::String longer = lines.isEmpty() ? word : lines[lines.size() - 1] + " " + word;
        if (!lines.isEmpty() && textWidth(longer, size) <= width)
            lines.set(lines.size() - 1, longer);
        else
            lines.add(word);
    }
    return lines;
}

juce::String megabytes(juce::int64 bytes) { return juce::String(static_cast<double>(bytes) / (1024.0 * 1024.0), 1); }

} // namespace

UpdatePanel::UpdatePanel(Context& ctx) : ctx_(ctx) {
    setTitle("Update");
    markOverlay(*this);
    close.setTitle("Close update");
    close.setTooltip("Close");
    close.ghost = true;
    close.setWantsKeyboardFocus(false); // Escape closes it; no focus outline when it opens
    close.onClick = [this] { if (onClose) onClose(); };
    news.setHelp("What's new", "Opens the release notes of the newest version on GitHub, in the browser.");
    news.onClick = [] { Updater::releaseNotes().launchInDefaultBrowser(); };
    action.setHelp("Update", "Downloads the installer from GitHub and checks it. It starts only when you say so.");
    action.onClick = [this] { act(); };
    for (Button* b : {&close, &news, &action})
        addAndMakeVisible(b);
    describe();
}

juce::Rectangle<int> UpdatePanel::neededSize() { return {380, 26 + kUpdateHeading + kUpdateLines * updateLineHeight() + kUpdateGap + kUpdateButtons}; }

void UpdatePanel::visibilityChanged() {
    if (onShown)
        onShown(isVisible());
}

void UpdatePanel::open() {
    if (auto* updater = ctx_.processor.updater(); updater != nullptr && updater->offered().isEmpty())
        updater->checkNow();
    tick(); // before it is seen
    setVisible(true);
}

bool UpdatePanel::tick() {
    const auto* updater = ctx_.processor.updater();
    if (updater == nullptr)
        return false;
    Updater::Status now = updater->status();
    const juce::String offered = updater->offered();
    if (offered.isNotEmpty() && (now.step == Step::UpToDate || now.step == Step::CheckFailed))
        now = {}; // found since then, by the daily check or by another copy of Zederia
    if (now == status_ && offered == offered_)
        return false;
    const bool ended = status_.step == Step::Downloading && (now.step == Step::Ready || now.step == Step::Failed);
    if (now.step != status_.step)
        changedAt_ = juce::Time::getMillisecondCounterHiRes();
    status_ = now;
    offered_ = offered;
    describe();
    if (ended && !isVisible() && ctx_.notify) // closed while it went on: say how it ended
        ctx_.notify(heading_ + " (the update icon in the top bar)");
    if (now.step == Step::Offer && offered.isEmpty() && isVisible() && onClose) // a check found the release withdrawn
        onClose();
    return true;
}

void UpdatePanel::describe() {
    const bool host = ctx_.processor.insideHost();
    const juce::String version = "Zederia " + (status_.version.isNotEmpty() ? status_.version : offered_);
    juce::String button;
    current_ = {};
    switch (status_.step) {
    case Step::Checking:
        heading_ = "Checking for updates";
        text_ = "Asking GitHub for the newest version...";
        button = "Try again";
        break;
    case Step::UpToDate:
        heading_ = "You're up to date";
        text_ = "No new updates found.";
        current_ = "Version " + juce::String(zed::kVersion);
        button = "Try again";
        break;
    case Step::CheckFailed:
        heading_ = "Could not check for updates";
        text_ = status_.problem;
        button = "Try again";
        break;
    case Step::Offer:
        heading_ = version + " is available";
        text_ = "You have " + juce::String(zed::kVersion) + ". The installer is downloaded and checked first, and starts when you say so.";
        button = "Update now";
        break;
    case Step::Downloading:
        heading_ = "Downloading " + version;
        text_ = status_.size > 0 ? megabytes(status_.done) + " of " + megabytes(status_.size) + " MB" : juce::String("Asking GitHub for the newest version...");
        button = "Cancel";
        break;
    case Step::Ready:
        heading_ = version + " is ready to install";
        text_ = status_.problem.isNotEmpty() ? status_.problem
                : host ? "Save your project first. When the installer is open, close your DAW, then go on in the installer."
                       : "Save your sound first. When the installer is open, close Zederia, then go on in the installer.";
        button = "Start installer";
        break;
    case Step::Starting:
        heading_ = "Starting the installer";
        text_ = "It is checked once more first.";
        button = "Start installer";
        break;
    case Step::Started: // also while Windows still asks, which only the installer hears of
        heading_ = "The installer is open";
        text_ = "Allow it when Windows asks, close " + juce::String(host ? "your DAW" : "Zederia") + ", then go on in the installer. " + version +
                " is there when you open it again.";
        button = "Start installer";
        break;
    case Step::Installed:
        heading_ = version + " is installed";
        text_ = "Close " + juce::String(host ? "your DAW" : "Zederia") + " and open it again to use it.";
        button = "Close";
        break;
    case Step::Failed:
        heading_ = "Zederia was not updated";
        text_ = status_.problem;
        button = "Try again";
        break;
    }
    setDescription(heading_ + ". " + text_ + " " + current_); // the text is drawn: this is how a screen reader gets it
    const bool busy = status_.step == Step::Checking || status_.step == Step::Starting || status_.step == Step::Started;
    action.accentStyle = !busy && status_.step != Step::Downloading && status_.step != Step::Installed;
    action.setText(button);
    if (busy && action.hasKeyboardFocus(false))
        news.grabKeyboardFocus(); // someone who came by keyboard stays in the popup
    action.setEnabledState(!busy);
    repaint();
}

void UpdatePanel::act() {
    auto* updater = ctx_.processor.updater();
    if (updater == nullptr)
        return;
    switch (status_.step) {
    case Step::Offer: updater->download(); break;
    case Step::Failed:
        if (offered_.isNotEmpty())
            updater->download();
        else
            updater->checkNow(); // the release was taken back meanwhile
        break;
    case Step::UpToDate:
    case Step::CheckFailed: updater->checkNow(); break;
    case Step::Downloading:
        if (juce::Time::getMillisecondCounterHiRes() - changedAt_ > 500.0) // not the second half of a double-click on Update now
            updater->cancelDownload();
        break;
    case Step::Ready: updater->startInstaller(getWindowHandle()); break;
    case Step::Installed:
        if (onClose)
            onClose();
        break;
    case Step::Checking:
    case Step::Starting:
    case Step::Started: break;
    }
}

void UpdatePanel::resized() {
    auto area = getLocalBounds().reduced(12, 10);
    close.setBounds(area.getRight() - 24, area.getY(), 24, 24);
    auto row = area.removeFromBottom(kUpdateButtons);
    news.setBounds(row.removeFromLeft(118));
    action.setBounds(row.removeFromRight(140));
}

void UpdatePanel::paint(juce::Graphics& g) {
    const Theme& t = theme();
    drawPanel(g, getLocalBounds().toFloat(), t.raised);
    g.setColour(t.lineStrong);
    g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(0.5f), t.radius, 1.0f);
    auto area = getLocalBounds().reduced(12, 10).withTrimmedBottom(kUpdateButtons + kUpdateGap).toFloat();
    drawText(g, heading_, area.removeFromTop(kUpdateHeading).withTrimmedRight(30.0f), kTextTitle, t.text, juce::Justification::centredLeft, true);
    area.removeFromTop(6.0f);
    const bool problem = status_.problem.isNotEmpty();
    for (const juce::String& line : linesOf(text_, area.getWidth(), kTextBody))
        drawText(g, line, area.removeFromTop(static_cast<float>(updateLineHeight())), kTextBody, problem ? t.warning : t.text);
    if (current_.isNotEmpty())
        drawText(g, current_, area.removeFromTop(static_cast<float>(updateLineHeight())), kTextBody, t.lamp);
    if (status_.step == Step::Downloading) {
        area.removeFromTop(6.0f);
        const auto bar = area.removeFromTop(10.0f);
        drawWell(g, bar);
        const double part = status_.size > 0 ? static_cast<double>(status_.done) / static_cast<double>(status_.size) : 0.0;
        g.setColour(t.control);
        g.fillRect(bar.reduced(2.0f).withWidth((bar.getWidth() - 4.0f) * static_cast<float>(part)));
    }
}

} // namespace zui

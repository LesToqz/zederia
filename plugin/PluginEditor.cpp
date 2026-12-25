#include "PluginEditor.h"

#include "ui/AgentPage.h"
#include "ui/Audit.h"
#include "ui/FxPage.h"
#include "ui/HostKeys.h"
#include "ui/KitPage.h"
#include "ui/LibraryPage.h"
#include "ui/ModPage.h"
#include "ui/PlayPage.h"
#include "ui/SynthPage.h"
#include "ui/TablePage.h"

#include "zederia/content/PresetIndex.h"
#include "zederia/patch/Modules.h"

#include <nlohmann/json.hpp>

using namespace zui;

namespace {

int idx(const char* id) { return zed::Registry::get().indexOf(id); }

} // namespace

// The scaled content: everything is laid out at 1320 x 940 and drawn through one transform.
class ZederiaEditor::Root final : public juce::Component {
public:
    explicit Root(ZederiaEditor& owner) : owner_(owner) {
        setName("root");
        setSize(kBaseWidth, kBaseHeight);
    }
    void paint(juce::Graphics& g) override { owner_.paintFrame(g); }
    void resized() override { owner_.applyLayout(); }

private:
    ZederiaEditor& owner_;
};

juce::StringArray ZederiaEditor::pageNames() { return {"SYNTH", "FX", "MOD", "TABLE", "PLAY", "LIBRARY", "AGENT"}; }

ZederiaEditor::ZederiaEditor(ZederiaProcessor& processor)
    : juce::AudioProcessorEditor(processor), processor_(processor), ctx_(processor), modMap_(ctx_) {
    Theme::setCurrent(ctx_.prefs.theme);
    setTextScale(static_cast<float>(ctx_.prefs.textSize) / 100.0f);
    lnf_.applyTheme();
    setLookAndFeel(&lnf_);
    setTitle("Zederia");
    setWantsKeyboardFocus(true); // the computer keys and the shortcuts arrive here (in the Standalone)
    // Inside a host a click leaves the keyboard with the host, so Space still runs its song or pattern
    // while presets and settings change here (ui/HostKeys.h).
    setMouseClickGrabsKeyboardFocus(!processor.insideHost());
    if (processor.insideHost()) { // Up and Down still switch presets there, and an Alt tap plays the clip
        presetKeys_ = std::make_unique<zui::PresetKeys>(*this, [this](int direction) { browsePreset(direction); });
        presetKeys_->setAltTap([this] { altTapped(); });
        presetKeys_->setHostClipboardKeys([this](char key, void* focus) { return hostClipboardKey(key, focus); });
        presetKeys_->setEditingKeys([this](int key, bool ctrl, bool shift, bool repeat) { return rollKey(key, ctrl, shift, repeat); });
        // One transport at a time: while Zederia's clip plays, Space stops it and the host's does not start.
        presetKeys_->setSpaceKey([this] {
            if (!processor_.engine().clipPlaying())
                return false;
            processor_.engine().stopClip();
            return true;
        });
    }
    root_ = std::make_unique<Root>(*this);
    addAndMakeVisible(*root_);

    topBar_ = std::make_unique<TopBar>(ctx_);
    output_ = std::make_unique<OutputPanel>(ctx_);
    nameplate_ = std::make_unique<Nameplate>(ctx_);
    monitor_ = std::make_unique<OutputMonitor>(ctx_, output_->scope);
    output_->scope.onClick = [this] { toggleOutputMonitor(); };
    monitor_->close.onClick = [this] { toggleOutputMonitor(); };
    tabs_ = std::make_unique<TabStrip>(pageNames());
    tabs_->large = true;
    tabs_->setTitle("Pages");
    tabs_->onChange = [this](int page) { showPage(page); };
    dock_ = std::make_unique<ModDock>(ctx_);
    keys_ = std::make_unique<KeyboardLayer>(ctx_);
    help_ = std::make_unique<HelpStrip>();
    markOverlay(*help_); // while hidden in the preferences it shows its messages over the keyboard's lower edge
    hoverList_ = std::make_unique<ModHoverList>(ctx_);
    palette_ = std::make_unique<CommandPalette>(ctx_);
    prefs_ = std::make_unique<PrefsPanel>(ctx_);
    history_ = std::make_unique<HistoryPanel>(ctx_);
    update_ = std::make_unique<UpdatePanel>(ctx_);
    for (juce::Component* c : std::initializer_list<juce::Component*>{topBar_.get(), output_.get(), nameplate_.get(), tabs_.get(), &simpleButton_, &mapButton_, &findButton_,
                                                                       &prefsButton_, dock_.get(), keys_.get(), help_.get()})
        root_->addAndMakeVisible(c);
    for (juce::Component* c : std::initializer_list<juce::Component*>{&modMap_, hoverList_.get(), history_.get(), update_.get(), palette_.get(), prefs_.get(), monitor_.get()})
        root_->addChildComponent(c);

    simpleButton_.toggleRole = true;
    simpleButton_.setHelp("Simple view", "Hides the advanced controls; everything stays reachable from Full view and the command palette.");
    simpleButton_.onClick = [this] {
        ctx_.prefs.simpleView = !ctx_.prefs.simpleView;
        Prefs::get().save();
        applyLayout();
    };
    mapButton_.toggleRole = true;
    mapButton_.setHelp("Mod map", "Draws every modulation connection on this page at once (Ctrl+M).");
    mapButton_.onClick = [this] { setModMap(!modMapShown()); };
    findButton_.setHelp("Find", "The command palette: any control, action or preset by name (Ctrl+K).");
    findButton_.onClick = [this] { showPalette(); };
    prefsButton_.setTitle("Preferences");
    prefsButton_.setTooltip("Preferences");
    prefsButton_.setHelp("Preferences", "Text size, knob and wheel behaviour, frame rate, rendering, default author and content folder.");
    prefsButton_.ghost = true;
    prefsButton_.onClick = [this] { showPrefs(); };

    topBar_->onMenu = [this] { showMainMenu(); };
    topBar_->onUpdate = [this] { toggleUpdate(); };
    topBar_->onPalette = [this] { showPalette(); };
    topBar_->onHistory = [this] { toggleHistory(); };
    topBar_->onSavePreset = [this] { savePresetAs(); };
    topBar_->onPresetBrowse = [this] { showPage(Library); };
    topBar_->onStepPreset = [this](int d) { stepPreset(d); };
    palette_->onClose = [this] { palette_->setVisible(false); };
    prefs_->onClose = [this] { prefs_->setVisible(false); };
    prefs_->onThemeChanged = [this] { applyTheme(); };
    prefs_->onLayout = [this] { applyLayout(); };
    history_->onClose = [this] { history_->setVisible(false); };
    update_->onClose = [this] { update_->setVisible(false); };
    update_->onShown = [this](bool open) { topBar_->setUpdateOpen(open); };

    ctx_.openParamMenu = [this](ParamWidget& w) { openParamMenu(w); };
    ctx_.hoverParam = [this](ParamWidget* w) {
        if (w != nullptr) {
            if (hoverCandidate_.getComponent() != w) {
                hoverCandidate_ = w;
                hoverSince_ = juce::Time::getMillisecondCounterHiRes();
            }
        } else {
            hoverCandidate_ = nullptr;
            hoverLeft_ = juce::Time::getMillisecondCounterHiRes();
        }
    };
    ctx_.showHelp = [this](const juce::String& title, const juce::String& text) { help_->show(title, text); };
    ctx_.notify = [this](const juce::String& message) { help_->message(message); };
    ctx_.reveal = [this](const juce::String& module) { revealModule(module); };
    ctx_.layoutChanged = [this] { applyLayout(); };
    ctx_.showModulator = [this](const juce::String& source) { dock_->select(source); };

    processor_.session().addChangeListener(this);
    root_->addMouseListener(this, true);

    setResizable(true, true);
    setResizeLimits(kBaseWidth * 70 / 100, kBaseHeight * 70 / 100, kBaseWidth * 3, kBaseHeight * 3);
    if (auto* c = getConstrainer())
        c->setFixedAspectRatio(static_cast<double>(kBaseWidth) / kBaseHeight);
    applyLayout();
    loadUiState(); // sets the page and the size
    processor_.agentLink().setWindow(this);
    ctx_.refresh();
    startTimerHz(ctx_.prefs.frameCap);
    // The preset folders are read in the background while the window opens: the LIBRARY page, the
    // preset arrows and the palette then find them read.
    processor_.warmPresetIndex(ctx_.userFolder().getFullPathName().toStdString());
    // Here and not when an instance is made: a host that only scans its plug-ins opens no window.
    if (auto* updater = processor_.updater())
        updater->checkIfDue();
}

ZederiaEditor::~ZederiaEditor() {
    processor_.agentLink().setWindow(nullptr);
    stopTimer();
    saveUiState();
    processor_.session().removeChangeListener(this);
    root_->removeMouseListener(this);
    keys_->piano().releaseAll(); // keys held with the mouse or the computer keys must not hang
    processor_.keyboardState().allNotesOff(0);
    processor_.stopAudition();
    ctx_.hoverParam = nullptr;
    for (auto& p : pages_)
        p.reset();
    setLookAndFeel(nullptr);
}

void ZederiaEditor::paint(juce::Graphics& g) { g.fillAll(theme().bg); }

juce::Rectangle<int> ZederiaEditor::pageArea() const {
    auto area = juce::Rectangle<int>(kBaseWidth, kBaseHeight).reduced(kChassisInset, 0).withTrimmedTop(kHeaderHeight);
    if (ctx_.prefs.helpStrip)
        area.removeFromBottom(kHelpStripHeight);
    area.removeFromBottom(kKeyboardHeight + kDockHeight);
    return area;
}

void ZederiaEditor::paintFrame(juce::Graphics& g) {
    drawChassis(g, juce::Rectangle<float>(static_cast<float>(kBaseWidth), static_cast<float>(kBaseHeight)));
    // The header is drawn once and kept: the meter and the CPU figure repaint over it every frame.
    const auto area = juce::Rectangle<int>(0, 0, kBaseWidth, kHeaderHeight);
    const auto window = topBar_ != nullptr ? topBar_->presetWindow() + topBar_->getPosition() : juce::Rectangle<int>();
    if (g.clipRegionIntersects(area))
        frameCache_.draw(g, *this, area, static_cast<std::uint64_t>(window.getX()) << 32 | static_cast<std::uint64_t>(window.getRight()), true,
                         [this, window](juce::Graphics& hg) {
                             paintHeader(hg);
                             if (!window.isEmpty())
                                 drawWell(hg, window.toFloat()); // the preset name's display window
                         });
}

void ZederiaEditor::paintHeader(juce::Graphics& g) {
    const Theme& t = theme();
    drawChassis(g, juce::Rectangle<float>(static_cast<float>(kBaseWidth), static_cast<float>(kHeaderHeight)));
    const auto header = juce::Rectangle<int>(0, 4, kBaseWidth, kHeaderHeight - 4).reduced(kChassisInset, 0).toFloat();
    drawPanel(g, header, t.raised);
    drawPanel(g, header.withTrimmedLeft(header.getWidth() - kOutputWidth), t.bg);
}

void ZederiaEditor::resized() {
    const float s = scale();
    root_->setTransform(juce::AffineTransform::scale(s));
    root_->setBounds(0, 0, kBaseWidth, kBaseHeight);
}

void ZederiaEditor::setScalePercent(int percent) {
    percent = juce::jlimit(70, 300, percent);
    setSize(kBaseWidth * percent / 100, kBaseHeight * percent / 100);
}

void ZederiaEditor::applyLayout() {
    if (layingOut_ || topBar_ == nullptr || help_ == nullptr || prefs_ == nullptr || history_ == nullptr || update_ == nullptr)
        return;
    const juce::ScopedValueSetter<bool> guard(layingOut_, true);
    auto area = root_->getLocalBounds();
    // Header: the logo, then the preset bar over the page tabs, and the output (meter and Master)
    // in a column of its own at the right, as tall as both rows.
    auto header = area.removeFromTop(kHeaderHeight).reduced(kChassisInset, 0).withTrimmedTop(4);
    nameplate_->setBounds(header.removeFromLeft(kLogoWidth));
    output_->setBounds(header.removeFromRight(kOutputWidth).reduced(2, 2));
    topBar_->setBounds(header.removeFromTop(kTopBarHeight));
    auto tabRow = header.reduced(0, 1);
    // A hidden help strip still shows messages ("Saved ...", errors) over the bottom edge for a few seconds.
    help_->messageOnly = !ctx_.prefs.helpStrip;
    help_->setVisible(ctx_.prefs.helpStrip || help_->showingMessage());
    if (ctx_.prefs.helpStrip)
        help_->setBounds(area.removeFromBottom(kHelpStripHeight));
    else
        help_->setBounds(area.withTop(area.getBottom() - kHelpStripHeight));
    area.reduce(kChassisInset, 0);
    // A page in full screen (the clip player's) takes the dock's and the keyboard's room as well;
    // hidden, they cost nothing (the frame clock skips them) and the computer keys still play.
    const auto whole = area;
    const bool covered = pages_[static_cast<std::size_t>(current_)] != nullptr && pages_[static_cast<std::size_t>(current_)]->fullScreen();
    keys_->setVisible(!covered);
    dock_->setVisible(!covered);
    keys_->setBounds(area.removeFromBottom(kKeyboardHeight));
    dock_->setBounds(area.removeFromBottom(kDockHeight));
    tabRow.reduce(8, 0);
    prefsButton_.setBounds(tabRow.removeFromRight(28).reduced(0, 3));
    tabRow.removeFromRight(6);
    findButton_.setBounds(tabRow.removeFromRight(70).reduced(0, 3));
    tabRow.removeFromRight(6);
    mapButton_.setBounds(tabRow.removeFromRight(92).reduced(0, 3));
    tabRow.removeFromRight(6);
    simpleButton_.setBounds(tabRow.removeFromRight(70).reduced(0, 3));
    simpleButton_.setToggled(ctx_.prefs.simpleView);
    tabRow.removeFromRight(12);
    tabs_->setBounds(tabRow);
    for (auto& p : pages_) {
        if (p == nullptr)
            continue;
        p->setBounds(p->fullScreen() ? whole : area);
        p->applySimpleView();
    }
    dock_->applySimpleView();
    keys_->refresh();
    modMap_.setBounds(covered ? whole : area);
    modMap_.scope = root_.get();
    palette_->setBounds(juce::Rectangle<int>(560, 420).withCentre(root_->getLocalBounds().getCentre()).withY(80));
    prefs_->setBounds(juce::Rectangle<int>(520, 640).withCentre(root_->getLocalBounds().getCentre()));
    history_->setBounds(juce::Rectangle<int>(360, 460).withPosition(330 + kLogoWidth, kHeaderHeight - 30));
    update_->setBounds(UpdatePanel::neededSize().withPosition(topBar_->getX() + 39, kHeaderHeight - 30)); // under its icon
    monitor_->setBounds(area.getRight() - 714, kHeaderHeight, 714, 254);
    if (isTimerRunning())
        startTimerHz(ctx_.prefs.frameCap);
    applyRenderer();
}

void ZederiaEditor::applyTheme() {
    Theme::setCurrent(ctx_.prefs.theme);
    setTextScale(static_cast<float>(ctx_.prefs.textSize) / 100.0f);
    lnf_.applyTheme();
    sendLookAndFeelChange();
    applyLayout(); // some parts size themselves to their text
    repaint();
}

void ZederiaEditor::applyRenderer() {
    auto* peer = getPeer();
    if (peer == nullptr)
        return;
    const auto engines = peer->getAvailableRenderingEngines();
    int wanted = -1;
    for (int i = 0; i < engines.size(); ++i) {
        const bool software = engines[i].containsIgnoreCase("software");
        if (software != ctx_.prefs.gpuRendering)
            wanted = i;
    }
    if (wanted >= 0 && peer->getCurrentRenderingEngine() != wanted)
        peer->setCurrentRenderingEngine(wanted);
}

void ZederiaEditor::parentHierarchyChanged() {
    applyRenderer();
    fitToScreen();
    takeKeysOnFirstShow();
}

// The standalone application plays from the computer keys as soon as it opens. Inside a host the
// keyboard stays with the host (only a text field being typed in takes it), so the host's own
// shortcuts and its transport keep working.
void ZederiaEditor::takeKeysOnFirstShow() {
    if (!focusPending_ || !isShowing() || processor_.wrapperType != juce::AudioProcessor::wrapperType_Standalone)
        return;
    focusPending_ = false;
    if (juce::Component::getCurrentlyFocusedComponent() == nullptr)
        grabKeyboardFocus();
}

namespace {
// Tab and Shift-Tab go through the controls in order as usual; a click on something that takes no
// focus finds no control to give it to, and the focus goes up to the editor.
class EditorFocusTraverser final : public juce::FocusTraverser {
public:
    juce::Component* getDefaultComponent(juce::Component*) override { return nullptr; }
};
} // namespace

std::unique_ptr<juce::ComponentTraverser> ZederiaEditor::createFocusTraverser() { return std::make_unique<EditorFocusTraverser>(); }

// When the editor first appears on a screen it shrinks, if it must, so the whole window, keyboard
// included, fits on that display (a size stored for a larger screen would hide the bottom layers).
void ZederiaEditor::fitToScreen() {
    if (!fitPending_ || getPeer() == nullptr)
        return;
    fitPending_ = false;
    const auto* display = juce::Desktop::getInstance().getDisplays().getDisplayForRect(getScreenBounds());
    if (display == nullptr)
        return;
    const auto room = display->userBounds.toNearestInt().reduced(0, 45); // the host's title bar and borders
    const int fit = juce::jmin(room.getWidth() * 100 / kBaseWidth, room.getHeight() * 100 / kBaseHeight);
    const int current = juce::roundToInt(scale() * 100.0f);
    if (fit < current)
        setScalePercent(juce::jmax(70, fit));
}

void ZederiaEditor::visibilityChanged() {
    applyRenderer();
    fitToScreen();
    takeKeysOnFirstShow();
    if (isVisible() && !isTimerRunning())
        startTimerHz(ctx_.prefs.frameCap);
}

// --- Pages -------------------------------------------------------------------------------------------

Page& ZederiaEditor::page(int id) {
    id = juce::jlimit(0, NumPages - 1, id);
    auto& slot = pages_[static_cast<std::size_t>(id)];
    if (slot == nullptr) {
        switch (id) {
        case Synth: slot = std::make_unique<SynthPage>(ctx_); break;
        case Fx: slot = std::make_unique<FxPage>(ctx_); break;
        case Mod: {
            auto mod = std::make_unique<ModPage>(ctx_);
            mod->onShowMap = [this] {
                showPage(Synth);
                setModMap(true);
            };
            slot = std::move(mod);
            break;
        }
        case Table: slot = std::make_unique<TablePage>(ctx_); break;
        case Play: slot = std::make_unique<PlayPage>(ctx_); break;
        case Library: slot = std::make_unique<LibraryPage>(ctx_); break;
        case Agent: slot = std::make_unique<AgentPage>(ctx_); break;
        default: slot = std::make_unique<KitPage>(ctx_); break;
        }
        root_->addChildComponent(*slot);
        slot->toBehind(&modMap_);
        slot->setBounds(pageArea());
        slot->applySimpleView();
        if (auto& pending = pendingStates_[static_cast<std::size_t>(id)]; !pending.empty()) {
            const std::string text = std::exchange(pending, {});
            try {
                const auto state = nlohmann::json::parse(text);
                if (state.is_object())
                    slot->loadState(state);
            } catch (const std::exception&) {
            }
        }
    }
    return *slot;
}

void ZederiaEditor::showPage(int id) {
    id = juce::jlimit(0, NumPages - 1, id);
    Page& shown = page(id);
    for (auto& p : pages_)
        if (p != nullptr)
            p->setVisible(p.get() == &shown);
    current_ = id;
    if (id < tabs_->count())
        tabs_->setSelected(id, false);
    hoverList_->setVisible(false);
    monitor_->setVisible(false);
    // The dock and the keyboard show unless this page covers them (and come back for one that does not).
    if (shown.fullScreen() == dock_->isVisible())
        applyLayout();
    modMap_.repaint();
    saveUiState();
}

void ZederiaEditor::describeClipPlayer(nlohmann::json& state) {
    state["page"] = current_ < pageNames().size() ? pageNames()[current_].toLowerCase().toStdString() : std::string("kit");
    if (pageMade(Play)) // not opened yet: there is no view to tell of
        if (const auto* play = dynamic_cast<PlayPage*>(pages_[static_cast<std::size_t>(Play)].get()))
            play->describeView(state);
}

bool ZederiaEditor::showClipPlayer(const nlohmann::json& view, std::string& error) {
    if (!PlayPage::canShow(view, error))
        return false;
    showPage(Play); // first: a page's layout is for the page that shows
    if (auto* play = dynamic_cast<PlayPage*>(&page(Play)))
        play->showView(view);
    return true;
}

bool ZederiaEditor::revealModule(const juce::String& module) {
    // The modulators and macros live in the dock, on every page.
    if (module.startsWith("env") || module.startsWith("lfo") || module.startsWith("flux") || module.startsWith("macro")) {
        dock_->select(module);
        return true;
    }
    static const std::vector<std::pair<juce::String, int>> where = {
        {"osc", Synth}, {"sub", Synth}, {"texture", Synth}, {"filter", Synth}, {"voice", Synth}, {"env", Synth}, {"lfo", Synth}, {"flux", Synth},
        {"macro", Synth}, {"global", Synth}, {"fx", Fx}, {"mod.", Mod}, {"arp", Play}, {"chord", Play}, {"clip", Play}, {"table", Table}};
    for (const auto& [prefix, id] : where)
        if (module.startsWith(prefix)) {
            showPage(id);
            return page(id).reveal(module);
        }
    return false;
}

bool ZederiaEditor::revealParam(int index) {
    if (index < 0 || index >= zed::Registry::get().size())
        return false;
    const auto& def = zed::Registry::get().at(index);
    revealModule(str(def.id));
    // Focus the control once the page is laid out.
    std::function<ParamWidget*(juce::Component&)> find = [&](juce::Component& c) -> ParamWidget* {
        for (auto* child : c.getChildren()) {
            if (!child->isVisible())
                continue;
            if (auto* w = dynamic_cast<ParamWidget*>(child); w != nullptr && w->param() == index)
                return w;
            if (auto* deeper = find(*child))
                return deeper;
        }
        return nullptr;
    };
    if (auto* w = find(*root_)) {
        w->grabKeyboardFocus();
        help_->show(w->getTitle(), w->helpText, w->valueText());
        return true;
    }
    return false;
}

// --- Overlays ----------------------------------------------------------------------------------------

void ZederiaEditor::closeOverlays() {
    const bool returnToScope = monitor_->isVisible() && monitor_->hasKeyboardFocus(true);
    for (juce::Component* c : std::initializer_list<juce::Component*>{palette_.get(), prefs_.get(), history_.get(), update_.get(), hoverList_.get(), monitor_.get()})
        c->setVisible(false);
    if (returnToScope && isShowing())
        output_->scope.grabKeyboardFocus();
}

void ZederiaEditor::toggleOutputMonitor() {
    const bool show = !monitor_->isVisible();
    const bool keyboard = output_->scope.hasKeyboardFocus(false);
    closeOverlays();
    if (show) {
        monitor_->setVisible(true);
        monitor_->toFront(false);
        if (keyboard && isShowing())
            monitor_->close.grabKeyboardFocus();
    }
}

void ZederiaEditor::showPalette() {
    closeOverlays();
    palette_->setEntries(paletteEntries());
    palette_->setVisible(true);
    palette_->toFront(true);
    palette_->open();
}

void ZederiaEditor::showPrefs() {
    closeOverlays();
    prefs_->refresh();
    prefs_->setVisible(true);
    prefs_->toFront(false); // the keyboard stays with the editor (Escape closes the panel): no focus outline in it
}

void ZederiaEditor::toggleHistory() {
    const bool show = !history_->isVisible();
    closeOverlays();
    history_->setVisible(show);
    if (show) {
        history_->refresh();
        history_->toFront(true);
    }
}

void ZederiaEditor::toggleUpdate() {
    const bool show = !update_->isVisible();
    const bool keyboard = topBar_->update.hasKeyboardFocus(false);
    closeOverlays();
    if (show) {
        update_->open();
        update_->toFront(false); // the keyboard stays where it is, but for someone who opened it with the keyboard
        if (keyboard && isShowing())
            (update_->action.isEnabled() ? update_->action : update_->news).grabKeyboardFocus();
    }
}

void ZederiaEditor::setModMap(bool shown) {
    modMap_.setVisible(shown);
    mapButton_.setToggled(shown);
    if (shown)
        modMap_.toFront(false);
    modMap_.repaint();
}

std::vector<CommandPalette::Entry> ZederiaEditor::paletteEntries() {
    std::vector<CommandPalette::Entry> out;
    const auto& reg = zed::Registry::get();
    const auto names = pageNames();
    for (int p = 0; p < names.size(); ++p)
        out.push_back({"Page", names[p], "Ctrl+" + juce::String(p + 1), [this, p] { showPage(p); }});
    const auto action = [&](const juce::String& name, const juce::String& detail, std::function<void()> run) {
        out.push_back({"Action", name, detail, std::move(run)});
    };
    action("Undo", "Ctrl+Z", [this] { ctx_.session.undo(); });
    action("Redo", "Ctrl+Shift+Z", [this] { ctx_.session.redo(); });
    action("Show history", "every change by name", [this] { toggleHistory(); });
    action("Output monitor", "waveform, spectrum and reference trace", [this] { toggleOutputMonitor(); });
    action("Init", "start from the init sound", [this] { ctx_.session.initPatch(); });
    action("Save preset", "Ctrl+S", [this] { savePresetAs(); });
    action("Compare: switch A and B", "Ctrl+B", [this] { ctx_.session.switchAB(); });
    action("Compare: copy to the other side", "A/B", [this] { ctx_.session.copyToOtherSide(); });
    action("Randomize", "half way, sources, filters, modulators, effects", [this] { ctx_.session.randomize({}, 0.5); });
    action("Mutate", "small changes", [this] { ctx_.session.mutate(0.5); });
    action("Mod map", "Ctrl+M", [this] { setModMap(!modMapShown()); });
    action("Clip editor full screen", "the clip player over the whole window", [this] {
        showPage(Play);
        if (auto* play = dynamic_cast<PlayPage*>(pages_[static_cast<std::size_t>(Play)].get()))
            play->setFullScreen(!play->fullScreen());
    });
    action("Simple view", "hide advanced controls", [this] { ctx_.prefs.simpleView = !ctx_.prefs.simpleView; Prefs::get().save(); applyLayout(); });
    action("Preferences", "text size, behaviour", [this] { showPrefs(); });
    action("All notes off", "stops every note and sound", [this] { keys_->allNotesOff(); });
    action("FX off", "bypass the whole rack", [this] { ctx_.session.setValue(idx("global.fx_off"), ctx_.processor.plainValue(idx("global.fx_off")) >= 0.5 ? 0.0 : 1.0); });
    for (const int s : {70, 100, 125, 150, 200, 300})
        action("Size " + juce::String(s) + " %", "window size", [this, s] { setScalePercent(s); });
    const zed::Patch patch = processor_.snapshot();
    for (const auto& def : reg.params()) {
        if (!patch.inUse(def.index) || def.retired)
            continue; // an empty effect slot, a route that does not exist, a setting with no control
        const int index = def.index;
        juce::String detail = str(def.module);
        out.push_back({"Control", str(def.name), detail, [this, index] { revealParam(index); }});
    }
    const auto presets = zed::scanPresets(processor_.library().factoryDir(), ctx_.userFolder().getFullPathName().toStdString());
    for (const auto& p : presets) {
        const juce::File file(str(p.path));
        out.push_back({"Preset", str(p.meta.name), str(p.meta.type.empty() ? p.folder : p.meta.type), [this, file] {
                           juce::String error;
                           if (!ctx_.session.loadPresetFile(file, error))
                               help_->message(error);
                       }});
    }
    return out;
}

void ZederiaEditor::openParamMenu(ParamWidget& w) {
    const auto& reg = zed::Registry::get();
    const int index = w.param();
    const auto& own = reg.at(index);
    juce::PopupMenu menu;
    menu.addSectionHeader(w.getTitle() + "  " + w.valueText());
    juce::Component::SafePointer<ParamWidget> safe(&w);
    menu.addItem("Type a value...", [safe] { if (safe != nullptr) safe->showTypeIn(); });
    menu.addItem("Reset to " + str(zed::formatValueText(w.def(), w.def().def)), [safe] { if (safe != nullptr) safe->resetToDefault(); });
    menu.addSeparator();
    if (processor_.hostParameter(index) != nullptr) {
        if (processor_.midiLearnTarget() == index)
            menu.addItem("Cancel MIDI learn", [this] { processor_.cancelMidiLearn(); });
        else
            menu.addItem("MIDI learn (move a controller next)", [this, index] {
                processor_.startMidiLearn(index);
                help_->message("Move a MIDI controller to bind it to this control.");
            });
        const auto map = processor_.ccMap();
        for (const auto& b : map.bindings)
            if (b.param == own.id)
                menu.addItem("Forget controller CC " + juce::String(b.controller), [this, id = own.id] {
                    auto m = processor_.ccMap();
                    m.unbindParam(id);
                    processor_.setCcMap(m);
                });
        if (auto* host = getHostContext())
            if (auto hostMenu = host->getContextMenuForParameter(processor_.hostParameter(index)))
                menu.addSubMenu("Host: automation and more", hostMenu->getEquivalentPopupMenu());
    } else {
        menu.addItem("MIDI learn (not available: this setting is not automatable)", false, false, [] {});
    }
    menu.addSeparator();
    const bool locked = processor_.paramLocked(index);
    menu.addItem(locked ? "Unlock (preset loads may change it)" : "Lock (keeps its value when presets load)", [this, index, locked] {
        ctx_.session.setLocked(index, !locked);
    });
    const juce::String module = str(own.module);
    juce::String moduleName = module;
    for (const auto& m : reg.modules())
        if (m.id == own.module)
            moduleName = str(m.name);
    const bool moduleLocked = ctx_.session.moduleLocked(module);
    menu.addItem((moduleLocked ? "Unlock " : "Lock ") + moduleName, [this, module, moduleLocked] { ctx_.session.setModuleLocked(module, !moduleLocked); });
    menu.addItem("Copy value", [this, safe] { if (safe != nullptr) ctx_.session.copyText(safe->valueText()); });
    menu.addItem("Paste value", [this, safe] {
        if (safe != nullptr)
            safe->typeValue(ctx_.session.clipboardText());
    });
    juce::String moduleId = module;
    if (module.startsWith("mod."))
        moduleId.clear();
    if (!zed::moduleClass(moduleId.toStdString()).empty()) {
        menu.addItem("Copy " + moduleName, [this, moduleId] { ctx_.session.copyModule(moduleId); help_->message("Copied; paste into any module of the same kind."); });
        const bool fits = ctx_.session.clipboardClass() == str(zed::moduleClass(moduleId.toStdString()));
        menu.addItem("Paste into " + moduleName, fits, false, [this, moduleId] {
            juce::String error;
            if (!ctx_.session.pasteModule(moduleId, error))
                help_->message(error);
        });
    }
    if (own.modulatable) {
        menu.addSeparator();
        juce::PopupMenu add;
        buildSourceMenu(add, [this, index](const juce::String& source) {
            const int route = ctx_.session.addRoute(source, index, 0.25);
            if (route < 0)
                help_->message("All 64 routes are in use; remove one on the MOD page first.");
            else {
                ctx_.selectedSource = source;
                ctx_.focusRoute = route;
            }
        });
        menu.addSubMenu("Add modulation", add);
        for (const auto* r : ctx_.routesTo(index)) {
            juce::PopupMenu sub;
            const int route = r->index;
            sub.addItem(r->route.mute ? "Unmute" : "Mute (bypass)", [this, route, m = r->route.mute] { ctx_.session.setRouteMute(route, !m); });
            sub.addItem(r->route.solo ? "Unsolo" : "Solo", [this, route, s = r->route.solo] { ctx_.session.setRouteSolo(route, !s); });
            sub.addItem("Flip polarity", [this, route] { ctx_.session.flipPolarity(route); });
            sub.addItem("Show on the MOD page", [this, route] { ctx_.focusRoute = route; showPage(Mod); page(Mod).reveal("mod." + juce::String(route + 1)); });
            sub.addItem("Remove", [this, route] { ctx_.session.removeRoute(route); });
            menu.addSubMenu("Modulation: " + Context::sourceName(str(r->route.source)) + " " +
                                str(zed::formatValueText(reg.at(r->amountParam), ctx_.routeAmount(route))),
                            sub);
        }
    }
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&w));
}

void ZederiaEditor::showMainMenu() {
    juce::PopupMenu menu;
    menu.addItem("Init", [this] { ctx_.session.initPatch(); });
    menu.addItem("Open preset file...", [this] {
        auto chooser = std::make_shared<juce::FileChooser>("Open a preset", ctx_.prefs.userContentFolder().getChildFile("Presets"), "*.zpreset");
        chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles, [this, chooser](const juce::FileChooser& fc) {
            juce::String error;
            if (fc.getResult().existsAsFile() && !ctx_.session.loadPresetFile(fc.getResult(), error))
                help_->message(error);
        });
    });
    menu.addItem("Save preset as...", [this] { savePresetAs(); });
    menu.addSeparator();
    juce::PopupMenu variation;
    for (const int amount : {10, 25, 50, 100})
        variation.addItem("Randomize " + juce::String(amount) + " %", [this, amount] { ctx_.session.randomize({}, amount / 100.0); });
    variation.addItem("Randomize sources only", [this] {
        zed::VariationScope s;
        s.filters = s.modulators = s.effects = false;
        ctx_.session.randomize(s, 0.6);
    });
    variation.addItem("Randomize effects only", [this] {
        zed::VariationScope s;
        s.sources = s.filters = s.modulators = false;
        ctx_.session.randomize(s, 0.6);
    });
    variation.addItem("Randomize everything, character and play too", [this] {
        zed::VariationScope s;
        s.character = s.play = true;
        ctx_.session.randomize(s, 0.5);
    });
    variation.addItem("Mutate", [this] { ctx_.session.mutate(0.5); });
    variation.addItem("Blend presets... (in the library)", [this] { showPage(Library); });
    menu.addSubMenu("Variation", variation);
    juce::PopupMenu locks;
    locks.addItem("Lock the effect rack", true, processor_.rackLocked(), [this] { processor_.setRackLocked(!processor_.rackLocked()); ctx_.session.sendChangeMessage(); });
    locks.addItem("Lock the tuning", true, processor_.engine().tuningLocked(), [this] {
        const bool on = !processor_.engine().tuningLocked();
        processor_.engine().setTuningLocked(on);
        for (const char* id : {"global.master_tune", "global.reference"})
            ctx_.session.setLocked(idx(id), on);
    });
    locks.addItem("Lock polyphony and voice mode", true, processor_.paramLocked(idx("global.polyphony")), [this] {
        const bool on = !processor_.paramLocked(idx("global.polyphony"));
        for (const char* id : {"global.polyphony", "global.mode"})
            ctx_.session.setLocked(idx(id), on);
    });
    locks.addItem("Unlock every parameter", [this] {
        for (int i = 0; i < zed::Registry::get().size(); ++i)
            if (processor_.paramLocked(i))
                processor_.setParamLocked(i, false);
        ctx_.session.sendChangeMessage();
    });
    menu.addSubMenu("Locks", locks);
    juce::PopupMenu midi;
    midi.addItem("Save controller map...", [this] {
        auto chooser = std::make_shared<juce::FileChooser>("Save the MIDI controller map", ctx_.prefs.userContentFolder().getChildFile("Controller maps.zccmap"), "*.zccmap");
        chooser->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting, [this, chooser](const juce::FileChooser& fc) {
            if (fc.getResult() != juce::File())
                fc.getResult().replaceWithText(str(zed::saveCcMap(processor_.ccMap())));
        });
    });
    midi.addItem("Load controller map...", [this] {
        auto chooser = std::make_shared<juce::FileChooser>("Load a MIDI controller map", ctx_.prefs.userContentFolder(), "*.zccmap");
        chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles, [this, chooser](const juce::FileChooser& fc) {
            zed::CcMap map;
            std::vector<zed::Issue> issues;
            if (fc.getResult().existsAsFile() && zed::loadCcMap(fc.getResult().loadFileAsString().toStdString(), map, issues))
                processor_.setCcMap(map);
            else if (!issues.empty())
                help_->message(str(issues.front().message));
        });
    });
    midi.addItem("Clear controller map", [this] { processor_.setCcMap({}); });
    midi.addItem("Program list from a folder...", [this] {
        auto chooser = std::make_shared<juce::FileChooser>("Presets for program changes", ctx_.prefs.userContentFolder().getChildFile("Presets"));
        chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories, [this, chooser](const juce::FileChooser& fc) {
            std::vector<std::string> files;
            for (const auto& f : fc.getResult().findChildFiles(juce::File::findFiles, false, "*.zpreset"))
                files.push_back(f.getFullPathName().toStdString());
            std::sort(files.begin(), files.end());
            processor_.setProgramList(files);
            help_->message(counted(static_cast<int>(files.size()), "preset") + " in the program list");
        });
    });
    menu.addSubMenu("MIDI", midi);
    menu.addSeparator();
    menu.addItem("Preferences...", [this] { showPrefs(); });
    menu.addItem("Command palette (Ctrl+K)", [this] { showPalette(); });
    menu.addItem("History", [this] { toggleHistory(); });
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&topBar_->menu));
}

juce::String ZederiaEditor::defaultSaveLocation() const {
    // The folder of the current preset when it is one of yours in User Presets (saving again keeps
    // it in its pack), otherwise User Presets: a free or an agent's preset is saved as your copy.
    const juce::File presets = ctx_.userFolder().getChildFile("Presets");
    const juce::File user = presets.getChildFile(LibraryPage::userPresetsName());
    const juce::File current = ctx_.session.currentPreset();
    if (current.existsAsFile() && current.isAChildOf(user))
        return current.getParentDirectory().getRelativePathFrom(presets).replaceCharacter('\\', '/');
    return LibraryPage::userPresetsName();
}

bool ZederiaEditor::savePresetTo(const juce::String& name, const juce::String& location, const juce::String& type, const juce::String& tags,
                                 juce::String& error, juce::File* saved) {
    const juce::File presets = ctx_.userFolder().getChildFile("Presets");
    const juce::File folder = LibraryPage::resolveLocation(presets, location, error);
    if (folder == juce::File())
        return false;
    zed::PatchMeta m = processor_.meta();
    m.name = name.trim().toStdString();
    if (m.name.empty())
        m.name = "Untitled";
    m.type = type.trim().toLowerCase().toStdString();
    m.tags.clear();
    for (const auto& t : juce::StringArray::fromTokens(tags, ",", ""))
        if (t.trim().isNotEmpty())
            m.tags.push_back(t.trim().toLowerCase().toStdString());
    const juce::File file = folder.getChildFile(juce::File::createLegalFileName(str(m.name)) + ".zpreset");
    const juce::File open = ctx_.session.currentPreset();
    const std::string author = ctx_.prefs.author.trim().toStdString();
    if (m.author.empty())
        m.author = author;
    if (file != open) {
        // A new preset, not the open one saved again: it is by the Default author and in the pack whose
        // folder it goes to, and a factory preset's description is not one of the new sound.
        if (!author.empty())
            m.author = author;
        const juce::File packs = presets.getChildFile(LibraryPage::userPresetsName());
        m.pack = folder.isAChildOf(packs) ? folder.getRelativePathFrom(packs).replaceCharacter('\\', '/').upToFirstOccurrenceOf("/", false, false).toStdString() : std::string();
        if (const std::string factory = processor_.library().factoryDir(); !factory.empty() && open.isAChildOf(juce::File(str(factory))))
            m.notes.clear();
        m.created.clear();
    }
    if (!ctx_.session.savePresetFile(file, m, error))
        return false;
    if (saved != nullptr)
        *saved = file;
    if (auto& library = pages_[static_cast<std::size_t>(Library)]; library != nullptr)
        static_cast<LibraryPage&>(*library).rescan(); // the new preset shows at once
    return true;
}

void ZederiaEditor::savePresetAs() {
    const juce::File presets = ctx_.userFolder().getChildFile("Presets");
    LibraryPage::makeDefaultFolders(presets);
    const auto meta = processor_.meta();
    auto dialog = std::make_shared<juce::AlertWindow>(
        "Save preset", "Location is a folder in\n" + presets.getFullPathName() + "\nType User Presets/My Pack to make a folder for a pack.",
        juce::MessageBoxIconType::NoIcon);
    dialog->addTextEditor("name", str(meta.name), "Name");
    dialog->addComboBox("location", LibraryPage::folderPaths(presets), "Location");
    if (auto* where = dialog->getComboBoxComponent("location")) {
        where->setEditableText(true);
        where->setText(defaultSaveLocation(), juce::dontSendNotification);
        where->setTitle("Location");
    }
    // A folder button under the location opens Explorer's folder picker inside the Presets folder.
    struct Browse {
        zui::Button button{"Choose folder...", zui::Glyph::Folder};
        std::unique_ptr<juce::FileChooser> chooser;
    };
    auto browse = std::make_shared<Browse>();
    browse->button.setSize(170, 26);
    browse->button.setWantsKeyboardFocus(false); // no focus outline when Explorer's picker hands the window back
    browse->button.textSize = kTextSmall + 0.5f;
    browse->button.setHelp("Choose folder", "Pick the folder in Explorer; it must be inside the Presets folder.");
    juce::Component::SafePointer<juce::AlertWindow> dialogPointer(dialog.get());
    browse->button.onClick = [browse = std::weak_ptr<Browse>(browse), dialogPointer, presets] {
        auto parts = browse.lock();
        if (parts == nullptr || dialogPointer == nullptr)
            return;
        juce::String error;
        auto* where = dialogPointer->getComboBoxComponent("location");
        juce::File start = LibraryPage::resolveLocation(presets, where != nullptr ? where->getText() : juce::String(), error);
        if (!start.isDirectory())
            start = presets.getChildFile(LibraryPage::userPresetsName());
        parts->chooser = std::make_unique<juce::FileChooser>("Save the preset in this folder", start);
        parts->chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                                    [dialogPointer, presets](const juce::FileChooser& fc) {
                                        const juce::File chosen = fc.getResult();
                                        if (chosen == juce::File() || dialogPointer == nullptr)
                                            return;
                                        if (chosen != presets && !chosen.isAChildOf(presets)) {
                                            juce::AlertWindow::showAsync(juce::MessageBoxOptions{}
                                                                             .withIconType(juce::MessageBoxIconType::InfoIcon)
                                                                             .withTitle("Choose a folder inside Presets")
                                                                             .withMessage("The library shows presets saved in " + presets.getFullPathName() +
                                                                                          ". Choose that folder or one inside it.")
                                                                             .withButton("OK", 1),
                                                                         [](int) {});
                                            return;
                                        }
                                        if (auto* where = dialogPointer->getComboBoxComponent("location"))
                                            where->setText(chosen == presets ? juce::String("Presets")
                                                                             : chosen.getRelativePathFrom(presets).replaceCharacter('\\', '/'),
                                                           juce::dontSendNotification);
                                    });
    };
    dialog->addCustomComponent(&browse->button);
    juce::StringArray types{"808", "bass", "synth", "lead", "pad", "pluck", "keys", "arp", "seq", "chord", "drum", "fx", "texture"};
    if (!meta.type.empty())
        types.addIfNotAlreadyThere(str(meta.type));
    dialog->addComboBox("type", types, "Type");
    if (auto* type = dialog->getComboBoxComponent("type")) {
        type->setEditableText(true);
        type->setText(str(meta.type), juce::dontSendNotification);
        type->setTitle("Type");
    }
    juce::StringArray tags;
    for (const auto& t : meta.tags)
        tags.add(str(t));
    dialog->addTextEditor("tags", tags.joinIntoString(", "), "Tags, separated by commas");
    dialog->addButton("Save", 1, juce::KeyPress(juce::KeyPress::returnKey));
    dialog->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
    juce::Component::SafePointer<ZederiaEditor> safe(this);
    dialog->enterModalState(true, juce::ModalCallbackFunction::create([safe, dialog, presets, browse](int result) {
        juce::ignoreUnused(browse); // the folder button lives as long as the dialog
        if (result != 1 || safe == nullptr)
            return;
        const juce::String name = dialog->getTextEditorContents("name");
        const juce::String location = dialog->getComboBoxComponent("location") != nullptr ? dialog->getComboBoxComponent("location")->getText() : juce::String();
        const juce::String type = dialog->getComboBoxComponent("type") != nullptr ? dialog->getComboBoxComponent("type")->getText() : juce::String();
        const juce::String tags = dialog->getTextEditorContents("tags");
        const auto save = [safe, name, location, type, tags] {
            if (safe == nullptr)
                return;
            juce::String error;
            juce::File file;
            if (safe->savePresetTo(name, location, type, tags, error, &file))
                safe->help_->message("Saved " + file.getFullPathName());
            else
                safe->help_->message(error);
        };
        // Replacing another preset of the same name asks first; saving the open preset again does not.
        juce::String error;
        const juce::File folder = LibraryPage::resolveLocation(presets, location, error);
        const juce::String legal = juce::File::createLegalFileName(name.trim().isEmpty() ? juce::String("Untitled") : name.trim());
        const juce::File target = folder == juce::File() ? juce::File() : folder.getChildFile(legal + ".zpreset");
        if (target.existsAsFile() && target != safe->ctx_.session.currentPreset()) {
            juce::AlertWindow::showAsync(juce::MessageBoxOptions{}
                                             .withIconType(juce::MessageBoxIconType::QuestionIcon)
                                             .withTitle("Replace preset")
                                             .withMessage("\"" + legal + "\" already exists in " + folder.getFullPathName() + ". Replace it?")
                                             .withButton("Replace", 1)
                                             .withButton("Cancel", 0),
                                         [save](int replace) {
                                             if (replace == 1)
                                                 save();
                                         });
            return;
        }
        save();
    }), false);
}

void ZederiaEditor::browsePreset(int direction) {
    if (current_ == Library)
        if (auto* library = dynamic_cast<zui::LibraryPage*>(pages_[Library].get()); library != nullptr && library->isVisible()) {
            library->stepSelection(direction);
            return;
        }
    stepPreset(direction);
}

namespace {
// Where the open preset is in the list: its file, or for a sound whose file is not there (a project from
// another computer or an earlier version, a preset an agent loaded) the preset of its name, of the same
// author when several have it; -1 for none.
int placeOf(const juce::File& file, const zed::PatchMeta& meta, const std::vector<zed::PresetInfo>& presets, const std::vector<int>& order) {
    int named = -1;
    bool sameAuthor = false;
    for (int i = 0; i < static_cast<int>(order.size()); ++i) {
        const auto& p = presets[static_cast<std::size_t>(order[static_cast<std::size_t>(i)])];
        if (file != juce::File() && juce::File(str(p.path)) == file)
            return i;
        if (p.meta.name == meta.name && (named < 0 || (!sameAuthor && p.meta.author == meta.author))) {
            named = i;
            sameAuthor = p.meta.author == meta.author;
        }
    }
    return named;
}
} // namespace

void ZederiaEditor::stepPreset(int direction) {
    const auto presets = zed::scanPresets(processor_.library().factoryDir(), ctx_.userFolder().getFullPathName().toStdString());
    if (presets.empty()) {
        help_->message("No presets yet: save one, or import a pack in the library.");
        return;
    }
    std::vector<int> order(presets.size());
    for (std::size_t i = 0; i < order.size(); ++i)
        order[i] = static_cast<int>(i);
    zed::sortPresets(presets, order, zed::PresetSort::Name, false);
    const int at = placeOf(ctx_.session.currentPreset(), processor_.meta(), presets, order);
    const int n = static_cast<int>(order.size());
    const int next = at < 0 ? (direction > 0 ? 0 : n - 1) : ((at + direction) % n + n) % n;
    juce::String error;
    if (!ctx_.session.loadPresetFile(juce::File(str(presets[static_cast<std::size_t>(order[static_cast<std::size_t>(next)])].path)), error))
        help_->message(error);
}

// --- Keys, mouse, clock --------------------------------------------------------------------------------

bool ZederiaEditor::keyPressed(const juce::KeyPress& key) {
    const auto mods = key.getModifiers();
    const int code = key.getKeyCode();
    if (mods.isAltDown())
        altAlone_ = false; // Alt with a key: a shortcut, not Play
    if (mods.isCommandDown() && (code == 'Z' || code == 'z')) {
        if (mods.isShiftDown()) ctx_.session.redo(); else ctx_.session.undo();
        return true;
    }
    if (mods.isCommandDown() && (code == 'Y' || code == 'y')) { ctx_.session.redo(); return true; }
    if (mods.isCommandDown() && (code == 'K' || code == 'k')) { showPalette(); return true; }
    if (mods.isCommandDown() && (code == 'S' || code == 's')) { savePresetAs(); return true; }
    if (mods.isCommandDown() && (code == 'B' || code == 'b')) { ctx_.session.switchAB(); return true; }
    if (mods.isCommandDown() && (code == 'M' || code == 'm')) { setModMap(!modMapShown()); return true; }
    if (mods.isCommandDown() && code >= '1' && code <= '7') { showPage(code - '1'); return true; }
    if (code == juce::KeyPress::F1Key) {
        help_->pinned = !help_->pinned;
        help_->repaint();
        return true;
    }
    if (code == juce::KeyPress::escapeKey) {
        // Escape closes what is open over the page first; with nothing open, it leaves full screen.
        const bool overlays = palette_->isVisible() || prefs_->isVisible() || history_->isVisible() || update_->isVisible() ||
                              hoverList_->isVisible() || monitor_->isVisible() || modMapShown();
        closeOverlays();
        setModMap(false);
        if (!overlays && pages_[static_cast<std::size_t>(current_)] != nullptr)
            pages_[static_cast<std::size_t>(current_)]->exitFullScreen();
        return true;
    }
    // Letters nobody else took play the keyboard (a text field keeps its letters).
    return keys_->piano().computerKeyDown(key);
}

bool ZederiaEditor::keyStateChanged(bool isKeyDown) {
    if (!isKeyDown)
        keys_->piano().checkHeld(); // a computer key went up: its note ends now, not at the next frame
    return false;
}

// Every click inside the editor, after the clicked part's own mouseDown. A part that keeps the focus
// to edit with keys keeps it for a click on itself (without an outline); a click anywhere else
// gives the keyboard back to the editor.
void ZederiaEditor::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) {
    if (e.mods.isAltDown())
        altAlone_ = false; // Alt with the wheel (the piano roll's row height): not Play
    juce::AudioProcessorEditor::mouseWheelMove(e, wheel);
}

// Alt on its own, pressed and let go within a moment, with no key, click or wheel meanwhile. The
// window has the keyboard (the Standalone, or typing aside inside a host); otherwise the host has
// it and PresetKeys watches the same tap there.
void ZederiaEditor::modifierKeysChanged(const juce::ModifierKeys& modifiers) {
    const double now = juce::Time::getMillisecondCounterHiRes();
    const bool alt = modifiers.isAltDown();
    if (alt && !altHeld_) {
        altHeld_ = true;
        altAlone_ = !modifiers.isCtrlDown() && !modifiers.isShiftDown() && !modifiers.isAnyMouseButtonDown();
        altSince_ = now;
    } else if (!alt && altHeld_) {
        altHeld_ = false;
        if (altAlone_ && now - altSince_ < 600.0 && !zui::typingIn(*this))
            altTapped();
    } else if (alt && (modifiers.isCtrlDown() || modifiers.isShiftDown() || modifiers.isAnyMouseButtonDown())) {
        altAlone_ = false;
    }
    juce::AudioProcessorEditor::modifierKeysChanged(modifiers);
}

void ZederiaEditor::altTapped() {
    if (current_ != Play)
        return;
    if (auto* play = dynamic_cast<PlayPage*>(pages_[static_cast<std::size_t>(Play)].get()))
        play->togglePlay();
}

bool ZederiaEditor::hostClipboardKey(char key, void* focus) {
    PlayPage::hostCopied(key, focus);
    auto* play = pageMade(Play) ? dynamic_cast<PlayPage*>(pages_[static_cast<std::size_t>(Play)].get()) : nullptr;
    return play != nullptr && play->hostClipboardKey(key, focus);
}

bool ZederiaEditor::rollKey(int keyCode, bool ctrl, bool shift, bool repeat) {
    if (!rollHasKeys_ || current_ != Play || !pageMade(Play))
        return false;
    auto* play = dynamic_cast<PlayPage*>(pages_[static_cast<std::size_t>(Play)].get());
    return play != nullptr && play->pianoRoll().isShowing() && play->rollKey(keyCode, ctrl, shift, repeat);
}

void ZederiaEditor::mouseDown(const juce::MouseEvent& e) {
    if (e.mods.isAltDown())
        altAlone_ = false; // Alt with a click (a modulation depth): not Play
    if (processor_.insideHost()) {
        // The piano roll's editing keys come through the keyboard hook after a click in it, until a
        // click anywhere else (ui/HostKeys.h).
        if (pageMade(Play)) {
            auto* play = dynamic_cast<PlayPage*>(pages_[static_cast<std::size_t>(Play)].get());
            rollHasKeys_ = play != nullptr && (e.eventComponent == &play->pianoRoll() || play->pianoRoll().isParentOf(e.eventComponent));
        }
        // Inside a host: a click in the text field being typed in keeps typing; any other click
        // ends the typing and gives the keyboard back to the host.
        auto* focused = juce::Component::getCurrentlyFocusedComponent();
        if (focused != nullptr && zui::typingIn(*this) &&
            (e.eventComponent == focused || focused->isParentOf(e.eventComponent) || e.eventComponent->isParentOf(focused)))
            return;
        zui::giveKeysToHost(*this);
        return;
    }
    auto* focused = dynamic_cast<Widget*>(juce::Component::getCurrentlyFocusedComponent());
    if (focused == nullptr)
        return;
    if (e.eventComponent == focused || focused->isParentOf(e.eventComponent))
        focused->clickedWhileFocused();
    else
        grabKeyboardFocus();
}

void ZederiaEditor::mouseMove(const juce::MouseEvent& e) {
    for (juce::Component* c = e.eventComponent; c != nullptr && c != root_.get(); c = c->getParentComponent()) {
        if (auto* w = dynamic_cast<Widget*>(c); w != nullptr && (w->helpTitle.isNotEmpty() || w->helpText.isNotEmpty())) {
            const auto* p = dynamic_cast<ParamWidget*>(w);
            help_->show(w->helpTitle, w->helpText, p != nullptr ? p->valueText() : juce::String());
            return;
        }
    }
}

void ZederiaEditor::changeListenerCallback(juce::ChangeBroadcaster*) {
    topBar_->refresh();
    if (history_->isVisible())
        history_->refresh();
}

void ZederiaEditor::timerCallback() {
    if (!isShowing()) { // hidden or minimised: nothing animates; look again twice a second
        if (getTimerInterval() < 400)
            startTimer(500);
        keys_->piano().checkHeld(); // a key let go while the window was hidden still ends its note
        return;
    }
    const int interval = 1000 / juce::jmax(15, ctx_.prefs.frameCap);
    if (getTimerInterval() != interval)
        startTimer(interval);
    // Inside a host, the keyboard comes back to it within a frame whenever a part took it in code
    // (a page's first control, a closed overlay, a text field finished with Enter or Escape), and
    // once a menu or dialog has closed (zui::giveKeysToHost leaves an open one alone).
    if (processor_.insideHost() && !zui::typingIn(*this))
        zui::giveKeysToHost(*this);
    tickFrame();
}

void ZederiaEditor::tickTree(juce::Component& c, std::vector<juce::Rectangle<int>>& dirty) {
    if (!c.isVisible())
        return;
    if (auto* w = dynamic_cast<Widget*>(&c); w != nullptr && w->tick()) {
        for (const auto& r : w->dirtyArea()) {
            const auto area = r.getIntersection(w->getLocalBounds());
            if (!area.isEmpty()) {
                w->repaint(area);
                dirty.push_back(getLocalArea(w, area));
            }
        }
    }
    for (auto* child : c.getChildren())
        tickTree(*child, dirty);
}

void ZederiaEditor::updateHover() {
    const double now = juce::Time::getMillisecondCounterHiRes();
    auto* candidate = hoverCandidate_.getComponent();
    if (candidate != nullptr && hoverList_->isParentOf(candidate))
        candidate = nullptr; // the list's own amount controls leave it as it is
    if (candidate != nullptr && candidate->modulated() && zui::visibleWithin(*candidate, this) && now - hoverSince_ > 350.0) {
        if (!hoverList_->isVisible() || hoverList_->target() != candidate) {
            if (hoverList_->showFor(*candidate)) {
                const auto at = root_->getLocalArea(candidate, candidate->getLocalBounds());
                const int h = hoverList_->preferredHeight();
                auto box = juce::Rectangle<int>(300, h).withPosition(at.getRight() + 4, at.getY());
                if (box.getRight() > kBaseWidth - 4)
                    box.setX(at.getX() - 304);
                box = box.constrainedWithin(root_->getLocalBounds().reduced(4));
                hoverList_->setBounds(box);
                hoverList_->setVisible(true);
                hoverList_->toFront(false);
            }
        }
    } else if (candidate == nullptr && hoverList_->isVisible() && !hoverList_->isMouseOver(true) && now - hoverLeft_ > 300.0) {
        hoverList_->setVisible(false);
    }
    // While open (the pointer on its target or in the list itself), the list follows the routes:
    // a mute, solo, flip or removal made in it shows at once, and it closes with its last route.
    if (hoverList_->isVisible()) {
        hoverList_->rebuild();
        if (hoverList_->target() == nullptr || hoverList_->rowCount() == 0)
            hoverList_->setVisible(false);
        else if (hoverList_->getHeight() != hoverList_->preferredHeight())
            hoverList_->setSize(hoverList_->getWidth(), hoverList_->preferredHeight());
    }
}

std::vector<juce::Rectangle<int>> ZederiaEditor::tickFrame() {
    std::vector<juce::Rectangle<int>> dirty;
    if (processor_.uiStateRestores() != seenRestores_)
        loadUiState(); // a project was opened while the editor was open
    const bool routesChanged = ctx_.refresh();
    if (processor_.stateGeneration() != seenGeneration_) {
        seenGeneration_ = processor_.stateGeneration();
        for (auto& p : pages_)
            if (p != nullptr)
                p->structureChanged();
        dock_->refreshNames();
        dock_->reloadShapes();
        topBar_->refresh();
        processor_.engine().collectGarbage();
    }
    if (ctx_.session.generation() != seenSession_) {
        seenSession_ = ctx_.session.generation();
        topBar_->refresh();
    }
    if (current_ >= 0 && pages_[static_cast<std::size_t>(current_)] != nullptr)
        tickTree(*pages_[static_cast<std::size_t>(current_)], dirty);
    tickTree(*topBar_, dirty);
    tickTree(*output_, dirty);
    tickTree(*nameplate_, dirty);
    tickTree(*monitor_, dirty);
    if (topBar_->tick())
        dirty.push_back(getLocalArea(&topBar_->cpuText, topBar_->cpuText.getLocalBounds()));
    if (update_->tick() && update_->isVisible())
        dirty.push_back(getLocalArea(update_.get(), update_->getLocalBounds()));
    // The fixed layers under the page (hidden while a page is in full screen).
    tickTree(*dock_, dirty);
    if (dock_->isVisible() && dock_->tickDock())
        dirty.push_back(getLocalArea(dock_.get(), dock_->getLocalBounds()));
    tickTree(*keys_, dirty);
    if (!keys_->isVisible())
        keys_->piano().checkHeld(); // a computer key let go still ends its note
    if (hoverList_->isVisible())
        tickTree(*hoverList_, dirty);
    if (help_->tick())
        dirty.push_back(getLocalArea(help_.get(), help_->getLocalBounds()));
    updateHover();
    if (modMap_.isVisible() && (routesChanged || !dirty.empty())) {
        modMap_.repaint();
        dirty.push_back(getLocalArea(&modMap_, modMap_.getLocalBounds()));
    }
    return dirty;
}

// --- Interface state -----------------------------------------------------------------------------------

void ZederiaEditor::saveUiState() {
    if (processor_.uiStateRestores() != seenRestores_)
        return; // the host restored a project since this editor opened: keep what it restored
    nlohmann::json state = nlohmann::json::object();
    state["page"] = current_;
    state["scale"] = juce::roundToInt(scale() * 100.0f);
    state["selected_source"] = ctx_.selectedSource.toStdString();
    state["modulator"] = dock_->selected().toStdString();
    nlohmann::json pages = nlohmann::json::object();
    for (int i = 0; i < NumPages; ++i) {
        const auto slot = static_cast<std::size_t>(i);
        if (pages_[slot] != nullptr) {
            nlohmann::json s = nlohmann::json::object();
            pages_[slot]->saveState(s);
            pages[std::to_string(i)] = s;
        } else if (!pendingStates_[slot].empty()) { // a page not opened this time keeps its state
            try {
                pages[std::to_string(i)] = nlohmann::json::parse(pendingStates_[slot]);
            } catch (const std::exception&) {
            }
        }
    }
    state["pages"] = pages;
    processor_.setUiState(state.dump());
}

void ZederiaEditor::loadUiState() {
    seenRestores_ = processor_.uiStateRestores();
    int pageId = Synth, percent = 0;
    nlohmann::json pages;
    try {
        const std::string text = processor_.uiState();
        if (!text.empty()) {
            const auto state = nlohmann::json::parse(text);
            pageId = juce::jlimit(0, NumPages - 1, state.value("page", 0));
            percent = state.value("scale", 0);
            ctx_.selectedSource = juce::String(state.value("selected_source", std::string()));
            if (const juce::String modulator(state.value("modulator", std::string())); modulator.isNotEmpty())
                dock_->select(modulator);
            if (state.contains("pages"))
                pages = state["pages"];
        }
    } catch (const std::exception&) {
    }
    setScalePercent(percent > 0 ? percent : 100); // the resize limits may already have set a size
    fitPending_ = true; // once on a screen: never larger than the screen
    // Pages already made take their state now; the others when they are first shown (page()).
    for (auto& pending : pendingStates_)
        pending.clear();
    if (pages.is_object())
        for (const auto& [key, value] : pages.items()) {
            const int i = std::atoi(key.c_str());
            if (i < 0 || i >= NumPages || !value.is_object())
                continue;
            if (auto& made = pages_[static_cast<std::size_t>(i)]; made != nullptr)
                made->loadState(value);
            else
                pendingStates_[static_cast<std::size_t>(i)] = value.dump();
        }
    showPage(pageId);
}

juce::Component& ZederiaEditor::content() { return *root_; }

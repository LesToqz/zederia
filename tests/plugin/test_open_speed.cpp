// How quickly the interface opens. Hosts such as FL Studio make a new editor each time their window
// opens (a click on the channel), so an editor must be quick to make and to paint every time: it
// builds only the page it shows (the others take their saved state when first shown), the drawings
// that look the same in every editor are kept for the next one, and the preset folders are read
// once and kept, so the LIBRARY page, the preset arrows and the palette do not read them again.
#include "../support/TestUtil.h"
#include "PluginEditor.h"
#include "PluginProcessor.h"
#include "Prefs.h"
#include "ui/Audit.h"
#include "ui/LibraryPage.h"
#include "ui/Theme.h"
#include "ui/Widgets.h"
#include "zederia/content/PresetIndex.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <vector>

namespace {

double msSince(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

#ifdef NDEBUG
constexpr bool kBudgetsApply = true;
#else
constexpr bool kBudgetsApply = false;
#endif

juce::File tempFolder(const char* name) {
    const juce::File folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile(juce::String(name) + juce::Uuid().toString());
    folder.createDirectory();
    return folder;
}

// Preferences of the test in a folder of its own (the processor keeps the preset index beside them),
// removed with the test; the tests after it go back to the ones before.
struct PrivatePrefs {
    juce::File previous = Prefs::file();
    juce::File folder = tempFolder("zederia_test_speed_prefs_");
    PrivatePrefs() { Prefs::useFile(folder.getChildFile("settings.json")); }
    ~PrivatePrefs() {
        Prefs::useFile(previous);
        zed::setPresetIndexFile({}); // the next processor names its own
        folder.deleteRecursively();
    }
};

// A processor whose content is the repository's factory presets and, in the user folder, the copy
// of them the installer leaves in Documents.
struct Instrument {
    juce::File factory = tempFolder("zederia_test_speed_factory_"), user = tempFolder("zederia_test_speed_user_");
    ZederiaProcessor processor;
    explicit Instrument(bool withPresets) {
        if (withPresets) {
            const juce::File presets = juce::File(juce::String(ZED_CONTENT_DIR)).getChildFile("presets");
            presets.copyDirectoryTo(factory.getChildFile("Presets"));
            presets.copyDirectoryTo(user.getChildFile("Presets"));
        }
        processor.setPlayConfigDetails(0, 2, 48000.0, 512);
        processor.prepareToPlay(48000.0, 512);
        processor.setContentFolders(factory.getFullPathName().toStdString(), user.getFullPathName().toStdString());
    }
    ~Instrument() {
        factory.deleteRecursively();
        user.deleteRecursively();
    }
};

juce::Image paint(juce::Component& c, float scale, bool direct = false) {
    juce::Image image(juce::Image::ARGB, juce::roundToInt(static_cast<float>(c.getWidth()) * scale), juce::roundToInt(static_cast<float>(c.getHeight()) * scale), true,
                      juce::SoftwareImageType());
    juce::Graphics g(image);
    g.addTransform(juce::AffineTransform::scale(scale));
    if (direct)
        zui::AuditRecorder::start(); // nothing comes from a kept drawing while an audit records
    c.paintEntireComponent(g, true);
    if (direct) {
        zui::AuditRecorder::stop();
        (void)zui::AuditRecorder::take();
    }
    return image;
}

ZederiaEditor& editorOf(std::unique_ptr<juce::AudioProcessorEditor>& base) {
    auto* editor = dynamic_cast<ZederiaEditor*>(base.get());
    REQUIRE(editor != nullptr);
    return *editor;
}

} // namespace

TEST_CASE("speed: a new editor builds only the page it shows, and the others keep their state", "[editor][open]") {
    const PrivatePrefs prefs; // first: it goes last, after the instrument
    Instrument instrument(false);
    instrument.user.getChildFile("Presets").getChildFile("Tests").createDirectory();
    std::unique_ptr<juce::AudioProcessorEditor> base(instrument.processor.createEditor());
    {
        auto& editor = editorOf(base);
        editor.showPage(ZederiaEditor::Library);
        auto& library = dynamic_cast<zui::LibraryPage&>(editor.page(ZederiaEditor::Library));
        library.setFolder("Tests");
        library.setQuery("warm");
        editor.showPage(ZederiaEditor::Fx);
    }
    for (int reopen = 0; reopen < 2; ++reopen) { // the state survives editors that never show the page
        base.reset();
        base.reset(instrument.processor.createEditor());
        auto& editor = editorOf(base);
        CHECK(editor.currentPage() == ZederiaEditor::Fx);
        CHECK(editor.pageMade(ZederiaEditor::Fx));
        for (const int page : {ZederiaEditor::Synth, ZederiaEditor::Mod, ZederiaEditor::Table, ZederiaEditor::Play, ZederiaEditor::Library, ZederiaEditor::Agent})
            CHECK_FALSE(editor.pageMade(page));
    }
    auto& editor = editorOf(base);
    editor.showPage(ZederiaEditor::Library);
    auto& library = dynamic_cast<zui::LibraryPage&>(editor.page(ZederiaEditor::Library));
    CHECK(library.folder() == "Tests");
    editor.saveUiState();
    CHECK(juce::String(instrument.processor.uiState()).contains("warm"));
}

TEST_CASE("speed: a second editor takes the drawings of the first, and they look as drawn", "[editor][open]") {
    const PrivatePrefs prefs; // first: it goes last, after the instrument
    Instrument instrument(false);
    zui::CachedDrawing::clearShared();
    std::unique_ptr<juce::AudioProcessorEditor> base(instrument.processor.createEditor());
    (void)paint(*base, 1.5f);
    const int kept = zui::CachedDrawing::sharedCount();
    CHECK(kept > 50); // panels, knobs, chips, the keyboard bed, the wavetables
    base.reset(instrument.processor.createEditor());
    const juce::Image fromKept = paint(*base, 1.5f);
    CHECK(zui::CachedDrawing::sharedCount() == kept); // nothing new to draw
    // Against the same editor drawn with nothing kept: the same picture, give or take the
    // antialiasing of edges (a kept knob may sit up to half a pixel off, never blurred).
    const juce::Image direct = paint(*base, 1.5f, true);
    int far = 0;
    for (int y = 0; y < direct.getHeight(); ++y)
        for (int x = 0; x < direct.getWidth(); ++x) {
            const auto a = direct.getPixelAt(x, y), b = fromKept.getPixelAt(x, y);
            const int d = std::max({std::abs(a.getRed() - b.getRed()), std::abs(a.getGreen() - b.getGreen()), std::abs(a.getBlue() - b.getBlue())});
            far += d > 64 ? 1 : 0;
        }
    INFO(far << " pixels of " << direct.getWidth() * direct.getHeight() << " differ by more than a quarter");
    CHECK(far < direct.getWidth() * direct.getHeight() / 100);
}

TEST_CASE("speed: the preset folders are read once, and the editor opens and shows the library quickly", "[editor][perf][open]") {
    const PrivatePrefs prefs; // first: it goes last, after the instrument
    Instrument instrument(true);
    const std::string factory = instrument.factory.getFullPathName().toStdString(), user = instrument.user.getFullPathName().toStdString();
    auto t0 = std::chrono::steady_clock::now();
    const auto first = zed::scanPresets(factory, user);
    const double firstMs = msSince(t0);
    t0 = std::chrono::steady_clock::now();
    const auto again = zed::scanPresets(factory, user);
    const double againMs = msSince(t0);
    std::printf("preset folders (%d presets, their copies in Documents left out): first read %.0f ms, again %.1f ms\n", static_cast<int>(first.size()),
                firstMs, againMs);
    REQUIRE(first.size() == again.size());
    CHECK(first.size() > 100);
    for (const auto& p : again)
        CHECK(p.factory); // the copies in Documents are the factory presets
    // A new session (the host started again): what was read comes from the index file the
    // processor keeps beside the settings, and only presets changed since are read.
    const juce::File index = Prefs::file().getSiblingFile("PresetIndex.json");
    REQUIRE(index.existsAsFile());
    zed::setPresetIndexFile(index.getSiblingFile("Other.json").getFullPathName().toStdString()); // forgets this session's reading
    zed::setPresetIndexFile(index.getFullPathName().toStdString());
    t0 = std::chrono::steady_clock::now();
    const auto session = zed::scanPresets(factory, user);
    const double sessionMs = msSince(t0);
    std::printf("the first read in a new session, from %s: %.1f ms\n", index.getFileName().toRawUTF8(), sessionMs);
    CHECK(session.size() == first.size());

    std::unique_ptr<juce::AudioProcessorEditor> base;
    const auto open = [&] {
        base.reset();
        const auto start = std::chrono::steady_clock::now();
        base.reset(instrument.processor.createEditor());
        (void)paint(*base, 1.5f);
        return msSince(start);
    };
    open(); // the first in the process also fills the font and glyph caches
    editorOf(base).showPage(ZederiaEditor::Library);
    editorOf(base).showPage(ZederiaEditor::Synth);
    std::vector<double> times;
    for (int i = 0; i < 3; ++i)
        times.push_back(open());
    std::sort(times.begin(), times.end());
    t0 = std::chrono::steady_clock::now();
    editorOf(base).showPage(ZederiaEditor::Library);
    (void)paint(*base, 1.5f);
    const double libraryMs = msSince(t0);
    std::printf("opening the editor again (made and painted at 150 %%): %.0f ms; the LIBRARY page first shown: %.0f ms\n", times[1], libraryMs);
    CHECK(dynamic_cast<zui::LibraryPage&>(editorOf(base).page(ZederiaEditor::Library)).resultCount() == static_cast<int>(first.size()));
    if (kBudgetsApply) {
        CHECK(againMs < 250.0);   // was the whole first read again: several seconds
        CHECK(sessionMs < 250.0); // was the whole first read
        CHECK(times[1] < 600.0);  // was seconds once the LIBRARY page had been opened
        CHECK(libraryMs < 600.0); // was seconds
    }
}

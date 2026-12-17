// Inside a host the keyboard goes back to the host's window (ui/HostKeys.h). Real windows, kept off
// the screen: a stand-in for the host's window and a plug-in window inside it, as the VST3 wrapper
// makes one.
#include "ui/HostKeys.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <initializer_list>
#include <iterator>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

TEST_CASE("host keys: the keyboard goes back to the host's window unless a text field is being typed in", "[editor][focus][host]") {
    juce::Component host; // the host's window
    host.setBounds(-4000, -4000, 400, 300);
    host.addToDesktop(0);
    host.setVisible(true);
    REQUIRE(host.getPeer() != nullptr);

    juce::Component plugin; // the plug-in's window inside it
    juce::TextEditor field("name");
    juce::TextEditor preview("preview");
    preview.setReadOnly(true);
    juce::Component knob;
    knob.setWantsKeyboardFocus(true);
    plugin.setBounds(0, 0, 300, 200);
    field.setBounds(10, 10, 120, 24);
    preview.setBounds(10, 40, 120, 24);
    knob.setBounds(10, 80, 40, 40);
    for (juce::Component* c : {static_cast<juce::Component*>(&field), static_cast<juce::Component*>(&preview), &knob})
        plugin.addAndMakeVisible(c);
    plugin.addToDesktop(0, host.getPeer()->getNativeHandle());
    plugin.setVisible(true);
    REQUIRE(plugin.getPeer() != nullptr);
    const auto pluginWindow = static_cast<HWND>(plugin.getPeer()->getNativeHandle());
    const auto hostWindow = static_cast<HWND>(host.getPeer()->getNativeHandle());
    REQUIRE(GetAncestor(pluginWindow, GA_ROOT) == hostWindow);

    // Typing a name: the plug-in keeps the keyboard.
    field.grabKeyboardFocus();
    REQUIRE(field.hasKeyboardFocus(false));
    CHECK(zui::typingIn(plugin));
    // A read-only text and a control are not typing.
    preview.grabKeyboardFocus();
    CHECK_FALSE(zui::typingIn(plugin));
    knob.grabKeyboardFocus();
    REQUIRE(knob.hasKeyboardFocus(false));
    CHECK(GetFocus() == pluginWindow);
    CHECK_FALSE(zui::typingIn(plugin));

    // Given back: no part has it, and the host's window has the keyboard (Space reaches the host).
    zui::giveKeysToHost(plugin);
    CHECK(juce::Component::getCurrentlyFocusedComponent() == nullptr);
    CHECK(GetFocus() == hostWindow);
    // Nothing to give back: nothing changes.
    zui::giveKeysToHost(plugin);
    CHECK(GetFocus() == hostWindow);

    plugin.removeFromDesktop();
    host.removeFromDesktop();
}

namespace {

// The keyboard hook's flags for a key going down and coming up (bit 31), as Windows sends them.
constexpr std::int64_t kPress = 0x00000001, kRelease = 0xC0000001;

// Runs what is waiting on the message thread (the steps are sent asynchronously).
void pump() {
    for (int round = 0; round < 5; ++round) {
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        Sleep(10);
    }
}

} // namespace

TEST_CASE("host keys: a menu stays open while the keyboard would go back to the host", "[editor][focus][host][menu]") {
    // Inside FL Studio every dropdown and right-click menu closed as it opened: the click had given
    // the plug-in's window the keyboard, and giving it back to the host took it from the window the
    // menu came from, which JUCE reads as a click outside the menu.
    juce::Component host;
    host.setBounds(-4000, -4000, 400, 300);
    host.addToDesktop(0);
    host.setVisible(true);
    REQUIRE(host.getPeer() != nullptr);

    juce::Component plugin;
    juce::Component choice; // a dropdown
    choice.setWantsKeyboardFocus(true);
    plugin.setBounds(0, 0, 300, 200);
    choice.setBounds(10, 10, 120, 24);
    plugin.addAndMakeVisible(choice);
    plugin.addToDesktop(0, host.getPeer()->getNativeHandle());
    plugin.setVisible(true);
    REQUIRE(plugin.getPeer() != nullptr);
    const auto pluginWindow = static_cast<HWND>(plugin.getPeer()->getNativeHandle());
    const auto hostWindow = static_cast<HWND>(host.getPeer()->getNativeHandle());

    choice.grabKeyboardFocus(); // the click gave the plug-in's window the keyboard
    REQUIRE(GetFocus() == pluginWindow);
    int result = -1;
    juce::PopupMenu menu;
    menu.addItem(1, "Hall");
    menu.addItem(2, "Plate");
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&choice), [&](int r) { result = r; });
    auto* open = juce::Component::getCurrentlyModalComponent();
    REQUIRE(open != nullptr);

    // The editor gives the keyboard back after the click and in every frame: not while a menu is open.
    // (Checked before the message loop runs: JUCE's menus close themselves when another program is in
    // front, as the tests run.)
    zui::giveKeysToHost(plugin);
    CHECK(result == -1);
    CHECK(juce::Component::getCurrentlyModalComponent() == open);
    CHECK(GetFocus() == pluginWindow);

    // Once it has closed, the keyboard goes back to the host.
    juce::PopupMenu::dismissAllActiveMenus();
    pump();
    CHECK(result == 0);
    CHECK(juce::Component::getCurrentlyModalComponent() == nullptr);
    zui::giveKeysToHost(plugin);
    CHECK(juce::Component::getCurrentlyFocusedComponent() == nullptr);
    CHECK(GetFocus() == hostWindow);

    plugin.removeFromDesktop();
    host.removeFromDesktop();
}

TEST_CASE("host keys: Up and Down switch presets after a click in the plug-in, every other key stays the host's", "[editor][focus][host]") {
    // A host's window that is not one of the plug-in's own. (Keys posted in a test never reach the
    // keyboard hook, which Windows calls for real key presses only; real ones would go to the user's
    // window in front, so the hook's handling is called as Windows calls it.)
    const HWND hostWindow = CreateWindowExW(0, L"STATIC", L"host", WS_OVERLAPPEDWINDOW, -4000, -4000, 400, 300, nullptr, nullptr,
                                            GetModuleHandleW(nullptr), nullptr);
    REQUIRE(hostWindow != nullptr);
    ShowWindow(hostWindow, SW_SHOWNA);

    juce::Component plugin;
    juce::TextEditor field("search");
    plugin.setBounds(0, 0, 300, 200);
    field.setBounds(10, 10, 120, 24);
    plugin.addAndMakeVisible(field);
    plugin.addToDesktop(0, hostWindow);
    plugin.setVisible(true);
    REQUIRE(plugin.getPeer() != nullptr);
    const auto pluginWindow = static_cast<HWND>(plugin.getPeer()->getNativeHandle());

    std::vector<int> steps;
    {
        zui::PresetKeys keys(plugin, [&](int direction) { steps.push_back(direction); });
        CHECK(zui::PresetKeys::hooked()); // the thread's keyboard and mouse hooks are in place
        SetFocus(hostWindow);             // the host has the keyboard, as inside FL Studio
        REQUIRE(GetFocus() == hostWindow);

        // Before any click in the plug-in, the arrows are the host's.
        CHECK_FALSE(zui::PresetKeys::hookKey(VK_DOWN, kPress));
        pump();
        CHECK(steps.empty());

        // A click in the plug-in: Up and Down are taken, press and release, and step once per press
        // (a held key repeats its press); Space, Left and Right are the host's.
        keys.clicked(pluginWindow);
        CHECK(keys.armed());
        CHECK(zui::PresetKeys::hookKey(VK_DOWN, kPress));
        CHECK(zui::PresetKeys::hookKey(VK_DOWN, kRelease));
        CHECK(zui::PresetKeys::hookKey(VK_UP, kPress));
        CHECK(zui::PresetKeys::hookKey(VK_UP, kPress | 0x40000000)); // auto-repeat
        CHECK(zui::PresetKeys::hookKey(VK_UP, kRelease));
        for (const int other : {VK_SPACE, VK_LEFT, VK_RIGHT, static_cast<int>('Z')}) {
            CHECK_FALSE(zui::PresetKeys::hookKey(other, kPress));
            CHECK_FALSE(zui::PresetKeys::hookKey(other, kRelease));
        }
        pump();
        CHECK(steps == std::vector<int>{1, -1, -1});

        // Typing in the plug-in's search field: its own window has the keyboard, nothing is taken.
        field.grabKeyboardFocus();
        REQUIRE(GetFocus() == pluginWindow);
        CHECK_FALSE(zui::PresetKeys::hookKey(VK_DOWN, kPress));
        CHECK_FALSE(zui::PresetKeys::hookKey(VK_DOWN, kRelease));
        SetFocus(hostWindow);

        // One of the plug-in's menus is open while the host has the keyboard: Up and Down are not
        // taken, so the preset does not change behind a dropdown. A Down pressed before the menu
        // opened still has its release taken.
        CHECK(zui::PresetKeys::hookKey(VK_DOWN, kPress));
        {
            juce::PopupMenu menu;
            menu.addItem(1, "Hall");
            menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&field));
            REQUIRE(juce::Component::getCurrentlyModalComponent() != nullptr);
            CHECK(zui::PresetKeys::hookKey(VK_DOWN, kRelease));
            CHECK_FALSE(zui::PresetKeys::hookKey(VK_DOWN, kPress));
            CHECK_FALSE(zui::PresetKeys::hookKey(VK_DOWN, kRelease));
            CHECK_FALSE(zui::PresetKeys::hookKey(VK_UP, kPress));
            CHECK_FALSE(zui::PresetKeys::hookKey(VK_UP, kRelease));
            juce::PopupMenu::dismissAllActiveMenus();
        }
        pump();
        CHECK(steps == std::vector<int>{1, -1, -1, 1});

        // A click anywhere else in the host: the arrows are the host's again.
        keys.clicked(hostWindow);
        CHECK_FALSE(keys.armed());
        CHECK_FALSE(zui::PresetKeys::hookKey(VK_DOWN, kPress));
        pump();
        CHECK(steps.size() == 4);
    }
    // Gone with the editor: the hooks are removed and nothing is taken.
    CHECK_FALSE(zui::PresetKeys::hooked());
    CHECK_FALSE(zui::PresetKeys::hookKey(VK_DOWN, kPress));

    plugin.removeFromDesktop();
    DestroyWindow(hostWindow);
}

namespace {

// Keys held as this thread's keyboard state has them (what the hook reads), until it goes.
class KeysHeld {
public:
    explicit KeysHeld(std::initializer_list<int> keys) {
        GetKeyboardState(saved_);
        BYTE now[256];
        std::copy(std::begin(saved_), std::end(saved_), std::begin(now));
        for (const int k : keys)
            now[k] = 0x80;
        SetKeyboardState(now);
    }
    ~KeysHeld() { SetKeyboardState(saved_); }
    KeysHeld(const KeysHeld&) = delete;
    KeysHeld& operator=(const KeysHeld&) = delete;

private:
    BYTE saved_[256] = {};
};

} // namespace

TEST_CASE("host keys: after a click in Zederia the piano roll's editing keys are taken for it, Space stays the host's", "[editor][focus][host][clip]") {
    const HWND hostWindow = CreateWindowExW(0, L"STATIC", L"host", WS_OVERLAPPEDWINDOW, -4000, -4000, 400, 300, nullptr, nullptr,
                                            GetModuleHandleW(nullptr), nullptr);
    REQUIRE(hostWindow != nullptr);
    ShowWindow(hostWindow, SW_SHOWNA);
    juce::Component plugin;
    plugin.setBounds(0, 0, 300, 200);
    plugin.addToDesktop(0, hostWindow);
    plugin.setVisible(true);
    REQUIRE(plugin.getPeer() != nullptr);
    const auto pluginWindow = static_cast<HWND>(plugin.getPeer()->getNativeHandle());

    struct Call {
        int code;
        bool ctrl, shift, repeat;
    };
    std::vector<Call> calls;
    std::vector<int> steps;
    bool take = true;
    {
        zui::PresetKeys keys(plugin, [&](int direction) { steps.push_back(direction); });
        keys.setEditingKeys([&](int code, bool ctrl, bool shift, bool repeat) {
            calls.push_back({code, ctrl, shift, repeat});
            return take;
        });
        SetFocus(hostWindow);
        // Before a click in Zederia the keys are the host's.
        {
            const KeysHeld ctrl{VK_CONTROL, VK_LCONTROL};
            CHECK_FALSE(zui::PresetKeys::hookKey('C', kPress));
            CHECK_FALSE(zui::PresetKeys::hookKey('C', kRelease));
        }
        CHECK(calls.empty());
        keys.clicked(pluginWindow);
        {
            // Ctrl+C, and a held Ctrl+V: taken, press and release, the repeat passed on as one.
            const KeysHeld ctrl{VK_CONTROL, VK_LCONTROL};
            CHECK(zui::PresetKeys::hookKey('C', kPress));
            CHECK(zui::PresetKeys::hookKey('C', kRelease));
            CHECK(zui::PresetKeys::hookKey('V', kPress));
            CHECK(zui::PresetKeys::hookKey('V', kPress | 0x40000000));
            CHECK(zui::PresetKeys::hookKey('V', kRelease));
            CHECK(zui::PresetKeys::hookKey('B', kPress));
            CHECK(zui::PresetKeys::hookKey('B', kRelease));
            CHECK_FALSE(zui::PresetKeys::hookKey(VK_DELETE, kPress)); // Delete with Ctrl is no editing key
        }
        REQUIRE(calls.size() == 4);
        CHECK((calls[0].code == 'C' && calls[0].ctrl && !calls[0].repeat));
        CHECK((calls[1].code == 'V' && !calls[1].repeat));
        CHECK((calls[2].code == 'V' && calls[2].repeat));
        CHECK(calls[3].code == 'B');
        // Delete and an arrow, as juce::KeyPress codes: the arrow is the roll's, not a preset step.
        CHECK(zui::PresetKeys::hookKey(VK_DELETE, kPress));
        CHECK(zui::PresetKeys::hookKey(VK_DELETE, kRelease));
        CHECK(zui::PresetKeys::hookKey(VK_UP, kPress));
        CHECK(zui::PresetKeys::hookKey(VK_UP, kRelease));
        REQUIRE(calls.size() == 6);
        CHECK(calls[4].code == juce::KeyPress::deleteKey);
        CHECK(calls[5].code == juce::KeyPress::upKey);
        pump();
        CHECK(steps.empty());
        // Space, and a letter without Ctrl (the host's typing keyboard), stay the host's.
        CHECK_FALSE(zui::PresetKeys::hookKey(VK_SPACE, kPress));
        CHECK_FALSE(zui::PresetKeys::hookKey(VK_SPACE, kRelease));
        CHECK_FALSE(zui::PresetKeys::hookKey('C', kPress));
        CHECK_FALSE(zui::PresetKeys::hookKey('C', kRelease));
        CHECK(calls.size() == 6);
        // Undo and redo (Ctrl+Z, Ctrl+Y, Ctrl+Shift+Z) are the roll's, not the host's own undo.
        {
            const KeysHeld ctrl{VK_CONTROL, VK_LCONTROL};
            CHECK(zui::PresetKeys::hookKey('Z', kPress));
            CHECK(zui::PresetKeys::hookKey('Z', kRelease));
            CHECK(zui::PresetKeys::hookKey('Y', kPress));
            CHECK(zui::PresetKeys::hookKey('Y', kRelease));
        }
        {
            const KeysHeld ctrlShift{VK_CONTROL, VK_LCONTROL, VK_SHIFT, VK_LSHIFT};
            CHECK(zui::PresetKeys::hookKey('Z', kPress));
            CHECK(zui::PresetKeys::hookKey('Z', kRelease));
        }
        REQUIRE(calls.size() == 9);
        CHECK((calls[6].code == 'Z' && calls[6].ctrl && !calls[6].shift));
        CHECK((calls[7].code == 'Y' && calls[7].ctrl));
        CHECK((calls[8].code == 'Z' && calls[8].ctrl && calls[8].shift));
        // The roll leaves Up (nothing selected): Up switches presets, as before.
        take = false;
        CHECK(zui::PresetKeys::hookKey(VK_UP, kPress));
        CHECK(zui::PresetKeys::hookKey(VK_UP, kRelease));
        pump();
        CHECK(steps == std::vector<int>{-1});
        // A click anywhere else in the host: the keys are the host's again.
        take = true;
        keys.clicked(hostWindow);
        CHECK_FALSE(zui::PresetKeys::hookKey(VK_DELETE, kPress));
        CHECK_FALSE(zui::PresetKeys::hookKey(VK_DELETE, kRelease));
    }
    plugin.removeFromDesktop();
    DestroyWindow(hostWindow);
}

TEST_CASE("host keys: Space is taken from the host only while the clip player wants it", "[editor][focus][host][clip]") {
    const HWND hostWindow = CreateWindowExW(0, L"STATIC", L"host", WS_OVERLAPPEDWINDOW, -4000, -4000, 400, 300, nullptr, nullptr,
                                            GetModuleHandleW(nullptr), nullptr);
    REQUIRE(hostWindow != nullptr);
    ShowWindow(hostWindow, SW_SHOWNA);
    juce::Component plugin;
    juce::TextEditor field("name");
    plugin.setBounds(0, 0, 300, 200);
    field.setBounds(10, 10, 120, 24);
    plugin.addAndMakeVisible(field);
    plugin.addToDesktop(0, hostWindow);
    plugin.setVisible(true);
    REQUIRE(plugin.getPeer() != nullptr);
    int asked = 0;
    bool clipPlays = true;
    {
        zui::PresetKeys keys(plugin, [](int) {});
        keys.setSpaceKey([&] {
            ++asked;
            return clipPlays;
        });
        SetFocus(hostWindow);
        // Zederia's clip plays: Space is taken, its repeats and its release too, and asked about once.
        CHECK(zui::PresetKeys::hookKey(VK_SPACE, kPress));
        CHECK(zui::PresetKeys::hookKey(VK_SPACE, kPress | 0x40000000));
        CHECK(zui::PresetKeys::hookKey(VK_SPACE, kRelease));
        CHECK(asked == 1);
        // Nothing plays in Zederia: Space is the host's.
        clipPlays = false;
        CHECK_FALSE(zui::PresetKeys::hookKey(VK_SPACE, kPress));
        CHECK_FALSE(zui::PresetKeys::hookKey(VK_SPACE, kRelease));
        CHECK(asked == 2);
        clipPlays = true;
        {
            // With Ctrl it is another shortcut, the host's.
            const KeysHeld ctrl{VK_CONTROL, VK_LCONTROL};
            CHECK_FALSE(zui::PresetKeys::hookKey(VK_SPACE, kPress));
            CHECK_FALSE(zui::PresetKeys::hookKey(VK_SPACE, kRelease));
        }
        // Typed in Zederia's own field: a space, not taken from it.
        field.grabKeyboardFocus();
        CHECK_FALSE(zui::PresetKeys::hookKey(VK_SPACE, kPress));
        CHECK_FALSE(zui::PresetKeys::hookKey(VK_SPACE, kRelease));
        CHECK(asked == 2);
        SetFocus(hostWindow);
    }
    plugin.removeFromDesktop();
    DestroyWindow(hostWindow);
}

TEST_CASE("host keys: Ctrl+V, Ctrl+C and Ctrl+X in the host reach the clip player, which may take a Ctrl+V", "[editor][focus][host][clip]") {
    const HWND hostWindow = CreateWindowExW(0, L"STATIC", L"host", WS_OVERLAPPEDWINDOW, -4000, -4000, 400, 300, nullptr, nullptr,
                                            GetModuleHandleW(nullptr), nullptr);
    REQUIRE(hostWindow != nullptr);
    ShowWindow(hostWindow, SW_SHOWNA);
    juce::Component plugin;
    juce::TextEditor field("name");
    plugin.setBounds(0, 0, 300, 200);
    field.setBounds(10, 10, 120, 24);
    plugin.addAndMakeVisible(field);
    plugin.addToDesktop(0, hostWindow);
    plugin.setVisible(true);
    REQUIRE(plugin.getPeer() != nullptr);

    std::vector<std::pair<char, void*>> calls;
    bool takePaste = true;
    {
        zui::PresetKeys keys(plugin, [](int) {});
        keys.setHostClipboardKeys([&](char key, void* focus) {
            calls.emplace_back(key, focus);
            return takePaste;
        });
        SetFocus(hostWindow);
        REQUIRE(GetFocus() == hostWindow);
        {
            const KeysHeld ctrl{VK_CONTROL, VK_LCONTROL};
            // Ctrl+V taken: its press once, then its repeats and release without a second call.
            CHECK(zui::PresetKeys::hookKey('V', kPress));
            CHECK(zui::PresetKeys::hookKey('V', kPress | 0x40000000));
            CHECK(zui::PresetKeys::hookKey('V', kRelease));
            REQUIRE(calls.size() == 1);
            CHECK(calls[0] == std::pair<char, void*>('V', hostWindow));
            // Ctrl+C and Ctrl+X are told and go on to the host.
            CHECK_FALSE(zui::PresetKeys::hookKey('C', kPress));
            CHECK_FALSE(zui::PresetKeys::hookKey('C', kRelease));
            CHECK_FALSE(zui::PresetKeys::hookKey('X', kPress));
            CHECK_FALSE(zui::PresetKeys::hookKey('X', kRelease));
            REQUIRE(calls.size() == 3);
            CHECK(calls[1].first == 'C');
            CHECK(calls[2].first == 'X');
            // A Ctrl+V the clip player leaves: the host's, press and release.
            takePaste = false;
            CHECK_FALSE(zui::PresetKeys::hookKey('V', kPress));
            CHECK_FALSE(zui::PresetKeys::hookKey('V', kRelease));
            CHECK(calls.size() == 4);
            takePaste = true;
            // Typing in Zederia's own field: its own keys, nobody is told.
            field.grabKeyboardFocus();
            CHECK_FALSE(zui::PresetKeys::hookKey('V', kPress));
            CHECK_FALSE(zui::PresetKeys::hookKey('V', kRelease));
            CHECK(calls.size() == 4);
            SetFocus(hostWindow);
        }
        {
            // With Shift as well: another shortcut, not a paste.
            const KeysHeld ctrlShift{VK_CONTROL, VK_LCONTROL, VK_SHIFT, VK_LSHIFT};
            CHECK_FALSE(zui::PresetKeys::hookKey('V', kPress));
            CHECK_FALSE(zui::PresetKeys::hookKey('V', kRelease));
        }
        // A V without Ctrl is the host's typing keyboard.
        CHECK_FALSE(zui::PresetKeys::hookKey('V', kPress));
        CHECK_FALSE(zui::PresetKeys::hookKey('V', kRelease));
        CHECK(calls.size() == 4);
    }
    plugin.removeFromDesktop();
    DestroyWindow(hostWindow);
}
#endif

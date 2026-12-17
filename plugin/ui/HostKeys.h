// Inside a host the computer keyboard belongs to the host: Space starts its transport and its
// typing keyboard plays notes. Zederia's window takes the keyboard only while the user types in one
// of its text fields, and hands it back when that ends. Clicks on knobs, buttons, lists and
// presets leave it with the host. The Standalone keeps the keyboard for its shortcuts and computer
// keys, as before.
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace zui {

// Whether clicks leave the keyboard with the host. Set from the processor when an editor's context
// is made; widgets read it as they are made.
bool keysStayWithHost();
void setKeysStayWithHost(bool on);

// Whether the user is typing in a text field inside `root`: an editable one that has the focus.
bool typingIn(const juce::Component& root);

// Takes the keyboard focus from `root`'s parts and, when `root`'s window has the keyboard, gives it
// to the host's window around it (Windows; elsewhere only the first). Nothing while a menu or a
// dialog is open (a modal component): taking the keyboard from under a menu closes it.
void giveKeysToHost(juce::Component& root);

// Inside a host, Up and Down switch presets while the user works in Zederia (from a click in one of
// its windows until a click anywhere else in the host), although the host keeps the keyboard: the
// two keys are taken before the host sees them, and other keys stay the host's, Space among them
// but while Zederia's clip plays (Space then stops it, and the host's transport does not start).
// Hosts ignore the keys a plug-in passes on to them, so Zederia cannot hold the keyboard and pass
// Space along. Nothing is taken while a Zederia window has the keyboard (a text field being typed
// in, a menu), while one of its menus or dialogs is open (the host may have the keyboard then) or
// with Ctrl, Alt or Shift held, but for the one Ctrl+V the clip player takes to paste
// a copied clip into FL Studio's piano roll and the piano roll's own editing keys after a click in
// it. Windows only; elsewhere it does nothing.
class PresetKeys {
public:
    PresetKeys(juce::Component& window, std::function<void(int direction)> step);
    ~PresetKeys();
    PresetKeys(const PresetKeys&) = delete;
    PresetKeys& operator=(const PresetKeys&) = delete;

    bool armed() const { return armed_; }
    // Alt pressed and let go on its own while the user works in Zederia (the clip player's Play and
    // Pause): the host gets the key as well, so its Alt shortcuts work as always. Runs on the
    // message thread.
    void setAltTap(std::function<void()> tap);
    // Ctrl+V, Ctrl+C and Ctrl+X pressed while the host has the keyboard (no Zederia window has it):
    // `key` is 'V', 'C' or 'X' and `focus` the host's window with the keyboard. True takes a Ctrl+V
    // from the host, its repeats and its release with it (the clip player pastes into FL Studio's
    // piano roll); Ctrl+C and Ctrl+X always go on to the host. Called inside the keyboard hook:
    // decide there, and do the work asynchronously.
    void setHostClipboardKeys(std::function<bool(char key, void* focus)> handler);
    // The piano roll's editing keys while the host has the keyboard after a click in Zederia: Ctrl with
    // A, B, C, V, X, Y or Z (Zederia's undo and redo, not the host's), Delete, Backspace, Escape and
    // the arrows, as juce::KeyPress codes. True takes the
    // key from the host (its repeats are passed on too, and its release is taken); the handler acts
    // asynchronously. Called inside the keyboard hook, before Up and Down switch presets.
    void setEditingKeys(std::function<bool(int keyCode, bool ctrl, bool shift, bool repeat)> handler);
    // Space pressed on its own while the host has the keyboard: true takes it from the host, its
    // repeats and its release with it (while Zederia's clip plays, so the host's transport does not
    // start beside it). Called inside the keyboard hook.
    void setSpaceKey(std::function<bool()> handler);
    // What the thread's input hooks call (public for the tests). A mouse button went down over
    // `nativeWindow`. A key went down (again, when `repeat`: held) or up: true when it is taken from
    // the host (its step runs asynchronously, on the message thread). The wheel turned (with Alt held
    // it is no tap).
    void clicked(void* nativeWindow);
    bool key(int virtualKey, bool down, bool repeat = false);
    void wheel() { altAlone_ = false; }

    // For the tests: whether the thread's input hooks are in place, and a key message as the keyboard
    // hook gets it (its virtual key and its lParam flags); true when it is taken from the host.
    static bool hooked();
    static bool hookKey(int virtualKey, std::int64_t flags);

private:
    bool clipboardKey(int virtualKey, bool down, bool repeat);
    bool editingKey(int virtualKey, bool down, bool repeat);
    bool spaceKey(bool down, bool repeat);

    juce::Component::SafePointer<juce::Component> window_;
    std::shared_ptr<std::function<void(int)>> step_;
    bool armed_ = false;
    bool taken_[2] = {false, false}; // Up and Down: their release is taken when their press was
    std::shared_ptr<std::function<void()>> altTap_;
    bool altHeld_ = false, altAlone_ = false; // Alt is down, and nothing else happened since
    double altSince_ = 0.0;
    std::function<bool(char, void*)> clipboardKeys_;
    bool pasteTaken_ = false; // the V of a Ctrl+V taken: its repeats and release are taken too
    std::function<bool(int, bool, bool, bool)> editingKeys_;
    std::vector<int> editTaken_; // editing keys taken while down: their releases are taken too
    std::function<bool()> spaceKey_;
    bool spaceTaken_ = false;
};

} // namespace zui

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "HostKeys.h"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace zui {

namespace {
bool& stayWithHost() {
    static bool on = false;
    return on;
}

// The open editors inside a host; the hooks exist while there is one (all on the message thread).
std::vector<PresetKeys*>& watchers() {
    static std::vector<PresetKeys*> list;
    return list;
}

#ifdef _WIN32
HHOOK keyHook = nullptr, mouseHook = nullptr;

// Called as the host's message loop takes a key message from the thread's queue, before the host
// handles it: returning 1 drops it.
LRESULT CALLBACK onKey(int code, WPARAM wParam, LPARAM lParam) {
    if (code == HC_ACTION && PresetKeys::hookKey(static_cast<int>(wParam), static_cast<std::int64_t>(lParam)))
        return 1;
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

// Only watches: every click goes on to its window.
LRESULT CALLBACK onMouse(int code, WPARAM wParam, LPARAM lParam) {
    if (code == HC_ACTION) {
        switch (wParam) {
        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN:
        case WM_MBUTTONDOWN:
        case WM_XBUTTONDOWN:
        case WM_NCLBUTTONDOWN:
        case WM_NCRBUTTONDOWN:
        case WM_NCMBUTTONDOWN:
        case WM_NCXBUTTONDOWN:
            for (auto* w : watchers())
                w->clicked(reinterpret_cast<const MOUSEHOOKSTRUCT*>(lParam)->hwnd);
            break;
        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL:
            for (auto* w : watchers())
                w->wheel();
            break;
        default:
            break;
        }
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

// One of this plug-in's own windows: the editor, a menu or a dialog it opened.
bool ownWindow(HWND h) {
    if (h == nullptr)
        return false;
    for (int i = juce::ComponentPeer::getNumPeers(); --i >= 0;)
        if (auto* peer = juce::ComponentPeer::getPeer(i); peer != nullptr) {
            const auto w = static_cast<HWND>(peer->getNativeHandle());
            if (w == h || IsChild(w, h))
                return true;
        }
    return false;
}
#endif
} // namespace

PresetKeys::PresetKeys(juce::Component& window, std::function<void(int)> step)
    : window_(&window), step_(std::make_shared<std::function<void(int)>>(std::move(step))) {
    watchers().push_back(this);
#ifdef _WIN32
    if (keyHook == nullptr)
        keyHook = SetWindowsHookExW(WH_KEYBOARD, onKey, nullptr, GetCurrentThreadId());
    if (mouseHook == nullptr)
        mouseHook = SetWindowsHookExW(WH_MOUSE, onMouse, nullptr, GetCurrentThreadId());
#endif
}

PresetKeys::~PresetKeys() {
    auto& list = watchers();
    list.erase(std::remove(list.begin(), list.end(), this), list.end());
#ifdef _WIN32
    if (list.empty()) {
        if (keyHook != nullptr)
            UnhookWindowsHookEx(keyHook);
        if (mouseHook != nullptr)
            UnhookWindowsHookEx(mouseHook);
        keyHook = mouseHook = nullptr;
    }
#endif
}

bool PresetKeys::hooked() {
#ifdef _WIN32
    return keyHook != nullptr && mouseHook != nullptr;
#else
    return false;
#endif
}

bool PresetKeys::hookKey(int virtualKey, std::int64_t flags) {
    const auto bits = static_cast<std::uint64_t>(flags);
    const bool down = (bits & 0x80000000u) == 0;   // bit 31: the key is going up
    const bool repeat = down && (bits & 0x40000000u) != 0; // bit 30: it was down already (held)
    for (auto* w : watchers())
        if (w->key(virtualKey, down, repeat))
            return true;
    return false;
}

void PresetKeys::setAltTap(std::function<void()> tap) { altTap_ = std::make_shared<std::function<void()>>(std::move(tap)); }

void PresetKeys::setHostClipboardKeys(std::function<bool(char, void*)> handler) { clipboardKeys_ = std::move(handler); }

void PresetKeys::setEditingKeys(std::function<bool(int, bool, bool, bool)> handler) { editingKeys_ = std::move(handler); }

void PresetKeys::setSpaceKey(std::function<bool()> handler) { spaceKey_ = std::move(handler); }

bool PresetKeys::spaceKey([[maybe_unused]] bool down, [[maybe_unused]] bool repeat) {
#ifdef _WIN32
    if (!down || repeat) { // the rest of a press: taken with it
        const bool taken = spaceTaken_;
        if (!down)
            spaceTaken_ = false;
        return taken;
    }
    spaceTaken_ = false;
    if (spaceKey_ == nullptr || GetKeyState(VK_CONTROL) < 0 || GetKeyState(VK_MENU) < 0 || GetKeyState(VK_SHIFT) < 0 ||
        GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0)
        return false;
    if (ownWindow(GetFocus()))
        return false; // a Zederia window has the keyboard: a space typed there
    spaceTaken_ = spaceKey_();
    return spaceTaken_;
#else
    return false;
#endif
}

bool PresetKeys::editingKey([[maybe_unused]] int virtualKey, [[maybe_unused]] bool down, [[maybe_unused]] bool repeat) {
#ifdef _WIN32
    int code = 0;
    bool letter = false;
    switch (virtualKey) {
    case VK_DELETE: code = juce::KeyPress::deleteKey; break;
    case VK_BACK: code = juce::KeyPress::backspaceKey; break;
    case VK_ESCAPE: code = juce::KeyPress::escapeKey; break;
    case VK_LEFT: code = juce::KeyPress::leftKey; break;
    case VK_RIGHT: code = juce::KeyPress::rightKey; break;
    case VK_UP: code = juce::KeyPress::upKey; break;
    case VK_DOWN: code = juce::KeyPress::downKey; break;
    case 'A': case 'B': case 'C': case 'V': case 'X': case 'Y': case 'Z':
        code = virtualKey;
        letter = true;
        break;
    default: return false;
    }
    const auto taken = std::find(editTaken_.begin(), editTaken_.end(), virtualKey);
    if (!down) { // the release of a key taken goes with it
        if (taken == editTaken_.end())
            return false;
        editTaken_.erase(taken);
        return true;
    }
    if (repeat && taken != editTaken_.end()) { // held: the roll decides whether it acts again
        if (editingKeys_ != nullptr)
            editingKeys_(code, GetKeyState(VK_CONTROL) < 0, GetKeyState(VK_SHIFT) < 0, true);
        return true;
    }
    if (editingKeys_ == nullptr || !armed_ || window_ == nullptr || GetKeyState(VK_MENU) < 0)
        return false;
    const bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
    if (ctrl != letter || GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0)
        return false; // the letters with Ctrl, the other keys without
    if (ownWindow(GetFocus()))
        return false; // a Zederia window has the keyboard and reads its own keys
    if (!editingKeys_(code, ctrl, shift, false))
        return false;
    if (taken == editTaken_.end())
        editTaken_.push_back(virtualKey);
    return true;
#else
    return false;
#endif
}

bool PresetKeys::clipboardKey([[maybe_unused]] int virtualKey, [[maybe_unused]] bool down, [[maybe_unused]] bool repeat) {
#ifdef _WIN32
    const bool paste = virtualKey == 'V';
    if (!down || repeat) { // the rest of a press: taken with it
        const bool taken = paste && pasteTaken_;
        if (paste && !down)
            pasteTaken_ = false;
        return taken;
    }
    if (paste)
        pasteTaken_ = false;
    if (clipboardKeys_ == nullptr || GetKeyState(VK_CONTROL) >= 0 || GetKeyState(VK_MENU) < 0 || GetKeyState(VK_SHIFT) < 0 ||
        GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0)
        return false;
    const HWND focus = GetFocus();
    if (focus == nullptr || ownWindow(focus))
        return false; // a Zederia window has the keyboard and reads its own keys
    pasteTaken_ = clipboardKeys_(static_cast<char>(virtualKey), focus) && paste;
    return pasteTaken_;
#else
    return false;
#endif
}

void PresetKeys::clicked([[maybe_unused]] void* nativeWindow) {
    altAlone_ = false; // Alt with a click: no tap
#ifdef _WIN32
    armed_ = ownWindow(static_cast<HWND>(nativeWindow));
#endif
}

bool PresetKeys::key([[maybe_unused]] int virtualKey, [[maybe_unused]] bool down, [[maybe_unused]] bool repeat) {
#ifdef _WIN32
    // A menu or dialog of Zederia's is open: a new press is not taken (Up and Down would switch the
    // preset behind a dropdown). The repeats and release of a key taken before it opened still are.
    if (down && !repeat && juce::Component::getCurrentlyModalComponent() != nullptr && virtualKey != VK_MENU &&
        virtualKey != VK_LMENU && virtualKey != VK_RMENU) {
        altAlone_ = false;
        return false;
    }
    if (virtualKey == VK_MENU || virtualKey == VK_LMENU || virtualKey == VK_RMENU) {
        const double now = juce::Time::getMillisecondCounterHiRes();
        if (down) {
            if (!altHeld_) { // a held key repeats its press
                altHeld_ = altAlone_ = true;
                altSince_ = now;
            }
            return false;
        }
        const bool tap = altHeld_ && altAlone_ && now - altSince_ < 600.0;
        altHeld_ = altAlone_ = false;
        // A Zederia window with the keyboard reads Alt itself (the editor's own tap).
        if (tap && armed_ && altTap_ != nullptr && window_ != nullptr && window_->isShowing() && !ownWindow(GetFocus())) {
            const std::weak_ptr<std::function<void()>> run = altTap_;
            juce::MessageManager::callAsync([run] {
                if (auto r = run.lock())
                    (*r)();
            });
        }
        return false; // Alt stays the host's
    }
    if (down)
        altAlone_ = false; // another key with Alt: a shortcut, not a tap
    if (virtualKey == VK_SPACE)
        return spaceKey(down, repeat);
    if (editingKey(virtualKey, down, repeat))
        return true; // the piano roll's, after a click in it
    if (virtualKey == 'V' || virtualKey == 'C' || virtualKey == 'X')
        return clipboardKey(virtualKey, down, repeat);
    const int which = virtualKey == VK_UP ? 0 : virtualKey == VK_DOWN ? 1 : -1;
    if (which < 0)
        return false;
    const auto i = static_cast<std::size_t>(which);
    if (!down) {
        const bool taken = taken_[i];
        taken_[i] = false;
        return taken;
    }
    if (!armed_ || window_ == nullptr || !window_->isShowing())
        return false;
    if (GetKeyState(VK_CONTROL) < 0 || GetKeyState(VK_MENU) < 0 || GetKeyState(VK_SHIFT) < 0)
        return false;
    if (ownWindow(GetFocus()))
        return false; // a Zederia window has the keyboard and reads its own keys
    taken_[i] = true;
    const std::weak_ptr<std::function<void(int)>> step = step_;
    const int direction = which == 0 ? -1 : 1;
    juce::MessageManager::callAsync([step, direction] {
        if (auto s = step.lock())
            (*s)(direction);
    });
    return true;
#else
    return false;
#endif
}

bool keysStayWithHost() { return stayWithHost(); }
void setKeysStayWithHost(bool on) { stayWithHost() = on; }

bool typingIn(const juce::Component& root) {
    auto* text = dynamic_cast<juce::TextEditor*>(juce::Component::getCurrentlyFocusedComponent());
    return text != nullptr && root.isParentOf(text) && text->isShowing() && text->isEnabled() && !text->isReadOnly();
}

void giveKeysToHost(juce::Component& root) {
    // A menu or dialog is open: it stays where the keyboard is until it closes. A window losing the
    // keyboard under an open menu is, to JUCE, a click outside it, and the menu closes (in FL Studio,
    // which gives a plug-in's window the keyboard when it is clicked, every dropdown and right-click
    // menu closed as it opened).
    if (juce::Component::getCurrentlyModalComponent() != nullptr)
        return;
    if (auto* focused = juce::Component::getCurrentlyFocusedComponent(); focused != nullptr && (focused == &root || root.isParentOf(focused)))
        focused->giveAwayKeyboardFocus();
#ifdef _WIN32
    // Unused keys would only be posted to the host's window, and some hosts (FL Studio) ignore
    // posted keys, so the window itself goes back to the host.
    auto* peer = root.getPeer();
    if (peer == nullptr)
        return;
    const auto own = static_cast<HWND>(peer->getNativeHandle());
    if (own == nullptr || GetFocus() != own)
        return;
    const HWND host = GetAncestor(own, GA_ROOT);
    if (host != nullptr && host != own)
        SetFocus(host);
#endif
}

} // namespace zui

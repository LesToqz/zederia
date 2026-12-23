// A stand-in for FL Studio around a plug-in, for the tests (Windows): windows of FL Studio's classes
// and titles, kept off the screen (its main window, the piano roll with the scroll bars that frame its
// note grid, the playlist and a plug-in's window frame), the piano roll registered as an OLE drop target
// as FL registers its own, with a target that records what a drop brings, and the piano roll's menu with
// File > Copy to MIDI clipboard, as FL Studio 2026's behaves (measured there: sizes, keys, places).
#pragma once

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <ole2.h>
#include <shellapi.h>

#include <juce_core/juce_core.h>

#include <cstring>
#include <utility>
#include <vector>

namespace ztest {

// Takes a copy of a dropped file list (or refuses everything), and counts the calls of a drag.
class RecordingDropTarget final : public IDropTarget {
public:
    bool accept = true;
    // As FL Studio does: while it takes a drop it runs the message loop, for this long (ms).
    int loopInDrop = 0;
    int entered = 0, over = 0, left = 0, drops = 0;
    DWORD dropKeys = 0;
    POINTL at{};
    juce::StringArray files;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if (out == nullptr)
            return E_POINTER;
        if (id == IID_IUnknown || id == IID_IDropTarget) {
            *out = static_cast<IDropTarget*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
    ULONG STDMETHODCALLTYPE Release() override { return --references; } // owned by the stand-in

    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject*, DWORD, POINTL, DWORD* effect) override {
        ++entered;
        *effect = accept ? (*effect & DROPEFFECT_COPY) : DROPEFFECT_NONE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL, DWORD* effect) override {
        ++over;
        *effect = accept ? (*effect & DROPEFFECT_COPY) : DROPEFFECT_NONE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override {
        ++left;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD keys, POINTL point, DWORD* effect) override {
        ++drops;
        dropKeys = keys;
        at = point;
        files.clear();
        FORMATETC format{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM medium{};
        if (data != nullptr && SUCCEEDED(data->GetData(&format, &medium))) {
            const auto list = static_cast<HDROP>(medium.hGlobal);
            const UINT count = DragQueryFileW(list, 0xFFFFFFFF, nullptr, 0);
            for (UINT i = 0; i < count; ++i) {
                std::vector<wchar_t> name(DragQueryFileW(list, i, nullptr, 0) + 1, L'\0');
                DragQueryFileW(list, i, name.data(), static_cast<UINT>(name.size()));
                files.add(juce::String(name.data()));
            }
            ReleaseStgMedium(&medium);
        }
        for (const DWORD until = GetTickCount() + static_cast<DWORD>(loopInDrop); loopInDrop > 0 && GetTickCount() < until;) {
            MSG m;
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
            Sleep(5);
        }
        *effect = accept ? DROPEFFECT_COPY : DROPEFFECT_NONE;
        return S_OK;
    }

    ULONG references = 1;
};

class FakeFlStudio {
public:
    FakeFlStudio() {
        ole_ = OleInitialize(nullptr);
        for (const wchar_t* name : {L"TFruityLoopsMainForm", L"TEventEditForm", L"TQuickScroller", L"TNumBar", L"TPluginForm"}) {
            WNDCLASSEXW c{};
            c.cbSize = sizeof c;
            c.lpfnWndProc = DefWindowProcW;
            c.hInstance = GetModuleHandleW(nullptr);
            c.lpszClassName = name;
            RegisterClassExW(&c); // already there from an earlier stand-in: fine
        }
        for (const wchar_t* name : {L"TNewCaption", L"TQuickPopupMenuWindow"}) {
            WNDCLASSEXW c{};
            c.cbSize = sizeof c;
            c.lpfnWndProc = menuProc;
            c.hInstance = GetModuleHandleW(nullptr);
            c.lpszClassName = name;
            RegisterClassExW(&c);
        }
        current() = this;
        main = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"TFruityLoopsMainForm", L"FL Studio 2026", WS_POPUP, -6000, -6000, 1000,
                               700, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        roll = child(main, L"TEventEditForm", L"Piano roll -", 0, 0, 920, 640);
        caption = child(roll, L"TNewCaption", L"Piano roll -", 6, 0, 900, 24);
        scroller = child(roll, L"TQuickScroller", L"", 72, 24, 800, 20);
        rows = child(roll, L"TNumBar", L"", 880, 44, 20, 420);
        lane = child(roll, L"TNumBar", L"", 880, 500, 20, 100);
        playlist = child(main, L"TEventEditForm", L"Playlist - Arrangement", 0, 0, 920, 640);
        pluginForm = child(main, L"TPluginForm", L"Zederia (Master)", 40, 40, 400, 300); // a plug-in's window frame
        ShowWindow(main, SW_SHOWNA);
        registered_ = SUCCEEDED(RegisterDragDrop(roll, &target));
    }
    ~FakeFlStudio() {
        closeMenus();
        current() = nullptr;
        if (registered_)
            RevokeDragDrop(roll);
        DestroyWindow(main);
        if (SUCCEEDED(ole_))
            OleUninitialize();
    }
    FakeFlStudio(const FakeFlStudio&) = delete;
    FakeFlStudio& operator=(const FakeFlStudio&) = delete;

    bool ready() const { return main != nullptr && roll != nullptr && registered_; }
    static RECT rect(HWND window) {
        RECT r{};
        GetWindowRect(window, &r);
        return r;
    }

    // The piano roll's menu: the MIDI data its copy puts on the clipboard, how tall its File menu is, the
    // keys pressed in it, how often it opened and which item of the File menu was chosen (6: the copy).
    std::vector<std::uint8_t> midi;
    int fileMenuHeight = 222;
    std::vector<int> menuKeys;
    int menuOpened = 0, chosen = -1;
    int openMenus() const { return (menu_ != nullptr ? 1 : 0) + (fileMenu_ != nullptr ? 1 : 0); }

    HWND main = nullptr, roll = nullptr, caption = nullptr, scroller = nullptr, rows = nullptr, lane = nullptr, playlist = nullptr, pluginForm = nullptr;
    RecordingDropTarget target;

    // The F7 presses posted to a window and waiting in this thread's queue, taken out of it.
    static int postedF7(HWND to) {
        int presses = 0;
        MSG m;
        while (PeekMessageW(&m, to, WM_KEYDOWN, WM_KEYUP, PM_REMOVE))
            if (m.message == WM_KEYDOWN && m.wParam == VK_F7)
                ++presses;
        return presses;
    }

private:
    static FakeFlStudio*& current() {
        static FakeFlStudio* fl = nullptr;
        return fl;
    }
    static HWND menu(int x, int height) {
        const HWND w = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST, L"TQuickPopupMenuWindow", L"", WS_POPUP, x, -5900, 275, height, nullptr,
                                       nullptr, GetModuleHandleW(nullptr), nullptr);
        ShowWindow(w, SW_SHOWNA);
        return w;
    }
    void closeMenus() {
        for (HWND* w : {&fileMenu_, &menu_})
            if (*w != nullptr)
                DestroyWindow(std::exchange(*w, nullptr));
    }
    static LRESULT CALLBACK menuProc(HWND window, UINT message, WPARAM w, LPARAM l) {
        if (auto* fl = current(); fl != nullptr) {
            if (message == WM_LBUTTONUP && window == fl->caption && fl->menu_ == nullptr && LOWORD(l) < 24) {
                ++fl->menuOpened;
                fl->item_ = -1;
                fl->menu_ = menu(-5900, 440);
                return 0;
            }
            if (message == WM_KEYDOWN && (window == fl->menu_ || window == fl->fileMenu_)) {
                fl->menuKey(static_cast<int>(w));
                return 0;
            }
        }
        return DefWindowProcW(window, message, w, l);
    }
    void menuKey(int key) {
        menuKeys.push_back(key);
        const int items = fileMenu_ != nullptr ? 8 : 16;
        if (key == VK_DOWN)
            item_ = (item_ + 1) % items;
        else if (key == VK_UP)
            item_ = (item_ + items - 1) % items;
        else if (key == VK_RIGHT && fileMenu_ == nullptr && item_ == 0) {
            fileMenu_ = menu(-5600, fileMenuHeight);
            item_ = 0;
        } else if (key == VK_ESCAPE) {
            DestroyWindow(std::exchange(fileMenu_ != nullptr ? fileMenu_ : menu_, nullptr));
        } else if (key == VK_RETURN && fileMenu_ != nullptr) {
            chosen = item_;
            closeMenus();
            if (chosen == 6 && !midi.empty() && OpenClipboard(nullptr) != 0) {
                EmptyClipboard();
                HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, midi.size());
                std::memcpy(GlobalLock(memory), midi.data(), midi.size());
                GlobalUnlock(memory);
                SetClipboardData(RegisterClipboardFormatW(L"Standard MIDI File"), memory);
                CloseClipboard();
            }
        }
    }
    HWND menu_ = nullptr, fileMenu_ = nullptr;
    int item_ = -1;

    static HWND child(HWND parent, const wchar_t* cls, const wchar_t* title, int x, int y, int w, int h) {
        return CreateWindowExW(0, cls, title, WS_CHILD | WS_VISIBLE, x, y, w, h, parent, nullptr, GetModuleHandleW(nullptr), nullptr);
    }

    HRESULT ole_ = E_FAIL;
    bool registered_ = false;
};

// Runs what waits on the message thread (work sent there asynchronously).
inline void pumpMessages() {
    for (int round = 0; round < 5; ++round) {
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        Sleep(10);
    }
}

} // namespace ztest

#endif

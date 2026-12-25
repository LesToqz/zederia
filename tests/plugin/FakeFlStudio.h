// A stand-in for FL Studio around a plug-in, for the tests (Windows): windows of FL Studio's classes
// and titles, kept off the screen (its main window, the piano roll with the scroll bars that frame its
// note grid, the playlist and a plug-in's window frame), the piano roll registered as an OLE drop target
// as FL registers its own, with a target that records what a drop brings, the piano roll's menu with
// File > Copy to MIDI clipboard and the import window with the notes of the pattern behind it, as FL
// Studio 2026's behave (measured there: sizes, keys, places, colours).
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

#include "zederia/midi/MidiFile.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <functional>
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
    std::function<void(const juce::File&)> take; // what FL does with a file dropped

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
        if (accept && take != nullptr && !files.isEmpty())
            take(juce::File(files[0]));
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
        for (const wchar_t* name : {L"TMIDIImportForm", L"TVectorPanel"}) {
            WNDCLASSEXW c{};
            c.cbSize = sizeof c;
            c.lpfnWndProc = importProc;
            c.hInstance = GetModuleHandleW(nullptr);
            c.lpszClassName = name;
            RegisterClassExW(&c);
        }
        current() = this;
        target.take = [this](const juce::File& file) { importFile(file); };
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
        closeImport(false);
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

    // The keys of the notes in the pattern the piano roll shows. A MIDI file of one track dropped there
    // comes in at once, over them. For one of several FL's import window opens, inside the drop's call, and
    // its notes come in when that is accepted: over those there, unless its blend switch is on. Its time
    // signatures switch is on at first and leaves a marker.
    std::vector<int> pattern;
    int importOpened = 0, signatureMarkers = 0;
    enum class Looks { Known, Taller, Dark } importLooks = Looks::Known; // another version's window, or another skin's
    // The person answers the window after this long (ms), with blending as they like it. 0: they leave it.
    DWORD personAfter = 0;
    bool personBlends = true;
    bool importOpen() const { return import_ != nullptr; }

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

    // --- The import window: 386 x 290 at 100 %, here at 150 %, its switches drawn in a panel ---------------
    enum Switch { Blend, Realign, Signatures, Silent };
    static constexpr int kPanelX = 12, kPanelY = 42, kAccept = 4;
    static constexpr POINT kSwitches[] = {{31, 271}, {31, 302}, {31, 334}, {263, 334}}; // the lamps' middles in the window
    static constexpr RECT kAcceptButton{467, 375, 569, 424};
    static constexpr int kFadeSteps = 4; // a lamp takes a moment to change, 30 ms a step

    void importFile(const juce::File& file) {
        juce::MemoryBlock data;
        std::vector<zed::ClipNote> notes;
        zed::midi::FileInfo info;
        std::string error;
        const auto bytes = [&] { return static_cast<const std::uint8_t*>(data.getData()); };
        if (!file.loadFileAsData(data) || data.getSize() < 14 || !zed::midi::readNotes({bytes(), data.getSize()}, notes, info, error))
            return;
        on_ = {false, false, false, false};
        if (bytes()[10] * 256 + bytes()[11] > 1 && !importAccepted())
            return;
        if (!on_[Blend])
            pattern.clear();
        if (on_[Signatures])
            ++signatureMarkers;
        for (const auto& n : notes)
            pattern.push_back(n.key);
    }
    // Opens the window and runs the message loop until it is closed, as FL does inside the drop's call.
    bool importAccepted() {
        ++importOpened;
        on_ = {false, false, importLooks != Looks::Dark, false};
        fade_ = {0, 0, 0, 0};
        accepted_ = false;
        const HINSTANCE self = GetModuleHandleW(nullptr);
        // Zederia reads what this window shows, so it is on the screen, unlike the others: next to transparent.
        import_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED, L"TMIDIImportForm", L"Import MIDI data", WS_POPUP, 0, 0, 579,
                                  importLooks == Looks::Taller ? 480 : 435, nullptr, nullptr, self, nullptr);
        SetLayeredWindowAttributes(import_, 0, 1, LWA_ALPHA);
        panel_ = CreateWindowExW(0, L"TVectorPanel", L"", WS_CHILD | WS_VISIBLE, kPanelX, kPanelY, 555, 322, import_, nullptr, self, nullptr);
        ShowWindow(import_, SW_SHOWNA);
        EnableWindow(main, FALSE);
        for (DWORD opened = GetTickCount(), faded = opened; import_ != nullptr;) {
            MSG m;
            for (int some = 0; some < 50 && import_ != nullptr && PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE); ++some) {
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
            if (import_ != nullptr && GetTickCount() - faded >= 30) { // here, so that a busy computer does not keep it waiting
                faded = GetTickCount();
                for (int& step : fade_)
                    step = std::max(0, step - 1);
                RedrawWindow(panel_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
            }
            if (import_ != nullptr && personAfter > 0 && GetTickCount() - opened > personAfter) {
                on_[Blend] = personBlends;
                closeImport(true);
            }
            if (GetTickCount() - opened > 15000) // nobody answers it: the test goes on, and finds nothing imported
                closeImport(false);
            Sleep(1);
        }
        EnableWindow(main, TRUE);
        return accepted_;
    }
    void closeImport(bool accepted) {
        if (import_ == nullptr)
            return;
        accepted_ = accepted;
        panel_ = nullptr;
        DestroyWindow(std::exchange(import_, nullptr));
    }
    void drawPanel(HDC dc) const {
        const RECT all{0, 0, 555, 322};
        const HBRUSH plate = CreateSolidBrush(RGB(61, 68, 73));
        FillRect(dc, &all, plate);
        DeleteObject(plate);
        for (std::size_t s = 0; s < on_.size(); ++s) {
            const double lit = on_[s] ? 1.0 - static_cast<double>(fade_[s]) / kFadeSteps : static_cast<double>(fade_[s]) / kFadeSteps;
            const auto mix = [&](int off, int on) { return static_cast<int>(off + (on - off) * lit); };
            const HBRUSH lamp = CreateSolidBrush(RGB(mix(90, 239), mix(97, 144), mix(100, 107)));
            const HGDIOBJ before = SelectObject(dc, lamp);
            const int x = kSwitches[s].x - kPanelX, y = kSwitches[s].y - kPanelY;
            Ellipse(dc, x - 9, y - 9, x + 10, y + 10);
            SelectObject(dc, before);
            DeleteObject(lamp);
        }
    }
    static LRESULT CALLBACK importProc(HWND window, UINT message, WPARAM w, LPARAM l) {
        auto* fl = current();
        if (fl == nullptr || (window != fl->import_ && window != fl->panel_))
            return DefWindowProcW(window, message, w, l);
        const bool inPanel = window == fl->panel_;
        if (message == WM_PAINT) {
            PAINTSTRUCT paint;
            HDC dc = BeginPaint(window, &paint);
            if (inPanel)
                fl->drawPanel(dc);
            else
                FillRect(dc, &paint.rcPaint, static_cast<HBRUSH>(GetStockObject(DKGRAY_BRUSH)));
            EndPaint(window, &paint);
            return 0;
        }
        if (message == WM_LBUTTONDOWN || message == WM_LBUTTONUP) {
            // What is under the pointer: a switch, which only the panel knows, or the button, which is the window's.
            const POINT at{static_cast<short>(LOWORD(l)), static_cast<short>(HIWORD(l))};
            int hit = -1;
            for (int s = 0; s < 4 && inPanel; ++s)
                if (std::abs(at.x + kPanelX - kSwitches[s].x) <= 9 && std::abs(at.y + kPanelY - kSwitches[s].y) <= 9)
                    hit = s;
            if (!inPanel && PtInRect(&kAcceptButton, at) != 0)
                hit = kAccept;
            const int pressed = std::exchange(fl->pressed_, message == WM_LBUTTONDOWN ? hit : -1);
            if (message == WM_LBUTTONUP && hit >= 0 && hit == pressed) {
                if (hit == kAccept) {
                    fl->closeImport(true);
                } else {
                    const auto s = static_cast<std::size_t>(hit);
                    fl->on_[s] = !fl->on_[s];
                    fl->fade_[s] = kFadeSteps;
                }
            }
            return 0;
        }
        return DefWindowProcW(window, message, w, l);
    }
    HWND import_ = nullptr, panel_ = nullptr;
    std::array<bool, 4> on_{};
    std::array<int, 4> fade_{};
    int pressed_ = -1;
    bool accepted_ = false;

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

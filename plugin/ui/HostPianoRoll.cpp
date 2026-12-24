#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <ole2.h>
#include <shlobj.h>
#ifdef _MSC_VER
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "uuid.lib")
#endif
#endif

#include "HostPianoRoll.h"

#include "FileClipboard.h"

#include <juce_events/juce_events.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace zui::pianoroll {

bool isPianoRoll(const juce::String& windowClass, const juce::String& title) {
    return windowClass == "TEventEditForm" && title.startsWithIgnoreCase("Piano roll");
}

#ifdef _WIN32

namespace {

juce::String classOf(HWND window) {
    wchar_t name[64] = {};
    GetClassNameW(window, name, 64);
    return juce::String(name);
}

bool ownProcess(HWND window) {
    DWORD process = 0;
    GetWindowThreadProcessId(window, &process);
    return process == GetCurrentProcessId();
}

// The class first: the title is asked of FL's own windows only (asking sends the window a message).
bool pianoRollWindow(HWND window) {
    if (window == nullptr || classOf(window) != "TEventEditForm")
        return false;
    wchar_t title[64] = {};
    GetWindowTextW(window, title, 64);
    return isPianoRoll("TEventEditForm", juce::String(title));
}

// Open, not minimized, and of a size to hold a grid (FL keeps a closed piano roll as a hidden window).
bool showing(HWND window) {
    RECT r{};
    return IsWindowVisible(window) != 0 && IsIconic(window) == 0 && GetWindowRect(window, &r) != 0 && r.right - r.left > 40 &&
           r.bottom - r.top > 40;
}

BOOL CALLBACK findInside(HWND window, LPARAM found) {
    if (pianoRollWindow(window) && showing(window)) {
        *reinterpret_cast<HWND*>(found) = window;
        return FALSE;
    }
    return TRUE;
}

BOOL CALLBACK findOnTop(HWND window, LPARAM found) {
    if (!ownProcess(window) || IsWindowVisible(window) == 0)
        return TRUE;
    if (pianoRollWindow(window) && showing(window)) { // a piano roll detached from FL's main window
        *reinterpret_cast<HWND*>(found) = window;
        return FALSE;
    }
    EnumChildWindows(window, findInside, found);
    return *reinterpret_cast<HWND*>(found) == nullptr;
}

// --- The drop target ------------------------------------------------------------------------------

// Memory that may be read, `bytes` long.
bool readable(const void* at, std::size_t bytes) {
    MEMORY_BASIC_INFORMATION m{};
    if (at == nullptr || VirtualQuery(at, &m, sizeof m) == 0 || m.State != MEM_COMMIT || (m.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0)
        return false;
    return static_cast<const char*>(at) + bytes <= static_cast<const char*>(m.BaseAddress) + m.RegionSize;
}

bool executable(const void* at) {
    MEMORY_BASIC_INFORMATION m{};
    if (at == nullptr || VirtualQuery(at, &m, sizeof m) == 0 || m.State != MEM_COMMIT)
        return false;
    return (m.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0;
}

// A COM object: readable, with a table of functions in program code (QueryInterface, AddRef, Release).
bool comObject(const void* at) {
    if (!readable(at, sizeof(void*)))
        return false;
    const auto* table = *static_cast<void* const* const*>(at);
    return readable(table, 3 * sizeof(void*)) && executable(table[0]) && executable(table[1]) && executable(table[2]);
}

// The drop target the window registered. RegisterDragDrop keeps it in this property of the window,
// where OLE's own drag finds it for a window of its process; it is checked before it is called.
IDropTarget* dropTargetOf(HWND window) {
    auto* registered = static_cast<IUnknown*>(GetPropW(window, L"OleDropTargetInterface"));
    if (!comObject(registered))
        return nullptr;
    IDropTarget* target = nullptr;
    if (FAILED(registered->QueryInterface(IID_IDropTarget, reinterpret_cast<void**>(&target))))
        return nullptr;
    return target;
}

// The file, as a drag of it carries it: one format, CF_HDROP, a fresh copy for each reader.
class FileData final : public IDataObject {
public:
    explicit FileData(std::vector<std::uint8_t> list) : list_(std::move(list)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if (out == nullptr)
            return E_POINTER;
        if (id == IID_IUnknown || id == IID_IDataObject) {
            *out = static_cast<IDataObject*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG left = --references_;
        if (left == 0)
            delete this;
        return left;
    }

    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* format, STGMEDIUM* medium) override {
        if (format == nullptr || medium == nullptr)
            return E_INVALIDARG;
        if (!ours(*format))
            return DV_E_FORMATETC;
        HGLOBAL copy = GlobalAlloc(GMEM_MOVEABLE, list_.size());
        if (copy == nullptr)
            return E_OUTOFMEMORY;
        void* to = GlobalLock(copy);
        if (to == nullptr) {
            GlobalFree(copy);
            return E_OUTOFMEMORY;
        }
        std::memcpy(to, list_.data(), list_.size());
        GlobalUnlock(copy);
        medium->tymed = TYMED_HGLOBAL;
        medium->hGlobal = copy;
        medium->pUnkForRelease = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) override { return DATA_E_FORMATETC; }
    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* format) override {
        if (format == nullptr)
            return E_INVALIDARG;
        return ours(*format) ? S_OK : DV_E_FORMATETC;
    }
    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC*, FORMATETC* out) override {
        if (out != nullptr)
            out->ptd = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE SetData(FORMATETC*, STGMEDIUM*, BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD direction, IEnumFORMATETC** out) override {
        if (out == nullptr)
            return E_POINTER;
        *out = nullptr;
        if (direction != DATADIR_GET)
            return E_NOTIMPL;
        FORMATETC format = kFormat;
        return SHCreateStdEnumFmtEtc(1, &format, out);
    }
    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override { return OLE_E_ADVISENOTSUPPORTED; }

private:
    ~FileData() = default; // Release deletes it

    static constexpr FORMATETC kFormat{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    static bool ours(const FORMATETC& f) {
        return f.cfFormat == CF_HDROP && (f.tymed & TYMED_HGLOBAL) != 0 && f.dwAspect == DVASPECT_CONTENT;
    }

    std::vector<std::uint8_t> list_;
    std::atomic<ULONG> references_{1};
};

// --- Where it lands -----------------------------------------------------------------------------------

struct Parts {
    RECT scroller{};  // the scroll bar along the top of the note grid
    RECT rows{};      // the scroll bar beside the grid's rows: the tallest one
    bool hasScroller = false, hasRows = false;
};

BOOL CALLBACK findParts(HWND window, LPARAM into) {
    auto& parts = *reinterpret_cast<Parts*>(into);
    if (IsWindowVisible(window) == 0)
        return TRUE;
    const juce::String name = classOf(window);
    RECT r{};
    GetWindowRect(window, &r);
    if (name == "TQuickScroller" && !parts.hasScroller) {
        parts.scroller = r;
        parts.hasScroller = true;
    } else if (name == "TNumBar" && (!parts.hasRows || r.bottom - r.top > parts.rows.bottom - parts.rows.top)) {
        parts.rows = r;
        parts.hasRows = true;
    }
    return TRUE;
}

// A point on the note grid, on its first column of pixels (the keyboard is left of it; a drop's time
// is where it lands), halfway down its rows: where the drag of a file ends. Without the parts FL's
// piano roll has, a point well inside the window.
POINT dropPoint(HWND roll) {
    RECT whole{};
    GetWindowRect(roll, &whole);
    POINT at{whole.left + (whole.right - whole.left) / 6, whole.top + (whole.bottom - whole.top) / 2};
    Parts parts;
    EnumChildWindows(roll, findParts, reinterpret_cast<LPARAM>(&parts));
    if (parts.hasScroller && parts.hasRows && parts.rows.left > parts.scroller.left + 8 && parts.rows.bottom > parts.rows.top + 8) {
        at.x = parts.scroller.left + 1;
        at.y = (parts.rows.top + parts.rows.bottom) / 2;
    }
    return at;
}

// --- Its menu -----------------------------------------------------------------------------------------

BOOL CALLBACK findCaption(HWND window, LPARAM found) {
    if (IsWindowVisible(window) == 0 || classOf(window) != "TNewCaption")
        return TRUE;
    *reinterpret_cast<HWND*>(found) = window;
    return FALSE;
}

BOOL CALLBACK collectMenus(HWND window, LPARAM into) {
    if (ownProcess(window) && IsWindowVisible(window) != 0 && classOf(window) == "TQuickPopupMenuWindow")
        reinterpret_cast<std::vector<HWND>*>(into)->push_back(window);
    return TRUE;
}

// FL's open menus, the one opened last first.
std::vector<HWND> openMenus() {
    std::vector<HWND> menus;
    EnumWindows(collectMenus, reinterpret_cast<LPARAM>(&menus));
    return menus;
}

bool modifierDown() {
    for (const int key : {VK_CONTROL, VK_SHIFT, VK_MENU, VK_LWIN, VK_RWIN})
        if (GetAsyncKeyState(key) < 0)
            return true;
    return false;
}

int heightOf(HWND window) {
    RECT r{};
    GetWindowRect(window, &r);
    return static_cast<int>(r.bottom - r.top);
}

void press(HWND window, WPARAM key) {
    const auto scan = static_cast<LPARAM>(MapVirtualKeyW(static_cast<UINT>(key), MAPVK_VK_TO_VSC)) << 16;
    const LPARAM extended = key == VK_DOWN || key == VK_UP || key == VK_RIGHT ? LPARAM{1} << 24 : 0;
    PostMessageW(window, WM_KEYDOWN, key, scan | extended | 1);
    PostMessageW(window, WM_KEYUP, key, scan | extended | 1 | (LPARAM{3} << 30));
}

// The menu's steps, each once the one before shows on the screen. It only posts messages and looks, so it
// never runs FL's code inside its own timer.
class MenuCopy final : private juce::Timer {
public:
    static MenuCopy& get() {
        static MenuCopy copy;
        return copy;
    }
    bool start(HWND roll, std::function<void(bool)> done) {
        if (step_ != Step::Idle || !openMenus().empty())
            return false;
        roll_ = roll;
        done_ = std::move(done);
        go(Step::KeysUp);
        startTimer(15);
        return true;
    }

private:
    enum class Step { Idle, KeysUp, Menu, FileMenu, Copied, Closing };

    void go(Step step) {
        step_ = step;
        since_ = juce::Time::getMillisecondCounter();
    }
    bool longerThan(std::uint32_t ms) const { return juce::Time::getMillisecondCounter() - since_ > ms; }

    void timerCallback() override {
        const auto menus = openMenus();
        switch (step_) {
        case Step::KeysUp: { // the Ctrl of the Ctrl+V that asked for it would change what the keys mean
            if (modifierDown())
                return longerThan(3000) ? finish(false) : void();
            HWND caption = nullptr;
            if (IsWindow(roll_) != 0)
                EnumChildWindows(roll_, findCaption, reinterpret_cast<LPARAM>(&caption));
            if (caption == nullptr || !menus.empty())
                return finish(false);
            // The menu's button is the square at the start of the title bar.
            const LPARAM at = MAKELPARAM(heightOf(caption) / 2, heightOf(caption) / 2);
            PostMessageW(caption, WM_LBUTTONDOWN, MK_LBUTTON, at);
            PostMessageW(caption, WM_LBUTTONUP, 0, at);
            return go(Step::Menu);
        }
        case Step::Menu:
            if (menus.empty())
                return longerThan(1500) ? finish(false) : void();
            press(menus.front(), VK_DOWN); // File, the first of its items
            press(menus.front(), VK_RIGHT);
            return go(Step::FileMenu);
        case Step::FileMenu: {
            if (menus.size() < 2)
                return longerThan(1000) ? close() : void();
            // As tall as the menus of FL Studio 2026 are to each other (8 items and 2 lines to 16 and 4):
            // another menu, or an item more in one, and its place is no longer known.
            const double share = static_cast<double>(heightOf(menus.front())) / std::max(1, heightOf(menus.back()));
            if (menus.size() > 2 || std::abs(share - 222.0 / 440.0) > 0.015)
                return close();
            sequence_ = clipboardSequence();
            press(menus.front(), VK_UP); // from the first item round to the last, Export as score sheet
            press(menus.front(), VK_UP); // Copy to MIDI clipboard
            press(menus.front(), VK_RETURN);
            return go(Step::Copied);
        }
        case Step::Copied:
            if (clipboardSequence() != sequence_ && midiWaiting())
                return finish(true);
            return longerThan(1500) ? close() : void();
        case Step::Closing: // Escape closes the last one opened
            if (menus.empty() || longerThan(1000))
                return finish(false);
            if (menus.size() < closing_) {
                closing_ = menus.size();
                press(menus.front(), VK_ESCAPE);
            }
            return;
        case Step::Idle: return;
        }
    }
    void close() {
        const auto menus = openMenus();
        if (menus.empty())
            return finish(false);
        closing_ = menus.size();
        press(menus.front(), VK_ESCAPE);
        go(Step::Closing);
    }
    void finish(bool copied) {
        stopTimer();
        step_ = Step::Idle;
        juce::MessageManager::callAsync([done = std::exchange(done_, nullptr), copied] {
            if (done != nullptr)
                done(copied);
        });
    }

    Step step_ = Step::Idle;
    HWND roll_ = nullptr;
    std::function<void(bool)> done_;
    std::uint32_t since_ = 0, sequence_ = 0;
    std::size_t closing_ = 0;
};

// --- Its import window --------------------------------------------------------------------------------

// FL Studio's "Import MIDI data" window. For a file of several tracks it opens as the file is dropped, and
// puts the notes in the place of those the pattern has unless "Blend with existing data" is on, which it is
// not when the window opens. So that is switched on here, "Import time signatures" off (it would leave a
// marker in the pattern), and the window accepted: by clicks posted to it, as MenuCopy works the menu.
//
// Its switches are drawn in the window, not windows of their own: they are found by their places, as parts
// of its size, and known by their looks. Only a window of the shape known, with one lamp lit and three dark
// in those places, is touched, and it is accepted once the lamps show what was asked for. Else it stays open
// for the person to answer: nothing is ever imported over the pattern's notes without that.
class ImportAnswer final : private juce::Timer {
public:
    static ImportAnswer& get() {
        static ImportAnswer answer;
        return answer;
    }
    bool start(std::function<void(Taken)> done) {
        if (step_ != Step::Idle || importWindow() != nullptr)
            return false;
        done_ = std::move(done);
        dropping_ = true;
        go(Step::Opening);
        startTimer(10);
        return true;
    }
    // The drop's call is back: a window that has not opened by now opens soon, or not at all.
    void dropped(bool taken) {
        dropping_ = false;
        if (!taken) {
            stopTimer();
            step_ = Step::Idle;
            done_ = nullptr;
        } else if (step_ == Step::Opening) {
            go(Step::Opening);
        }
    }

private:
    enum class Step { Idle, Opening, Looking, Switches, Accept };
    struct Colour {
        int r = 0, g = 0, b = 0;
    };
    struct Lamps {
        Colour blend, realign, signatures, silent;
    };
    // The middles of its lamps and of its Accept button in FL Studio 2026, as parts of the window (386 x 290
    // at 100 %).
    static constexpr double kLampX = 0.0534, kSilentX = 0.4541, kBlendY = 0.6228, kRealignY = 0.6940, kSignaturesY = 0.7676, kAcceptX = 0.8945,
                            kAcceptY = 0.9170, kShape = 386.0 / 290.0;

    static BOOL CALLBACK findImport(HWND window, LPARAM found) {
        if (!ownProcess(window) || IsWindowVisible(window) == 0 || classOf(window) != "TMIDIImportForm")
            return TRUE;
        *reinterpret_cast<HWND*>(found) = window;
        return FALSE;
    }
    static HWND importWindow() {
        HWND found = nullptr;
        EnumWindows(findImport, reinterpret_cast<LPARAM>(&found));
        return found;
    }

    static int apart(const Colour& a, const Colour& b) {
        return std::max({std::abs(a.r - b.r), std::abs(a.g - b.g), std::abs(a.b - b.b)});
    }
    // The colour the window shows about a place in it, read off its surface (none of FL's code runs).
    static Colour colourAt(HDC window, int width, int height, double x, double y) {
        const int reach = std::max(1, width / 190), side = 2 * reach + 1;
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof info.bmiHeader;
        info.bmiHeader.biWidth = side;
        info.bmiHeader.biHeight = -side;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        Colour out;
        HDC memory = CreateCompatibleDC(window);
        HBITMAP bitmap = CreateDIBSection(window, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (memory != nullptr && bitmap != nullptr && bits != nullptr) {
            const HGDIOBJ before = SelectObject(memory, bitmap);
            BitBlt(memory, 0, 0, side, side, window, juce::roundToInt(x * width) - reach, juce::roundToInt(y * height) - reach, SRCCOPY);
            GdiFlush();
            const auto* pixels = static_cast<const std::uint8_t*>(bits);
            for (int i = 0; i < side * side; ++i) {
                out.b += pixels[i * 4];
                out.g += pixels[i * 4 + 1];
                out.r += pixels[i * 4 + 2];
            }
            out = {out.r / (side * side), out.g / (side * side), out.b / (side * side)};
            SelectObject(memory, before);
        }
        if (bitmap != nullptr)
            DeleteObject(bitmap);
        if (memory != nullptr)
            DeleteDC(memory);
        return out;
    }
    bool knownShape() const {
        RECT r{};
        GetWindowRect(window_, &r);
        return std::abs(static_cast<double>(r.right - r.left) / std::max(1L, r.bottom - r.top) - kShape) <= 0.02;
    }
    Lamps lamps() const {
        Lamps out;
        RECT r{};
        GetWindowRect(window_, &r);
        const int w = r.right - r.left, h = r.bottom - r.top;
        if (HDC dc = GetWindowDC(window_)) {
            out = {colourAt(dc, w, h, kLampX, kBlendY), colourAt(dc, w, h, kLampX, kRealignY), colourAt(dc, w, h, kLampX, kSignaturesY),
                   colourAt(dc, w, h, kSilentX, kSignaturesY)};
            ReleaseDC(window_, dc);
        }
        return out;
    }
    // A click on a place in the window, posted to the part of it there (the switches are in a panel).
    void click(double x, double y) const {
        RECT r{};
        GetWindowRect(window_, &r);
        POINT at{r.left + juce::roundToInt(x * (r.right - r.left)), r.top + juce::roundToInt(y * (r.bottom - r.top))};
        POINT inside = at;
        ScreenToClient(window_, &inside);
        const HWND part = ChildWindowFromPointEx(window_, inside, CWP_SKIPINVISIBLE);
        const HWND to = part != nullptr ? part : window_;
        ScreenToClient(to, &at);
        const LPARAM place = MAKELPARAM(at.x, at.y);
        PostMessageW(to, WM_LBUTTONDOWN, MK_LBUTTON, place);
        PostMessageW(to, WM_LBUTTONUP, 0, place);
    }

    void go(Step step) {
        step_ = step;
        since_ = juce::Time::getMillisecondCounter();
    }
    bool longerThan(std::uint32_t ms) const { return juce::Time::getMillisecondCounter() - since_ > ms; }

    void timerCallback() override {
        if (step_ == Step::Opening) {
            window_ = importWindow();
            if (window_ == nullptr)
                return !dropping_ && longerThan(700) ? finish(Taken::Unasked) : void();
            go(Step::Looking);
        }
        if (importWindow() != window_) // accepted here, or closed by the person
            return finish(step_ == Step::Accept ? Taken::Added : Taken::Asked);
        const Lamps now = lamps();
        const auto alike = [](const Colour& a, const Colour& b) { return apart(a, b) <= kAlike; };
        switch (step_) {
        case Step::Looking: {
            if (!knownShape()) // another window (it has a moment to take its size)
                return longerThan(300) ? finish(Taken::Asked) : void();
            const bool dark = alike(now.blend, now.realign) && alike(now.blend, now.silent) && alike(now.realign, now.silent);
            if (!dark || apart(now.signatures, now.realign) < kUnlike) // other lamps, or not drawn yet
                return longerThan(kPatienceMs) ? finish(Taken::Asked) : void();
            lit_ = now.signatures;
            dark_ = now.realign;
            click(kLampX, kBlendY);
            click(kLampX, kSignaturesY);
            return go(Step::Switches);
        }
        case Step::Switches: // the lamps fade over to their new looks
            if (!alike(now.blend, lit_) || !alike(now.signatures, dark_) || !alike(now.realign, dark_) || !alike(now.silent, dark_))
                return longerThan(kPatienceMs) ? finish(Taken::Asked) : void();
            click(kAcceptX, kAcceptY);
            return go(Step::Accept);
        case Step::Accept: return longerThan(kPatienceMs) ? finish(Taken::Asked) : void();
        case Step::Opening:
        case Step::Idle: return;
        }
    }
    void finish(Taken how) {
        stopTimer();
        step_ = Step::Idle;
        window_ = nullptr;
        juce::MessageManager::callAsync([done = std::exchange(done_, nullptr), how] {
            if (done != nullptr)
                done(how);
        });
    }

    static constexpr int kAlike = 32, kUnlike = 64; // of 255, in the channel that differs most
    static constexpr std::uint32_t kPatienceMs = 4000; // it takes half a second to one; more on a busy computer
    Step step_ = Step::Idle;
    HWND window_ = nullptr;
    Colour lit_, dark_;
    bool dropping_ = false;
    std::function<void(Taken)> done_;
    std::uint32_t since_ = 0;
};

} // namespace

void* open() {
    HWND found = nullptr;
    EnumWindows(findOnTop, reinterpret_cast<LPARAM>(&found));
    return found;
}

void* containing(void* nativeWindow) {
    const HWND desktop = GetDesktopWindow();
    for (auto window = static_cast<HWND>(nativeWindow); window != nullptr && window != desktop; window = GetAncestor(window, GA_PARENT))
        if (ownProcess(window) && pianoRollWindow(window))
            return window;
    return nullptr;
}

namespace {

bool drop(void* pianoRoll, const juce::File& midiFile) {
    const auto roll = static_cast<HWND>(pianoRoll);
    if (roll == nullptr || IsWindow(roll) == 0 || GetWindowThreadProcessId(roll, nullptr) != GetCurrentThreadId() || !midiFile.existsAsFile())
        return false;
    IDropTarget* target = dropTargetOf(roll);
    if (target == nullptr)
        return false;
    auto* data = new FileData(fileListBytes({midiFile.getFullPathName()}));
    const POINT at = dropPoint(roll);
    const POINTL point{at.x, at.y};
    // As OLE's drag calls a target: it enters with the button held, moves over it, and the button
    // goes up on it. The target says on the way whether it takes a copy; only then does the drop come.
    bool dropped = false;
    DWORD effect = DROPEFFECT_COPY;
    if (SUCCEEDED(target->DragEnter(data, MK_LBUTTON, point, &effect))) {
        effect = DROPEFFECT_COPY;
        if (SUCCEEDED(target->DragOver(MK_LBUTTON, point, &effect)) && effect != DROPEFFECT_NONE) {
            effect = DROPEFFECT_COPY;
            dropped = SUCCEEDED(target->Drop(data, 0, point, &effect));
        } else {
            target->DragLeave();
        }
    }
    data->Release();
    target->Release();
    return dropped;
}

} // namespace

bool addNotes(void* pianoRoll, const juce::File& midiFile, std::function<void(Taken)> done) {
    if (GetAsyncKeyState(VK_SHIFT) < 0 || !ImportAnswer::get().start(std::move(done)))
        return false;
    const bool taken = drop(pianoRoll, midiFile);
    ImportAnswer::get().dropped(taken);
    return taken;
}

void* pluginFrame(void* nativeWindow) {
    const HWND desktop = GetDesktopWindow();
    for (auto window = static_cast<HWND>(nativeWindow); window != nullptr && window != desktop; window = GetAncestor(window, GA_PARENT))
        if (ownProcess(window) && classOf(window) == "TPluginForm")
            return window;
    return nullptr;
}

bool showSelectedChannel(void* frame) {
    const auto window = static_cast<HWND>(frame);
    if (window == nullptr || IsWindow(window) == 0)
        return false;
    // A key press and its release, as the keyboard sends F7 (its scan code in bits 16 to 23; the release
    // with bits 30 and 31 set), through FL's message loop, where its shortcuts are read.
    const auto scan = static_cast<LPARAM>(MapVirtualKeyW(VK_F7, MAPVK_VK_TO_VSC)) << 16;
    return PostMessageW(window, WM_KEYDOWN, VK_F7, scan | 1) != 0 && PostMessageW(window, WM_KEYUP, VK_F7, scan | 1 | (LPARAM{3} << 30)) != 0;
}

bool copyAllNotes(void* pianoRoll, std::function<void(bool)> done) {
    const auto roll = static_cast<HWND>(pianoRoll);
    if (roll == nullptr || IsWindow(roll) == 0 || GetWindowThreadProcessId(roll, nullptr) != GetCurrentThreadId() || !showing(roll))
        return false;
    return MenuCopy::get().start(roll, std::move(done));
}

void toFront(void* window) {
    if (const auto w = static_cast<HWND>(window); w != nullptr && IsWindow(w) != 0)
        SetWindowPos(w, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

#else

bool copyAllNotes(void*, std::function<void(bool)>) { return false; }
void toFront(void*) {}
void* open() { return nullptr; }
void* containing(void*) { return nullptr; }
bool addNotes(void*, const juce::File&, std::function<void(Taken)>) { return false; }
void* pluginFrame(void*) { return nullptr; }
bool showSelectedChannel(void*) { return false; }

#endif

} // namespace zui::pianoroll

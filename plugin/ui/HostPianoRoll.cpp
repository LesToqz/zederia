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
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "uuid.lib")
#endif
#endif

#include "HostPianoRoll.h"

#include "FileClipboard.h"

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

#else

void* open() { return nullptr; }
void* containing(void*) { return nullptr; }
bool drop(void*, const juce::File&) { return false; }
void* pluginFrame(void*) { return nullptr; }
bool showSelectedChannel(void*) { return false; }

#endif

} // namespace zui::pianoroll

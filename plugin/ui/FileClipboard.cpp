#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#ifdef _MSC_VER
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "user32.lib")
#endif
#endif

#include "FileClipboard.h"

#include <cstring>
#include <vector>

namespace zui {

#ifdef _WIN32

namespace {

// The clipboard is shared with every program; another may hold it for a moment.
bool openClipboard() {
    for (int attempt = 0; attempt < 10; ++attempt) {
        if (OpenClipboard(nullptr) != 0)
            return true;
        Sleep(10);
    }
    return false;
}

} // namespace

bool copyFilesToClipboard(const juce::StringArray& paths) {
    if (paths.isEmpty())
        return false;
    // CF_HDROP: a DROPFILES header, then the paths as wide strings, each ended by a zero and the
    // list by another.
    std::vector<wchar_t> list;
    for (const auto& path : paths) {
        const wchar_t* wide = path.toWideCharPointer();
        list.insert(list.end(), wide, wide + std::wcslen(wide));
        list.push_back(L'\0');
    }
    list.push_back(L'\0');
    const SIZE_T bytes = sizeof(DROPFILES) + list.size() * sizeof(wchar_t);
    HGLOBAL files = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
    if (files == nullptr)
        return false;
    auto* header = static_cast<DROPFILES*>(GlobalLock(files));
    if (header == nullptr) {
        GlobalFree(files);
        return false;
    }
    header->pFiles = sizeof(DROPFILES);
    header->fWide = TRUE;
    std::memcpy(reinterpret_cast<char*>(header) + sizeof(DROPFILES), list.data(), list.size() * sizeof(wchar_t));
    GlobalUnlock(files);
    // Pasted as a copy, never a move of the file.
    HGLOBAL effect = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DWORD));
    if (effect != nullptr) {
        if (auto* value = static_cast<DWORD*>(GlobalLock(effect))) {
            *value = DROPEFFECT_COPY;
            GlobalUnlock(effect);
        }
    }
    if (!openClipboard()) {
        GlobalFree(files);
        if (effect != nullptr)
            GlobalFree(effect);
        return false;
    }
    EmptyClipboard();
    const bool ok = SetClipboardData(CF_HDROP, files) != nullptr;
    if (!ok)
        GlobalFree(files); // the clipboard owns it only when it took it
    if (effect != nullptr && SetClipboardData(RegisterClipboardFormatW(L"Preferred DropEffect"), effect) == nullptr)
        GlobalFree(effect);
    CloseClipboard();
    return ok;
}

juce::StringArray filesOnClipboard() {
    juce::StringArray out;
    if (!openClipboard())
        return out;
    if (auto* drop = static_cast<HDROP>(GetClipboardData(CF_HDROP))) {
        const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
        for (UINT i = 0; i < count; ++i) {
            const UINT length = DragQueryFileW(drop, i, nullptr, 0);
            std::vector<wchar_t> name(length + 1, L'\0');
            DragQueryFileW(drop, i, name.data(), length + 1);
            out.add(juce::String(name.data()));
        }
    }
    CloseClipboard();
    return out;
}

#else

bool copyFilesToClipboard(const juce::StringArray&) { return false; }
juce::StringArray filesOnClipboard() { return {}; }

#endif

} // namespace zui

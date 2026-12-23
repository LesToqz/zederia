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
#else
#include <juce_gui_basics/juce_gui_basics.h>
#endif

#include "FileClipboard.h"

#include <cstring>
#include <utility>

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

// The name FL Studio registers for MIDI data on the clipboard (its Tools menu offers to save it).
UINT midiFormat() { return RegisterClipboardFormatW(L"Standard MIDI File"); }

HGLOBAL globalCopy(const void* bytes, std::size_t size) {
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, size);
    if (memory == nullptr)
        return nullptr;
    void* to = GlobalLock(memory);
    if (to == nullptr) {
        GlobalFree(memory);
        return nullptr;
    }
    std::memcpy(to, bytes, size);
    GlobalUnlock(memory);
    return memory;
}

} // namespace

std::vector<std::uint8_t> fileListBytes(const juce::StringArray& paths) {
    if (paths.isEmpty())
        return {};
    // The paths as wide strings, each ended by a zero and the list by another.
    std::vector<wchar_t> list;
    for (const auto& path : paths) {
        const wchar_t* wide = path.toWideCharPointer();
        list.insert(list.end(), wide, wide + std::wcslen(wide));
        list.push_back(L'\0');
    }
    list.push_back(L'\0');
    std::vector<std::uint8_t> bytes(sizeof(DROPFILES) + list.size() * sizeof(wchar_t), 0);
    DROPFILES header{};
    header.pFiles = sizeof(DROPFILES);
    header.fWide = TRUE;
    std::memcpy(bytes.data(), &header, sizeof header);
    std::memcpy(bytes.data() + sizeof(DROPFILES), list.data(), list.size() * sizeof(wchar_t));
    return bytes;
}

std::uint32_t copyClipToClipboard(const juce::String& text, const std::vector<std::uint8_t>& midi, const juce::File& midiFile) {
    std::vector<std::pair<UINT, HGLOBAL>> items;
    const auto add = [&items](UINT format, const void* bytes, std::size_t size) {
        if (HGLOBAL memory = globalCopy(bytes, size))
            items.emplace_back(format, memory);
    };
    if (text.isNotEmpty()) {
        const wchar_t* wide = text.toWideCharPointer();
        add(CF_UNICODETEXT, wide, (std::wcslen(wide) + 1) * sizeof(wchar_t));
    }
    if (!midi.empty())
        add(midiFormat(), midi.data(), midi.size());
    if (midiFile.existsAsFile()) {
        const auto list = fileListBytes({midiFile.getFullPathName()});
        add(CF_HDROP, list.data(), list.size());
        const DWORD effect = DROPEFFECT_COPY; // pasted as a copy, never a move of the file
        add(RegisterClipboardFormatW(L"Preferred DropEffect"), &effect, sizeof effect);
    }
    if (items.empty() || !openClipboard()) {
        for (auto& item : items)
            GlobalFree(item.second);
        return 0;
    }
    EmptyClipboard();
    bool any = false;
    for (auto& [format, memory] : items) {
        if (SetClipboardData(format, memory) != nullptr)
            any = true;
        else
            GlobalFree(memory); // the clipboard owns it only when it took it
    }
    CloseClipboard();
    return any ? static_cast<std::uint32_t>(GetClipboardSequenceNumber()) : 0;
}

std::uint32_t clipboardSequence() { return static_cast<std::uint32_t>(GetClipboardSequenceNumber()); }

bool midiWaiting() { return IsClipboardFormatAvailable(midiFormat()) != 0; }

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

std::vector<std::uint8_t> midiOnClipboard() {
    std::vector<std::uint8_t> out;
    if (!openClipboard())
        return out;
    if (HANDLE memory = GetClipboardData(midiFormat())) {
        if (const void* from = GlobalLock(memory)) {
            const auto* bytes = static_cast<const std::uint8_t*>(from);
            out.assign(bytes, bytes + GlobalSize(memory));
            GlobalUnlock(memory);
        }
    }
    CloseClipboard();
    return out;
}

#else

// Text only: the formats above are Windows ones.
std::uint32_t copyClipToClipboard(const juce::String& text, const std::vector<std::uint8_t>&, const juce::File&) {
    if (text.isEmpty())
        return 0;
    juce::SystemClipboard::copyTextToClipboard(text);
    return 1;
}
std::uint32_t clipboardSequence() { return 0; }
std::vector<std::uint8_t> fileListBytes(const juce::StringArray&) { return {}; }
juce::StringArray filesOnClipboard() { return {}; }
std::vector<std::uint8_t> midiOnClipboard() { return {}; }
bool midiWaiting() { return false; }

#endif

} // namespace zui

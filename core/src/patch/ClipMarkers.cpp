#include "zederia/patch/ClipMarkers.h"

#include <algorithm>
#include <cmath>

namespace zed {

namespace {

// How many bytes the UTF-8 character at `i` takes, 0 when there is none (as RFC 3629: no overlong
// forms, no surrogates, nothing past U+10FFFF).
std::size_t characterAt(std::string_view s, std::size_t i) {
    const auto byte = [&](std::size_t k) { return k < s.size() ? static_cast<unsigned char>(s[k]) : 0u; };
    const auto follows = [&](std::size_t k, unsigned low = 0x80u, unsigned high = 0xBFu) { return byte(k) >= low && byte(k) <= high; };
    const unsigned c = byte(i);
    if (c < 0x80u)
        return 1;
    if (c >= 0xC2u && c <= 0xDFu)
        return follows(i + 1) ? 2 : 0;
    if (c >= 0xE0u && c <= 0xEFu)
        return follows(i + 1, c == 0xE0u ? 0xA0u : 0x80u, c == 0xEDu ? 0x9Fu : 0xBFu) && follows(i + 2) ? 3 : 0;
    if (c >= 0xF0u && c <= 0xF4u)
        return follows(i + 1, c == 0xF0u ? 0x90u : 0x80u, c == 0xF4u ? 0x8Fu : 0xBFu) && follows(i + 2) && follows(i + 3) ? 4 : 0;
    return 0;
}

bool isUtf8(std::string_view s) {
    for (std::size_t i = 0; i < s.size();) {
        const std::size_t n = characterAt(s, i);
        if (n == 0)
            return false;
        i += n;
    }
    return true;
}

double placeOf(double beat) { return std::isfinite(beat) ? std::clamp(beat, 0.0, kMaxMarkerBeat) : 0.0; }

// The first number from `from` on that no marker says.
std::string freeNumber(const Clip& clip, int from) {
    for (int n = from;; ++n) {
        std::string text = std::to_string(n);
        if (std::none_of(clip.markers.begin(), clip.markers.end(), [&](const ClipMarker& m) { return m.text == text; }))
            return text;
    }
}

bool earlier(const ClipMarker& a, const ClipMarker& b) { return a.beat < b.beat; }

bool has(const Clip& clip, int index) { return index >= 0 && index < static_cast<int>(clip.markers.size()); }

// After the markers at its own beat.
int insert(Clip& clip, ClipMarker marker) {
    const auto at = std::upper_bound(clip.markers.begin(), clip.markers.end(), marker, earlier);
    return static_cast<int>(clip.markers.insert(at, std::move(marker)) - clip.markers.begin());
}

} // namespace

std::string nextMarkerText(const Clip& clip) { return freeNumber(clip, static_cast<int>(clip.markers.size()) + 1); }

std::string markerText(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    if (isUtf8(text)) {
        out = text;
    } else {
        for (const char c : text) {
            const auto byte = static_cast<unsigned char>(c);
            if (byte < 0x80u) {
                out.push_back(c);
            } else if (byte < 0xA0u) { // Latin-1 has control characters there
                out.push_back(' ');
            } else {
                out.push_back(static_cast<char>(0xC0u | (byte >> 6)));
                out.push_back(static_cast<char>(0x80u | (byte & 0x3Fu)));
            }
        }
    }
    for (char& c : out)
        if (static_cast<unsigned char>(c) < 0x20u || c == '\x7f')
            c = ' ';
    const auto trim = [&out] {
        while (!out.empty() && out.back() == ' ')
            out.pop_back();
        out.erase(0, std::min(out.find_first_not_of(' '), out.size()));
    };
    trim();
    if (out.size() > kMaxMarkerText) {
        std::size_t n = kMaxMarkerText;
        while (n > 0 && (static_cast<unsigned char>(out[n]) & 0xC0u) == 0x80u)
            --n; // not through a character
        out.resize(n);
        trim();
    }
    return out;
}

int addMarker(Clip& clip, double beat, std::string_view text) {
    if (static_cast<int>(clip.markers.size()) >= kMaxClipMarkers)
        return -1;
    ClipMarker marker{placeOf(beat), markerText(text)};
    if (marker.text.empty())
        marker.text = nextMarkerText(clip);
    return insert(clip, std::move(marker));
}

int moveMarker(Clip& clip, int index, double beat) {
    if (!has(clip, index))
        return -1;
    ClipMarker marker = std::move(clip.markers[static_cast<std::size_t>(index)]);
    clip.markers.erase(clip.markers.begin() + index);
    marker.beat = placeOf(beat);
    return insert(clip, std::move(marker));
}

void renameMarker(Clip& clip, int index, std::string_view text) {
    if (!has(clip, index))
        return;
    auto& marker = clip.markers[static_cast<std::size_t>(index)];
    marker.text = markerText(text);
    if (marker.text.empty())
        marker.text = freeNumber(clip, index + 1);
}

void tidyMarkers(Clip& clip) {
    auto& markers = clip.markers;
    for (auto& m : markers) {
        m.beat = placeOf(m.beat);
        m.text = markerText(m.text);
    }
    std::stable_sort(markers.begin(), markers.end(), earlier);
    if (markers.size() > static_cast<std::size_t>(kMaxClipMarkers))
        markers.resize(static_cast<std::size_t>(kMaxClipMarkers));
    for (std::size_t i = 0; i < markers.size(); ++i)
        if (markers[i].text.empty())
            markers[i].text = freeNumber(clip, static_cast<int>(i) + 1);
}

} // namespace zed

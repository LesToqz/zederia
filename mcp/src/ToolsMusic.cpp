#include "Tools.h"

#include "zederia/music/Theory.h"
#include "zederia/params/Registry.h"
#include "zederia/params/ValueText.h"
#include "zederia/patch/ClipMarkers.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <thread>
#include <utility>
#include <vector>

namespace zmcp {

using zed::Patch;
namespace music = zed::music;

namespace {

thread_local bool tFlats = false;

// What is wrong with a clip's markers, for the tools' "issues".
void addMarkerIssues(const zed::Clip& clip, J& list) {
    for (const auto& is : music::validateClip(clip, {}))
        if (is.code.rfind("marker_", 0) == 0)
            list.push_back({{"severity", is.error ? "error" : "warning"}, {"code", is.code}, {"path", is.path}, {"message", is.message}, {"fix", is.fix}});
}

// The marker an operation of edit_markers names: by what it says ("marker"), by where it is ("at"), or by both
// when several say the same.
int markerOf(const zed::Clip& clip, const J& op, const std::string& path) {
    const bool byText = op.contains("marker"), byPlace = op.contains("at");
    std::string says;
    if (byText)
        says = op["marker"].is_string() ? zed::markerText(op["marker"].get<std::string>()) : std::to_string(op["marker"].get<long long>());
    if (!byText && !byPlace)
        fail(path, "the operation does not say which marker", "give \"marker\", what it says now (such as \"2\" or \"Chorus\"), or \"at\", its beat");
    std::vector<int> found;
    for (int i = 0; i < static_cast<int>(clip.markers.size()); ++i) {
        const auto& m = clip.markers[static_cast<std::size_t>(i)];
        if ((!byText || m.text == says) && (!byPlace || std::abs(m.beat - argNumber(op, "at", 0.0)) < 1.0e-6))
            found.push_back(i);
    }
    if (found.size() == 1)
        return found.front();
    std::string all;
    for (const auto& m : clip.markers) {
        char beat[32];
        std::snprintf(beat, sizeof beat, "%.4g", m.beat);
        all += (all.empty() ? "" : ", ") + ("\"" + m.text + "\" at beat " + beat);
        if (all.size() > 600) {
            all += ", ...";
            break;
        }
    }
    if (found.empty())
        fail(path + (byText ? "/marker" : "/at"), byText ? "no marker says \"" + says + "\"" + (byPlace ? " at that beat" : "") : "there is no marker at that beat",
             all.empty() ? "the clip has no markers; add one with {\"op\": \"add\"}" : "use one of the clip's markers: " + all);
    fail(path + (byText ? "/marker" : "/at"), std::to_string(found.size()) + " markers " + (byText ? "say \"" + says + "\"" : "are at that beat"),
         byText ? "say which one with \"at\", its beat: " + all : "say which one with \"marker\", what it says: " + all);
}

// The operations of one edit_markers call, in order. Each sees what the ones before it did.
void editMarkers(zed::Clip& clip, const J& operations) {
    for (std::size_t i = 0; i < operations.size(); ++i) {
        const J& op = operations[i];
        const std::string path = "/operations/" + std::to_string(i), kind = argString(op, "op");
        if (kind == "add") {
            if (zed::addMarker(clip, markerPlaceArg(op, clip.beatsPerBar, path), argString(op, "text", "")) < 0)
                fail(path, "the clip has " + std::to_string(zed::kMaxClipMarkers) + " markers, as many as it takes", "remove one first");
        } else if (kind == "clear") {
            clip.markers.clear();
        } else {
            const int at = markerOf(clip, op, path);
            if (kind == "rename") {
                if (!op.contains("text"))
                    fail(path + "/text", "a rename needs the new text", "add \"text\" (an empty one gives the marker its number again)");
                zed::renameMarker(clip, at, argString(op, "text", ""));
            } else if (kind == "move") {
                zed::moveMarker(clip, at, markerPlaceArg(op, clip.beatsPerBar, path));
            } else {
                clip.markers.erase(clip.markers.begin() + at);
            }
        }
    }
}

// The notes that a paste in a live instance would take. FL Studio hands over its own a moment after it is
// asked, so the instance is asked again until they are there.
J copiedNotes(Bridge& bridge, const std::string& target, Call& call) {
    const auto start = std::chrono::steady_clock::now();
    for (;;) {
        call.checkCancelled();
        J state = bridge.liveRequest(target, "clip_player", {{"action", "copied"}}, call);
        if (!state["copied"].value("pending", false))
            return state;
        if (std::chrono::steady_clock::now() - start > std::chrono::seconds(10))
            fail("/action", "FL Studio has not handed over its notes", "ask the user to choose File > Copy to MIDI clipboard in its piano roll's menu, then try again");
        std::this_thread::sleep_for(std::chrono::milliseconds(120));
    }
}

// The copied notes into a clip, from `beat` on, as the user's Ctrl+V: past the end they make the clip longer, by
// whole bars. With `replace` in place of its notes, and the clip is as long as they need (or as was set for it).
void pasteNotes(zed::Clip& clip, const J& copied, double beat, bool replace) {
    if (replace) {
        clip.notes.clear();
        clip.tempo = copied.value("tempo", clip.tempo);
        clip.beatsPerBar = copied.value("beats_per_bar", clip.beatsPerBar);
    }
    if (clip.notes.size() + copied["notes"].size() > static_cast<std::size_t>(zed::kMaxClipNotes))
        fail("/action", "the clip has no room for these notes: it holds " + std::to_string(zed::kMaxClipNotes), "paste into another slot, or with replace: true");
    double end = 0.0;
    for (const auto& n : copied["notes"]) {
        clip.notes.push_back({n.value("start", 0.0) + beat, n.value("length", 0.25), n.value("key", 60), n.value("velocity", 0.8)});
        end = std::max(end, clip.notes.back().start + clip.notes.back().length);
    }
    const double fit = std::clamp(std::ceil(end / std::max(1, clip.beatsPerBar) - 1.0e-9), 1.0, 256.0);
    if (replace)
        clip.bars = std::max(clip.minBars, fit);
    else if (end > clip.lengthBeats() + 1.0e-9)
        clip.bars = std::max(clip.bars, fit);
}

std::string keyNoteName(int n) { return music::pitchClassName(n % 12, tFlats) + std::to_string(n / 12 - 1); }

J noteNames(const std::vector<int>& notes) {
    J out = J::array();
    for (const int n : notes)
        out.push_back(keyNoteName(n));
    return out;
}

music::Key keyArg(const J& a, bool required) {
    music::Key k;
    if (!a.contains("key")) {
        if (required)
            fail("/key", "this action needs a key", "add \"key\": \"F minor\" (tonic and scale)");
        return k;
    }
    if (!music::parseKey(argString(a, "key"), k)) {
        std::string list;
        for (const auto& s : music::scales())
            list += (list.empty() ? "" : ", ") + s.id;
        fail("/key", "cannot read the key \"" + argString(a, "key") + "\"", "write a tonic and a scale, such as \"F minor\" or \"D dorian\"; scales: " + list);
    }
    return k;
}

J chordJson(const music::Chord& c, const std::vector<int>& notes, int bass) {
    J iv = J::array();
    for (const int i : c.intervals)
        iv.push_back(i);
    J o = {{"symbol", c.symbol}, {"root", music::pitchClassName(c.root, tFlats)}, {"intervals", iv}, {"notes", notes}, {"names", noteNames(notes)}};
    if (bass >= 0) {
        o["bass"] = bass;
        o["bass_name"] = keyNoteName(bass);
    }
    return o;
}

} // namespace

void addMusicTools(std::vector<ToolDef>& tools, Bridge& bridge) {
    // --- theory ---
    tools.push_back({"theory", "Music theory helper",
                     "Turns chord symbols (Fm7, Db/F, Csus4, G7b9) and roman numerals in a key (i iv VI v, bVII) into notes; lists a "
                     "key's scale; voice-leads a progression (each chord in the inversion that moves least, inside low..high, optionally "
                     "with a bass note) and returns ready clip notes; quantizes notes to a key; lists the scales. Notes are MIDI numbers "
                     "(60 = C4).",
                     schema(R"json({"type":"object","additionalProperties":false,"required":["action"],"properties":{
                        "action":{"enum":["chord","scale","progression","quantize","scales"]},
                        "symbols":{"type":"array","minItems":1,"maxItems":64,"items":{"type":"string"},"description":"chord symbols or roman numerals (with key)"},
                        "key":{"type":"string","description":"tonic and scale, such as \"F minor\""},
                        "notes":{"type":"array","maxItems":4096,"items":{"type":["integer","string"]},"description":"for quantize"},
                        "octave":{"type":"integer","minimum":-1,"maximum":8,"description":"chord and scale: the octave to start in (default 3; C4 = 60)"},
                        "low":{"type":"integer","minimum":0,"maximum":127,"description":"progression: lowest note of the voicings (default 53, F3)"},
                        "high":{"type":"integer","minimum":0,"maximum":127,"description":"progression: highest note (default 76, E5)"},
                        "centre":{"type":"integer","minimum":0,"maximum":127,"description":"progression: where the first chord sits (default 64)"},
                        "bass":{"type":"boolean","description":"progression: add each chord's root (or slash bass) an octave below"},
                        "beats_per_chord":{"type":"number","exclusiveMinimum":0,"maximum":64,"description":"progression: length of each chord in the returned clip notes (default 4)"},
                        "velocity":{"type":"number","minimum":0,"maximum":127},
                        "direction":{"enum":["nearest","up","down"],"description":"quantize: where notes outside the key go"}}})json"),
                     schema(R"json({"type":"object","required":["action"],"properties":{"action":{"type":"string"},"key":{"type":"string"},
                        "chords":{"type":"array","items":{"type":"object","required":["symbol","notes","names"]}},
                        "scale":{"type":"object"},"notes":{"type":"array"},"clip_notes":{"type":"array"},"scales":{"type":"array"},"length_beats":{"type":"number"}}})json"),
                     true, false, true, [](const J& a, Call&) {
                         const std::string action = argString(a, "action");
                         ToolOutput out;
                         out.structured["action"] = action;
                         const music::Key key = keyArg(a, action == "scale" || action == "quantize");
                         tFlats = key.valid() && music::prefersFlats(key.tonic, key.scale->minorLike);
                         if (key.valid())
                             out.structured["key"] = key.name();
                         if (action == "scales") {
                             J list = J::array();
                             for (const auto& s : music::scales())
                                 list.push_back({{"id", s.id}, {"steps", s.steps}});
                             out.structured["scales"] = list;
                             out.summary = std::to_string(list.size()) + " scales.";
                             return out;
                         }
                         if (action == "scale") {
                             const int base = (argInt(a, "octave", 3) + 1) * 12 + key.tonic;
                             std::vector<int> notes;
                             for (const int s : key.scale->steps)
                                 notes.push_back(base + s);
                             notes.push_back(base + 12);
                             J pcs = J::array();
                             for (const int s : key.scale->steps)
                                 pcs.push_back(music::pitchClassName(key.tonic + s, music::prefersFlats(key.tonic, key.scale->minorLike)));
                             out.structured["scale"] = {{"name", key.name()}, {"pitch_classes", pcs}, {"notes", notes}, {"names", noteNames(notes)}};
                             std::string text;
                             for (const auto& p : pcs)
                                 text += (text.empty() ? "" : " ") + p.get<std::string>();
                             out.summary = key.name() + ": " + text + ".";
                             return out;
                         }
                         if (action == "quantize") {
                             if (!a.contains("notes"))
                                 fail("/notes", "quantize needs notes", "give MIDI numbers or names");
                             const std::string dir = argString(a, "direction", "nearest");
                             J list = J::array();
                             int moved = 0;
                             for (std::size_t i = 0; i < a["notes"].size(); ++i) {
                                 const int n = noteArg(a["notes"][i], "/notes/" + std::to_string(i));
                                 const int q = music::quantize(n, key, dir == "up" ? 1 : dir == "down" ? -1 : 0);
                                 moved += q != n ? 1 : 0;
                                 list.push_back({{"from", n}, {"to", q}, {"name", keyNoteName(q)}});
                             }
                             out.structured["notes"] = list;
                             out.summary = std::to_string(moved) + " of " + std::to_string(list.size()) + " note(s) moved into " + key.name() + ".";
                             return out;
                         }
                         if (!a.contains("symbols"))
                             fail("/symbols", "this action needs chord symbols", "give [\"Fm\", \"Db\", \"Ab\", \"Eb\"] or numerals with a key: [\"i\", \"VI\", \"III\", \"VII\"]");
                         std::vector<music::Chord> chords;
                         for (std::size_t i = 0; i < a["symbols"].size(); ++i) {
                             music::Chord c;
                             std::string error;
                             if (!music::parseChordOrRoman(a["symbols"][i].get<std::string>(), key.valid() ? &key : nullptr, c, error))
                                 fail("/symbols/" + std::to_string(i), error, "write symbols such as \"Fm7\", \"Bb/D\", \"Csus4\", or numerals with a key");
                             chords.push_back(c);
                         }
                         J list = J::array();
                         if (action == "chord") {
                             const int lowest = (argInt(a, "octave", 3) + 1) * 12;
                             for (const auto& c : chords) {
                                 auto notes = music::closeVoicing(c, lowest);
                                 int bass = -1;
                                 if (c.bass >= 0) {
                                     bass = lowest - 12 + ((c.bass - (lowest - 12)) % 12 + 12) % 12;
                                     notes.insert(notes.begin(), bass);
                                 }
                                 list.push_back(chordJson(c, notes, -1));
                             }
                             out.structured["chords"] = list;
                             out.summary = std::to_string(list.size()) + " chord(s).";
                             return out;
                         }
                         // progression
                         const int low = argInt(a, "low", 53), high = argInt(a, "high", 76);
                         if (high - low < 12)
                             fail("/high", "the range low..high must span at least an octave", "widen low and high");
                         const auto voicings = music::voiceLead(chords, argInt(a, "centre", 64), low, high, argBool(a, "bass", false));
                         const double beats = argNumber(a, "beats_per_chord", 4.0);
                         const double vel = velocityArg(a.value("velocity", J(90)), 0.7);
                         J clipNotes = J::array();
                         for (std::size_t i = 0; i < chords.size(); ++i) {
                             list.push_back(chordJson(chords[i], voicings[i].notes, voicings[i].bass));
                             for (const int n : voicings[i].notes)
                                 clipNotes.push_back({{"start", beats * static_cast<double>(i)}, {"length", beats}, {"key", n}, {"velocity", vel}});
                             if (voicings[i].bass >= 0)
                                 clipNotes.push_back({{"start", beats * static_cast<double>(i)}, {"length", beats}, {"key", voicings[i].bass}, {"velocity", vel}});
                         }
                         out.structured["chords"] = list;
                         out.structured["clip_notes"] = clipNotes;
                         out.structured["length_beats"] = beats * static_cast<double>(chords.size());
                         std::string text;
                         for (const auto& c : list) {
                             std::string names;
                             for (const auto& n : c["names"])
                                 names += (names.empty() ? "" : " ") + n.get<std::string>();
                             text += (text.empty() ? "" : " | ") + c["symbol"].get<std::string>() + ": " + names;
                         }
                         out.summary = text + ". clip_notes is ready for write_clip.";
                         return out;
                     }});

    // --- write_clip ---
    tools.push_back({"write_clip", "Write a clip",
                     "Creates or replaces a clip: notes with start and length in beats, key (MIDI number or name) and velocity (0..1 or "
                     "1..127), the clip's bars, beats per bar, tempo and key. Checks range, overlaps, key membership and bar length and "
                     "reports problems (errors stop the write; warnings are notes). Returns a clip id for render_audio and export_pack. "
                     "With target and slot (1..8) the clip also goes into that target's clip player; activate: true also makes it the "
                     "slot that the PLAY page's Play plays. Markers name places in the clip (\"Verse\", \"Chorus\"): the user sees them as "
                     "tags under the piano roll's ruler. Without markers here, a clip that is replaced keeps its own.",
                     schema(R"json({"type":"object","additionalProperties":false,"required":["name","bars","tempo","notes"],"properties":{
                        "clip_id":{"type":"string","description":"replace this clip"},
                        "name":{"type":"string","minLength":1,"maxLength":60,"description":"used in file names, such as \"chords\" or \"melody\""},
                        "bars":{"type":"number","exclusiveMinimum":0,"maximum":64},
                        "beats_per_bar":{"type":"integer","minimum":1,"maximum":16},
                        "tempo":{"type":"number","minimum":20,"maximum":400},
                        "key":{"type":"string","description":"such as \"F minor\"; notes outside it are reported"},
                        "root":{"type":["integer","string"],"description":"the key that plays the clip untransposed (default: the key's tonic near C4)"},
                        "notes":{"type":"array","maxItems":2048,"items":{"type":"object","additionalProperties":false,"required":["start","length"],"properties":{
                            "start":{"type":"number","minimum":0},"length":{"type":"number","exclusiveMinimum":0},
                            "key":{"type":["integer","string"]},"note":{"type":["integer","string"],"description":"the same as key"},
                            "velocity":{"type":"number","minimum":0,"maximum":127}}}},
                        "markers":{"type":"array","maxItems":128,"description":"names for places in the clip; they change nothing that plays. Omitted: a replaced clip keeps its markers; []: none",
                            "items":{"type":"object","additionalProperties":false,"properties":{
                            "beat":{"type":"number","minimum":0,"maximum":4096,"description":"where, in beats from the clip's start"},
                            "bar":{"type":"integer","minimum":1,"maximum":1024,"description":"or the start of this bar, from 1"},
                            "text":{"type":"string","maxLength":128,"description":"such as \"Chorus\" (default: its number)"}}}},
                        "target":{"type":"string"},"slot":{"type":"integer","minimum":1,"maximum":8},"activate":{"type":"boolean"}}})json"),
                     schema(R"json({"type":"object","required":["clip_id","name","notes","length_beats","issues"],"properties":{"clip_id":{"type":"string"},
                        "name":{"type":"string"},"notes":{"type":"integer"},"length_beats":{"type":"number"},"key":{"type":"string"},
                        "markers":{"type":"array"},"markers_kept":{"type":"integer"},
                        "issues":{"type":"array","items":{"type":"object","required":["severity","code","path","message","fix"]}},"loaded_into":{"type":"object"}}})json"),
                     false, false, false, [&bridge](const J& a, Call& call) {
                         for (std::size_t i = 0; i < a["notes"].size(); ++i)
                             if (!a["notes"][i].contains("key") && !a["notes"][i].contains("note"))
                                 fail("/notes/" + std::to_string(i), "the note has no key", "add \"key\": 60 or a name such as \"F3\"");
                         zed::Clip clip = clipFromArgs(a);
                         music::Key key;
                         if (!clip.key.empty()) {
                             key = keyArg(a, false);
                             clip.key = key.name();
                             if (!a.contains("root"))
                                 clip.root = 60 + ((key.tonic - 60) % 12 + 12) % 12 - (key.tonic > 6 ? 12 : 0);
                         }
                         const auto issues = music::validateClip(clip, key);
                         J list = J::array();
                         std::vector<Problem> errors;
                         for (const auto& is : issues) {
                             list.push_back({{"severity", is.error ? "error" : "warning"}, {"code", is.code}, {"path", is.path}, {"message", is.message}, {"fix", is.fix}});
                             if (is.error)
                                 errors.push_back({is.path, is.message, is.fix});
                         }
                         if (!errors.empty())
                             throw ToolError{errors};
                         // The target is checked before anything is written, so a refused call changes nothing.
                         if (a.contains("slot") && !a.contains("target"))
                             fail("/slot", "slot needs a target", "add the target whose clip player gets the clip");
                         if (a.contains("target"))
                             bridge.checkTarget(argString(a, "target"));
                         std::string id = argString(a, "clip_id", "");
                         const bool keepMarkers = !a.contains("markers");
                         if (!id.empty()) {
                             zed::Clip old;
                             if (!bridge.loadClip(id, old))
                                 fail("/clip_id", "no clip \"" + id + "\" to replace", "leave clip_id out to make a new clip");
                             if (keepMarkers)
                                 clip.markers = old.markers;
                         }
                         id = bridge.saveClip(clip, id);
                         bridge.report(call, "wrote the clip \"" + clip.name + "\" (" + id + ")");
                         ToolOutput out;
                         out.structured = {{"clip_id", id}, {"name", clip.name}, {"notes", clip.notes.size()}, {"length_beats", clip.lengthBeats()},
                                           {"issues", list}};
                         if (key.valid())
                             out.structured["key"] = key.name();
                         if (a.contains("target")) {
                             const std::string t = argString(a, "target");
                             const int slot = argInt(a, "slot", 1);
                             const bool activate = argBool(a, "activate", false);
                             const zed::Clip written = clip;
                             bridge.edit(t, call, "Clip " + std::to_string(slot) + ": " + clip.name, [&](Patch& p) {
                                 auto& there = p.clips[static_cast<std::size_t>(slot - 1)];
                                 // The user's own tags in that slot stay, unless the agent says what goes there.
                                 clip.markers = keepMarkers && !there.markers.empty() ? there.markers : written.markers;
                                 there = clip;
                                 if (activate)
                                     p.set("clip.slot", static_cast<double>(slot));
                             });
                             out.structured["loaded_into"] = {{"target", t}, {"slot", slot}, {"active", activate}};
                         }
                         out.structured["markers"] = markersToJson(clip);
                         if (keepMarkers && !clip.markers.empty()) {
                             out.structured["markers_kept"] = clip.markers.size();
                             addMarkerIssues(clip, out.structured["issues"]);
                         }
                         int warnings = 0;
                         for (const auto& is : issues)
                             warnings += is.error ? 0 : 1;
                         char bars[32];
                         std::snprintf(bars, sizeof bars, "%.4g", clip.bars);
                         out.summary = "Clip " + id + " \"" + clip.name + "\": " + std::to_string(clip.notes.size()) + " notes over " +
                                       std::string(bars) + " bar(s)" + (warnings ? ", " + std::to_string(warnings) + " warning(s)" : "") +
                                       (out.structured.contains("loaded_into") ? ", in clip slot " + std::to_string(argInt(a, "slot", 1)) : "") + "." +
                                       (out.structured.contains("markers_kept") ? " Kept its " + std::to_string(clip.markers.size()) + " marker(s)." : "");
                         return out;
                     }});

    // --- get_clip ---
    tools.push_back({"get_clip", "Read a clip",
                     "Reads a clip by its id, or the clip in a target's clip player slot: its notes, length, tempo and key, and its markers "
                     "(the named tags under the piano roll's ruler).",
                     schema(R"json({"type":"object","additionalProperties":false,"properties":{
                        "clip_id":{"type":"string"},"target":{"type":"string"},"slot":{"type":"integer","minimum":1,"maximum":8}}})json"),
                     schema(R"json({"type":"object","required":["clip"],"properties":{"clip_id":{"type":"string"},
                        "clip":{"type":"object","required":["name","bars","beats_per_bar","tempo","key","notes","markers"]}}})json"),
                     true, false, true, [&bridge](const J& a, Call& call) {
                         zed::Clip c;
                         ToolOutput out;
                         if (a.contains("clip_id")) {
                             if (!bridge.loadClip(argString(a, "clip_id"), c))
                                 fail("/clip_id", "no clip \"" + argString(a, "clip_id") + "\"", "use an id from write_clip");
                             out.structured["clip_id"] = argString(a, "clip_id");
                         } else if (a.contains("target")) {
                             const std::string t = argString(a, "target");
                             bridge.checkTarget(t);
                             const int slot = argInt(a, "slot", 1);
                             c = bridge.patch(t, call).clips[static_cast<std::size_t>(slot - 1)];
                         } else {
                             fail("", "say which clip", "give clip_id, or target and slot");
                         }
                         out.structured["clip"] = clipToJson(c);
                         out.summary = clipToText(c) + ".";
                         return out;
                     }});

    // --- edit_markers ---
    tools.push_back({"edit_markers", "Edit a clip's markers",
                     "Adds, renames, moves or removes a clip's markers: named tags for places in it (\"Verse\", \"Chorus\"), which the user "
                     "sees and edits under the piano roll's ruler on the PLAY page. The notes stay as they are. Works on the clip in a "
                     "target's clip player slot, or on a stored clip (clip_id). The operations run in order; together they are one undo "
                     "step. A marker added without a text gets its number, as the user's do: 1 for the first, 2 for the second. Returns "
                     "all of the clip's markers.",
                     schema(R"json({"type":"object","additionalProperties":false,"required":["operations"],"properties":{
                        "target":{"type":"string"},"slot":{"type":"integer","minimum":1,"maximum":8,"description":"default 1"},
                        "clip_id":{"type":"string","description":"a stored clip, instead of target and slot"},
                        "operations":{"type":"array","minItems":1,"maxItems":256,"items":{"type":"object","additionalProperties":false,"required":["op"],"properties":{
                            "op":{"enum":["add","rename","move","remove","clear"]},
                            "marker":{"type":["string","integer"],"description":"rename, move, remove: which one, by what it says now, such as \"2\" or \"Chorus\""},
                            "at":{"type":"number","minimum":0,"description":"or by the beat it is at now (with marker too, when several say the same)"},
                            "beat":{"type":"number","minimum":0,"maximum":4096,"description":"add, move: where to, in beats from the clip's start"},
                            "bar":{"type":"integer","minimum":1,"maximum":1024,"description":"add, move: or the start of this bar, from 1"},
                            "text":{"type":"string","maxLength":128,"description":"add, rename: what it says"}}}}}})json"),
                     schema(R"json({"type":"object","required":["markers","changed","issues"],"properties":{"target":{"type":"string"},"slot":{"type":"integer"},
                        "clip_id":{"type":"string"},"changed":{"type":"boolean"},"issues":{"type":"array"},
                        "markers":{"type":"array","items":{"type":"object","required":["beat","place","text"],"properties":{
                            "beat":{"type":"number"},"place":{"type":"string"},"text":{"type":"string"}}}}}})json"),
                     false, false, false, [&bridge](const J& a, Call& call) {
                         const J& operations = a["operations"];
                         ToolOutput out;
                         zed::Clip clip;
                         if (a.contains("clip_id") == a.contains("target"))
                             fail("", a.contains("target") ? "give either a target or a clip_id" : "say which clip", "give target and slot, or clip_id");
                         if (a.contains("clip_id")) {
                             const std::string id = argString(a, "clip_id");
                             if (a.contains("slot"))
                                 fail("/slot", "slot goes with a target", "leave slot out for a stored clip");
                             if (!bridge.loadClip(id, clip))
                                 fail("/clip_id", "no clip \"" + id + "\"", "use an id from write_clip");
                             const auto before = clip.markers;
                             editMarkers(clip, operations);
                             out.structured = {{"clip_id", id}, {"changed", clip.markers != before}};
                             if (clip.markers != before) {
                                 bridge.saveClip(clip, id);
                                 bridge.report(call, "edited the markers of the clip \"" + clip.name + "\" (" + id + ")");
                             }
                         } else {
                             const std::string t = argString(a, "target");
                             const int slot = argInt(a, "slot", 1);
                             bridge.checkTarget(t);
                             const std::string kind = argString(operations[0], "op");
                             const std::string label = operations.size() > 1 ? "Edit markers"
                                                       : kind == "add"       ? "Add marker " + argString(operations[0], "text", "")
                                                       : kind == "rename"    ? "Rename marker"
                                                       : kind == "move"      ? "Move marker"
                                                       : kind == "remove"    ? "Delete marker"
                                                                             : "Delete all markers";
                             const auto r = bridge.edit(t, call, label.back() == ' ' ? label.substr(0, label.size() - 1) : label, [&](Patch& p) {
                                 clip = p.clips[static_cast<std::size_t>(slot - 1)];
                                 editMarkers(clip, operations);
                                 p.clips[static_cast<std::size_t>(slot - 1)].markers = clip.markers;
                             });
                             out.structured = {{"target", t}, {"slot", slot}, {"changed", r.applied}};
                         }
                         out.structured["markers"] = markersToJson(clip);
                         out.structured["issues"] = J::array();
                         addMarkerIssues(clip, out.structured["issues"]);
                         std::string list;
                         for (const auto& m : out.structured["markers"]) {
                             if (list.size() > 300) {
                                 list += ", ...";
                                 break;
                             }
                             list += (list.empty() ? "" : ", ") + m["text"].get<std::string>() + " at " + m["place"].get<std::string>();
                         }
                         out.summary = clip.markers.empty() ? std::string("The clip has no markers.")
                                                            : "The clip has " + std::to_string(clip.markers.size()) + " marker(s): " + list + ".";
                         return out;
                     }});

    // --- clip_player ---
    tools.push_back({"clip_player", "Look at and show the clip player",
                     "The clip player of a live instance, as the user has it in front of them. status: the chosen slot, whether its clip "
                     "plays and where, the playhead (the yellow line where Play starts), the stretch and the keys in view, and which notes "
                     "(places in get_clip's list) or marker the user has selected. view: shows the user a place: opens the piano roll in "
                     "full screen and scrolls and zooms it to from_beat..to_beat and low_key..high_key, or makes the rows taller or shorter "
                     "with row_height; playhead moves the yellow line. copied: the notes the user copied last, in Zederia's piano roll, in "
                     "FL Studio's (Ctrl+C there; its piano roll's menu opens for a moment) or as MIDI in any program. paste: puts those into "
                     "the clip, as one undo step. Playing the clip is left to the user; audition plays notes through the instance.",
                     schema(R"json({"type":"object","additionalProperties":false,"required":["target"],"properties":{
                        "target":{"type":"string","description":"a \"live:...\" instance"},
                        "action":{"enum":["status","view","copied","paste"],"description":"default status"},
                        "slot":{"type":"integer","minimum":1,"maximum":8,"description":"view: choose this slot and show its clip; paste: into this slot (default: the chosen one)"},
                        "full_screen":{"type":"boolean","description":"view: the large piano roll (default when it scrolls or zooms), or false for the page"},
                        "from_beat":{"type":"number","minimum":0,"maximum":4096,"description":"view: the beat at the left edge"},
                        "to_beat":{"type":"number","minimum":0,"maximum":4096,"description":"view: the beat at the right edge"},
                        "low_key":{"type":["integer","string"],"description":"view, with high_key: the lowest key to show, a MIDI number or a name (C4 is 60)"},
                        "high_key":{"type":["integer","string"]},
                        "row_height":{"type":"number","minimum":6,"maximum":64,"description":"view: the vertical zoom, a row's height in pixels at 100 % (18 to begin with)"},
                        "playhead":{"type":"number","minimum":0,"maximum":4096,"description":"view: move the playhead here, in beats"},
                        "beat":{"type":"number","minimum":0,"maximum":4096,"description":"paste: where, in beats (default: the playhead)"},
                        "replace":{"type":"boolean","description":"paste: in place of the clip's notes (default: beside them)"}}})json"),
                     schema(R"json({"type":"object","required":["target","action","slot","clip","playing","window_open"],"properties":{
                        "target":{"type":"string"},"action":{"type":"string"},"slot":{"type":"integer"},"clip":{"type":"object"},
                        "playing":{"type":"boolean"},"position":{"type":"number"},"loop":{"type":"boolean"},"host_playing":{"type":"boolean"},
                        "window_open":{"type":"boolean"},"page":{"type":"string"},"full_screen":{"type":"boolean"},"playhead":{"type":"number"},
                        "view":{"type":"object","required":["from_beat","to_beat","low_key","high_key","row_height"]},
                        "selected_notes":{"type":"array","items":{"type":"integer"}},"selected_marker":{"type":"object"},
                        "copied_from":{"enum":["nothing","zederia","midi","fl_studio"]},
                        "copied":{"type":"object","required":["from","notes"]},
                        "pasted":{"type":"object","required":["notes","slot","beat","from"]}}})json"),
                     false, false, false, [&bridge](const J& a, Call& call) {
                         const std::string t = argString(a, "target"), action = argString(a, "action", "status");
                         if (!Bridge::isLive(t))
                             fail("/target", "only a live instance has a clip player to look at", "for a headless session use get_clip, write_clip and edit_markers");
                         bridge.checkTarget(t);
                         // An argument of another action means the action was forgotten: say so rather than ignore it.
                         static const std::vector<std::pair<const char*, const char*>> uses = {
                             {"full_screen", "view"}, {"from_beat", "view"}, {"to_beat", "view"}, {"low_key", "view"}, {"high_key", "view"},
                             {"row_height", "view"}, {"playhead", "view"}, {"beat", "paste"}, {"replace", "paste"}};
                         for (const auto& [name, use] : uses)
                             if (a.contains(name) && action != use)
                                 fail(std::string("/") + name, std::string(name) + " goes with action " + use + ", not " + action, std::string("add \"action\": \"") + use + "\"");
                         if (a.contains("slot") && action != "view" && action != "paste")
                             fail("/slot", "slot goes with action view or paste, not " + action, "get_clip reads the clip in any slot");

                         ToolOutput out;
                         J state;
                         const auto keyArgument = [&](const char* name) { return noteArg(a[name], std::string("/") + name); };
                         if (action == "view") {
                             if (a.contains("low_key") != a.contains("high_key"))
                                 fail(a.contains("low_key") ? "/high_key" : "/low_key", "the keys to show need both ends", "give low_key and high_key, or row_height alone");
                             if (a.contains("low_key") && a.contains("row_height"))
                                 fail("/row_height", "low_key and high_key set the rows' height already", "give either the keys or row_height");
                             J view = J::object();
                             for (const char* name : {"full_screen", "from_beat", "to_beat", "row_height", "playhead"})
                                 if (a.contains(name))
                                     view[name] = a[name];
                             if (a.contains("low_key")) {
                                 view["low_key"] = keyArgument("low_key");
                                 view["high_key"] = keyArgument("high_key");
                             }
                             if (a.contains("slot")) {
                                 if (!bridge.liveRequest(t, "clip_player", {{"action", "status"}}, call).value("window_open", false))
                                     fail("/target", "Zederia's window is closed: there is nothing to show the clip in", "ask the user to open Zederia's window in the host");
                                 const int slot = argInt(a, "slot", 1);
                                 bridge.edit(t, call, "Clip slot " + std::to_string(slot), [slot](Patch& p) { p.set("clip.slot", static_cast<double>(slot)); });
                             }
                             state = bridge.liveRequest(t, "clip_player", {{"action", "view"}, {"view", view}}, call);
                         } else if (action == "copied" || action == "paste") {
                             state = copiedNotes(bridge, t, call);
                             const J copied = state["copied"];
                             state.erase("copied");
                             const std::size_t count = copied["notes"].size();
                             if (action == "copied") {
                                 J notes = copied["notes"];
                                 for (auto& n : notes)
                                     n["note"] = zed::noteName(n["key"].get<int>());
                                 out.structured["copied"] = {{"from", copied["from"]}, {"notes", notes}};
                                 for (const char* name : {"tempo", "beats_per_bar"})
                                     if (copied.contains(name))
                                         out.structured["copied"][name] = copied[name];
                             } else {
                                 if (count == 0)
                                     fail("/action", "there are no copied notes to paste", "the user copies them first: Ctrl+C in Zederia's or FL Studio's piano roll, or MIDI from any program");
                                 const int slot = argInt(a, "slot", state.value("slot", 1));
                                 const bool replace = argBool(a, "replace", false);
                                 const double beat = argNumber(a, "beat", replace || slot != state.value("slot", 1) ? 0.0 : state.value("playhead", 0.0));
                                 bridge.edit(t, call, "Paste " + std::to_string(count) + " notes into clip " + std::to_string(slot),
                                             [&](Patch& p) { pasteNotes(p.clips[static_cast<std::size_t>(slot - 1)], copied, beat, replace); });
                                 state = bridge.liveRequest(t, "clip_player", {{"action", "status"}}, call);
                                 out.structured["pasted"] = {{"notes", count}, {"slot", slot}, {"beat", beat}, {"from", copied["from"]}};
                             }
                         } else {
                             state = bridge.liveRequest(t, "clip_player", {{"action", "status"}}, call);
                         }
                         out.structured.update(state);
                         out.structured["target"] = t;
                         out.structured["action"] = action;

                         const auto number = [](const J& v) {
                             char text[32];
                             std::snprintf(text, sizeof text, "%.4g", v.get<double>());
                             return std::string(text);
                         };
                         const J& clip = state["clip"];
                         out.summary = "Clip slot " + std::to_string(state.value("slot", 1)) + (clip.value("name", "").empty() ? "" : " (\"" + clip.value("name", "") + "\")") + ": " +
                                       std::to_string(clip.value("notes", 0)) + " notes over " + number(clip["bars"]) + " bar(s), " + (state.value("playing", false) ? "playing" : "not playing") + ".";
                         if (state.contains("view"))
                             out.summary += " " + std::string(state.value("full_screen", false) ? "Full screen shows" : "The page shows") + " beats " + number(state["view"]["from_beat"]) + " to " +
                                            number(state["view"]["to_beat"]) + ", keys " + zed::noteName(state["view"]["low_key"].get<int>()) + " to " + zed::noteName(state["view"]["high_key"].get<int>()) + ".";
                         else if (!state.value("window_open", false))
                             out.summary += " Zederia's window is closed.";
                         if (out.structured.contains("copied"))
                             out.summary = std::to_string(out.structured["copied"]["notes"].size()) + " copied note(s), from " + out.structured["copied"]["from"].get<std::string>() + ".";
                         if (out.structured.contains("pasted"))
                             out.summary = "Pasted " + std::to_string(out.structured["pasted"]["notes"].get<std::size_t>()) + " notes into clip " +
                                           std::to_string(out.structured["pasted"]["slot"].get<int>()) + " at beat " + number(out.structured["pasted"]["beat"]) + ".";
                         return out;
                     }});
}

} // namespace zmcp

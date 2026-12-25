// The play features (plan 3.9, 6.1): arpeggiator order and timing for every mode, the step lane,
// chord memory, scale lock and strum, the clip player against its source MIDI file, MIDI out
// content, and the MIDI file reader and writer.
#include "../support/EngineRig.h"
#include "zederia/midi/MidiFile.h"
#include "zederia/patch/ClipMarkers.h"
#include "zederia/play/Player.h"
#include "zederia/render/OfflineRenderer.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <map>

using namespace zed;
using Catch::Approx;

namespace {

constexpr double kRate = 48000.0;
constexpr std::int64_t kBeat = 24000; // samples per quarter note at 120 bpm

struct Played {
    int key = 0;
    std::int64_t on = 0, off = -1;
    float velocity = 0.0f;
};

// The notes the play features sent out, in the order they started.
std::vector<Played> notesOf(const RenderResult& r) {
    std::vector<Played> notes;
    std::map<int, std::size_t> open;
    for (const SeqEvent& e : r.midiOut) {
        if (e.event.type == MidiEvent::Type::NoteOn) {
            open[e.event.number] = notes.size();
            notes.push_back({e.event.number, e.sample, -1, e.event.value});
        } else if (e.event.type == MidiEvent::Type::NoteOff) {
            const auto it = open.find(e.event.number);
            if (it != open.end()) {
                notes[it->second].off = e.sample;
                open.erase(it);
            }
        }
    }
    return notes;
}

std::vector<int> keysOf(const std::vector<Played>& notes) {
    std::vector<int> keys;
    for (const Played& p : notes)
        keys.push_back(p.key);
    return keys;
}

std::vector<SeqEvent> chordHeld(std::vector<int> keys, std::int64_t from, std::int64_t to, float velocity = 0.8f) {
    std::vector<SeqEvent> events;
    for (const int k : keys)
        events.push_back({from, MidiEvent::noteOn(0, k, velocity)});
    for (const int k : keys)
        events.push_back({to, MidiEvent::noteOff(0, k)});
    std::stable_sort(events.begin(), events.end(), [](const SeqEvent& a, const SeqEvent& b) { return a.sample < b.sample; });
    return events;
}

RenderResult perform(const Patch& p, const std::vector<SeqEvent>& events, double tail = 0.5, std::uint64_t seed = 1) {
    RenderSettings settings;
    settings.tailSeconds = tail;
    settings.seed = seed;
    return renderOffline(p, events, settings);
}

Patch arpPatch(const char* mode, const char* rate = "1/16") {
    Patch p;
    p.set("arp.on", 1);
    p.set("arp.mode", Registry::get().find("arp.mode")->choiceIndex(mode));
    p.set("arp.rate", Registry::get().find("arp.rate")->choiceIndex(rate));
    p.set("arp.gate", 0.5);
    return p;
}

int choiceOf(const char* id, const char* token) { return Registry::get().find(id)->choiceIndex(token); }

// Drives the engine block by block as a host would, keeping the notes the play features send out.
struct PlayRig {
    Engine engine;
    Transport transport;
    std::vector<SeqEvent> out;
    std::int64_t now = 0;
    explicit PlayRig(const Patch& p) {
        engine.prepare(kRate);
        engine.loadPatch(p);
    }
    void run(int frames, const std::vector<MidiEvent>& events = {}) {
        std::vector<float> l(static_cast<std::size_t>(frames)), r(static_cast<std::size_t>(frames));
        std::vector<MidiEvent> made(2048);
        int count = 0;
        ProcessArgs args{l.data(), r.data(), frames, events, transport};
        args.midiOut = made.data();
        args.midiOutCapacity = static_cast<int>(made.size());
        args.midiOutCount = &count;
        engine.process(args);
        for (int i = 0; i < count; ++i)
            out.push_back({now + made[static_cast<std::size_t>(i)].offset, made[static_cast<std::size_t>(i)]});
        now += frames;
        if (transport.playing)
            transport.ppqPosition += frames * transport.bpm / (60.0 * kRate);
    }
    void runFor(std::int64_t samples, int block = 256) {
        for (; samples > 0; samples -= block)
            run(static_cast<int>(std::min<std::int64_t>(block, samples)));
    }
    std::vector<Played> notes() const {
        RenderResult r;
        r.midiOut = out;
        return notesOf(r);
    }
};

} // namespace

TEST_CASE("play: Play, Pause and Stop run the clip at its own tempo without a host tempo, and say where it is", "[play][clip]") {
    Patch p;
    Clip& clip = p.clips[0];
    clip.bars = 1;
    clip.tempo = 60.0; // a beat is a second
    clip.notes = {{0.0, 0.5, 60, 0.8}, {1.0, 0.5, 62, 0.8}, {2.0, 0.5, 64, 0.8}, {3.0, 0.5, 65, 0.8}};
    // Only Play plays the clip.
    PlayRig rig(p);
    rig.transport.tempoKnown = false; // the Standalone
    rig.run(256);
    CHECK(rig.engine.clipPosition() < 0.0);
    CHECK_FALSE(rig.engine.clipPlaying());
    rig.engine.playClip();
    rig.runFor(72000); // a beat and a half
    CHECK(rig.engine.clipPlaying());
    auto played = rig.notes();
    REQUIRE(played.size() == 2);
    CHECK(played[0].key == 60);
    CHECK(played[0].on == 256);
    CHECK(played[1].key == 62);
    CHECK(played[1].on == 256 + 48000);
    CHECK(rig.engine.clipPosition() == Approx(1.5).margin(1.0e-6));
    // Pause ends the notes and keeps the place; Play goes on from it.
    rig.engine.pauseClip();
    rig.runFor(48000 * 3);
    CHECK_FALSE(rig.engine.clipPlaying());
    CHECK(rig.engine.clipPaused());
    CHECK(rig.engine.clipPosition() == Approx(1.5).margin(1.0e-6));
    played = rig.notes();
    REQUIRE(played.size() == 2);
    CHECK(played[1].off >= 0);
    const std::int64_t resumed = rig.now;
    rig.engine.playClip();
    rig.runFor(48000);
    played = rig.notes();
    REQUIRE(played.size() == 3);
    CHECK(played[2].key == 64);
    CHECK(played[2].on == resumed + 24000); // beat 2 is half a beat after the place it paused at
    // Stop forgets the place: Play starts over.
    rig.engine.stopClip();
    rig.run(256);
    CHECK_FALSE(rig.engine.clipPlaying());
    CHECK_FALSE(rig.engine.clipPaused());
    CHECK(rig.engine.clipPosition() < 0.0);
    const std::int64_t restarted = rig.now;
    rig.engine.playClip();
    rig.run(256);
    played = rig.notes();
    REQUIRE(played.size() == 4);
    CHECK(played[3].key == 60);
    CHECK(played[3].on == restarted);
    // Without Loop it plays once, then stops by itself.
    rig.engine.loadPatch([&] {
        Patch once = p;
        once.set("clip.loop", 0);
        return once;
    }());
    rig.engine.stopClip();
    rig.run(256);
    rig.engine.playClip();
    rig.runFor(48000 * 5);
    CHECK_FALSE(rig.engine.clipPlaying());
    CHECK(rig.engine.clipPosition() < 0.0);
}

TEST_CASE("play: Play starts from the beat it is given, and moves a run that plays there", "[play][clip]") {
    Patch p;
    Clip& clip = p.clips[0];
    clip.bars = 1;
    clip.tempo = 60.0; // a beat is a second
    clip.notes = {{0.0, 0.5, 60, 0.8}, {1.0, 0.5, 62, 0.8}, {2.0, 0.5, 64, 0.8}, {3.0, 0.5, 65, 0.8}};
    PlayRig rig(p);
    rig.transport.tempoKnown = false;
    rig.run(256);
    // From beat 2 (the playhead marker): the note on it plays at once, the ones before it not.
    const std::int64_t started = rig.now;
    rig.engine.playClip(2.0);
    rig.runFor(24000);
    auto played = rig.notes();
    REQUIRE(played.size() == 1);
    CHECK(played[0].key == 64);
    CHECK(played[0].on == started);
    CHECK(rig.engine.clipPosition() == Approx(2.5).margin(0.01)); // half a beat on
    // Play while it plays moves the run: from beat 1 now, the note sounding ends.
    const std::int64_t moved = rig.now;
    rig.engine.playClip(1.0);
    rig.runFor(256);
    played = rig.notes();
    REQUIRE(played.size() == 2);
    CHECK(played[0].off >= 0); // beat 2's note ended where the run moved
    CHECK(played[0].off <= moved + 256);
    CHECK(played[1].key == 62);
    CHECK(played[1].on == moved);
    // Stop, then Play from the same beat starts there again (not where it stopped).
    rig.runFor(48000);
    rig.engine.stopClip();
    rig.run(256);
    CHECK(rig.engine.clipPosition() < 0.0);
    const std::int64_t again = rig.now;
    rig.engine.playClip(1.0);
    rig.run(256);
    played = rig.notes();
    REQUIRE_FALSE(played.empty());
    CHECK(played.back().key == 62);
    CHECK(played.back().on == again);
    // A beat past the end comes round in a loop.
    rig.engine.stopClip();
    rig.run(256);
    const std::int64_t wrapped = rig.now;
    rig.engine.playClip(4.0 + 3.0);
    rig.run(256);
    played = rig.notes();
    CHECK(played.back().key == 65);
    CHECK(played.back().on == wrapped);
}

TEST_CASE("play: one transport at a time: Play waits while the host plays, and the host's start stops Play's run", "[play][clip]") {
    Patch p;
    Clip& clip = p.clips[0];
    clip.bars = 1;
    clip.tempo = 60.0;
    clip.notes = {{0.0, 0.5, 60, 0.8}, {1.0, 0.5, 62, 0.8}, {2.0, 0.5, 64, 0.8}, {3.0, 0.5, 65, 0.8}};
    PlayRig rig(p);
    rig.transport.bpm = 120.0;
    // The host plays: Play does nothing, and nothing of the clip sounds.
    rig.transport.playing = true;
    rig.run(256);
    rig.engine.playClip(0.0);
    rig.runFor(24000);
    CHECK_FALSE(rig.engine.clipPlaying());
    CHECK(rig.notes().empty());
    // The host stops: Play plays.
    rig.transport.playing = false;
    rig.run(256);
    rig.engine.playClip(0.0);
    rig.runFor(4800);
    CHECK(rig.engine.clipPlaying());
    auto played = rig.notes();
    REQUIRE(played.size() == 1);
    CHECK(played[0].off < 0); // still sounding
    // The host starts: Play's run stops, its note ends, and nothing more of the clip comes.
    rig.transport.playing = true;
    rig.run(256);
    CHECK_FALSE(rig.engine.clipPlaying());
    rig.runFor(48000 * 2);
    played = rig.notes();
    REQUIRE(played.size() == 1);
    CHECK(played[0].off >= 0);
    CHECK(rig.engine.clipPosition() < 0.0);
}

TEST_CASE("play: a clip Play starts follows the host's tempo, or its own with Sync off or without a host tempo", "[play][clip]") {
    Patch p;
    p.clips[0].bars = 1;
    p.clips[0].tempo = 60.0;
    p.clips[0].notes = {{0.0, 0.25, 60, 0.8}, {1.0, 0.25, 62, 0.8}};
    const auto secondNote = [&](bool tempoKnown, bool sync) {
        Patch q = p;
        q.set("clip.sync", sync ? 1.0 : 0.0);
        PlayRig rig(q);
        rig.transport.bpm = 120.0;
        rig.transport.tempoKnown = tempoKnown;
        rig.engine.playClip(0.0);
        rig.runFor(48000 * 2);
        const auto played = rig.notes();
        return played.size() >= 2 ? played[1].on : std::int64_t{-1};
    };
    CHECK(secondNote(true, true) == kBeat); // the host's 120 bpm
    CHECK(secondNote(true, false) == 48000); // its own 60
    CHECK(secondNote(false, true) == 48000); // no host tempo: its own
    CHECK(Registry::get().find("clip.sync")->def == 1.0); // a patch from before keeps following the host
}

TEST_CASE("play: arpeggiator order in every mode", "[play][arp]") {
    const auto run = [](Patch p, int octaves = 1, std::uint64_t seed = 1) {
        p.set("arp.octaves", octaves);
        return keysOf(notesOf(perform(p, chordHeld({60, 64, 67}, 0, 2 * kBeat), 0.5, seed)));
    };
    using V = std::vector<int>;
    CHECK(run(arpPatch("up")) == V{60, 64, 67, 60, 64, 67, 60, 64});
    CHECK(run(arpPatch("down")) == V{67, 64, 60, 67, 64, 60, 67, 64});
    CHECK(run(arpPatch("up_down")) == V{60, 64, 67, 64, 60, 64, 67, 64});
    CHECK(run(arpPatch("up_down_repeat")) == V{60, 64, 67, 67, 64, 60, 60, 64});
    CHECK(run(arpPatch("up"), 2) == V{60, 64, 67, 72, 76, 79, 60, 64});
    CHECK(run(arpPatch("down"), 2) == V{79, 76, 72, 67, 64, 60, 79, 76});

    // Chord: every held note on every step, an octave higher on alternate steps with two octaves.
    const auto chord = notesOf(perform(arpPatch("chord"), chordHeld({60, 64, 67}, 0, kBeat)));
    REQUIRE(chord.size() == 12);
    CHECK(chord[0].on == chord[2].on);
    CHECK(chord[3].on == 6000);
    Patch twoOctaves = arpPatch("chord");
    twoOctaves.set("arp.octaves", 2);
    const auto keys = keysOf(notesOf(perform(twoOctaves, chordHeld({60, 64, 67}, 0, kBeat / 2))));
    CHECK(keys == V{60, 64, 67, 72, 76, 79});

    // Random: only the held notes, the same sequence for the same seed, another for another seed.
    const V random = run(arpPatch("random"));
    for (const int k : random)
        CHECK((k == 60 || k == 64 || k == 67));
    CHECK(run(arpPatch("random")) == random);
    CHECK(run(arpPatch("random"), 1, 99) != random);
    // Walk: always to a neighbour.
    const V walk = run(arpPatch("walk"), 2);
    const V order = {60, 64, 67, 72, 76, 79};
    for (std::size_t i = 1; i < walk.size(); ++i) {
        const auto a = std::find(order.begin(), order.end(), walk[i - 1]) - order.begin();
        const auto b = std::find(order.begin(), order.end(), walk[i]) - order.begin();
        CHECK(std::abs(a - b) == 1);
    }
    // As played: the order the keys went down.
    std::vector<SeqEvent> pressed = {{0, MidiEvent::noteOn(0, 67, 0.8f)}, {10, MidiEvent::noteOn(0, 60, 0.8f)},
                                     {20, MidiEvent::noteOn(0, 64, 0.8f)}};
    for (const int k : {67, 60, 64})
        pressed.push_back({2 * kBeat, MidiEvent::noteOff(0, k)});
    CHECK(keysOf(notesOf(perform(arpPatch("as_played"), pressed))) == V{67, 60, 64, 67, 60, 64, 67, 60});
}

TEST_CASE("play: arpeggiator timing, gate, swing, latch and restart", "[play][arp]") {
    // On the song's grid at the step rate; the gate sets the length.
    const auto notes = notesOf(perform(arpPatch("up"), chordHeld({60, 64}, 0, kBeat)));
    REQUIRE(notes.size() == 4);
    for (std::size_t i = 0; i < notes.size(); ++i) {
        CHECK(notes[i].on == static_cast<std::int64_t>(i) * 6000);
        CHECK(notes[i].off == notes[i].on + 3000);
        CHECK(notes[i].velocity == Approx(0.8f).margin(0.01f));
    }
    // Swing delays every second step by up to half a step.
    Patch swung = arpPatch("up", "1/8");
    swung.set("arp.swing", 1.0);
    const auto s = notesOf(perform(swung, chordHeld({60, 64}, 0, 2 * kBeat)));
    REQUIRE(s.size() == 4);
    CHECK(s[0].on == 0);
    CHECK(s[1].on == 12000 + 6000);
    CHECK(s[2].on == 24000);
    CHECK(s[3].on == 36000 + 6000);
    // Triplet rate.
    const auto t = notesOf(perform(arpPatch("up", "1/8T"), chordHeld({60}, 0, kBeat)));
    REQUIRE(t.size() == 3);
    CHECK(t[1].on == 8000);
    CHECK(t[2].on == 16000);

    // A phrase that starts between grid lines starts at once, then follows the grid.
    const auto late = notesOf(perform(arpPatch("up"), chordHeld({60, 64}, 1000, kBeat)));
    REQUIRE(late.size() >= 3);
    CHECK(late[0].on == 1000);
    CHECK(late[1].on == 6000);
    CHECK(late[2].on == 12000);

    // Latch: the pattern goes on after the keys are released; a new chord replaces it.
    Patch latched = arpPatch("up");
    latched.set("arp.latch", 1);
    std::vector<SeqEvent> events = chordHeld({60, 64}, 0, kBeat / 2);
    const auto more = chordHeld({72}, 2 * kBeat, 2 * kBeat + 100);
    events.insert(events.end(), more.begin(), more.end());
    const auto l = notesOf(perform(latched, events, 1.0));
    std::vector<int> before, after;
    for (const Played& p : l)
        (p.on < 2 * kBeat ? before : after).push_back(p.key);
    CHECK(before.size() == 8); // two beats of steps although the keys went up after half a beat
    CHECK(std::all_of(after.begin(), after.end(), [](int k) { return k == 72; }));
    CHECK(after.size() >= 4);

    // Restart: a new phrase from silence starts the pattern over; without it the pattern goes on.
    for (const bool restart : {true, false}) {
        Patch p = arpPatch("up");
        p.set("arp.restart", restart ? 1 : 0);
        std::vector<SeqEvent> phrases = chordHeld({60, 64, 67}, 0, 12000); // two steps: 60, 64
        const auto second = chordHeld({60, 64, 67}, kBeat, kBeat + 12000);
        phrases.insert(phrases.end(), second.begin(), second.end());
        const auto k = keysOf(notesOf(perform(p, phrases)));
        REQUIRE(k.size() == 4);
        CHECK(k[2] == (restart ? 60 : 67));
    }

    // Without a running transport the steps count from the first key.
    Patch free = arpPatch("up");
    zedtest::EngineRig rig(free);
    MidiEvent out[256];
    int made = 0;
    std::vector<int> ons;
    for (int block = 0; block < 40; ++block) {
        std::vector<MidiEvent> in;
        if (block == 1)
            in = {MidiEvent::noteOn(100, 60, 0.8f), MidiEvent::noteOn(100, 64, 0.8f)};
        rig.left.resize(512);
        rig.right.resize(512);
        ProcessArgs args{rig.left.data(), rig.right.data(), 512, in, Transport{}};
        args.midiOut = out;
        args.midiOutCapacity = 256;
        args.midiOutCount = &made;
        rig.engine.process(args);
        for (int i = 0; i < made; ++i)
            if (out[i].type == MidiEvent::Type::NoteOn)
                ons.push_back(block * 512 + out[i].offset);
    }
    REQUIRE(ons.size() >= 3);
    CHECK(ons[0] == 612);
    CHECK(ons[1] == 612 + 6000);
    CHECK(ons[2] == 612 + 12000);
}

TEST_CASE("play: a key pressed while nothing shaped the notes ends even if shaping started meanwhile", "[play][chord][arp]") {
    // Found by the soak render (milestone 7): with every play feature off, notes go straight
    // through and nothing is recorded. When the arpeggiator, chord memory, scale lock, a strum or
    // the clip player (now: its Play) came on while such a key was down, its release went into the
    // shaping stage, which knew nothing of it, and the note hung for good.
    struct Case {
        const char* id;
        double value;
    };
    for (const Case c : {Case{"arp.on", 1.0}, Case{"chord.memory", 1.0}, Case{"chord.scale_lock", 1.0}, Case{"chord.strum", 30.0},
                         Case{"Play", 0.0}}) {
        INFO(c.id);
        Patch p;
        p.set("env1.release", 20.0);
        zedtest::EngineRig rig(p);
        rig.run(512, {MidiEvent::noteOn(0, 60, 0.8f)});
        rig.run(512);
        CHECK(rig.engine.activeVoices() == 1);
        if (std::string_view(c.id) == "Play")
            rig.engine.playClip(c.value); // the clip player's Play while the key is down
        else
            rig.engine.params().set(zedtest::idx(c.id), c.value); // switched on while the key is down
        rig.run(512);
        rig.run(512, {MidiEvent::noteOff(0, 60)});
        for (int b = 0; b < 40; ++b)
            rig.run(512);
        CHECK(rig.engine.activeVoices() == 0);
        // And a key pressed now is shaped as usual and ends too.
        rig.run(512, {MidiEvent::noteOn(0, 62, 0.8f)});
        for (int b = 0; b < 20; ++b)
            rig.run(512);
        rig.run(512, {MidiEvent::noteOff(0, 62)});
        for (int b = 0; b < 60; ++b)
            rig.run(512);
        CHECK(rig.engine.activeVoices() == 0);
    }
}

TEST_CASE("play: a key held when the clip player starts is released where it went down", "[play][clip][arp]") {
    // Found by the soak render (milestone 7): a key went down while the arpeggiator took the keys,
    // then the clip player came on (in the key trigger it had until 1.1.0); the key's release went
    // to the clip player, the arpeggiator never heard it and played that key on for good. Now Play
    // starts the clip, and the release still goes to the arpeggiator.
    Patch p = arpPatch("up");
    p.set("arp.octaves", 3);
    zedtest::EngineRig rig(p);
    MidiEvent out[256];
    int made = 0;
    std::vector<std::pair<int, int>> starts; // block, key
    for (int block = 0; block < 100; ++block) {
        std::vector<MidiEvent> in;
        if (block == 1)
            in = {MidiEvent::noteOn(0, 72, 0.8f)};
        if (block == 20)
            rig.engine.playClip(0.0); // the clip player plays from now on
        if (block == 40)
            in = {MidiEvent::noteOff(0, 72)};
        rig.left.resize(512);
        rig.right.resize(512);
        ProcessArgs args{rig.left.data(), rig.right.data(), 512, in, Transport{}};
        args.midiOut = out;
        args.midiOutCapacity = 256;
        args.midiOutCount = &made;
        rig.engine.process(args);
        for (int i = 0; i < made; ++i)
            if (out[i].type == MidiEvent::Type::NoteOn)
                starts.emplace_back(block, out[i].number);
    }
    int before = 0, after = 0;
    for (const auto& [block, key] : starts)
        (block < 40 ? before : after) += block < 40 || block > 41 ? 1 : 0;
    CHECK(before >= 3); // the arpeggio of the held key
    CHECK(after == 0);  // stops when the key comes up
    for (int b = 0; b < 40; ++b)
        rig.run(512);
    CHECK(rig.engine.activeVoices() == 0);
}

TEST_CASE("play: switching Latch off lets go of the keys released while it was on", "[play][arp]") {
    // Found by the soak render (milestone 7): with Latch on, a key let go stayed in the pattern;
    // when Latch went off while another key was still down, that key never left, so the pattern
    // played on after the last key came up.
    Patch p = arpPatch("up");
    p.set("arp.latch", 1);
    zedtest::EngineRig rig(p);
    MidiEvent out[256];
    int made = 0;
    std::vector<std::pair<int, int>> starts; // block, key
    for (int block = 0; block < 120; ++block) {
        std::vector<MidiEvent> in;
        if (block == 1)
            in = {MidiEvent::noteOn(0, 60, 0.8f), MidiEvent::noteOn(0, 64, 0.8f)};
        if (block == 10)
            in = {MidiEvent::noteOff(0, 60)}; // latched: 60 stays in the pattern
        if (block == 30)
            rig.engine.params().set(zedtest::idx("arp.latch"), 0.0); // Latch off while 64 is still down
        if (block == 60)
            in = {MidiEvent::noteOff(0, 64)};
        rig.left.resize(512);
        rig.right.resize(512);
        ProcessArgs args{rig.left.data(), rig.right.data(), 512, in, Transport{}};
        args.midiOut = out;
        args.midiOutCapacity = 256;
        args.midiOutCount = &made;
        rig.engine.process(args);
        for (int i = 0; i < made; ++i)
            if (out[i].type == MidiEvent::Type::NoteOn)
                starts.emplace_back(block, out[i].number);
    }
    int sixties = 0, afterRelease = 0, onlySixtyFour = 0;
    for (const auto& [block, key] : starts) {
        if (block > 10 && block < 30)
            sixties += key == 60 ? 1 : 0; // latched: 60 still plays
        if (block > 31 && block < 60)
            onlySixtyFour += key == 64 ? 0 : 1;
        if (block > 61)
            ++afterRelease;
    }
    CHECK(sixties >= 1);
    CHECK(onlySixtyFour == 0); // with Latch off only the key still down plays
    CHECK(afterRelease == 0);  // and when it comes up, the pattern stops
}

TEST_CASE("play: the step lane: rests, ties, transposition, velocity and ratchets", "[play][arp]") {
    Patch p = arpPatch("up");
    p.set("arp.steps", 4);
    p.set("arp.pattern", 3); // pattern slot 3
    ArpPattern& lane = p.arpPatterns[2];
    lane.steps = {ArpStep{}, ArpStep{StepState::Tie}, ArpStep{StepState::Rest}, ArpStep{StepState::On, 0.5, 12, 2}};
    const auto notes = notesOf(perform(p, chordHeld({60, 64}, 0, kBeat)));
    REQUIRE(notes.size() == 3);
    CHECK(notes[0].key == 60);
    CHECK(notes[0].on == 0);
    CHECK(notes[0].off == 6000 + 3000); // held through the tie
    CHECK(notes[1].key == 64 + 12);
    CHECK(notes[1].on == 18000);
    CHECK(notes[1].off == 18000 + 1500);
    CHECK(notes[1].velocity == Approx(0.4f).margin(0.01f));
    CHECK(notes[2].key == 64 + 12);
    CHECK(notes[2].on == 18000 + 3000); // the second ratchet
}

TEST_CASE("play: chord memory, scale lock and strum", "[play][chord]") {
    Patch p;
    p.set("chord.memory", 1);
    const auto chord = notesOf(perform(p, chordHeld({60}, 0, kBeat)));
    REQUIRE(chord.size() == 3);
    CHECK(keysOf(chord) == std::vector<int>{60, 64, 67});
    CHECK(chord[2].on == 0);
    CHECK(chord[2].off == kBeat);
    p.chordNotes = {0, 7, 12};
    CHECK(keysOf(notesOf(perform(p, chordHeld({50}, 0, kBeat)))) == std::vector<int>{50, 57, 62});

    // Scale lock: snap to the nearest note of C major (the lower one on a tie), or drop the note.
    Patch lock;
    lock.set("chord.scale_lock", 1);
    CHECK(keysOf(notesOf(perform(lock, chordHeld({61}, 0, kBeat)))) == std::vector<int>{60});
    CHECK(keysOf(notesOf(perform(lock, chordHeld({66}, 0, kBeat)))) == std::vector<int>{65});
    lock.set("chord.key", choiceOf("chord.key", "a"));
    lock.set("chord.scale", choiceOf("chord.scale", "minor_pentatonic"));
    CHECK(keysOf(notesOf(perform(lock, chordHeld({59}, 0, kBeat)))) == std::vector<int>{60}); // B -> C, the nearer
    lock.set("chord.lock_mode", choiceOf("chord.lock_mode", "filter"));
    CHECK(notesOf(perform(lock, chordHeld({59}, 0, kBeat))).empty());
    CHECK(keysOf(notesOf(perform(lock, chordHeld({60}, 0, kBeat)))) == std::vector<int>{60});

    // Strum: 10 ms between the notes of a chord, upward, downward or alternating.
    Patch strum;
    strum.set("chord.memory", 1);
    strum.set("chord.strum", 10.0);
    const auto up = notesOf(perform(strum, chordHeld({60}, 0, kBeat)));
    REQUIRE(up.size() == 3);
    CHECK(keysOf(up) == std::vector<int>{60, 64, 67});
    CHECK(up[1].on == 480);
    CHECK(up[2].on == 960);
    strum.set("chord.strum_direction", choiceOf("chord.strum_direction", "down"));
    CHECK(keysOf(notesOf(perform(strum, chordHeld({60}, 0, kBeat)))) == std::vector<int>{67, 64, 60});
    strum.set("chord.strum_direction", choiceOf("chord.strum_direction", "alternate"));
    std::vector<SeqEvent> two = chordHeld({60}, 0, kBeat);
    const auto again = chordHeld({60}, 2 * kBeat, 3 * kBeat);
    two.insert(two.end(), again.begin(), again.end());
    CHECK(keysOf(notesOf(perform(strum, two))) == std::vector<int>{60, 64, 67, 67, 64, 60});
    // Hand-played chords strum too, and a key let go before its turn never sounds.
    Patch hand;
    hand.set("chord.strum", 50.0);
    std::vector<SeqEvent> quick = {{0, MidiEvent::noteOn(0, 60, 0.8f)}, {0, MidiEvent::noteOn(0, 64, 0.8f)},
                                   {0, MidiEvent::noteOn(0, 67, 0.8f)}, {3000, MidiEvent::noteOff(0, 67)},
                                   {kBeat, MidiEvent::noteOff(0, 60)}, {kBeat, MidiEvent::noteOff(0, 64)}};
    CHECK(keysOf(notesOf(perform(hand, quick))) == std::vector<int>{60, 64});
}

TEST_CASE("play: only Play starts the clip: neither the host's transport nor a key does", "[play][clip]") {
    Patch p;
    Clip& clip = p.clips[1];
    clip.bars = 1;
    clip.notes = {{0.0, 0.5, 60, 0.8}, {1.0, 0.5, 62, 0.6}, {2.5, 1.0, 64, 1.0}};
    p.set("clip.slot", 2);
    // A patch from before 1.1.0 with the player switched on, on the host's transport or a key, and
    // latched: those settings are retired and do nothing.
    p.set("clip.on", 1);
    p.set("clip.trigger", choiceOf("clip.trigger", "transport"));
    p.set("clip.latch", 1);
    CHECK(notesOf(perform(p, {}, 4.0)).empty()); // the host's transport plays: no clip
    p.set("clip.trigger", choiceOf("clip.trigger", "key"));
    CHECK(notesOf(perform(p, chordHeld({62}, 1000, 1000 + 30000))).empty()); // a key plays only itself
    // Play plays it: two passes of the one-bar loop at the host's tempo, in the slot chosen.
    PlayRig rig(p);
    rig.engine.playClip(0.0);
    rig.runFor(8 * kBeat);
    CHECK(rig.engine.clipPlaying());
    const auto played = rig.notes();
    REQUIRE(played.size() >= 6);
    const std::int64_t starts[] = {0, kBeat, 60000, 4 * kBeat, 5 * kBeat, 4 * kBeat + 60000};
    for (std::size_t i = 0; i < 6; ++i) {
        INFO("note " << i);
        CHECK(played[i].on == starts[i]);
        CHECK(played[i].key == clip.notes[i % 3].key);
        CHECK(played[i].off - played[i].on == static_cast<std::int64_t>(clip.notes[i % 3].length * kBeat));
        CHECK(played[i].velocity == Approx(clip.notes[i % 3].velocity).margin(0.01));
    }
    // A key played meanwhile neither stops, restarts nor transposes it.
    const std::int64_t from = rig.now;
    rig.run(256, {MidiEvent::noteOn(0, 70, 0.8f)});
    rig.runFor(4 * kBeat);
    rig.run(256, {MidiEvent::noteOff(0, 70)});
    CHECK(rig.engine.clipPlaying());
    std::vector<int> clipKeys;
    for (const Played& n : rig.notes())
        if (n.on >= from && n.on < from + 4 * kBeat && n.key != 70) // the next pass of the loop
            clipKeys.push_back(n.key);
    CHECK(clipKeys == std::vector<int>{60, 62, 64});
    // Without the loop it plays once and stops by itself.
    p.set("clip.loop", 0);
    PlayRig once(p);
    once.engine.playClip(0.0);
    once.runFor(8 * kBeat);
    CHECK(keysOf(once.notes()) == std::vector<int>{60, 62, 64});
    CHECK_FALSE(once.engine.clipPlaying());
}

TEST_CASE("play: a clip from a MIDI file plays back what the file holds", "[play][clip][midi]") {
    Clip written;
    written.name = "Riff";
    written.bars = 2;
    written.tempo = 96.0;
    written.key = "A minor";
    Rng rng(5);
    for (int i = 0; i < 24; ++i)
        written.notes.push_back({i * 1.0 / 3.0, 0.25, 45 + static_cast<int>(rng.next() % 24), (1 + rng.next() % 127) / 127.0});
    const auto file = midi::clipToFile(written);
    Clip read;
    std::string error;
    REQUIRE(midi::clipFromFile(file, read, error));
    CHECK(read.name == "Riff");
    CHECK(read.bars == 2.0);
    CHECK(read.minBars == 2.0); // the file's length is the length set for the clip
    CHECK(read.tempo == Approx(96.0).margin(0.01));
    CHECK(read.key == "A minor");
    CHECK(read.root == 57);
    REQUIRE(read.notes.size() == written.notes.size());
    for (std::size_t i = 0; i < read.notes.size(); ++i) {
        CHECK(read.notes[i].start == Approx(written.notes[i].start).margin(0.5 / 960.0));
        CHECK(read.notes[i].key == written.notes[i].key);
        CHECK(read.notes[i].velocity == Approx(written.notes[i].velocity).margin(0.5 / 127.0));
    }
    // Played by the clip player's Play at the host's tempo, every note starts where the file says.
    Patch p;
    p.clips[0] = read;
    p.set("clip.loop", 0);
    PlayRig rig(p);
    rig.engine.playClip(0.0);
    rig.runFor(static_cast<std::int64_t>(4.5 * kRate));
    const auto notes = rig.notes();
    for (const Played& n : notes)
        UNSCOPED_INFO("played " << n.key << " at " << n.on);
    REQUIRE(notes.size() == read.notes.size());
    for (std::size_t i = 0; i < notes.size(); ++i) {
        INFO("note " << i);
        CHECK(notes[i].key == read.notes[i].key);
        CHECK(notes[i].on == static_cast<std::int64_t>(std::ceil(read.notes[i].start * kBeat - 1e-6)));
        CHECK(notes[i].velocity == Approx(read.notes[i].velocity).margin(1e-6));
    }
}

TEST_CASE("play: a clip's MIDI file with an empty track beside the notes holds the same clip", "[play][clip][midi]") {
    Clip clip;
    clip.name = "Riff";
    clip.bars = 2;
    clip.tempo = 98.0;
    clip.key = "D minor";
    clip.notes = {{0.5, 1.0, 62, 0.8}, {4.0, 2.0, 69, 0.5}};
    const auto one = midi::clipToFile(clip);
    const auto two = midi::withEmptyTrack(one);
    CHECK(std::vector<std::uint8_t>(one.begin() + 8, one.begin() + 12) == std::vector<std::uint8_t>{0, 0, 0, 1}); // format 0, one track
    CHECK(std::vector<std::uint8_t>(two.begin() + 8, two.begin() + 12) == std::vector<std::uint8_t>{0, 1, 0, 2}); // format 1, two
    Clip fromOne, fromTwo;
    std::string error;
    REQUIRE(midi::clipFromFile(one, fromOne, error));
    REQUIRE(midi::clipFromFile(two, fromTwo, error));
    CHECK(fromTwo == fromOne);
    CHECK(fromTwo.notes.size() == 2);
    // What is not a MIDI file stays what it is.
    const std::vector<std::uint8_t> text = {'n', 'o', 't', 'e', 's', ' ', 'o', 'f', ' ', 'a', ' ', 's', 'o', 'n', 'g'};
    CHECK(midi::withEmptyTrack(text) == text);
    CHECK(midi::withEmptyTrack({}).empty());
}

TEST_CASE("play: a clip's markers go to a MIDI file and back, and change nothing that plays", "[play][clip][midi][markers]") {
    Clip clip;
    clip.bars = 4;
    clip.notes = {{0.0, 1.0, 60, 0.8}, {4.0, 1.0, 64, 0.8}, {15.0, 1.0, 67, 0.8}};
    addMarker(clip, 0.0, "Verse");
    addMarker(clip, 4.0);
    addMarker(clip, 4.0, "caf\xc3\xa9");
    addMarker(clip, 9.25);
    addMarker(clip, 16.0, "End");
    addMarker(clip, 20.0, "Later"); // after the clip's end: the file would get longer with it
    Clip read;
    std::string error;
    REQUIRE(midi::clipFromFile(midi::clipToFile(clip), read, error));
    CHECK(read.bars == 4.0);
    CHECK(read.markers == std::vector<ClipMarker>{{0.0, "Verse"}, {4.0, "2"}, {4.0, "caf\xc3\xa9"}, {9.25, "4"}, {16.0, "End"}});
    // Without them the file is the one the notes alone make.
    Clip plain = clip;
    plain.markers.clear();
    CHECK(midi::clipToFile(clip, 960, false) == midi::clipToFile(plain));
    CHECK(midi::clipToFile(clip) != midi::clipToFile(plain));
    // The clip plays the same with them.
    Patch p;
    p.clips[0] = clip;
    PlayRig with(p);
    with.engine.playClip(0.0);
    with.runFor(8 * kBeat);
    p.clips[0] = plain;
    PlayRig without(p);
    without.engine.playClip(0.0);
    without.runFor(8 * kBeat);
    const auto a = with.notes(), b = without.notes();
    REQUIRE(a.size() == b.size());
    REQUIRE(a.size() == 2);
    for (std::size_t i = 0; i < a.size(); ++i) {
        CHECK(a[i].key == b[i].key);
        CHECK(a[i].on == b[i].on);
    }

    // Another program's file: the markers in a track of their own, repeated in the next, one in Latin-1,
    // one blank; a cue point is no marker.
    const std::vector<std::uint8_t> file = {
        'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 1, 0, 2, 0, 96, // 96 ticks per quarter
        'M', 'T', 'r', 'k', 0, 0, 0, 28, 0, 0xFF, 0x06, 1, 'A', 0, 0xFF, 0x07, 1, 'q', 96, 0xFF, 0x06, 4, 'c', 'a', 'f', 0xE9,
        96, 0xFF, 0x06, 2, ' ', ' ', 0, 0xFF, 0x2F, 0,
        'M', 'T', 'r', 'k', 0, 0, 0, 17, 0, 0xFF, 0x06, 1, 'A', 0, 0x90, 60, 100, 96, 0x80, 60, 0, 0, 0xFF, 0x2F, 0};
    std::vector<ClipNote> notes;
    midi::FileInfo info;
    REQUIRE(midi::readNotes(file, notes, info, error));
    REQUIRE(notes.size() == 1);
    CHECK(info.markers == std::vector<ClipMarker>{{0.0, "A"}, {1.0, "caf\xc3\xa9"}});
}

TEST_CASE("play: MIDI out carries only what the play features made", "[play][midi]") {
    Patch plain;
    CHECK(perform(plain, chordHeld({60}, 0, kBeat)).midiOut.empty()); // nothing was made
    Patch arp = arpPatch("up");
    CHECK(perform(arp, chordHeld({60}, 0, kBeat)).midiOut.size() == 8); // four notes, on and off
    arp.set("global.midi_out", 0);
    CHECK(perform(arp, chordHeld({60}, 0, kBeat)).midiOut.empty());
    // The voices play what the arpeggiator makes: one note at a time.
    zedtest::EngineRig rig(arpPatch("up"));
    rig.transport.playing = true;
    rig.run(512, {MidiEvent::noteOn(0, 60, 0.8f), MidiEvent::noteOn(0, 64, 0.8f), MidiEvent::noteOn(0, 67, 0.8f)});
    rig.run(512);
    CHECK(rig.engine.activeVoices() == 1);
}

TEST_CASE("play: an arpeggio with effects renders the same every time", "[play][determinism]") {
    Patch p = arpPatch("random");
    p.addFxSlot(0, Registry::get().effectIndex("chorus"));
    p.addFxSlot(0, Registry::get().effectIndex("delay"));
    p.addFxSlot(2, Registry::get().effectIndex("reverb"));
    const auto events = chordHeld({57, 60, 64, 69}, 0, 4 * kBeat);
    const RenderResult a = perform(p, events, 2.0), b = perform(p, events, 2.0);
    CHECK(a.hash() == b.hash());
    CHECK(a.midiOut.size() == b.midiOut.size());
    RenderSettings blocks;
    blocks.tailSeconds = 2.0;
    blocks.blockSize = 64;
    CHECK(renderOffline(p, events, blocks).hash() == a.hash()); // and the same for another block size
}

TEST_CASE("midi: key names, signatures and damaged files", "[midi]") {
    int tonic = -1;
    bool minor = false;
    REQUIRE(midi::parseKey("A minor", tonic, minor));
    CHECK(tonic == 9);
    CHECK(minor);
    REQUIRE(midi::parseKey("bb", tonic, minor));
    CHECK(tonic == 10);
    CHECK_FALSE(minor);
    REQUIRE(midi::parseKey("F# min", tonic, minor));
    CHECK(midi::keySignature(tonic, minor) == 3);
    CHECK_FALSE(midi::parseKey("H major", tonic, minor));
    CHECK_FALSE(midi::parseKey("C dorian", tonic, minor));
    CHECK(midi::keySignature(4, false) == 4);  // E major
    CHECK(midi::keySignature(10, false) == -2); // B flat major
    CHECK(midi::keyName(-3, false) == "Eb major");
    CHECK(midi::keyName(3, true) == "F# minor");

    // A format 1 file written by hand: two tracks, running status, a note-on of velocity zero as
    // the release.
    const std::vector<std::uint8_t> file = {
        'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 1, 0, 2, 0x01, 0xE0, // 480 ticks per quarter
        'M', 'T', 'r', 'k', 0, 0, 0, 11, 0, 0xFF, 0x51, 3, 0x07, 0xA1, 0x20, 0, 0xFF, 0x2F, 0,
        'M', 'T', 'r', 'k', 0, 0, 0, 16, 0, 0x90, 60, 100, 0x83, 0x60, 60, 0, 0, 64, 90, 0x81, 0x70, 0x80, 64, 0};
    std::vector<ClipNote> notes;
    midi::FileInfo info;
    std::string error;
    // Track 2 length: 0 90 3C 64 | 83 60 3C 00 | 00 40 5A | 81 70 80 40 00 = 16 bytes; no end-of-track (tolerated).
    REQUIRE(midi::readNotes(file, notes, info, error));
    CHECK(info.tempo == Approx(120.0));
    REQUIRE(notes.size() == 2);
    CHECK(notes[0].key == 60);
    CHECK(notes[0].length == Approx(1.0));
    CHECK(notes[1].key == 64);
    CHECK(notes[1].start == Approx(1.0));
    CHECK(notes[1].length == Approx(0.5));

    // Damaged or foreign data is refused with a message, never a crash.
    CHECK_FALSE(midi::readNotes(std::vector<std::uint8_t>{'R', 'I', 'F', 'F'}, notes, info, error));
    CHECK_FALSE(error.empty());
    Rng rng(9);
    for (int trial = 0; trial < 2000; ++trial) {
        std::vector<std::uint8_t> bytes = file;
        const int flips = 1 + static_cast<int>(rng.next() % 6);
        for (int f = 0; f < flips; ++f)
            bytes[rng.next() % bytes.size()] = static_cast<std::uint8_t>(rng.next());
        if (rng.next() % 3 == 0)
            bytes.resize(rng.next() % bytes.size());
        Clip clip;
        (void)midi::clipFromFile(bytes, clip, error);
    }
}

TEST_CASE("play: a key pressed and let go at one moment ends, whatever is switched on", "[play][keys]") {
    // The on-screen keys have no place inside a block, so a quick tap starts and ends at the same sample.
    // The end went first there: with the arpeggiator or chord memory on, the note then never stopped.
    const auto tap = [](int offset, int key) { return std::vector<MidiEvent>{MidiEvent::noteOn(offset, key, 0.8f), MidiEvent::noteOff(offset, key)}; };
    Patch chord, scale, strum;
    chord.set("chord.memory", 1);
    chord.chordNotes = {0, 4, 7};
    scale.set("chord.scale_lock", 1);
    strum = chord;
    strum.set("chord.strum", 40.0);
    const std::pair<const char*, Patch> features[] = {{"arpeggiator", arpPatch("up")}, {"chord memory", chord}, {"scale lock", scale}, {"strum", strum}};
    for (const auto& [name, patch] : features)
        for (const int offset : {0, 100, 255}) { // the block's last sample too: the end belongs to the next block
            INFO(name << ", at " << offset);
            PlayRig rig(patch);
            rig.run(256, tap(offset, 60));
            rig.runFor(48000);
            const auto notes = rig.notes();
            REQUIRE_FALSE(notes.empty());
            for (const Played& n : notes) {
                CHECK(n.off > n.on);
                CHECK(n.on == offset); // one step of the arpeggiator, the chord once, nothing later
            }
            CHECK(rig.engine.activeVoices() == 0);
        }

    // A burst of taps in one block, as a fast typist's or a tool's: every note ends.
    PlayRig burst(arpPatch("up"));
    std::vector<MidiEvent> keys;
    for (int k = 60; k < 74; ++k)
        for (const MidiEvent& e : tap(0, k))
            keys.push_back(e);
    burst.run(256, keys);
    burst.runFor(48000);
    CHECK(burst.engine.activeVoices() == 0);

    // The same key again at the moment it is let go: the new note is held, in either order of the two events.
    for (const bool startFirst : {false, true}) {
        INFO("the start first: " << startFirst);
        PlayRig rig(chord);
        rig.run(256, {MidiEvent::noteOn(0, 60, 0.8f)});
        std::vector<MidiEvent> again{MidiEvent::noteOff(10, 60), MidiEvent::noteOn(10, 60, 0.8f)};
        if (startFirst)
            std::swap(again[0], again[1]);
        rig.run(256, again);
        rig.runFor(24000);
        CHECK(rig.engine.activeVoices() >= 3);
        rig.run(256, {MidiEvent::noteOff(0, 60)});
        rig.runFor(48000);
        CHECK(rig.engine.activeVoices() == 0);
    }
    // Tapped and pressed again at that moment: one note, held until its own end.
    PlayRig twice(chord);
    twice.run(256, {MidiEvent::noteOn(5, 60, 0.8f), MidiEvent::noteOff(5, 60), MidiEvent::noteOn(5, 60, 0.8f)});
    twice.runFor(24000);
    CHECK(twice.engine.activeVoices() >= 3);
    twice.run(256, {MidiEvent::noteOff(0, 60)});
    twice.runFor(48000);
    CHECK(twice.engine.activeVoices() == 0);
    // All notes off right after a start, at the same sample: nothing is left sounding.
    PlayRig off(chord);
    off.run(256, {MidiEvent::noteOn(5, 60, 0.8f), MidiEvent::controller(5, 123, 0.0f)});
    off.runFor(48000);
    CHECK(off.engine.activeVoices() == 0);
}

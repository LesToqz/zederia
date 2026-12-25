// The live link (plan 4.2, 4.8, 6.1): a processor with Agent Link on, reached by the agent server
// through its pipe, while audio runs on its own thread under the audio-thread guard. Edits appear
// in the instance as undo steps labelled with the client's name and can be undone and reverted.
#include "../mcp/McpTestUtil.h"
#include "AgentLink.h"
#include "PluginEditor.h"
#include "PluginProcessor.h"
#include "Session.h"
#include "ui/FileClipboard.h"
#include "ui/NoteClipboard.h"
#include "ui/PlayPage.h"

#include "FakeFlStudio.h" // after JUCE: Windows' own headers define words it uses

#include "zederia/link/Link.h"
#include "zederia/midi/MidiFile.h"
#include "zederia/rt/AudioThreadGuard.h"
#include "zederia/util/Math.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <future>
#include <thread>

using namespace mcptest;
using Catch::Approx;
using zmcp::J;

namespace {

// Runs `work` on a request thread while this (the message) thread services the instance, as the
// host's message loop would.
template <class F>
auto withMessageThread(ZederiaProcessor& p, F work) {
    auto future = std::async(std::launch::async, work);
    while (future.wait_for(std::chrono::milliseconds(1)) != std::future_status::ready)
        p.serviceMessageThread();
    return future.get();
}

struct AudioThread {
    ZederiaProcessor& p;
    std::atomic<bool> running{true};
    std::atomic<int> blocks{0};
    std::thread thread;
    explicit AudioThread(ZederiaProcessor& processor) : p(processor) {
        thread = std::thread([this] {
            juce::AudioBuffer<float> buffer(2, 256);
            juce::MidiBuffer midi;
            midi.ensureSize(4096);
            while (running) {
                buffer.clear();
                p.processBlock(buffer, midi);
                midi.clear();
                ++blocks;
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        });
    }
    ~AudioThread() {
        running = false;
        thread.join();
    }
};

} // namespace

TEST_CASE("live link: agent edits reach a playing instance, are labelled undo steps and can be reverted", "[plugin][live][agent]") {
    const fs::path root = freshRoot("live");
    ZederiaProcessor p;
    p.setPlayConfigDetails(0, 2, 48000.0, 256);
    p.prepareToPlay(48000.0, 256);
    const zed::Patch before = p.snapshot();
    std::string error;
    REQUIRE(p.agentLink().setEnabled(true, error));
    REQUIRE(p.agentLink().enabled());
    const auto discoveries = zed::link::listDiscoveries();
    REQUIRE(discoveries.size() == 1);
    CHECK(discoveries[0].instanceId == p.agentLink().discovery().instanceId);
    CHECK(discoveries[0].token.size() == 48);

    zmcp::Bridge::Config config;
    config.userDir = (root / "user").string();
    config.factoryDir = (root / "factory").string();
    zmcp::Bridge bridge(config);
    zmcp::Server server(bridge);
    zmcp::LegacyChannel channel;
    int id = 1;
    AudioThread* playing = nullptr; // set once audio runs: every call then lets two more blocks play
    const auto call = [&](const std::string& tool, const J& args) {
        J req = {{"jsonrpc", "2.0"}, {"id", id++}, {"method", "tools/call"}, {"params", {{"name", tool}, {"arguments", args}, {"_meta", Rig::meta()}}}};
        J result = withMessageThread(p, [&] {
            zmcp::RequestInfo info;
            return server.handle(req, &channel, info)["result"];
        });
        if (playing != nullptr) {
            const int target = playing->blocks.load() + 2;
            while (playing->blocks.load() < target)
                p.serviceMessageThread();
        }
        return result;
    };

    AudioThread audio(p); // the instance plays while the agent works
    playing = &audio;
    p.pushUiEvent(zed::MidiEvent::noteOn(0, 60, 0.8f));

    const J targets = call("list_targets", J::object())["structuredContent"]["targets"];
    REQUIRE(targets.size() == 1);
    const std::string live = targets[0]["target"];
    CHECK(live == "live:" + p.agentLink().discovery().instanceId);
    const J status = call("get_status", J::object())["structuredContent"];
    CHECK(status["live_targets"][0]["status"]["voices"].is_number());

    const int cutoff = zed::Registry::get().indexOf("filter1.cutoff");
    J r = call("set_params", {{"target", live}, {"params", {{{"id", "filter1.on"}, {"value", true}}, {{"id", "filter1.cutoff"}, {"value", "900 Hz"}}}}});
    REQUIRE(r["isError"] == false);
    CHECK(p.plainValue(cutoff) == Approx(900.0));
    const auto& h = p.session().history();
    CHECK(h.label(h.current()) == "Tests: Set parameters");
    CHECK(h.origin(h.current()) == "Tests");
    CHECK(call("get_patch", {{"target", live}, {"form", "full"}})["structuredContent"]["patch"]["filter1"]["cutoff_hz"].get<double>() == Approx(900.0));

    r = call("apply_patch", {{"target", live}, {"patch", {{"filter1", {{"cutoff_hz", 2500}}}}}, {"dry_run", true}});
    CHECK(r["structuredContent"]["applied"] == false);
    CHECK(p.plainValue(cutoff) == Approx(900.0));
    r = call("set_modulation", {{"target", live}, {"routes", {{{"source", "lfo1"}, {"dest", "filter1.cutoff"}, {"amount", 0.3}}}}});
    REQUIRE(p.routes().size() == 1);
    const auto route = p.routes()[0].id.value;
    r = call("write_clip", {{"name", "riff"}, {"bars", 1}, {"tempo", 120}, {"key", "C minor"}, {"notes", {{{"start", 0}, {"length", 1}, {"key", 60}}, {{"start", 1}, {"length", 1}, {"key", 63}}}},
                            {"target", live}, {"slot", 2}, {"activate", true}});
    REQUIRE(r["isError"] == false);
    const std::string clipId = r["structuredContent"]["clip_id"];
    CHECK(p.clip(1).notes.size() == 2); // the clip player has the agent's clip
    REQUIRE(p.routes().size() == 1);
    CHECK(p.routes()[0].id.value == route); // and the route it left alone is the same one: the MOD page keeps its tick
    CHECK(p.plainValue(zed::Registry::get().indexOf("clip.slot")) == 2.0); // activate: the slot Play plays

    // Undo through the agent, and by hand.
    r = call("history", {{"target", live}, {"action", "undo"}});
    REQUIRE(r["isError"] == false);
    CHECK(p.clip(1).notes.empty());
    CHECK(p.session().undo()); // the user's Ctrl+Z
    CHECK(p.routes().empty());
    CHECK(p.session().redo());

    // Audition through the instance, level-capped.
    r = call("audition", {{"target", live}, {"notes", {{{"note", 64}, {"start", 0}, {"length", 0.2}}}}});
    REQUIRE(r["isError"] == false);
    CHECK(p.auditioning());

    // The AGENT page's view.
    const auto clients = p.agentLink().clients();
    REQUIRE(clients.size() == 1); // the agent that asked, and nothing else
    CHECK(clients.front().name == "Tests");
    CHECK(clients.front().edits >= 4);
    const auto logged = [&](const std::string& action) {
        for (const auto& e : p.agentLink().activity())
            if (e.action == action)
                return true;
        return false;
    };
    CHECK(logged("Tests: Set parameters"));

    // Work the instance does not see itself, in a headless session and in files: the server reports
    // it, so the page lists it too. An agent that designed a sound in a headless session used to
    // leave this page saying no client had connected.
    const std::string headless = call("open_session", {{"name", "kick"}})["structuredContent"]["target"];
    REQUIRE(call("set_params", {{"target", headless}, {"label", "Kick body"}, {"params", {{{"id", "filter1.cutoff"}, {"value", 300}}}}})["isError"] == false);
    REQUIRE(call("history", {{"target", headless}, {"action", "undo"}})["isError"] == false);
    REQUIRE(call("save_preset", {{"target", headless}, {"name", "Basement Kick"}})["isError"] == false);
    CHECK(withMessageThread(p, [&] { return bridge.flushReports(10000); }));
    CHECK(logged("Tests: opened headless " + headless + " (\"kick\")"));
    CHECK(logged("Tests: Kick body (headless " + headless + ")"));
    CHECK(logged("Tests: undo (headless " + headless + ")"));
    CHECK(logged("Tests: saved the preset user:Agent/Basement Kick (headless " + headless + ")"));
    CHECK(logged("Tests: wrote the clip \"riff\" (" + clipId + ")")); // the clip file; loading it was this instance's own edit
    CHECK(p.session().history().label(p.session().history().current()) != "Tests: Kick body"); // headless edits stay headless
    const auto after = p.agentLink().clients();
    REQUIRE(after.size() == 1);
    CHECK(after.front().reported >= 5);
    CHECK(after.front().edits == clients.front().edits); // counted apart from edits to this instance

    // Revert agent session restores the sound from before the first agent edit.
    REQUIRE(p.agentLink().canRevert());
    r = call("history", {{"target", live}, {"action", "revert_agent_session"}});
    REQUIRE(r["isError"] == false);
    const zed::Patch reverted = p.snapshot();
    CHECK(reverted.get(cutoff) == Approx(before.get(cutoff)));
    CHECK(reverted.routes.empty());
    CHECK_FALSE(p.agentLink().canRevert());

    // Permissions from the AGENT page apply at once.
    zed::link::Permissions perms;
    perms.editPatch = false;
    REQUIRE(zed::link::savePermissions(perms, error));
    r = call("set_params", {{"target", live}, {"params", {{{"id", "filter1.cutoff"}, {"value", 300}}}}});
    CHECK(r["isError"] == true);
    CHECK(r["content"][0]["text"].get<std::string>().find("switched off") != std::string::npos);
    perms = zed::link::Permissions{};
    perms.audition = false;
    REQUIRE(zed::link::savePermissions(perms, error));
    CHECK(call("audition", {{"target", live}, {"notes", {{{"note", 64}, {"start", 0}, {"length", 0.2}}}}})["isError"] == true);
    REQUIRE(zed::link::savePermissions(zed::link::Permissions{}, error));

    CHECK(audio.blocks.load() > 20);
    p.pushUiEvent(zed::MidiEvent::noteOff(0, 60));

    // Switching the link off closes the pipe and removes the discovery file.
    p.agentLink().setEnabled(false, error);
    CHECK(zed::link::listDiscoveries().empty());
    CHECK(call("get_patch", {{"target", live}})["isError"] == true);
}

TEST_CASE("live link: the pipe wants the instance's token", "[plugin][live][agent][safety]") {
    freshRoot("token");
    ZederiaProcessor p;
    p.prepareToPlay(48000.0, 256);
    std::string error;
    REQUIRE(p.agentLink().setEnabled(true, error));
    const auto d = p.agentLink().discovery();
    const auto ask = [&](const J& request) {
        return withMessageThread(p, [&] {
            zed::link::PipeClient client; // no test assertions on this thread: they are not thread-safe
            std::string err, reply;
            if (!client.connect(d.pipe, 2000, err) || !client.request(request.dump(), reply, 5000, err))
                return J{{"ok", false}, {"error", {{"message", "transport: " + err}}}, {"transport", true}};
            return J::parse(reply);
        });
    };
    J r = ask({{"v", 1}, {"id", 1}, {"token", "wrong"}, {"method", "get_patch"}});
    CHECK(r["ok"] == false);
    CHECK(r["error"]["message"].get<std::string>().find("token") != std::string::npos);
    r = ask({{"v", 1}, {"id", 2}, {"method", "get_patch"}});
    CHECK(r["ok"] == false);
    r = ask({{"v", 2}, {"id", 3}, {"token", d.token}, {"method", "get_patch"}});
    CHECK(r["ok"] == false);
    r = ask({{"v", 1}, {"id", 4}, {"token", d.token}, {"method", "get_patch"}});
    CHECK(r["ok"] == true);
    CHECK_FALSE(r["result"]["patch"].get<std::string>().empty());
    r = ask({{"v", 1}, {"id", 5}, {"token", d.token}, {"method", "put_patch"}, {"params", {{"patch", "{not json"}}}});
    CHECK(r["ok"] == false);
    r = ask({{"v", 1}, {"id", 6}, {"token", d.token}, {"method", "put_patch"}, {"params", {{"patch", "{\"format\":\"zederia.patch\",\"version\":1}"}, {"expect_hash", "0"}}}});
    CHECK(r["error"]["message"].get<std::string>().find("changed meanwhile") != std::string::npos);
    r = ask({{"v", 1}, {"id", 7}, {"token", d.token}, {"method", "launch_missiles"}});
    CHECK(r["ok"] == false);
    // Fields of the wrong type are refused like wrong values. {"v": "x"} used to throw on the pipe
    // thread, which ended the whole host process (found by the pre-milestone-7 audit).
    for (const J& bad : {J{{"v", "x"}, {"id", 8}}, J{{"v", 1.5}, {"id", 9}, {"token", d.token}}, J{{"v", 1}, {"id", 10}, {"token", 5}},
                         J{{"v", 1}, {"id", 11}, {"token", J::array()}, {"method", "get_patch"}}, J{{"v", 1}, {"id", 12}, {"token", d.token}, {"method", 7}},
                         J{{"v", 1}, {"id", 13}, {"token", d.token}, {"method", "audition"}, {"params", {{"notes", "loud"}}}}, J::array({1, 2})}) {
        r = ask(bad);
        INFO(bad.dump() << " -> " << r.dump());
        CHECK_FALSE(r.contains("transport")); // the instance answered
        CHECK(r["ok"] == false);
    }
    r = ask({{"v", 1}, {"id", 14}, {"token", d.token}, {"method", "get_patch"}});
    CHECK(r["ok"] == true); // and still serves
    // Lines the server reports: they need the token, and every field is checked and bounded.
    r = ask({{"v", 1}, {"id", 15}, {"token", "wrong"}, {"method", "note"}, {"params", {{"entries", {{{"action", "x"}}}}}}});
    CHECK(r["ok"] == false);
    for (const J& bad : {J{{"entries", "x"}}, J{{"entries", J::array()}}, J::array({1}), J{{"entries", std::vector<J>(201, J{{"action", "x"}})}}}) {
        r = ask({{"v", 1}, {"id", 16}, {"token", d.token}, {"method", "note"}, {"params", bad}});
        INFO(bad.dump().substr(0, 200) << " -> " << r.dump());
        CHECK_FALSE(r.contains("transport"));
        CHECK(r["ok"] == false);
    }
    r = ask({{"v", 1}, {"id", 17}, {"token", d.token}, {"method", "note"},
             {"params", {{"entries", {{{"client", 5}, {"action", "\nsaved " + std::string(1000, 'a')}, {"target", "session:12345678"}, {"at", "soon"}},
                                      7,
                                      {{"client", "Tests"}, {"action", ""}}}}}}});
    REQUIRE(r["ok"] == true);
    CHECK(r["result"]["noted"] == 1);
    const auto last = p.agentLink().activity().back();
    CHECK(last.client == "agent");
    CHECK(last.action.rfind("agent:  saved aaa", 0) == 0);
    CHECK(last.action.size() < 320);
    CHECK(last.action.find("... (headless session:12345678)") != std::string::npos);
    // The link state travels with the host project.
    juce::MemoryBlock state;
    p.getStateInformation(state);
    p.agentLink().setEnabled(false, error);
    ZederiaProcessor q;
    q.setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    CHECK(q.agentLink().enabled());
    q.agentLink().setEnabled(false, error);
}

#ifdef _WIN32
namespace {

// An instance with Agent Link on, its window when a test opens it, and an agent's calls to it. While a call
// waits, the message loop runs as the host's does.
struct LiveRig {
    fs::path root;
    ZederiaProcessor p;
    std::unique_ptr<juce::AudioProcessorEditor> window;
    std::unique_ptr<zmcp::Bridge> bridge;
    std::unique_ptr<zmcp::Server> server;
    zmcp::LegacyChannel channel;
    std::string live;
    int id = 1;

    explicit LiveRig(const std::string& tag) : root(freshRoot(tag)) {
        p.setPlayConfigDetails(0, 2, 48000.0, 256);
        p.prepareToPlay(48000.0, 256);
        std::string error;
        REQUIRE(p.agentLink().setEnabled(true, error));
        zmcp::Bridge::Config config;
        config.userDir = (root / "user").string();
        config.factoryDir = (root / "factory").string();
        bridge = std::make_unique<zmcp::Bridge>(config);
        server = std::make_unique<zmcp::Server>(*bridge);
        live = "live:" + p.agentLink().discovery().instanceId;
    }
    ~LiveRig() {
        window.reset();
        std::string error;
        p.agentLink().setEnabled(false, error);
    }
    ZederiaEditor& open() {
        window.reset(p.createEditor());
        return dynamic_cast<ZederiaEditor&>(*window);
    }
    J call(const std::string& tool, J args) {
        args["target"] = live;
        const J request = {{"jsonrpc", "2.0"}, {"id", id++}, {"method", "tools/call"}, {"params", {{"name", tool}, {"arguments", args}, {"_meta", Rig::meta()}}}};
        auto future = std::async(std::launch::async, [&] {
            zmcp::RequestInfo info;
            return server->handle(request, &channel, info)["result"];
        });
        while (future.wait_for(std::chrono::milliseconds(1)) != std::future_status::ready) {
            p.serviceMessageThread();
            ztest::pumpMessages();
        }
        return future.get();
    }
    J ok(const std::string& tool, const J& args) {
        const J r = call(tool, args);
        INFO(tool << " " << args.dump() << ": " << r.dump().substr(0, 3000));
        REQUIRE(r.value("isError", true) == false);
        for (const auto& problem : zmcp::validate(server->findTool(tool)->output, r["structuredContent"]))
            FAIL_CHECK(tool << " output " << problem.path << ": " << problem.problem);
        return r["structuredContent"];
    }
    J error(const std::string& tool, const J& args) {
        const J r = call(tool, args);
        INFO(tool << " " << args.dump() << ": " << r.dump().substr(0, 2000));
        REQUIRE(r.value("isError", false) == true);
        const J errors = J::parse(r["content"][1]["text"].get<std::string>())["errors"];
        for (const auto& e : errors)
            CHECK_FALSE(e.value("fix", "").empty());
        return errors;
    }
    std::string undo() { return p.session().history().undoLabel(); }
    bool logged(const std::string& action) {
        const auto lines = p.agentLink().activity();
        return std::any_of(lines.begin(), lines.end(), [&](const auto& e) { return e.action == action; });
    }
};

} // namespace

TEST_CASE("live link: an agent sees the clip player as the user has it, and shows a place in it", "[plugin][live][agent][clip_player]") {
    LiveRig r("clip_view");
    const auto status = [&] { return r.ok("clip_player", J::object()); };
    const auto view = [&](J args) {
        args["action"] = "view";
        return r.ok("clip_player", args);
    };
    const auto refused = [&](const J& args) { return r.error("clip_player", args); };
    const auto about = [](const J& v, double expected) { return std::abs(v.get<double>() - expected) < 0.02; };
    J notes = J::array();
    for (int i = 0; i < 32; ++i)
        notes.push_back({{"start", i * 0.5}, {"length", 0.25}, {"key", 48 + i % 24}});
    r.ok("write_clip", {{"name", "riff"}, {"bars", 8}, {"tempo", 120}, {"notes", notes}, {"slot", 2}, {"markers", {{{"bar", 3}, {"text", "Chorus"}}}}});

    // The window closed: the clip and the transport, and nothing to show a place in.
    J s = status();
    CHECK(s["action"] == "status");
    CHECK(s["slot"] == 1);
    CHECK(s["clip"]["notes"] == 0);
    CHECK(s["playing"] == false);
    CHECK(s["window_open"] == false);
    CHECK_FALSE(s.contains("view"));
    for (const J& args : {J{{"action", "view"}, {"from_beat", 0}, {"to_beat", 4}}, J{{"action", "view"}, {"slot", 2}}})
        CHECK(anyText(refused(args), "window is closed"));
    CHECK(status()["slot"] == 1); // a refused call chooses no slot either

    // Open, on another page: the agent brings the clip player up, on the place it means.
    auto& editor = r.open();
    s = status();
    CHECK(s["window_open"] == true);
    CHECK(s["page"] == "synth");
    s = view({{"slot", 2}, {"from_beat", 8}, {"to_beat", 16}, {"low_key", "C3"}, {"high_key", 71}});
    CHECK(s["page"] == "play");
    CHECK(s["full_screen"] == true);
    CHECK(s["slot"] == 2);
    CHECK(s["clip"] == J{{"name", "riff"}, {"bars", 8.0}, {"beats_per_bar", 4}, {"tempo", 120.0}, {"notes", 32}, {"markers", 1}});
    CHECK(about(s["view"]["from_beat"], 8.0));
    CHECK(about(s["view"]["to_beat"], 16.0));
    CHECK(s["view"]["low_key"].get<int>() <= 48);
    CHECK(s["view"]["high_key"].get<int>() >= 71);
    CHECK(s["view"]["high_key"].get<int>() - s["view"]["low_key"].get<int>() <= 26); // and hardly more
    CHECK(r.undo() == "Tests: Clip slot 2");
    CHECK(r.logged("Tests: showed the clip player"));
    // It stays there: the first frame after another slot was chosen does not fit the view again.
    const J there = s["view"];
    for (int i = 0; i < 5; ++i)
        editor.tickFrame();
    CHECK(status()["view"] == there);
    // The vertical zoom on its own, and one end on its own: the rest stays.
    s = view({{"row_height", 40}});
    CHECK(s["view"]["row_height"] == 40.0);
    CHECK(about(s["view"]["from_beat"], 8.0));
    s = view({{"from_beat", 0}});
    CHECK(about(s["view"]["to_beat"], 8.0));
    s = view({{"to_beat", 12}});
    CHECK(about(s["view"]["from_beat"], 4.0));
    CHECK(about(s["view"]["to_beat"], 12.0));
    CHECK(s["view"]["row_height"] == 40.0);
    s = view({{"row_height", 6}});
    CHECK(s["view"]["high_key"].get<int>() - s["view"]["low_key"].get<int>() > 60);
    // The playhead, for the user's Play.
    s = view({{"playhead", 8}});
    CHECK(s["playhead"] == 8.0);
    auto& play = dynamic_cast<zui::PlayPage&>(editor.page(ZederiaEditor::Play));
    CHECK(play.playhead() == 8.0);
    CHECK(s["playing"] == false); // which only the user presses
    // What the user has selected: "make these louder" is about these notes.
    const juce::ModifierKeys ctrl(juce::ModifierKeys::ctrlModifier);
    CHECK(play.pianoRoll().keyPressed(juce::KeyPress('A', ctrl, 0)));
    s = status();
    REQUIRE(s["selected_notes"].size() == 32);
    CHECK(s["selected_notes"][31] == 31);
    CHECK_FALSE(s.contains("selected_marker"));
    play.setPlayhead(0.0);
    CHECK(play.pianoRoll().keyPressed(juce::KeyPress(juce::KeyPress::rightKey, ctrl, 0)));
    s = status();
    CHECK(s["selected_marker"] == J{{"beat", 8.0}, {"text", "Chorus"}});
    CHECK(s["selected_notes"].empty());
    // While the clip plays, where it is.
    play.togglePlay();
    juce::AudioBuffer<float> buffer(2, 256);
    juce::MidiBuffer midi;
    for (int i = 0; i < 40; ++i)
        r.p.processBlock(buffer, midi);
    s = status();
    CHECK(s["playing"] == true);
    CHECK(about(s["position"], 8.0 + 40.0 * 256.0 / 24000.0));
    play.togglePlay();
    r.p.processBlock(buffer, midi);
    // Back to the page, whose small roll shows the whole clip.
    s = view({{"full_screen", false}});
    CHECK(s["full_screen"] == false);
    CHECK(about(s["view"]["from_beat"], 0.0));
    CHECK(about(s["view"]["to_beat"], 32.0));

    // What an agent gets wrong. None of it moves the user's window.
    editor.showPage(ZederiaEditor::Fx);
    CHECK(anyPath(refused({{"from_beat", 4}}), "/from_beat")); // the action forgotten
    CHECK(anyPath(refused({{"action", "paste"}, {"row_height", 20}}), "/row_height"));
    CHECK(anyPath(refused({{"slot", 2}}), "/slot"));
    CHECK(anyPath(refused({{"action", "view"}, {"low_key", 60}}), "/high_key"));
    CHECK(anyPath(refused({{"action", "view"}, {"low_key", 60}, {"high_key", 72}, {"row_height", 20}}), "/row_height"));
    CHECK(anyPath(refused({{"action", "view"}, {"low_key", "H9"}, {"high_key", 72}}), "/low_key"));
    CHECK(anyText(refused({{"action", "view"}, {"from_beat", 8}, {"to_beat", 8}}), "sixteenth"));
    CHECK(anyText(refused({{"action", "view"}, {"from_beat", 8}, {"full_screen", false}}), "whole clip"));
    CHECK(anyPath(refused({{"action", "play"}}), "/action"));
    CHECK(editor.currentPage() == ZederiaEditor::Fx);
    CHECK_FALSE(play.fullScreen());
    // The AGENT page's switches: without editing an agent may look, without reading not even that.
    std::string error;
    zed::link::Permissions perms;
    perms.editPatch = false;
    REQUIRE(zed::link::savePermissions(perms, error));
    CHECK(anyText(refused({{"action", "view"}, {"playhead", 0}}), "switched off"));
    CHECK(status()["slot"] == 2);
    perms.readPatch = false;
    REQUIRE(zed::link::savePermissions(perms, error));
    CHECK(anyText(refused(J::object()), "switched off"));
    REQUIRE(zed::link::savePermissions(zed::link::Permissions{}, error));
    // The window closed again.
    r.window.reset();
    s = status();
    CHECK(s["window_open"] == false);
    CHECK_FALSE(s.contains("view"));
}

TEST_CASE("live link: an agent reads and pastes the notes the user copied, FL Studio's too", "[plugin][live][agent][clip_player][flpaste][clipboard]") {
    LiveRig r("clip_paste");
    auto& editor = r.open();
    editor.showPage(ZederiaEditor::Play);
    auto& play = dynamic_cast<zui::PlayPage&>(editor.page(ZederiaEditor::Play));
    const auto copied = [&] { return r.ok("clip_player", {{"action", "copied"}})["copied"]; };
    const auto paste = [&](J args) {
        args["action"] = "paste";
        return r.ok("clip_player", args)["pasted"];
    };
    const auto refused = [&](const char* action) { return r.error("clip_player", {{"action", action}}); };
    const auto notes = [&](int slot) { return r.p.clip(slot - 1).notes; };
    zui::noteClipboard() = {};
    juce::SystemClipboard::copyTextToClipboard("nothing to paste");
    CHECK(copied() == J{{"from", "nothing"}, {"notes", J::array()}});
    CHECK(anyText(refused("paste"), "no copied notes"));

    // MIDI from any program: an empty bar before the notes goes, as when the user pastes. Reading changes nothing.
    zed::Clip source;
    source.bars = 2;
    source.tempo = 98.0;
    source.notes = {{5.0, 0.5, 60, 0.5}, {6.0, 0.5, 63, 1.0}};
    REQUIRE(zui::copyClipToClipboard("", zed::midi::clipToFile(source), {}) != 0);
    J c = copied();
    CHECK(c["from"] == "midi");
    CHECK(c["tempo"].get<double>() == Approx(98.0).margin(0.01));
    CHECK(c["beats_per_bar"] == 4);
    REQUIRE(c["notes"].size() == 2);
    CHECK(c["notes"][0]["start"] == 1.0);
    CHECK(c["notes"][0]["note"] == "C4");
    CHECK(notes(1).empty());
    CHECK(r.logged("Tests: read the copied notes"));
    // At the playhead, beside the notes there; past the end the clip gets longer. One step to undo.
    play.setPlayhead(4.0);
    CHECK(paste(J::object()) == J{{"notes", 2}, {"slot", 1}, {"beat", 4.0}, {"from", "midi"}});
    REQUIRE(notes(1).size() == 2);
    CHECK(notes(1)[0].start == 5.0);
    CHECK(r.p.clip(0).bars == 2.0);
    CHECK(r.undo() == "Tests: Paste 2 notes into clip 1");
    CHECK(paste({{"beat", 0}})["beat"] == 0.0);
    CHECK(notes(1).size() == 4);
    CHECK(paste({{"slot", 3}})["beat"] == 0.0); // another slot has no playhead of its own
    CHECK(notes(3).size() == 2);
    // In place of the clip's notes, with the copy's tempo; the markers are the user's and stay.
    r.ok("edit_markers", {{"slot", 1}, {"operations", {{{"op", "add"}, {"beat", 2}}}}});
    paste({{"replace", true}});
    CHECK(notes(1).size() == 2);
    CHECK(notes(1)[0].start == 1.0);
    CHECK(r.p.clip(0).bars == 1.0);
    CHECK(r.p.clip(0).tempo == Approx(98.0).margin(0.01));
    CHECK(r.p.clip(0).markers.size() == 1);
    REQUIRE(r.p.session().undo());
    CHECK(notes(1).size() == 4);
    // Copied in Zederia's own piano roll: from the first note's start.
    juce::String message;
    REQUIRE(play.copyNotes(message));
    c = copied();
    CHECK(c["from"] == "zederia");
    CHECK(c["notes"].size() == 4);
    CHECK(c["notes"][0]["start"] == 4.0); // the clip's own order: the first added, four beats after the first to sound

    // Ctrl+C in FL Studio's piano roll: looking does not trouble FL, taking the notes asks it for them.
    ztest::FakeFlStudio fl;
    REQUIRE(fl.ready());
    source.notes = {{0.75, 0.5, 83, 0.8}, {1.75, 0.5, 80, 0.8}, {2.75, 0.5, 77, 0.8}};
    fl.midi = zed::midi::clipToFile(source);
    editor.hostClipboardKey('C', fl.scroller);
    CHECK(r.ok("clip_player", J::object())["copied_from"] == "fl_studio");
    CHECK(fl.menuOpened == 0);
    CHECK(paste({{"slot", 5}}) == J{{"notes", 3}, {"slot", 5}, {"beat", 0.0}, {"from", "fl_studio"}});
    CHECK(fl.menuOpened == 1);
    CHECK(fl.openMenus() == 0);
    REQUIRE(notes(5).size() == 3);
    CHECK(notes(5)[2].key == 77);
    CHECK(notes(5)[2].start == 2.75);
    CHECK(copied()["from"] == "fl_studio"); // on the clipboard by now, and FL's still
    CHECK(fl.menuOpened == 1);
    // FL does not hand them over, or it was a cut: the agent hears what the user can do, and the clip stays.
    fl.fileMenuHeight = 247;
    editor.hostClipboardKey('C', fl.roll);
    CHECK(anyText(refused("paste"), "Copy to MIDI clipboard"));
    CHECK(fl.openMenus() == 0);
    editor.hostClipboardKey('X', fl.roll);
    CHECK(anyText(refused("copied"), "cut"));
    CHECK(notes(1).size() == 4);
    zui::noteClipboard() = {};
}
#endif

TEST_CASE("live link: a client cannot raise the audition cap the user set", "[plugin][live][agent][safety]") {
    freshRoot("cap");
    std::string error;
    zed::link::Permissions perms;
    perms.auditionCapDb = -40.0;
    REQUIRE(zed::link::savePermissions(perms, error));
    ZederiaProcessor p;
    p.setPlayConfigDetails(0, 2, 48000.0, 256);
    p.prepareToPlay(48000.0, 256);
    REQUIRE(p.agentLink().setEnabled(true, error));
    const auto d = p.agentLink().discovery();
    const J request = {{"v", 1}, {"id", 1}, {"token", d.token}, {"method", "audition"},
                       {"params", {{"notes", {{{"note", 60}, {"start", 0.0}, {"duration", 1.0}, {"velocity", 1.0}}}}, {"cap_db", 0.0}}}};
    const J r = withMessageThread(p, [&] {
        zed::link::PipeClient client;
        std::string err, reply;
        if (!client.connect(d.pipe, 2000, err) || !client.request(request.dump(), reply, 5000, err))
            return J{{"ok", false}};
        return J::parse(reply);
    });
    REQUIRE(r["ok"] == true);
    juce::AudioBuffer<float> buffer(2, 256);
    juce::MidiBuffer midi;
    float peak = 0.0f;
    for (int b = 0; b < 60; ++b) { // 0.32 s of the note
        buffer.clear();
        p.processBlock(buffer, midi);
        if (b >= 2) // the cap's gain steps down within the first block (docs/STATUS.md, known issues)
            peak = std::max({peak, buffer.getMagnitude(0, 0, 256), buffer.getMagnitude(1, 0, 256)});
    }
    CHECK(peak > 0.0f);                                              // it played
    CHECK(peak <= static_cast<float>(zed::dbToGain(-40.0)) * 1.05f); // at the user's cap, not the client's 0 dB
    p.agentLink().setEnabled(false, error);
}

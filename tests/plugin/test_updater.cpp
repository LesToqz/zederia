// In-app updates (Updater.h) without a network: canned answers of GitHub's "latest release" address,
// and an updater whose network, clock and Windows are stand-ins. What is offered, what is refused,
// how often it asks, that nothing runs which is not exactly the release's installer, and that a
// transfer under way never keeps the last instance from closing. Then the same through the
// interface: the icon, the popup and the preference, with snapshots in
// build/<preset>/snapshots/updates.
#include "PluginEditor.h"
#include "PluginProcessor.h"
#include "Prefs.h"
#include "Updater.h"
#include "ui/Audit.h"

#include "zederia/Version.h"

#include <catch2/catch_test_macros.hpp>
#include <juce_cryptography/juce_cryptography.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

using J = nlohmann::json;
using Step = Updater::Step;

namespace {

const juce::String kApi = "https://api.github.com/repos/LesToqz/zederia/releases/latest";
const juce::String kFile = "https://github.com/LesToqz/zederia/releases/download/v1.1.2/ZederiaSetup-1.1.2.exe";
const juce::String kStore = "https://release-assets.githubusercontent.com/github-production-release-asset/1?sp=r&sig=a%2Bb%3D";

std::string sha256(const std::string& data) { return juce::SHA256(data.data(), data.size()).toHexString().toStdString(); }

// The installer of the canned release: any bytes will do, more than one read of them.
const std::string kInstaller = [] {
    std::string bytes = "MZ";
    for (int i = 0; i < 100000; ++i)
        bytes.push_back(static_cast<char>((i * 7) & 0xff));
    return bytes;
}();

// What api.github.com answers, as it did for 1.1.0 (the parts that matter and some that do not).
J release(const std::string& version = "1.1.2") {
    const std::string name = "ZederiaSetup-" + version + ".exe";
    return {{"url", "https://api.github.com/repos/LesToqz/zederia/releases/1"},
            {"html_url", "https://github.com/LesToqz/zederia/releases/tag/v" + version},
            {"id", 1},
            {"author", {{"login", "LesToqz"}, {"type", "User"}}},
            {"tag_name", "v" + version},
            {"target_commitish", "master"},
            {"name", "Zederia " + version},
            {"draft", false},
            {"prerelease", false},
            {"published_at", "2026-12-01T12:00:00Z"},
            {"assets",
             {{{"id", 2},
               {"name", name},
               {"label", nullptr},
               {"content_type", "application/x-msdownload"},
               {"state", "uploaded"},
               {"size", kInstaller.size()},
               {"digest", "sha256:" + sha256(kInstaller)},
               {"browser_download_url", "https://github.com/LesToqz/zederia/releases/download/v" + version + "/" + name}}}},
            {"body", "What is new, with \"quotes\" and \xe2\x80\x93 other characters"}};
}

// GitHub, canned. Addresses it does not know behave as if there were no connection.
constexpr std::chrono::seconds kPatience(10); // then a test fails, and does not hang

class FakeNetwork final : public Updater::Network {
public:
    ~FakeNetwork() override { CHECK_FALSE(ranOut_); } // every stalled transfer was cancelled

    struct Page {
        int status = 200;
        std::string body;
        juce::String location;
    };
    std::map<juce::String, Page> pages;
    std::map<juce::String, int> misses; // so many requests to this address find nobody there first
    std::vector<juce::String> asked;
    juce::String stalls; // this address sends its body and then nothing more, until cancel()

    Updater::Reply get(const juce::String& url, const Updater::Stop& stop, const Updater::Sink& sink) override {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (stop)
                return {};
            cancelled_ = false;
            asked.push_back(url);
            if (auto left = misses.find(url); left != misses.end() && left->second-- > 0)
                return {};
        }
        const auto page = pages.find(url);
        if (page == pages.end())
            return {};
        const std::string& body = page->second.body;
        for (std::size_t at = 0; page->second.status == 200 && at < body.size(); at += 1000)
            if (!sink(body.data() + at, static_cast<int>(std::min<std::size_t>(1000, body.size() - at))))
                break;
        if (url == stalls) {
            std::unique_lock<std::mutex> lock(mutex_);
            stalled_ = true;
            changed_.notify_all();
            ranOut_ = !changed_.wait_for(lock, kPatience, [this] { return cancelled_; }) || ranOut_;
        }
        return {page->second.status, page->second.location};
    }
    void cancel() override {
        const std::lock_guard<std::mutex> lock(mutex_);
        cancelled_ = true;
        changed_.notify_all();
    }
    void waitUntilStalled() {
        std::unique_lock<std::mutex> lock(mutex_);
        REQUIRE(changed_.wait_for(lock, kPatience, [this] { return stalled_; }));
        stalled_ = false; // seen: the next call waits for the next one
    }

private:
    std::mutex mutex_;
    std::condition_variable changed_;
    bool cancelled_ = false, stalled_ = false, ranOut_ = false;
};

// A folder and preferences of the test's own, both removed with it.
struct Rig {
    juce::File previous = Prefs::file();
    juce::File folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("zederia_test_updates_" + juce::Uuid().toString());
    juce::File downloads = folder.getChildFile("updates");
    juce::int64 now = 1'800'000'000'000;
    // The installer: it opens, stays open while `stays` is true, and then ends as `ends` says.
    std::vector<juce::File> launched;
    std::function<void()> beforeItOpens = [] {};
    std::atomic<bool> stays = false;
    std::atomic<Updater::Launch> ends = Updater::Launch::Done;
    FakeNetwork* network = nullptr;
    std::shared_ptr<Updater> updater;

    explicit Rig(const juce::String& running = "1.1.1") {
        folder.createDirectory();
        Prefs::useFile(folder.getChildFile("settings.json"));
        start(running);
        network->pages[kApi].body = release().dump();
        network->pages[kFile] = {302, {}, kStore};
        network->pages[kStore].body = kInstaller;
    }
    ~Rig() {
        updater.reset();
        Prefs::useFile(previous);
        folder.deleteRecursively();
    }
    // As a new session of a host: another updater, the same settings file.
    void start(const juce::String& running) {
        updater.reset();
        Prefs::useFile(folder.getChildFile("settings.json"));
        auto fake = std::make_unique<FakeNetwork>();
        network = fake.get();
        Updater::Setup setup;
        setup.network = std::move(fake);
        setup.launch = [this](const juce::File& file, void*, const Updater::Stop& stop, const std::function<void()>& opened) {
            launched.push_back(file);
            beforeItOpens();
            if (ends != Updater::Launch::Failed)
                opened();
            while (stays && !stop)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return ends.load();
        };
        setup.now = [this] { return now; };
        setup.folder = downloads;
        setup.version = running;
        updater = std::make_shared<Updater>(std::move(setup));
    }
    void check() {
        updater->checkIfDue();
        updater->finish();
    }
    Updater::Status checkNow() {
        updater->checkNow();
        updater->finish();
        return updater->status();
    }
    Updater::Status download() {
        updater->download();
        updater->finish();
        return updater->status();
    }
    Updater::Status install() {
        updater->startInstaller(nullptr);
        updater->finish();
        return updater->status();
    }
    // After startInstaller(), with `stays`.
    void waitUntilOpen() const {
        const auto until = std::chrono::steady_clock::now() + kPatience;
        while (updater->status().step == Step::Starting && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        REQUIRE(updater->status().step == Step::Started);
    }
    Updater::Status closeInstaller(Updater::Launch how) {
        ends = how;
        stays = false;
        updater->finish();
        return updater->status();
    }
    int filesLeft() const { return downloads.getNumberOfChildFiles(juce::File::findFiles); }
};

} // namespace

TEST_CASE("updates: versions compare number by number", "[updates]") {
    CHECK(Updater::isNewer("1.1.2", "1.1.1"));
    CHECK(Updater::isNewer("1.1.10", "1.1.9"));
    CHECK(Updater::isNewer("1.10.0", "1.9.9"));
    CHECK(Updater::isNewer("2.0", "1.99.99"));
    CHECK(Updater::isNewer("1.2.0", "1.2.0-rc1")); // a release follows its candidates
    CHECK_FALSE(Updater::isNewer("1.1.1", "1.1.1"));
    CHECK_FALSE(Updater::isNewer("1.1.0", "1.1.1"));
    CHECK_FALSE(Updater::isNewer("1.9.9", "1.10.0"));
    CHECK_FALSE(Updater::isNewer("1.1", "1.1.0"));
    CHECK_FALSE(Updater::isNewer("1.1.0", "1.2.0-rc1"));
    for (const char* notAVersion : {"", "1.2.0-rc1", "v1.2.0", "1..2", "1.2.", "one", "1.2.3.4.5", "1.-2", "9999999.0", "1.2 "}) {
        INFO(notAVersion);
        CHECK_FALSE(Updater::isNewer(notAVersion, "0.1"));
    }
}

TEST_CASE("updates: GitHub's answer offers a newer release's installer, and nothing else", "[updates]") {
    const auto read = [](const J& answer, const char* running = "1.1.1") { return Updater::readAnswer(answer.dump(), running); };
    SECTION("newer") {
        const auto answer = read(release());
        CHECK(answer.understood);
        REQUIRE(answer.installer.has_value());
        CHECK(answer.installer->version == "1.1.2");
        CHECK(answer.installer->fileName == "ZederiaSetup-1.1.2.exe");
        CHECK(answer.installer->url == kFile);
        CHECK(answer.installer->size == static_cast<juce::int64>(kInstaller.size()));
        CHECK(answer.installer->sha256.toStdString() == sha256(kInstaller));
        CHECK(read(release("1.10.0"), "1.9.0").installer.has_value());
    }
    SECTION("the same version, or an older one") {
        for (const char* running : {"1.1.2", "1.1.3", "1.2.0", "2.0.0"}) {
            INFO(running);
            const auto answer = read(release(), running);
            CHECK(answer.understood);
            CHECK_FALSE(answer.installer.has_value());
        }
    }
    SECTION("a pre-release or a draft") {
        for (const char* key : {"prerelease", "draft"}) {
            INFO(key);
            J answer = release();
            answer[key] = true;
            CHECK_FALSE(read(answer).installer.has_value());
            answer.erase(key); // not said to be finished
            CHECK_FALSE(read(answer).installer.has_value());
        }
        J answer = release();
        answer["tag_name"] = "v1.1.2-rc1";
        CHECK_FALSE(read(answer).installer.has_value());
    }
    SECTION("no installer for the version") {
        J answer = release();
        answer["assets"][0]["name"] = "ZederiaSetup-1.1.1.exe";
        CHECK_FALSE(read(answer).installer.has_value());
        answer["assets"] = J::array();
        CHECK_FALSE(read(answer).installer.has_value());
        answer.erase("assets");
        CHECK_FALSE(read(answer).installer.has_value());
        answer["assets"] = {1, "two", nullptr};
        CHECK_FALSE(read(answer).installer.has_value());
        CHECK(read(answer).understood);
    }
    SECTION("other files beside the installer") {
        J answer = release();
        answer["assets"].insert(answer["assets"].begin(), {{"name", "source.zip"}, {"size", 5}});
        CHECK(read(answer).installer.has_value());
    }
    SECTION("nothing to check the download with") {
        const std::string hex = sha256(kInstaller);
        for (const J& digest : {J(nullptr), J(""), J("sha256:"), J(hex), J("md5:" + hex), J("sha512:" + hex), J("sha256:" + hex.substr(1)),
                                J("sha256:" + hex + "0"), J("sha256:" + hex.substr(1) + "g"), J(5)}) {
            INFO(digest.dump());
            J answer = release();
            answer["assets"][0]["digest"] = digest;
            CHECK_FALSE(read(answer).installer.has_value());
            answer["assets"][0].erase("digest");
            CHECK_FALSE(read(answer).installer.has_value());
        }
        for (const J& size : {J(nullptr), J(0), J(-1), J("100"), J(1.5), J(1ll << 40)}) {
            INFO(size.dump());
            J answer = release();
            answer["assets"][0]["size"] = size;
            CHECK_FALSE(read(answer).installer.has_value());
        }
        J answer = release(); // GitHub writes the digits small; large ones mean the same
        answer["assets"][0]["digest"] = "sha256:" + juce::String(hex).toUpperCase().toStdString();
        CHECK(read(answer).installer.has_value());
    }
    SECTION("an address that is not this repository's release") {
        for (const char* url : {"https://example.com/LesToqz/zederia/releases/download/v1.1.2/ZederiaSetup-1.1.2.exe",
                                "https://github.com.example.com/LesToqz/zederia/releases/download/v1.1.2/ZederiaSetup-1.1.2.exe",
                                "https://github.com/somebody/zederia/releases/download/v1.1.2/ZederiaSetup-1.1.2.exe",
                                "https://github.com/LesToqz/zederia/releases/download/v1.1.1/ZederiaSetup-1.1.2.exe",
                                "https://github.com/LesToqz/zederia/releases/download/v1.1.2/../../../../../somebody/x/ZederiaSetup-1.1.2.exe",
                                "https://github.com/LesToqz/zederia/releases/download/v1.1.2/ZederiaSetup-1.1.2.exe?x",
                                "http://github.com/LesToqz/zederia/releases/download/v1.1.2/ZederiaSetup-1.1.2.exe",
                                "file:///C:/ZederiaSetup-1.1.2.exe", ""}) {
            INFO(url);
            J answer = release();
            answer["assets"][0]["browser_download_url"] = url;
            CHECK_FALSE(read(answer).installer.has_value());
        }
    }
    SECTION("broken JSON, and answers that are not a release") {
        const std::string whole = release().dump();
        for (const std::string& text : {std::string(), whole.substr(0, whole.size() / 2), std::string("<html>Sign in to this network</html>"), std::string("null"),
                                        std::string("[]"), std::string("7"), std::string("{}"), std::string(R"({"message":"API rate limit exceeded"})"),
                                        std::string(R"({"tag_name":112})"), std::string("\xff\xfe{")}) {
            INFO(text);
            const auto answer = Updater::readAnswer(text, "1.1.1");
            CHECK_FALSE(answer.understood);
            CHECK_FALSE(answer.installer.has_value());
        }
    }
}

TEST_CASE("updates: a file is intact only with the size and the SHA-256 of the release", "[updates]") {
    const Rig rig;
    const juce::File file = rig.folder.getChildFile("file");
    REQUIRE(file.replaceWithText("abc"));
    Updater::Installer installer;
    installer.size = 3;
    installer.sha256 = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"; // FIPS 180-2's example
    CHECK(Updater::isIntact(file, installer));
    for (const juce::int64 size : {-3, 0, 2, 4}) { // the right SHA-256 alone is not enough
        installer.size = size;
        CHECK_FALSE(Updater::isIntact(file, installer));
    }
    installer.size = 3;
    REQUIRE(file.replaceWithText("abd"));
    CHECK_FALSE(Updater::isIntact(file, installer));
    REQUIRE(file.replaceWithText("abcd"));
    CHECK_FALSE(Updater::isIntact(file, installer));
    REQUIRE(file.replaceWithText("abc"));
    CHECK_FALSE(Updater::isIntact(file, {}));
    installer.sha256 = {};
    CHECK_FALSE(Updater::isIntact(file, installer));
    file.deleteFile();
    CHECK_FALSE(Updater::isIntact(file, installer));
}

TEST_CASE("updates: a newer version is found once a day, kept between checks and gone once it runs", "[updates]") {
    Rig rig;
    CHECK(Prefs::get().updateCheck); // on by default
    CHECK(rig.updater->offered().isEmpty());
    rig.check();
    CHECK(rig.updater->offered() == "1.1.2");
    CHECK(rig.updater->status().step == Step::Offer); // a check downloads nothing
    CHECK(rig.network->asked == std::vector<juce::String>{kApi});
    // Not again today, in this session or the next; the version found is still offered.
    rig.now += 23 * 60 * 60 * 1000;
    rig.check();
    CHECK(rig.network->asked.size() == 1);
    rig.start("1.1.1");
    CHECK(rig.updater->offered() == "1.1.2");
    rig.check();
    CHECK(rig.network->asked.empty());
    // A day after the last check it asks again: 1.1.2 was withdrawn.
    rig.now += 60 * 60 * 1000;
    rig.network->pages[kApi].body = release("1.1.1").dump();
    rig.check();
    CHECK(rig.network->asked.size() == 1);
    CHECK(rig.updater->offered().isEmpty());
    // 1.1.2 is back, and then it is the version that runs.
    rig.now += 25 * 60 * 60 * 1000;
    rig.network->pages[kApi].body = release().dump();
    rig.check();
    CHECK(rig.updater->offered() == "1.1.2");
    rig.start("1.1.2");
    CHECK(rig.updater->offered().isEmpty());
    // A clock that was ahead once does not stop the checks.
    Prefs::get().lastUpdateCheck = rig.now + 1000ll * 24 * 60 * 60 * 1000;
    Prefs::get().saveUpdates();
    rig.check();
    CHECK(rig.network->asked.size() == 1);
    CHECK(Prefs::get().lastUpdateCheck == rig.now);
}

TEST_CASE("updates: whoever asks is told what there is, and the daily check goes on as before", "[updates]") {
    Rig rig("1.1.2");
    rig.check();
    CHECK(rig.updater->status().step == Step::Offer); // the daily check says nothing
    const auto lastCheck = Prefs::get().lastUpdateCheck;
    // Minutes after the daily check, and as often as the person likes.
    rig.now += 5 * 60 * 1000;
    for (std::size_t times = 2; times <= 3; ++times) {
        CHECK(rig.checkNow().step == Step::UpToDate);
        CHECK(rig.updater->offered().isEmpty());
        CHECK(rig.network->asked.size() == times);
    }
    CHECK(Prefs::get().lastUpdateCheck == lastCheck);
    // A newer one came out: offered from then on, also in the next session.
    rig.network->pages[kApi].body = release("1.1.3").dump();
    CHECK(rig.checkNow().step == Step::Offer);
    CHECK(rig.updater->offered() == "1.1.3");
    CHECK(rig.launched.empty());
    CHECK(rig.filesLeft() == 0); // looking downloads nothing
    rig.start("1.1.2");
    CHECK(rig.updater->offered() == "1.1.3");
    // The day's own check still comes a day after the last one.
    rig.now += 24 * 60 * 60 * 1000;
    rig.check();
    CHECK(rig.network->asked == std::vector<juce::String>{kApi});
    // Only while the answer is on its way is there nothing else to do.
    rig.start("1.1.2");
    rig.network->pages[kApi].body = release("1.1.3").dump();
    rig.network->stalls = kApi;
    rig.updater->checkNow();
    rig.network->waitUntilStalled();
    CHECK(rig.updater->status().step == Step::Checking);
    rig.updater->checkNow();
    rig.updater->download();
    CHECK(rig.updater->status().step == Step::Checking);
    rig.network->cancel(); // of the connection: the answer was there
    rig.updater->finish();
    CHECK(rig.updater->status().step == Step::Offer);
    CHECK(rig.network->asked.size() == 1);
    // The last window closes in the middle of it.
    rig.updater->checkNow();
    rig.network->waitUntilStalled();
    const auto before = std::chrono::steady_clock::now();
    rig.updater.reset();
    CHECK(std::chrono::steady_clock::now() - before < std::chrono::seconds(2));
}

TEST_CASE("updates: whoever asks hears when GitHub does not answer", "[updates]") {
    Rig rig;
    rig.network->pages.erase(kApi); // no connection
    auto status = rig.checkNow();
    CHECK(status.step == Step::CheckFailed);
    CHECK(status.problem.contains("internet connection"));
    for (const int code : {301, 403, 404, 429, 500}) { // 403 and 429: asked too often from this address
        INFO(code);
        rig.network->pages[kApi] = {code, release().dump(), "https://example.com/"};
        status = rig.checkNow();
        CHECK(status.step == Step::CheckFailed);
        CHECK(status.problem.contains("later"));
    }
    rig.network->pages[kApi] = {200, "<html>Sign in</html>", {}};
    CHECK(rig.checkNow().step == Step::CheckFailed);
    CHECK(rig.updater->offered().isEmpty());
    rig.network->pages[kApi].body = release().dump();
    CHECK(rig.checkNow().step == Step::Offer);
    CHECK(rig.updater->offered() == "1.1.2");
    // What is known stays known.
    rig.network->pages.erase(kApi);
    CHECK(rig.checkNow().step == Step::CheckFailed);
    CHECK(rig.updater->offered() == "1.1.2");
}

TEST_CASE("updates: switched off, nothing is asked unless the person asks", "[updates]") {
    Rig rig;
    Prefs::get().updateCheck = false;
    Prefs::get().saveUpdates();
    rig.check();
    CHECK(rig.network->asked.empty());
    CHECK(rig.checkNow().step == Step::Offer);
    CHECK(rig.updater->offered() == "1.1.2"); // the one who asked gets the offer
    CHECK_FALSE(Prefs::get().updateCheck);
    rig.now += 48 * 60 * 60 * 1000;
    rig.check();
    CHECK(rig.network->asked.size() == 1);
    // Another copy of Zederia switched it off while this one still had it on.
    Prefs::get().updateCheck = true;
    rig.check();
    CHECK(rig.network->asked.size() == 1);
    CHECK_FALSE(Prefs::get().updateCheck);
}

TEST_CASE("updates: offline, or with an error from GitHub, everything stays as it was", "[updates]") {
    Rig rig;
    const auto dayPasses = [&] { rig.now += 24 * 60 * 60 * 1000; };
    rig.network->pages.erase(kApi); // no connection
    rig.check();
    CHECK(rig.updater->offered().isEmpty());
    CHECK(rig.updater->status().step == Step::Offer);
    rig.check(); // a failed check counts as the day's
    CHECK(rig.network->asked.size() == 1);
    dayPasses();
    rig.network->pages[kApi].body = release().dump();
    rig.check();
    REQUIRE(rig.updater->offered() == "1.1.2");
    for (const int status : {0, 301, 304, 403, 404, 429, 500, 503}) {
        INFO(status);
        dayPasses();
        rig.network->pages[kApi] = {status, release("9.9.9").dump(), "https://example.com/"};
        rig.check();
        CHECK(rig.updater->offered() == "1.1.2");
    }
    for (const std::string& page : {std::string("<html>Sign in</html>"), std::string(2u << 20, ' ') + release("9.9.9").dump()}) {
        dayPasses();
        rig.network->pages[kApi] = {200, page, {}};
        rig.check();
        CHECK(rig.updater->offered() == "1.1.2");
    }
    CHECK(rig.updater->status().step == Step::Offer);
    CHECK(std::all_of(rig.network->asked.begin(), rig.network->asked.end(), [](const juce::String& url) { return url == kApi; }));
}

TEST_CASE("updates: the installer is downloaded, checked, and started only when asked", "[updates]") {
    Rig rig;
    rig.check();
    const auto ready = rig.download();
    INFO(ready.problem);
    REQUIRE(ready.step == Step::Ready);
    CHECK(ready.version == "1.1.2");
    CHECK(rig.network->asked == std::vector<juce::String>{kApi, kApi, kFile, kStore});
    const juce::File file = rig.downloads.getChildFile("ZederiaSetup-1.1.2.exe");
    CHECK(rig.filesLeft() == 1);
    CHECK(file.getSize() == static_cast<juce::int64>(kInstaller.size()));
    CHECK(rig.launched.empty());
    // While it is open nobody can swap the file, which it starts a second time as the administrator.
    rig.stays = true;
    rig.updater->startInstaller(nullptr);
    rig.waitUntilOpen();
    CHECK_FALSE(file.replaceWithText("something else"));
    CHECK_FALSE(file.deleteFile());
    CHECK_FALSE(file.moveFileTo(rig.downloads.getChildFile("elsewhere.exe")));
    rig.updater->startInstaller(nullptr); // it is open already
    rig.updater->download();
    CHECK(rig.updater->status().step == Step::Started);
    // "No" at Windows' prompt, or Cancel in the installer: it can be started again.
    const auto closed = rig.closeInstaller(Updater::Launch::Closed);
    CHECK(closed.step == Step::Ready);
    CHECK(closed.version == "1.1.2");
    CHECK(closed.problem.isNotEmpty());
    CHECK(rig.launched == std::vector<juce::File>{file});
    rig.ends = Updater::Launch::Done;
    const auto installed = rig.install();
    CHECK(installed.step == Step::Installed);
    CHECK(installed.version == "1.1.2");
    CHECK(rig.launched == std::vector<juce::File>{file, file});
    CHECK(rig.updater->offered() == "1.1.2"); // until it runs
    // Windows cannot start it at all.
    CHECK(rig.download().step == Step::Ready);
    rig.ends = Updater::Launch::Failed;
    const auto failed = rig.install();
    CHECK(failed.step == Step::Failed);
    CHECK(failed.problem.isNotEmpty());
    // The next session has it already: nothing is downloaded twice.
    rig.start("1.1.1");
    rig.network->pages[kApi].body = release().dump();
    CHECK(rig.download().step == Step::Ready);
    CHECK(rig.network->asked == std::vector<juce::String>{kApi});
    // Once 1.1.2 runs, the day's check clears it away; a newer installer stays.
    REQUIRE(rig.downloads.getChildFile("ZederiaSetup-1.1.3.exe").replaceWithText("newer"));
    REQUIRE(rig.downloads.getChildFile("ZederiaSetup-1.1.3.exe.1.part").replaceWithText("cut off"));
    rig.start("1.1.2");
    rig.now += 24 * 60 * 60 * 1000;
    rig.check();
    CHECK_FALSE(file.exists());
    CHECK(rig.filesLeft() == 1);
}

TEST_CASE("updates: the newest release is downloaded, also when it came out after the check", "[updates]") {
    Rig rig;
    rig.check();
    REQUIRE(rig.updater->offered() == "1.1.2");
    rig.network->pages[kApi].body = release("1.2.0").dump();
    rig.network->pages["https://github.com/LesToqz/zederia/releases/download/v1.2.0/ZederiaSetup-1.2.0.exe"].body = kInstaller;
    const auto ready = rig.download();
    CHECK(ready.step == Step::Ready);
    CHECK(ready.version == "1.2.0");
    CHECK(rig.updater->offered() == "1.2.0");
}

TEST_CASE("updates: a download that is not the release's installer is deleted and never run", "[updates]") {
    Rig rig;
    rig.check();
    const auto refuse = [&](const char* what) {
        INFO(what);
        const auto status = rig.download();
        CHECK(status.step == Step::Failed);
        CHECK(status.problem.isNotEmpty());
        CHECK(rig.filesLeft() == 0);
        CHECK(rig.install().step == Step::Failed); // there is nothing to start
        CHECK(rig.launched.empty());
        CHECK(rig.updater->offered() == "1.1.2"); // it can be tried again
    };
    auto& store = rig.network->pages[kStore];
    store.body.back() = static_cast<char>(store.body.back() + 1);
    refuse("wrong checksum");
    store.body = kInstaller.substr(0, kInstaller.size() - 1);
    refuse("cut short");
    store.body = kInstaller + "x";
    refuse("too long");
    store.body.clear();
    refuse("empty");
    store = {404, "Not Found", {}};
    refuse("gone");
    rig.network->pages.erase(kStore);
    refuse("connection lost");
    rig.network->pages["http://release-assets.githubusercontent.com/1"].body = kInstaller;
    rig.network->pages[kFile].location = "http://release-assets.githubusercontent.com/1";
    refuse("redirected away from HTTPS");
    CHECK(rig.network->asked.back() == kFile);
    rig.network->pages[kFile].location = kFile;
    refuse("redirected in circles");
    rig.network->pages[kFile].location = {};
    refuse("redirected nowhere");
    // Right again, it works.
    rig.network->pages[kFile] = {200, kInstaller, {}};
    CHECK(rig.download().step == Step::Ready);
    CHECK(rig.filesLeft() == 1);
}

TEST_CASE("updates: a download without a connection or a newer release says so", "[updates]") {
    Rig rig;
    rig.check();
    rig.network->pages.erase(kApi);
    CHECK(rig.download().step == Step::Failed);
    CHECK(rig.updater->offered() == "1.1.2");
    rig.network->pages[kApi].body = release("1.1.1").dump();
    CHECK(rig.download().step == Step::Failed);
    CHECK(rig.updater->offered().isEmpty()); // withdrawn
    J unchecked = release();
    unchecked["assets"][0].erase("digest");
    rig.network->pages[kApi].body = unchecked.dump();
    CHECK(rig.download().step == Step::Failed);
    CHECK(std::count(rig.network->asked.begin(), rig.network->asked.end(), kFile) == 0);
}

TEST_CASE("updates: an installer changed after its check is deleted and not run", "[updates]") {
    Rig rig;
    rig.check();
    const juce::File file = rig.downloads.getChildFile("ZederiaSetup-1.1.2.exe");
    for (const bool removed : {false, true}) {
        INFO((removed ? "removed" : "changed"));
        REQUIRE(rig.download().step == Step::Ready);
        std::string other = kInstaller; // the same size
        other[500] = 'x';
        REQUIRE((removed ? file.deleteFile() : file.replaceWithData(other.data(), other.size())));
        const auto status = rig.install();
        CHECK(status.step == Step::Failed);
        CHECK(status.problem.isNotEmpty());
        CHECK(rig.launched.empty());
        CHECK_FALSE(file.exists());
    }
    // A file found under the installer's name goes the same way, whether or not the download works.
    REQUIRE(file.replaceWithText("left here by something else"));
    rig.network->pages[kStore].status = 500;
    CHECK(rig.download().step == Step::Failed);
    CHECK_FALSE(file.exists());
    REQUIRE(file.replaceWithText("left here by something else"));
    rig.network->pages[kStore].status = 200;
    CHECK(rig.download().step == Step::Ready);
    CHECK(file.getSize() == static_cast<juce::int64>(kInstaller.size()));
}

TEST_CASE("updates: a download can be cancelled, and never holds up the last instance", "[updates]") {
    Rig rig;
    rig.check();
    rig.network->stalls = kStore;
    rig.updater->download();
    rig.network->waitUntilStalled();
    const auto under = rig.updater->status();
    CHECK(under.step == Step::Downloading);
    CHECK(under.done == static_cast<juce::int64>(kInstaller.size()));
    CHECK(under.size == under.done);
    rig.updater->cancelDownload();
    rig.updater->finish();
    CHECK(rig.updater->status().step == Step::Offer);
    CHECK(rig.filesLeft() == 0);
    // The last instance closes in the middle of a transfer, with more waiting.
    for (const juce::String& address : {kStore, kApi}) {
        INFO(address);
        rig.start("1.1.1");
        rig.now += 24 * 60 * 60 * 1000;
        rig.network->pages[kApi].body = release().dump();
        rig.network->pages[kFile].body = kInstaller;
        rig.network->pages[kStore].body = kInstaller;
        rig.network->stalls = address == kStore ? kFile : address;
        rig.updater->checkIfDue();
        rig.updater->download();
        rig.network->waitUntilStalled();
        const auto before = std::chrono::steady_clock::now();
        rig.updater.reset();
        CHECK(std::chrono::steady_clock::now() - before < std::chrono::seconds(2));
        CHECK(rig.filesLeft() == 0);
    }
}

TEST_CASE("updates: the last instance closes while the installer is open, as it should", "[updates]") {
    Rig rig;
    REQUIRE(rig.download().step == Step::Ready);
    rig.stays = true;
    rig.updater->startInstaller(nullptr);
    rig.waitUntilOpen();
    const auto before = std::chrono::steady_clock::now();
    rig.updater.reset();
    CHECK(std::chrono::steady_clock::now() - before < std::chrono::seconds(2));
    CHECK(rig.filesLeft() == 1); // the installer still needs it
    CHECK(rig.downloads.getChildFile("ZederiaSetup-1.1.2.exe").deleteFile()); // but nobody here holds it any more
}

TEST_CASE("updates: a download that finds nobody at one address is tried once more", "[updates]") {
    Rig rig;
    for (const juce::String& address : {kFile, kStore}) {
        INFO(address);
        rig.downloads.deleteRecursively();
        rig.network->misses[address] = 1;
        CHECK(rig.download().step == Step::Ready);
        rig.downloads.deleteRecursively();
        rig.network->misses[address] = 2;
        rig.network->asked.clear();
        const auto status = rig.download();
        CHECK(status.step == Step::Failed);
        CHECK(status.problem.contains("did not finish"));
        CHECK(std::count(rig.network->asked.begin(), rig.network->asked.end(), address) == 2);
        CHECK(rig.filesLeft() == 0);
        rig.network->misses.clear();
    }
}

TEST_CASE("updates: a processor without a host has no updater", "[updates]") {
    ZederiaProcessor processor;
    CHECK(processor.updater() == nullptr);
    processor.setInsideHost(true); // as tests of the host's keyboard do
    const std::unique_ptr<juce::AudioProcessorEditor> editor(processor.createEditor());
    CHECK(processor.updater() == nullptr);
}

TEST_CASE("updates: copies of Zederia that share the settings keep each other's changes", "[updates][prefs]") {
    const Rig rig;
    Prefs here, there; // two processes, each with the settings as they were when it started
    here.save();
    // The other one checks: only its update values reach the file.
    here.textSize = 90;
    here.save();
    there.lastUpdateCheck = 12345678901234;
    there.updateFound = "1.1.2";
    there.saveUpdates();
    Prefs file;
    REQUIRE(file.load(Prefs::file()));
    CHECK(file.textSize == 90);
    CHECK(file.lastUpdateCheck == 12345678901234);
    CHECK(file.updateFound == "1.1.2");
    // A preference saved here, with the update values from before that check, leaves them.
    here.tooltips = false;
    here.save();
    file = {};
    REQUIRE(file.load(Prefs::file()));
    CHECK_FALSE(file.tooltips);
    CHECK(file.lastUpdateCheck == 12345678901234);
    here.loadUpdates();
    CHECK(here.updateFound == "1.1.2");
    // Broken values mean the defaults, and a missing file is made whole.
    REQUIRE(Prefs::file().replaceWithText(R"({"update_check": 1, "last_update_check": -5, "update_found": [], "text_size": 100, "defaults": 2})"));
    file = {};
    REQUIRE(file.load(Prefs::file()));
    CHECK(file.updateCheck);
    CHECK(file.lastUpdateCheck == 0);
    CHECK(file.updateFound.isEmpty());
    CHECK(file.textSize == 100);
    Prefs::file().deleteFile();
    here.updateCheck = false;
    here.saveUpdates();
    file = {};
    REQUIRE(file.load(Prefs::file()));
    CHECK_FALSE(file.updateCheck);
    CHECK(file.textSize == 90);
}

namespace {

// An editor over the rig's updater, as a host's window (or the Standalone's) would be.
struct Window {
    ZederiaProcessor processor;
    juce::File content;
    std::unique_ptr<juce::AudioProcessorEditor> base;
    ZederiaEditor* editor = nullptr;

    explicit Window(Rig& rig, bool insideHost = true) : content(rig.folder.getChildFile("content")) {
        content.createDirectory();
        processor.setInsideHost(insideHost);
        processor.setPlayConfigDetails(0, 2, 48000.0, 512);
        processor.prepareToPlay(48000.0, 512);
        processor.setContentFolders("", content.getFullPathName().toStdString());
        processor.setUpdater(rig.updater);
        base.reset(processor.createEditor());
        editor = dynamic_cast<ZederiaEditor*>(base.get());
        REQUIRE(editor != nullptr);
    }
    zui::UpdatePanel& popup() { return editor->updatePanel(); }
    zui::Button& icon() { return editor->topBar().update; }
    // The updater does what it was asked to, and the next frame shows it.
    void settle(Rig& rig) {
        rig.updater->finish();
        editor->tickFrame();
    }
    // The window with the automatic checks at every text size: none may find anything.
    void snapshot(const juce::String& name) {
        for (const int size : {100, 120, 150}) {
            editor->context().prefs.textSize = size;
            editor->applyTheme();
            editor->tickFrame();
            std::vector<zui::Finding> findings;
            const auto image = zui::renderSnapshot(*editor, &findings);
            for (auto& f : zui::checkLayout(*editor))
                findings.push_back(f);
            const juce::String file = "update_" + name + "_text" + juce::String(size);
            REQUIRE(zui::writePng(image, juce::File(juce::String(ZED_SNAPSHOT_DIR)).getChildFile("updates").getChildFile(file + ".png")));
            for (const auto& f : findings)
                UNSCOPED_INFO(file << ": " << f.kind << ": " << f.where << ": " << f.detail);
            CHECK(findings.empty());
        }
        editor->context().prefs.textSize = 100;
        editor->applyTheme();
    }
    zui::Button* preference(const juce::String& title, juce::Component* in = nullptr) {
        for (auto* child : (in != nullptr ? *in : editor->content()).getChildren()) {
            if (auto* button = dynamic_cast<zui::Button*>(child); button != nullptr && button->getTitle() == title)
                return button;
            if (auto* found = preference(title, child))
                return found;
        }
        return nullptr;
    }
};

} // namespace

namespace {

// The icon offers a newer version, lit; or it only looks for one.
bool offers(zui::Button& icon) {
    CHECK(icon.isVisible());
    CHECK(icon.getTooltip().contains("is available") == (icon.glyph == zui::Glyph::Update));
    CHECK((icon.glyph == zui::Glyph::Update || icon.glyph == zui::Glyph::Refresh));
    CHECK(icon.lampGlyph == (icon.glyph == zui::Glyph::Update));
    return icon.glyph == zui::Glyph::Update && icon.toggled();
}

} // namespace

TEST_CASE("updates: the icon in the top bar lights up for as long as a newer version is offered", "[updates][editor]") {
    Rig rig;
    juce::Rectangle<int> alone;
    {
        Window window(rig);
        CHECK_FALSE(offers(window.icon())); // nothing is known yet
        CHECK_FALSE(window.icon().toggled());
        alone = window.editor->topBar().presetWindow();
        window.settle(rig);
        CHECK(rig.network->asked == std::vector<juce::String>{kApi}); // opening the window asked
        REQUIRE(offers(window.icon()));
        CHECK(window.icon().getTooltip() == "Zederia 1.1.2 is available");
        CHECK_FALSE(window.popup().isVisible()); // nobody asked for it
        const auto& bar = window.editor->topBar();
        CHECK(window.icon().getX() >= bar.menu.getRight());
        CHECK(window.icon().getRight() <= bar.presetWindow().getX());
        CHECK(bar.presetWindow() == alone); // nothing moved
        window.snapshot("icon");
    }
    {
        INFO("a new session on the same day: there from the first frame, and nothing asked");
        rig.start("1.1.1");
        Window window(rig);
        CHECK(offers(window.icon()));
        window.settle(rig);
        CHECK(rig.network->asked.empty());
        CHECK(offers(window.icon()));
    }
    {
        INFO("the newer version runs");
        rig.start("1.1.2");
        Window window(rig);
        window.settle(rig);
        CHECK_FALSE(offers(window.icon()));
        CHECK(window.editor->topBar().presetWindow() == alone);
        window.snapshot("none");
        window.processor.setUpdater(nullptr); // tests and tools: no icon, and its place goes to the preset
        window.editor->tickFrame();
        CHECK_FALSE(window.icon().isVisible());
        CHECK(window.editor->topBar().presetWindow().getWidth() > alone.getWidth());
    }
    {
        INFO("no connection: the daily check says nothing");
        rig.start("1.1.1");
        Prefs::get().updateFound = {};
        Prefs::get().lastUpdateCheck = 0;
        Prefs::get().saveUpdates();
        Window window(rig);
        window.settle(rig);
        CHECK(rig.network->asked == std::vector<juce::String>{kApi});
        CHECK_FALSE(offers(window.icon()));
        CHECK_FALSE(window.popup().isVisible());
        CHECK_FALSE(window.editor->helpStrip().showingMessage());
    }
}

TEST_CASE("updates: a click on the icon looks for a newer version and says what it found", "[updates][editor]") {
    Rig rig("1.1.2");
    Window window(rig);
    Window other(rig); // a second instance in the same host
    window.settle(rig);
    other.settle(rig);
    auto& popup = window.popup();
    rig.network->asked.clear();

    // Asked at once, the daily check of a moment ago notwithstanding.
    rig.network->stalls = kApi;
    window.icon().onClick();
    REQUIRE(popup.isVisible());
    CHECK(window.icon().toggled()); // lit while its popup is open
    CHECK_FALSE(offers(window.icon()));
    CHECK(popup.heading() == "Checking for updates");
    CHECK_FALSE(popup.action.isEnabled());
    rig.network->waitUntilStalled();
    window.snapshot("checking");
    rig.network->stalls = {};
    rig.network->cancel();
    window.settle(rig);
    CHECK(rig.network->asked == std::vector<juce::String>{kApi});
    CHECK(popup.isVisible());
    CHECK(popup.heading() == "You're up to date");
    CHECK(popup.text() == "No new updates found.");
    CHECK(popup.getDescription().contains(juce::String("Version ") + zed::kVersion));
    CHECK(popup.news.isVisible());
    CHECK(popup.action.text() == "Try again");
    CHECK(popup.action.isEnabled());
    window.snapshot("up_to_date");
    other.editor->tickFrame();
    CHECK_FALSE(other.popup().isVisible()); // only where it was asked
    CHECK_FALSE(other.icon().toggled());

    // Try again, now without a connection.
    rig.network->pages.erase(kApi);
    popup.action.onClick();
    window.settle(rig);
    CHECK(popup.heading() == "Could not check for updates");
    CHECK(popup.text().contains("internet connection"));
    window.snapshot("check_failed");
    // Closed, the icon is as before; the next click asks again and finds a newer version.
    window.icon().onClick();
    CHECK_FALSE(popup.isVisible());
    CHECK_FALSE(window.icon().toggled());
    rig.network->pages[kApi].body = release("1.1.3").dump();
    window.icon().onClick();
    CHECK(popup.heading() == "Checking for updates"); // not what was there before
    window.settle(rig);
    CHECK(popup.isVisible());
    CHECK(popup.heading() == "Zederia 1.1.3 is available");
    CHECK(popup.action.text() == "Update now");
    CHECK(offers(window.icon()));
    other.editor->tickFrame();
    CHECK(offers(other.icon())); // known to every window
    CHECK_FALSE(other.popup().isVisible());
    // The offer is there, so a click only opens it.
    const auto asked = rig.network->asked.size();
    window.icon().onClick();
    window.icon().onClick();
    window.settle(rig);
    CHECK(rig.network->asked.size() == asked);
    CHECK(popup.heading() == "Zederia 1.1.3 is available");
    CHECK(rig.launched.empty());
    CHECK(rig.filesLeft() == 0);
}

TEST_CASE("updates: a version the daily check finds takes the place of \"up to date\"", "[updates][editor]") {
    Rig rig("1.1.2");
    Window window(rig);
    window.settle(rig);
    window.icon().onClick();
    window.settle(rig);
    REQUIRE(window.popup().heading() == "You're up to date");
    rig.network->pages[kApi].body = release("1.1.3").dump();
    rig.now += 25 * 60 * 60 * 1000;
    rig.updater->checkIfDue();
    window.settle(rig);
    CHECK(offers(window.icon()));
    CHECK(window.popup().heading() == "Zederia 1.1.3 is available");
    CHECK(window.popup().action.text() == "Update now");
}

TEST_CASE("updates: a release taken back takes its icon and popup with it", "[updates][editor]") {
    Rig rig;
    Window window(rig);
    window.settle(rig);
    window.icon().onClick();
    REQUIRE(window.popup().isVisible());
    rig.network->pages[kApi].body = release("1.1.1").dump(); // the one before is the latest again
    rig.now += 25 * 60 * 60 * 1000;
    rig.updater->checkIfDue();
    window.settle(rig);
    CHECK_FALSE(offers(window.icon()));
    CHECK_FALSE(window.popup().isVisible());
}

TEST_CASE("updates: the preferences switch the check off and on", "[updates][editor][prefs]") {
    Rig rig;
    Window window(rig);
    window.settle(rig);
    REQUIRE(offers(window.icon()));
    window.editor->showPrefs();
    auto* row = window.preference("Updates");
    REQUIRE(row != nullptr);
    CHECK(row->text() == "Checked once a day"); // on unless switched off
    const std::function<zui::Caption*(juce::Component&)> version = [&version](juce::Component& in) -> zui::Caption* {
        for (auto* child : in.getChildren()) {
            if (auto* caption = dynamic_cast<zui::Caption*>(child); caption != nullptr && caption->getTitle().startsWith("Version "))
                return caption;
            if (auto* found = version(*child))
                return found;
        }
        return nullptr;
    };
    const auto* running = version(window.editor->content());
    REQUIRE(running != nullptr);
    CHECK(running->isShowing() == row->isShowing());
    CHECK(running->text() == juce::String("Zederia ") + zed::kVersion);
    CHECK(running->getParentComponent()->getLocalBounds().contains(running->getBounds()));
    CHECK(running->getY() > row->getBottom());
    window.editor->context().prefs.helpStrip = true;
    window.editor->applyLayout();
    window.editor->helpStrip().show(row->helpTitle, row->helpText); // one line: it has to fit
    window.snapshot("preferences");
    row->onClick();
    CHECK(row->text() == "Off");
    window.settle(rig);
    CHECK(offers(window.icon())); // what is known stays known
    Prefs file;
    REQUIRE(file.load(Prefs::file()));
    CHECK_FALSE(file.updateCheck);
    // Off: days later nothing is asked, whatever opens.
    rig.start("1.1.2");
    rig.now += 30 * 24 * 60 * 60 * 1000ll;
    window.processor.setUpdater(rig.updater);
    {
        Window later(rig);
        later.settle(rig);
        CHECK(rig.network->asked.empty());
        CHECK_FALSE(offers(later.icon()));
        rig.network->pages[kApi].body = release("1.1.2").dump();
        later.icon().onClick(); // unless the person asks
        later.settle(rig);
        CHECK(later.popup().heading() == "You're up to date");
        CHECK(row->text() == "Off");
        rig.network->asked.clear();
    }
    // On again: asked at once, as the last answer is old.
    rig.network->pages[kApi].body = release("1.1.3").dump();
    row->onClick();
    CHECK(row->text() == "Checked once a day");
    window.settle(rig);
    CHECK(rig.network->asked == std::vector<juce::String>{kApi});
    CHECK(offers(window.icon()));
}

TEST_CASE("updates: the popup leads from the offer to the installer, one step at a time", "[updates][editor]") {
    Rig rig;
    // An installer of the real size, of which a third arrives before the transfer stalls.
    J answer = release();
    answer["assets"][0]["size"] = 36084329;
    rig.network->pages[kApi].body = answer.dump();
    rig.network->pages[kStore].body.assign(12'900'000, 'z');
    rig.network->stalls = kStore;
    Window window(rig);
    window.settle(rig);
    auto& popup = window.popup();

    window.icon().onClick();
    REQUIRE(popup.isVisible());
    CHECK(popup.heading() == "Zederia 1.1.2 is available");
    CHECK(popup.text().contains(zed::kVersion));
    CHECK(popup.news.text() == "What's new");
    CHECK(popup.action.text() == "Update now");
    CHECK(Updater::releaseNotes().toString(true) == "https://github.com/LesToqz/zederia/releases/latest");
    window.snapshot("offer");
    // The icon and Escape close it, and nothing was downloaded by looking.
    window.icon().onClick();
    CHECK_FALSE(popup.isVisible());
    window.icon().onClick();
    CHECK(window.editor->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)));
    CHECK_FALSE(popup.isVisible());
    window.icon().onClick();
    CHECK(rig.network->asked.size() == 1);
    CHECK(rig.filesLeft() == 0);

    popup.action.onClick(); // Update now
    window.editor->tickFrame();
    CHECK(popup.action.text() == "Cancel");
    popup.action.onClick(); // the second half of a double-click cancels nothing
    rig.network->waitUntilStalled();
    window.editor->tickFrame();
    CHECK(popup.heading() == "Downloading Zederia 1.1.2");
    CHECK(popup.text() == "12.3 of 34.4 MB");
    window.snapshot("downloading");
    popup.action.onClick(); // the snapshots took longer than a double-click
    window.settle(rig);
    CHECK(popup.heading() == "Zederia 1.1.2 is available");
    CHECK(rig.filesLeft() == 0);

    // One that ends early, and one that is not the file GitHub describes.
    rig.network->stalls = {};
    popup.action.onClick();
    window.settle(rig);
    CHECK(popup.heading() == "Zederia was not updated");
    CHECK(popup.text().contains("did not finish"));
    answer["assets"][0]["size"] = 12'900'000;
    rig.network->pages[kApi].body = answer.dump();
    popup.action.onClick(); // Try again
    window.settle(rig);
    CHECK(popup.heading() == "Zederia was not updated");
    CHECK(popup.text().contains("deleted"));
    CHECK(rig.filesLeft() == 0);
    CHECK(popup.action.text() == "Try again");
    CHECK(rig.launched.empty());
    window.snapshot("failed");

    // The right one, with the popup closed before it is there: a message says when it is.
    rig.network->pages[kApi].body = release().dump();
    rig.network->pages[kStore].body = kInstaller;
    rig.network->stalls = kStore;
    popup.action.onClick();
    rig.network->waitUntilStalled();
    window.editor->tickFrame();
    window.editor->closeOverlays();
    window.editor->tickFrame();
    CHECK(rig.updater->status().step == Step::Downloading); // closing it stops nothing
    CHECK_FALSE(window.editor->helpStrip().showingMessage());
    rig.network->cancel(); // of the connection, not the download: it goes on with all it was sent
    window.settle(rig);
    CHECK(rig.updater->status().step == Step::Ready);
    CHECK(window.editor->helpStrip().showingMessage());
    CHECK_FALSE(popup.isVisible());
    window.icon().onClick();
    CHECK(popup.heading() == "Zederia 1.1.2 is ready to install");
    CHECK(popup.text().contains("Save your project"));
    CHECK(popup.text().contains("close your DAW"));
    CHECK(popup.action.text() == "Start installer");
    CHECK(rig.launched.empty()); // nothing starts by itself
    window.snapshot("ready");

    // Open, and closed with "No" at Windows' prompt or with Cancel.
    rig.stays = true;
    popup.action.onClick();
    rig.waitUntilOpen();
    window.editor->tickFrame();
    CHECK(popup.heading() == "The installer is open");
    CHECK(popup.text().contains("close your DAW"));
    CHECK_FALSE(popup.action.isEnabled()); // one is enough
    window.snapshot("started");
    rig.closeInstaller(Updater::Launch::Closed);
    window.editor->tickFrame();
    CHECK(popup.heading() == "Zederia 1.1.2 is ready to install");
    CHECK(popup.text().contains("closed before it was done"));
    CHECK(popup.action.text() == "Start installer");
    CHECK(popup.action.isEnabled());
    window.snapshot("closed");
    // Done, with the DAW still open.
    rig.ends = Updater::Launch::Done;
    popup.action.onClick();
    window.settle(rig);
    CHECK(rig.launched.size() == 2);
    CHECK(popup.heading() == "Zederia 1.1.2 is installed");
    CHECK(popup.text().contains("Close your DAW and open it again"));
    window.snapshot("installed");
    popup.action.onClick(); // Close
    CHECK_FALSE(popup.isVisible());
    window.editor->tickFrame();
    CHECK(offers(window.icon())); // this session still runs the old version
}

TEST_CASE("updates: the popup's texts fit at every size, also the Standalone's and the longest", "[updates][editor]") {
    Rig rig;
    Window window(rig, false);
    window.settle(rig);
    auto& popup = window.popup();
    window.icon().onClick();
    std::mutex opening;
    opening.lock();
    rig.beforeItOpens = [&opening] { const std::lock_guard<std::mutex> until(opening); };
    rig.stays = true;
    rig.download();
    window.editor->tickFrame();
    CHECK(popup.text().contains("close Zederia"));
    CHECK_FALSE(popup.text().contains("DAW"));
    window.snapshot("standalone_ready");
    popup.action.onClick();
    window.editor->tickFrame();
    CHECK(popup.heading() == "Starting the installer");
    CHECK_FALSE(popup.action.isEnabled());
    window.snapshot("starting");
    opening.unlock();
    rig.waitUntilOpen();
    window.editor->tickFrame();
    CHECK(popup.text().contains("close Zederia"));
    window.snapshot("standalone_started");
    rig.closeInstaller(Updater::Launch::Done);
    window.editor->tickFrame();
    CHECK(popup.text().contains("Close Zederia"));
    CHECK_FALSE(popup.text().contains("DAW"));
    window.snapshot("standalone_installed");
    // The installer is gone when it is to start again: the longest of the messages.
    rig.download();
    window.editor->tickFrame();
    rig.downloads.deleteRecursively();
    popup.action.onClick();
    window.settle(rig);
    CHECK(popup.heading() == "Zederia was not updated");
    window.snapshot("changed");
    rig.network->pages.clear();
    popup.action.onClick();
    window.settle(rig);
    CHECK(popup.text().contains("internet connection"));
    window.snapshot("offline");
}

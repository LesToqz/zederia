#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <objbase.h>
#include <shellapi.h>
#endif

#include "Updater.h"

#include "Prefs.h"

#include "zederia/Version.h"
#include "zederia/link/Link.h"

#include <juce_cryptography/juce_cryptography.h>
#include <nlohmann/json.hpp>

#include <array>

using J = nlohmann::json;

namespace {

constexpr const char* kLatestRelease = "https://api.github.com/repos/LesToqz/zederia/releases/latest";
constexpr const char* kDownloads = "https://github.com/LesToqz/zederia/releases/download/"; // <tag>/<file>
constexpr const char* kReleaseNotes = "https://github.com/LesToqz/zederia/releases/latest";
constexpr const char* kInstallerName = "ZederiaSetup-"; // <version>.exe
constexpr juce::int64 kDay = 24 * 60 * 60 * 1000;
constexpr std::size_t kLargestAnswer = 1u << 20;       // GitHub's is a few kilobytes
constexpr juce::int64 kLargestInstaller = 1ll << 30;   // 35 MB so far
constexpr int kTimeoutMs = 15000;                      // without a connection or any data
constexpr int kMostRedirects = 5;

std::string textOf(const J& object, const char* key) {
    const auto it = object.find(key);
    return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
}

// Why nothing is known, to someone who asked.
juce::String withoutAnswer(const Updater::Answer& answer) {
    return answer.reached ? "GitHub could not say which version is the newest. Try again later."
                          : "GitHub did not answer. Check the internet connection and try again.";
}

bool isFalse(const J& object, const char* key) {
    const auto it = object.find(key);
    return it != object.end() && it->is_boolean() && !it->get<bool>();
}

// "1.10.2" as its numbers; nothing for text that is not one to four numbers with dots between them.
std::optional<std::array<int, 4>> numbersOf(const juce::String& version) {
    const auto parts = juce::StringArray::fromTokens(version, ".", {});
    if (parts.isEmpty() || parts.size() > 4)
        return {};
    std::array<int, 4> numbers{};
    for (int i = 0; i < parts.size(); ++i) {
        if (parts[i].isEmpty() || parts[i].length() > 6 || !parts[i].containsOnly("0123456789"))
            return {};
        numbers[static_cast<std::size_t>(i)] = parts[i].getIntValue();
    }
    return numbers;
}

#ifdef _WIN32
// While it exists nobody can write to the file, replace it or delete it: what was checked is what runs.
class FileHold {
public:
    explicit FileHold(const juce::File& file)
        : handle_(CreateFileW(file.getFullPathName().toWideCharPointer(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)) {}
    ~FileHold() {
        if (held())
            CloseHandle(handle_);
    }
    bool held() const { return handle_ != INVALID_HANDLE_VALUE; }

private:
    HANDLE handle_;
    JUCE_DECLARE_NON_COPYABLE(FileHold)
};

// HTTPS through Windows' own internet functions (juce::URL without curl), with its proxy settings
// and its certificate checks. A request carries no cookies and nothing about the person.
class WebNetwork final : public Updater::Network {
public:
    Updater::Reply get(const juce::String& url, const Updater::Stop& stop, const Updater::Sink& sink) override {
        // As it is: a redirect's address is signed, and taking it apart could change it.
        juce::WebInputStream stream(juce::URL::createWithoutParsing(url), false);
        stream.withConnectionTimeout(kTimeoutMs).withNumRedirectsToFollow(0);
        const Current current(*this, stream);
        Updater::Reply reply;
        if (stop || !stream.connect(nullptr)) // cancel() reaches the stream from here on
            return reply;
        reply.status = stream.getStatusCode();
        reply.location = stream.getResponseHeaders()["Location"];
        std::array<char, 32768> buffer;
        while (reply.status == 200 && !stop) {
            const int bytes = stream.read(buffer.data(), static_cast<int>(buffer.size()));
            if (bytes <= 0 || !sink(buffer.data(), bytes))
                break;
        }
        return reply;
    }
    void cancel() override {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (stream_ != nullptr)
            stream_->cancel();
    }

private:
    struct Current {
        Current(WebNetwork& n, juce::WebInputStream& s) : network(n) { set(&s); }
        ~Current() { set(nullptr); }
        void set(juce::WebInputStream* s) {
            const std::lock_guard<std::mutex> lock(network.mutex_);
            network.stream_ = s;
        }
        WebNetwork& network;
        JUCE_DECLARE_NON_COPYABLE(Current)
    };
    std::mutex mutex_;
    juce::WebInputStream* stream_ = nullptr; // the request under way
};

// Opens the installer as a double-click would, and stays with it: it asks Windows for the
// administrator's permission itself, and only its end tells whether it got that.
Updater::Launch launchInstaller(const juce::File& installer, void* window, const Updater::Stop& stop, const std::function<void()>& opened) {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const juce::String path = installer.getFullPathName();
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof info;
    info.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI | SEE_MASK_NOCLOSEPROCESS;
    info.hwnd = GetAncestor(static_cast<HWND>(window), GA_ROOT); // the host's window
    info.lpFile = path.toWideCharPointer();
    info.nShow = SW_SHOWNORMAL;
    const bool started = ShellExecuteExW(&info) != FALSE;
    const DWORD error = started ? ERROR_SUCCESS : GetLastError();
    if (SUCCEEDED(com))
        CoUninitialize();
    if (!started)
        return error == ERROR_CANCELLED ? Updater::Launch::Closed : Updater::Launch::Failed;
    opened();
    while (!stop && WaitForSingleObject(info.hProcess, 50) == WAIT_TIMEOUT) {
    }
    DWORD code = 1; // 0 once the installer has done its work
    if (info.hProcess != nullptr) {
        GetExitCodeProcess(info.hProcess, &code);
        CloseHandle(info.hProcess);
    }
    return code == 0 ? Updater::Launch::Done : Updater::Launch::Closed;
}
#endif

} // namespace

// --- What GitHub says ----------------------------------------------------------------------------------

bool Updater::isNewer(const juce::String& version, const juce::String& running) {
    const auto theirs = numbersOf(version), ours = numbersOf(running.upToFirstOccurrenceOf("-", false, false));
    if (!theirs || !ours)
        return false;
    return *theirs > *ours || (*theirs == *ours && running.containsChar('-')); // 1.2.0 follows 1.2.0-rc1
}

Updater::Answer Updater::readAnswer(const std::string& json, const juce::String& running) {
    Answer answer;
    const J release = J::parse(json, nullptr, false);
    const juce::String tag = juce::String::fromUTF8(textOf(release, "tag_name").c_str());
    if (tag.isEmpty())
        return answer;
    answer.understood = true;
    const juce::String version = tag.startsWithChar('v') ? tag.substring(1) : tag;
    if (!isFalse(release, "draft") || !isFalse(release, "prerelease") || !isNewer(version, running))
        return answer;
    Installer installer;
    installer.version = version;
    installer.fileName = kInstallerName + version + ".exe";
    installer.url = kDownloads + tag + "/" + installer.fileName;
    const auto assets = release.find("assets");
    if (assets == release.end() || !assets->is_array())
        return answer;
    for (const J& asset : *assets) {
        if (textOf(asset, "name") != installer.fileName.toStdString())
            continue;
        const juce::String digest = juce::String::fromUTF8(textOf(asset, "digest").c_str()).toLowerCase();
        const auto size = asset.find("size");
        installer.size = size != asset.end() && size->is_number_integer() ? static_cast<juce::int64>(size->get<std::int64_t>()) : 0;
        installer.sha256 = digest.fromFirstOccurrenceOf("sha256:", false, false);
        if (textOf(asset, "browser_download_url") == installer.url.toStdString() && digest.startsWith("sha256:") && installer.sha256.length() == 64 &&
            installer.sha256.containsOnly("0123456789abcdef") && installer.size > 0 && installer.size <= kLargestInstaller)
            answer.installer = installer;
        break;
    }
    return answer;
}

bool Updater::isIntact(const juce::File& file, const Installer& installer) {
    if (installer.size <= 0 || installer.sha256.length() != 64)
        return false;
    juce::FileInputStream in(file);
    if (!in.openedOk() || in.getTotalLength() != installer.size)
        return false;
    juce::BufferedInputStream buffered(in, 1 << 16); // the hash reads 64 bytes at a time
    return juce::SHA256(buffered).toHexString() == installer.sha256;
}

juce::URL Updater::releaseNotes() { return juce::URL(kReleaseNotes); }

// --- Life ------------------------------------------------------------------------------------------------

Updater::Updater(Setup setup) : setup_(std::move(setup)) {}

Updater::~Updater() {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        quit_ = true;
        if (running_ != nullptr)
            running_->store(true);
    }
    wake_.notify_all();
    setup_.network->cancel();
    if (thread_.joinable())
        thread_.join();
    cancelPendingUpdate();
}

std::shared_ptr<Updater> Updater::shared() {
#ifdef _WIN32
    static std::mutex mutex;
    static std::weak_ptr<Updater> current;
    const std::lock_guard<std::mutex> lock(mutex);
    std::shared_ptr<Updater> updater = current.lock();
    if (updater == nullptr) {
        Setup setup;
        setup.network = std::make_unique<WebNetwork>();
        setup.launch = launchInstaller;
        setup.now = [] { return juce::Time::currentTimeMillis(); };
        setup.folder = juce::File(juce::String::fromUTF8(zed::link::localDir().c_str())).getChildFile("updates");
        setup.version = zed::kVersion;
        updater = std::make_shared<Updater>(std::move(setup));
        current = updater;
    }
    return updater;
#else
    return nullptr; // the installer is a Windows program
#endif
}

// --- For the interface -------------------------------------------------------------------------------------

void Updater::checkIfDue() {
    Prefs& prefs = Prefs::get();
    prefs.loadUpdates(); // another copy of Zederia may have checked today, or been told not to
    const juce::int64 now = setup_.now();
    const bool dayPassed = now - prefs.lastUpdateCheck >= kDay || now < prefs.lastUpdateCheck; // or the clock was set back
    if (!prefs.updateCheck || !dayPassed)
        return;
    prefs.lastUpdateCheck = now; // whether or not it works: a failed check waits for the next day too
    prefs.saveUpdates();
    post([this](const Stop& stop) { runCheck(stop); });
}

void Updater::checkNow() {
    const Step step = status().step;
    if (step == Step::Checking || step == Step::Downloading || step == Step::Starting || step == Step::Started || step == Step::Installed)
        return;
    setStatus({Step::Checking, {}, 0, 0, {}});
    post([this](const Stop& stop) { runCheckNow(stop); });
}

juce::String Updater::offered() const {
    const Prefs& prefs = Prefs::get();
    return isNewer(prefs.updateFound, setup_.version) ? prefs.updateFound : juce::String();
}

Updater::Status Updater::status() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return status_;
}

void Updater::download() {
    if (const Step step = status().step; step == Step::Checking || step == Step::Downloading || step == Step::Starting || step == Step::Started)
        return;
    setStatus({Step::Downloading, offered(), 0, 0, {}});
    downloadStop_ = post([this](const Stop& stop) { runDownload(stop); });
}

void Updater::cancelDownload() {
    if (status().step != Step::Downloading || downloadStop_ == nullptr)
        return;
    downloadStop_->store(true);
    setup_.network->cancel();
}

void Updater::startInstaller(void* window) {
    const Status now = status();
    if (now.step != Step::Ready)
        return;
    setStatus({Step::Starting, now.version, 0, 0, {}});
    post([this, window](const Stop& stop) { runInstaller(window, stop); });
}

void Updater::finish() {
    {
        std::unique_lock<std::mutex> lock(mutex_);
        idle_.wait(lock, [this] { return jobs_.empty() && running_ == nullptr; });
    }
    handleUpdateNowIfNeeded();
}

void Updater::handleAsyncUpdate() {
    std::optional<juce::String> found;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        found.swap(found_);
    }
    if (!found)
        return;
    if (Prefs& prefs = Prefs::get(); *found != prefs.updateFound) {
        prefs.loadUpdates();
        prefs.updateFound = *found;
        prefs.saveUpdates();
    }
    // Only now, so that "found" is never said before offered() has it.
    const std::lock_guard<std::mutex> lock(mutex_);
    if (status_.step == Step::Checking)
        status_ = {found->isEmpty() ? Step::UpToDate : Step::Offer, {}, 0, 0, {}};
}

void Updater::setStatus(Status status) {
    const std::lock_guard<std::mutex> lock(mutex_);
    status_ = std::move(status);
}

// --- The thread ---------------------------------------------------------------------------------------------

std::shared_ptr<Updater::Stop> Updater::post(std::function<void(const Stop&)> run) {
    auto stop = std::make_shared<Stop>(false);
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        jobs_.push_back({stop, std::move(run)});
        if (!thread_.joinable())
            thread_ = std::thread([this] { work(); });
    }
    wake_.notify_one();
    return stop;
}

void Updater::work() {
    juce::Thread::setCurrentThreadName("Zederia updates");
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        wake_.wait(lock, [this] { return quit_ || !jobs_.empty(); });
        if (quit_)
            return;
        const Job job = std::move(jobs_.front());
        jobs_.pop_front();
        running_ = job.stop;
        lock.unlock();
        try {
            job.run(*job.stop);
        } catch (...) { // out of memory, say: never the host's problem
            setStatus({status().step == Step::Checking ? Step::CheckFailed : Step::Failed, {}, 0, 0, "Something went wrong. Try again."});
        }
        lock.lock();
        running_ = nullptr;
        idle_.notify_all();
    }
}

Updater::Answer Updater::askGitHub(const Stop& stop) {
    std::string json;
    const Reply reply = setup_.network->get(kLatestRelease, stop, [&json](const void* data, int bytes) {
        json.append(static_cast<const char*>(data), static_cast<std::size_t>(bytes));
        return json.size() <= kLargestAnswer;
    });
    Answer answer = reply.status == 200 && !stop ? readAnswer(json, setup_.version) : Answer();
    answer.reached = reply.status != 0;
    if (answer.understood) { // an error leaves what is known as it is
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            found_ = answer.installer ? answer.installer->version : juce::String();
        }
        triggerAsyncUpdate();
    }
    return answer;
}

void Updater::runCheck(const Stop& stop) {
    removeOldDownloads();
    askGitHub(stop);
}

void Updater::runCheckNow(const Stop& stop) {
    if (const Answer answer = askGitHub(stop); !answer.understood) // otherwise handleAsyncUpdate() says what it found
        setStatus({Step::CheckFailed, {}, 0, 0, withoutAnswer(answer)});
}

void Updater::runDownload(const Stop& stop) {
    const auto fail = [&](const juce::String& problem) {
        setStatus(stop ? Status() : Status{Step::Failed, {}, 0, 0, problem}); // cancelled: back to the offer
    };
    const Answer answer = askGitHub(stop);
    if (!answer.understood)
        return fail(withoutAnswer(answer));
    if (!answer.installer)
        return fail("There is no newer version to download now.");
    const Installer& installer = *answer.installer;
    setStatus({Step::Downloading, installer.version, 0, installer.size, {}});
    const juce::File file = setup_.folder.getChildFile(installer.fileName);
    if (!isIntact(file, installer)) { // not downloaded before
        file.deleteFile();            // nor anything else under that name
        const juce::File part = setup_.folder.getChildFile(installer.fileName + "." + juce::Uuid().toString() + ".part");
        const juce::ScopeGuard cleanUp{[&part] { part.deleteFile(); }}; // whatever happens, it does not stay
        if (setup_.folder.createDirectory().failed())
            return fail("The download could not be saved in " + setup_.folder.getFullPathName() + ".");
        if (!fetch(installer, part, stop))
            return fail("The download did not finish. Try again.");
        if (!isIntact(part, installer))
            return fail("The download is not the file GitHub describes, so it was deleted and nothing was run.");
        if (!part.moveFileTo(file))
            return fail("The download could not be saved in " + setup_.folder.getFullPathName() + ".");
    }
    const std::lock_guard<std::mutex> lock(mutex_);
    ready_ = installer;
    status_ = stop ? Status() : Status{Step::Ready, installer.version, 0, 0, {}};
}

// True when exactly the announced number of bytes arrived. GitHub redirects the release's address to
// its file store, whose name has changed over the years: any HTTPS address will do there, because the
// SHA-256 decides about what came.
bool Updater::fetch(const Installer& installer, const juce::File& file, const Stop& stop) {
    juce::FileOutputStream out(file);
    juce::int64 done = 0;
    const Sink save = [&](const void* data, int bytes) {
        done += bytes;
        if (done > installer.size || !out.write(data, static_cast<std::size_t>(bytes)))
            return false;
        setStatus({Step::Downloading, installer.version, done, installer.size, {}});
        return true;
    };
    juce::String url = installer.url;
    int unanswered = 0;
    for (int hop = 0; hop <= kMostRedirects && out.openedOk() && url.startsWith("https://"); ++hop) {
        const Reply reply = setup_.network->get(url, stop, save);
        if (reply.status == 0 && ++unanswered == 1 && !stop)
            continue; // the file store has several addresses: when one is dead, Windows takes another the next time
        if (reply.status < 300 || reply.status >= 400) {
            out.flush();
            return reply.status == 200 && !stop && done == installer.size && out.getStatus().wasOk();
        }
        url = reply.location;
    }
    return false;
}

void Updater::runInstaller(void* window, const Stop& stop) {
    Installer installer;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        installer = ready_;
    }
    const juce::File file = setup_.folder.getChildFile(installer.fileName);
    Launch result = Launch::Failed;
    bool intact = false;
    {
#ifdef _WIN32
        const FileHold hold(file); // until it ends: it starts itself a second time, as the administrator
        intact = hold.held() && isIntact(file, installer);
#endif
        if (intact && !stop)
            result = setup_.launch(file, window, stop, [&] { setStatus({Step::Started, installer.version, 0, 0, {}}); });
    }
    if (stop) // the host closes, as it should while the installer is open
        return;
    if (!intact) {
        file.deleteFile();
        setStatus({Step::Failed, {}, 0, 0, "The installer on this computer was changed or removed, so it was not run. Download it again."});
    } else if (result == Launch::Done) {
        setStatus({Step::Installed, installer.version, 0, 0, {}});
    } else if (result == Launch::Closed) {
        setStatus({Step::Ready, installer.version, 0, 0, "The installer was closed before it was done. You can start it again."});
    } else {
        setStatus({Step::Failed, {}, 0, 0, "Windows could not start the installer."});
    }
}

// The installer of the version that runs now has done its work. A part file is a download that was
// cut off; one that is still being written cannot be deleted.
void Updater::removeOldDownloads() const {
    for (const juce::File& file : setup_.folder.findChildFiles(juce::File::findFiles, false, juce::String(kInstallerName) + "*")) {
        const juce::String version = file.getFileNameWithoutExtension().fromFirstOccurrenceOf(kInstallerName, false, false);
        if (file.hasFileExtension("part") || (numbersOf(version) && !isNewer(version, setup_.version)))
            file.deleteFile();
    }
}

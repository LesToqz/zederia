// In-app updates without a server of our own. Once a day, and whenever the person clicks the icon in
// the top bar (ui/Shell.h), a background thread asks GitHub for the newest release of Zederia. While
// that is newer than the running version, the icon offers it: from its popup the installer is
// downloaded into %LOCALAPPDATA%\Zederia\updates, checked against the size and SHA-256 GitHub gives
// for it, and started once the person says so.
//
// One Updater per process, shared by every instance in it, with one thread. Tests and tools make the
// processor themselves and get none (ZederiaProcessor's constructor), so they never use the network;
// the updater's own tests give it canned answers in place of the network and Windows.
#pragma once

#include <juce_events/juce_events.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

class Updater final : private juce::AsyncUpdater {
public:
    // --- What GitHub says ---------------------------------------------------------------------------
    struct Installer {
        juce::String version;  // "1.1.2"
        juce::String fileName; // "ZederiaSetup-1.1.2.exe"
        juce::String url;      // this repository's release download, over HTTPS
        juce::int64 size = 0;  // bytes
        juce::String sha256;   // 64 hexadecimal digits, lower case
    };
    struct Answer {
        bool reached = false;               // there was an answer at all
        bool understood = false;            // it describes a release; false for errors and broken JSON
        std::optional<Installer> installer; // set when that release is newer and can be downloaded and checked
    };
    // Reads the answer of GitHub's "latest release" address for someone who runs version `running`.
    static Answer readAnswer(const std::string& json, const juce::String& running);
    // Compares number by number: 1.10.0 is newer than 1.9.2. False for anything but numbers and dots.
    static bool isNewer(const juce::String& version, const juce::String& running);
    // The file has the size and the SHA-256 of the release. Never true without both.
    static bool isIntact(const juce::File& file, const Installer& installer);
    static juce::URL releaseNotes();

    // --- What the updater needs from outside ----------------------------------------------------------
    using Stop = std::atomic<bool>;
    using Sink = std::function<bool(const void* data, int bytes)>; // false ends the transfer
    struct Reply {
        int status = 0;        // the HTTP status; 0 when the server was not reached
        juce::String location; // where a redirect leads
    };
    class Network {
    public:
        virtual ~Network() = default;
        // One request (blocking), redirects not followed; the body of a 200 reply goes to `sink`.
        virtual Reply get(const juce::String& url, const Stop& stop, const Sink& sink) = 0;
        // From another thread, after `stop` was set: a request under way returns at once.
        virtual void cancel() = 0;
    };
    // How the installer ended: with its work done or closed before that (also by "No" at Windows'
    // administrator prompt, which it asks for itself); or it could not be started.
    enum class Launch { Done, Closed, Failed };
    struct Setup {
        std::unique_ptr<Network> network;
        // Starts the installer, calls `opened`, and returns when the installer has ended or `stop` is set.
        std::function<Launch(const juce::File& installer, void* window, const Stop& stop, const std::function<void()>& opened)> launch;
        std::function<juce::int64()> now; // milliseconds since 1970
        juce::File folder;                // the downloads
        juce::String version;             // the running version
    };
    explicit Updater(Setup setup);
    ~Updater() override; // stops the thread and what it is doing
    // This process's updater, made for the first instance and gone with the last.
    static std::shared_ptr<Updater> shared();

    // --- For the interface (message thread) -------------------------------------------------------------
    enum class Step {
        Offer,       // nothing under way
        Checking,    // checkNow(): GitHub is being asked
        UpToDate,    // checkNow() found nothing newer
        CheckFailed, // checkNow() got no answer: `problem` says why
        Downloading, // `done` of `size` bytes are here; while `size` is 0, GitHub is being asked
        Ready,       // downloaded and checked: startInstaller() may run it. `problem` when it was closed too early
        Starting,    // checked once more
        Started,     // the installer is open
        Installed,   // it has done its work: the next session runs the new version
        Failed       // `problem` says why
    };
    struct Status {
        Step step = Step::Offer;
        juce::String version; // the one being installed
        juce::int64 done = 0, size = 0;
        juce::String problem;
        bool operator==(const Status&) const = default;
    };
    void checkIfDue();            // looks for a newer release, when that is on and a day has passed; says nothing
    void checkNow();              // looks for one because the person asks, whatever the preference; says how it went
    juce::String offered() const; // the newer version to offer, or nothing
    Status status() const;
    void download();              // always the newest release, also when a newer one came out meanwhile
    void cancelDownload();
    void startInstaller(void* window); // the native window the person clicked in: the installer opens in front of it

    void finish(); // tests: waits for the thread to be done and takes over what it found

private:
    struct Job {
        std::shared_ptr<Stop> stop;
        std::function<void(const Stop&)> run;
    };
    std::shared_ptr<Stop> post(std::function<void(const Stop&)> run);
    void setStatus(Status status);
    // On the thread.
    void work();
    void runCheck(const Stop& stop);
    void runCheckNow(const Stop& stop);
    void runDownload(const Stop& stop);
    void runInstaller(void* window, const Stop& stop);
    Answer askGitHub(const Stop& stop);
    bool fetch(const Installer& installer, const juce::File& file, const Stop& stop);
    void removeOldDownloads() const;
    void handleAsyncUpdate() override; // message thread: what a check found goes into the preferences

    const Setup setup_;
    std::shared_ptr<Stop> downloadStop_; // message thread
    mutable std::mutex mutex_;           // everything below
    std::condition_variable wake_, idle_;
    std::deque<Job> jobs_;
    std::shared_ptr<Stop> running_; // the job the thread is on
    bool quit_ = false;
    Status status_;
    Installer ready_;                   // what `Ready` is about
    std::optional<juce::String> found_; // a check's result: a version, or empty for "nothing newer"
    std::thread thread_;                // made with the first job

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(Updater)
};

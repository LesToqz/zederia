#include "zederia/content/PresetIndex.h"

#include "zederia/patch/PatchIO.h"
#include "zederia/render/OfflineRenderer.h"
#include "zederia/rt/AudioThreadGuard.h"
#include "zederia/util/Math.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <functional>
#include <nlohmann/json.hpp>
#include <mutex>
#include <span>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace zed {
namespace {

namespace fs = std::filesystem;

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool contains(std::string_view haystack, std::string_view needleLower) {
    return lower(haystack).find(needleLower) != std::string::npos;
}

bool anyEquals(const std::vector<std::string>& values, std::string_view wantLower) {
    for (const auto& v : values)
        if (lower(v) == wantLower)
            return true;
    return false;
}

std::int64_t secondsSince1970(fs::file_time_type t) {
    const auto system = std::chrono::clock_cast<std::chrono::system_clock>(t);
    return std::chrono::duration_cast<std::chrono::seconds>(system.time_since_epoch()).count();
}

std::int64_t timeOf(const fs::path& file) {
    std::error_code ec;
    const auto t = fs::last_write_time(file, ec);
    if (ec)
        return 0;
    return secondsSince1970(t);
}

// Splits on spaces, keeping "quoted phrases" and field:"quoted values" together.
std::vector<std::string> tokens(std::string_view text) {
    std::vector<std::string> out;
    std::string current;
    bool quoted = false;
    for (const char c : text) {
        if (c == '"') {
            quoted = !quoted;
            continue;
        }
        if (!quoted && std::isspace(static_cast<unsigned char>(c))) {
            if (!current.empty())
                out.push_back(std::move(current));
            current.clear();
            continue;
        }
        current += c;
    }
    if (!current.empty())
        out.push_back(std::move(current));
    return out;
}

const std::string& field(const PresetInfo& p, PresetSort key) {
    switch (key) {
    case PresetSort::Type: return p.meta.type;
    case PresetSort::Author: return p.meta.author;
    case PresetSort::Pack: return p.meta.pack;
    default: return p.meta.name;
    }
}

int compare(const PresetInfo& a, const PresetInfo& b, PresetSort key) {
    switch (key) {
    case PresetSort::Rating: return (a.meta.rating > b.meta.rating) - (a.meta.rating < b.meta.rating);
    case PresetSort::Modified: return (a.fileTime > b.fileTime) - (a.fileTime < b.fileTime);
    case PresetSort::Origin: return static_cast<int>(a.factory) - static_cast<int>(b.factory);
    default: {
        const std::string x = lower(field(a, key)), y = lower(field(b, key));
        return x < y ? -1 : x > y ? 1 : 0;
    }
    }
}

// --- The scan cache -----------------------------------------------------------------------------
//
// Reading a preset means parsing its JSON and decoding the tables it carries, several milliseconds
// a file, and the library, the command palette, the preset arrows and the agent tools all scan the
// same folders. So each file is read once per process and again only when its size or write time
// changes, new and changed files are read on several threads at once, and the sound hash (a full
// load and save of the patch) is worked out only when something asks for it.

struct FileStamp {
    std::uintmax_t size = 0;
    std::int64_t written = 0; // the last write time in the file clock's ticks
    bool operator==(const FileStamp&) const = default;
};

struct CacheEntry {
    FileStamp stamp;
    std::int64_t readAt = 0; // when the file was read, in the file clock's ticks
    bool bytesKnown = false;
    std::uint64_t bytesHash = 0; // of the file's bytes
    bool parsed = false;         // ok, error and meta are known
    bool ok = false;
    std::string error;
    PatchMeta meta;
    bool soundKnown = false;
    std::uint64_t sound = 0;
};

struct ScanCache {
    rt::Mutex entriesLock; // guards entries and the index file's state
    rt::Mutex scanLock;    // one scan at a time
    std::atomic<int> waiting{0}; // scans someone waits for: a background scan gives way to them
    std::unordered_map<std::string, CacheEntry> entries; // by path
    std::string indexFile;    // where the entries are kept between sessions ("": nowhere)
    bool indexRead = false;   // the file was read into the entries
    bool changed = false;     // entries were read or dropped since the file was written
};

ScanCache& scanCache() {
    static ScanCache cache;
    return cache;
}

// Runs work(0) .. work(count - 1) on up to eight threads, this one included; a background scan
// takes half the cores, leaving the rest to the interface and the audio, and returns as soon as
// `stopping` says so. Each index runs once at most; one that throws is left as it was (no
// exception may leave a thread, nor reach a host).
void parallelFor(std::size_t count, const std::function<void(std::size_t)>& work, bool background = false,
                 const std::function<bool()>& stopping = {}) {
    if (count == 0)
        return;
    const std::size_t hardware = std::max(1u, std::thread::hardware_concurrency());
    const std::size_t share = background ? std::max<std::size_t>(1, hardware / 2) : hardware;
    const std::size_t threads = std::min({count, share, std::size_t{8}});
    std::atomic<std::size_t> next{0};
    const auto run = [&] {
        for (std::size_t i = next.fetch_add(1); i < count; i = next.fetch_add(1)) {
            if (stopping && stopping())
                return;
            try {
                work(i);
            } catch (...) {
            }
        }
    };
    std::vector<std::thread> helpers;
    for (std::size_t t = 1; t < threads; ++t) {
        try {
            helpers.emplace_back(run);
        } catch (...) {
            break; // no more threads to be had: the ones running share the work
        }
    }
    run();
    for (auto& h : helpers)
        h.join();
}

std::int64_t fileClockNow() { return static_cast<std::int64_t>(fs::file_time_type::clock::now().time_since_epoch().count()); }

// What a scan read can be used again while the file's size and write time stay the same, unless
// the file was written shortly before it was read: a second write within the same tick of the
// file clock would leave both unchanged, so such a file is read again next time.
bool trusted(const CacheEntry& e, const FileStamp& now) {
    using Ticks = fs::file_time_type::duration;
    const auto margin = std::chrono::duration_cast<Ticks>(std::chrono::seconds(2)).count();
    return e.stamp == now && now.written < e.readAt - static_cast<std::int64_t>(margin);
}

bool readBytes(const std::string& path, std::vector<std::uint8_t>& bytes, CacheEntry& e) {
    std::string error;
    e.readAt = fileClockNow();
    if (readFile(path, bytes, error)) {
        e.bytesKnown = true;
        e.bytesHash = fnv1a(bytes.data(), bytes.size());
        return true;
    }
    e.bytesKnown = false;
    e.parsed = true;
    e.ok = false;
    e.error = error;
    return false;
}

void parseInto(const std::vector<std::uint8_t>& bytes, CacheEntry& e) {
    const LoadResult loaded = loadPatch(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    e.parsed = true;
    e.ok = loaded.ok();
    if (e.ok) {
        e.error.clear();
        e.meta = loaded.patch.meta;
    } else {
        e.error = loaded.issues.empty() ? "not a patch" : loaded.issues.front().message;
        e.meta = PatchMeta{};
    }
}

bool sameBytes(const CacheEntry& a, const CacheEntry& b) {
    return a.bytesKnown && b.bytesKnown && a.stamp.size == b.stamp.size && a.bytesHash == b.bytesHash;
}

// Reads one file into `e`: the hash of its bytes, then its metadata (the whole patch is checked, as
// a load would) unless the file is byte for byte `twin`, the factory preset it is a copy of.
void readEntry(const std::string& path, const CacheEntry* twin, CacheEntry& e) {
    std::vector<std::uint8_t> bytes;
    if (!readBytes(path, bytes, e))
        return;
    if (twin != nullptr && sameBytes(*twin, e))
        return;
    parseInto(bytes, e);
}

// The sound hash of a file, or false when it cannot be loaded.
bool soundOfFile(const std::string& path, std::uint64_t& out) {
    std::vector<std::uint8_t> bytes;
    std::string error;
    if (!readFile(path, bytes, error))
        return false;
    const LoadResult loaded = loadPatch(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    if (!loaded.ok())
        return false;
    out = soundHash(loaded.patch);
    return true;
}

bool stampOf(const std::string& path, FileStamp& out) {
    std::error_code sizeEc, timeEc;
    const fs::path file(path);
    const auto size = fs::file_size(file, sizeEc);
    const auto written = fs::last_write_time(file, timeEc);
    if (sizeEc || timeEc)
        return false;
    out = {size, static_cast<std::int64_t>(written.time_since_epoch().count())};
    return true;
}

struct Found {
    fs::path file;
    std::string path;
    FileStamp stamp;
    std::int64_t fileTime = 0;
    std::string folder; // relative to Presets, with '/'
    std::string place;  // folder and file name in lower case: where a copy of a factory preset sits
};

// Every *.zpreset under <root>/Presets, sorted, with what the directory listing says of each.
std::vector<Found> listPresets(const std::string& root, fs::path& base) {
    std::vector<Found> files;
    if (root.empty())
        return files;
    // One spelling of each path whatever the folder's was ("C:\ProgramData\Zederia/Factory"): the
    // paths listed match the ones the interface makes, and every caller shares the cache's entries.
    base = (fs::path(root) / "Presets").lexically_normal();
    std::error_code ec;
    if (!fs::is_directory(base, ec))
        return files;
    for (auto it = fs::recursive_directory_iterator(base, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        std::error_code fileEc;
        if (!it->is_regular_file(fileEc) || lower(it->path().extension().string()) != ".zpreset")
            continue;
        Found f;
        f.file = it->path();
        std::error_code sizeEc, timeEc;
        const auto size = it->file_size(sizeEc);
        const auto written = it->last_write_time(timeEc);
        f.stamp.size = sizeEc ? 0 : size;
        f.stamp.written = timeEc ? 0 : static_cast<std::int64_t>(written.time_since_epoch().count());
        f.fileTime = timeEc ? 0 : secondsSince1970(written);
        files.push_back(std::move(f));
    }
    std::sort(files.begin(), files.end(), [](const Found& a, const Found& b) { return a.file < b.file; });
    for (auto& f : files) {
        f.path = f.file.string();
        // Lexical: the files were found under `base`, so nothing needs looking up on the disk.
        const fs::path rel = f.file.parent_path().lexically_relative(base);
        f.folder = rel.empty() || rel == "." ? std::string() : rel.generic_string();
        f.place = lower(f.folder + "/" + f.file.filename().string());
    }
    return files;
}

// --- The index kept between sessions -------------------------------------------------------------
//
// What the scans read, in a JSON file: the next session reads it and then only the presets whose
// size or write time changed. Every entry is still checked against its file before it is used.

constexpr std::string_view kIndexFormat = "zederia.preset-index";
constexpr int kIndexVersion = 1;

nlohmann::json metaToJson(const PatchMeta& m) {
    return {{"name", m.name},       {"author", m.author},     {"pack", m.pack},     {"type", m.type},         {"notes", m.notes},
            {"created", m.created}, {"modified", m.modified}, {"tags", m.tags},     {"genres", m.genres},     {"rating", m.rating},
            {"favourite", m.favourite}};
}

PatchMeta metaFromJson(const nlohmann::json& j) {
    PatchMeta m;
    m.name = j.at("name").get<std::string>();
    m.author = j.at("author").get<std::string>();
    m.pack = j.at("pack").get<std::string>();
    m.type = j.at("type").get<std::string>();
    m.notes = j.at("notes").get<std::string>();
    m.created = j.at("created").get<std::string>();
    m.modified = j.at("modified").get<std::string>();
    m.tags = j.at("tags").get<std::vector<std::string>>();
    m.genres = j.at("genres").get<std::vector<std::string>>();
    m.rating = std::clamp(j.at("rating").get<int>(), 0, 5);
    m.favourite = j.at("favourite").get<bool>();
    return m;
}

// Reads the index file into the cache, once per file named. Entries this process read itself win.
void readIndex(ScanCache& cache) {
    std::string file;
    {
        const std::lock_guard<rt::Mutex> lock(cache.entriesLock);
        if (cache.indexRead || cache.indexFile.empty())
            return;
        cache.indexRead = true;
        file = cache.indexFile;
    }
    std::vector<std::uint8_t> bytes;
    std::string error;
    if (!readFile(file, bytes, error))
        return;
    std::unordered_map<std::string, CacheEntry> read;
    try {
        const auto doc = nlohmann::json::parse(bytes.begin(), bytes.end());
        if (!doc.is_object() || doc.value("format", std::string()) != kIndexFormat || doc.value("version", 0) != kIndexVersion)
            return;
        for (const auto& [path, j] : doc.at("files").items()) {
            CacheEntry e;
            e.stamp.size = j.at("size").get<std::uintmax_t>();
            e.stamp.written = j.at("written").get<std::int64_t>();
            e.readAt = j.at("read").get<std::int64_t>();
            if (const auto it = j.find("bytes"); it != j.end()) {
                e.bytesKnown = true;
                e.bytesHash = it->get<std::uint64_t>();
            }
            if (const auto it = j.find("ok"); it != j.end()) {
                e.parsed = true;
                e.ok = it->get<bool>();
                if (e.ok)
                    e.meta = metaFromJson(j.at("meta"));
                else
                    e.error = j.value("error", std::string("not a patch"));
            }
            if (const auto it = j.find("sound"); it != j.end()) {
                e.soundKnown = true;
                e.sound = it->get<std::uint64_t>();
            }
            read.emplace(path, std::move(e));
        }
    } catch (const std::exception&) {
        return; // damaged: everything is read from the presets again
    }
    const std::lock_guard<rt::Mutex> lock(cache.entriesLock);
    for (auto& [path, e] : read)
        cache.entries.try_emplace(path, std::move(e));
}

// Whether `path` is inside the folder `base` (both as a scan spells them).
bool isUnder(const std::string& path, const fs::path& base) {
    const std::string prefix = base.string();
    return !prefix.empty() && path.size() > prefix.size() + 1 && path.compare(0, prefix.size(), prefix) == 0 &&
           (path[prefix.size()] == '\\' || path[prefix.size()] == '/');
}

// Writes the entries under the folders just scanned, when something changed. Written beside the
// file and moved over it, so no reader ever sees half of it. Failing to write costs only speed.
void writeIndex(ScanCache& cache, const fs::path& factoryBase, const fs::path& userBase) {
    std::string file, text;
    {
        const std::lock_guard<rt::Mutex> lock(cache.entriesLock);
        if (cache.indexFile.empty() || !cache.changed)
            return;
        cache.changed = false;
        file = cache.indexFile;
        nlohmann::json files = nlohmann::json::object();
        for (const auto& [path, e] : cache.entries) {
            if ((!e.bytesKnown && !e.parsed) || !(isUnder(path, factoryBase) || isUnder(path, userBase)))
                continue;
            nlohmann::json j = {{"size", e.stamp.size}, {"written", e.stamp.written}, {"read", e.readAt}};
            if (e.bytesKnown)
                j["bytes"] = e.bytesHash;
            if (e.parsed) {
                j["ok"] = e.ok;
                if (e.ok)
                    j["meta"] = metaToJson(e.meta);
                else
                    j["error"] = e.error;
            }
            if (e.soundKnown)
                j["sound"] = e.sound;
            files[path] = std::move(j);
        }
        const nlohmann::json doc = {{"format", kIndexFormat}, {"version", kIndexVersion}, {"files", std::move(files)}};
        text = doc.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    }
    const fs::path target(file);
    std::error_code ec;
    fs::create_directories(target.parent_path(), ec);
    const fs::path temp = target.parent_path() / (target.filename().string() + "." +
                                                  std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".tmp");
    std::string error;
    if (!writeFile(temp.string(), std::span(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()), error))
        return;
    fs::rename(temp, target, ec);
    if (ec)
        fs::remove(temp, ec);
}

// `stop` is given for a background scan (the warm-up while the interface opens). It stops when told
// to, and also as soon as another scan waits for it: that one, which someone is waiting for, reads
// the rest on every core, starting from what was read so far.
std::vector<PresetInfo> scanImpl(const std::string& factoryDir, const std::string& userDir, std::vector<std::string>* problems,
                                 const std::atomic<bool>* stop) {
    ScanCache& cache = scanCache();
    const bool background = stop != nullptr;
    if (!background)
        cache.waiting.fetch_add(1);
    const std::lock_guard<rt::Mutex> oneScan(cache.scanLock);
    if (!background)
        cache.waiting.fetch_sub(1);
    const std::function<bool()> stopping = [&] {
        return background && (stop->load(std::memory_order_relaxed) || cache.waiting.load(std::memory_order_relaxed) > 0);
    };
    readIndex(cache); // the first scan of a session starts from what the last one kept
    fs::path factoryBase, userBase;
    const std::vector<Found> factoryFiles = listPresets(factoryDir, factoryBase);
    const std::vector<Found> userFiles = listPresets(userDir, userBase);

    // What the cache knows of each file, copied out so the reading below runs without the lock. A
    // file whose size or write time changed (or that was written just before it was read) starts
    // again.
    const auto known = [&](const std::vector<Found>& files) {
        std::vector<CacheEntry> entries(files.size());
        const std::lock_guard<rt::Mutex> lock(cache.entriesLock);
        for (std::size_t i = 0; i < files.size(); ++i) {
            const auto it = cache.entries.find(files[i].path);
            if (it != cache.entries.end() && trusted(it->second, files[i].stamp))
                entries[i] = it->second;
            else
                entries[i].stamp = files[i].stamp;
        }
        return entries;
    };
    std::vector<CacheEntry> factory = known(factoryFiles), user = known(userFiles);

    // The factory presets first: their bytes tell the installer's copies apart below.
    std::vector<std::size_t> work;
    for (std::size_t i = 0; i < factory.size(); ++i)
        if (!factory[i].parsed || (factory[i].ok && !factory[i].bytesKnown))
            work.push_back(i);
    parallelFor(work.size(), [&](std::size_t w) { readEntry(factoryFiles[work[w]].path, nullptr, factory[work[w]]); }, background, stopping);
    bool changed = !work.empty();

    // The installer also copies the factory presets into the user's Presets folder, into the same
    // folders, so they can be seen in Explorer. Such a copy is the factory preset, listed once: a
    // user file in the same place as a factory preset with the same sound is left out. One whose
    // sound was changed is the user's. An unchanged copy has the factory file's bytes, so it is not
    // parsed at all; only a copy that was changed is compared by sound.
    std::unordered_map<std::string, std::size_t> factoryAt;
    for (std::size_t i = 0; i < factory.size(); ++i)
        if (factory[i].parsed && factory[i].ok)
            factoryAt.emplace(factoryFiles[i].place, i);
    const auto twinIndex = [&](std::size_t u) -> std::ptrdiff_t {
        const auto it = factoryAt.find(userFiles[u].place);
        return it == factoryAt.end() ? -1 : static_cast<std::ptrdiff_t>(it->second);
    };
    const auto twinOf = [&](std::size_t u) -> CacheEntry* {
        const std::ptrdiff_t t = twinIndex(u);
        return t < 0 ? nullptr : &factory[static_cast<std::size_t>(t)];
    };
    work.clear();
    for (std::size_t i = 0; i < user.size(); ++i) {
        const CacheEntry* twin = twinOf(i);
        const bool settled = (twin != nullptr && sameBytes(user[i], *twin)) || (user[i].parsed && (user[i].bytesKnown || !user[i].ok));
        if (!settled)
            work.push_back(i);
    }
    parallelFor(work.size(), [&](std::size_t w) { readEntry(userFiles[work[w]].path, twinOf(work[w]), user[work[w]]); }, background, stopping);

    // Copies that were changed: compared with their factory preset by sound.
    std::vector<CacheEntry*> needSound;
    std::vector<std::string> soundPaths;
    for (std::size_t i = 0; i < user.size(); ++i) {
        const std::ptrdiff_t t = twinIndex(i);
        if (t < 0 || sameBytes(user[i], factory[static_cast<std::size_t>(t)]) || !user[i].parsed || !user[i].ok)
            continue;
        const std::pair<CacheEntry*, const std::string*> pair[] = {{&user[i], &userFiles[i].path},
                                                                   {&factory[static_cast<std::size_t>(t)], &factoryFiles[static_cast<std::size_t>(t)].path}};
        for (const auto& [entry, path] : pair)
            if (!entry->soundKnown && std::find(needSound.begin(), needSound.end(), entry) == needSound.end()) {
                needSound.push_back(entry);
                soundPaths.push_back(*path);
            }
    }
    parallelFor(needSound.size(), [&](std::size_t w) {
        std::uint64_t sound = 0;
        if (soundOfFile(soundPaths[w], sound)) {
            needSound[w]->sound = sound;
            needSound[w]->soundKnown = true;
        }
    }, background, stopping);
    changed = changed || !work.empty() || !needSound.empty();

    // Keep what was read, and forget files that are gone from the folders scanned.
    {
        const std::lock_guard<rt::Mutex> lock(cache.entriesLock);
        std::unordered_set<std::string> seen;
        for (std::size_t i = 0; i < factory.size(); ++i) {
            const auto [it, added] = cache.entries.insert_or_assign(factoryFiles[i].path, factory[i]);
            changed = changed || added;
            seen.insert(factoryFiles[i].path);
        }
        for (std::size_t i = 0; i < user.size(); ++i)
            if (seen.insert(userFiles[i].path).second) { // the same folder as the factory's: its entry stands
                const auto [it, added] = cache.entries.insert_or_assign(userFiles[i].path, user[i]);
                changed = changed || added;
            }
        for (auto it = cache.entries.begin(); it != cache.entries.end();) {
            if (seen.count(it->first) == 0 && (isUnder(it->first, factoryBase) || isUnder(it->first, userBase))) {
                it = cache.entries.erase(it);
                changed = true;
            } else {
                ++it;
            }
        }
        cache.changed = cache.changed || changed;
    }
    writeIndex(cache, factoryBase, userBase);
    if (stopping())
        return {};

    std::vector<PresetInfo> out;
    const auto add = [&](const Found& f, const CacheEntry& e, bool isFactory) {
        if (!e.parsed || !e.ok) {
            if (problems != nullptr)
                problems->push_back(f.path + ": " + (e.parsed ? e.error : std::string("could not be read")));
            return;
        }
        PresetInfo info;
        info.path = f.path;
        info.factory = isFactory;
        info.meta = e.meta;
        info.fileTime = f.fileTime;
        info.folder = f.folder;
        out.push_back(std::move(info));
    };
    for (std::size_t i = 0; i < factory.size(); ++i)
        add(factoryFiles[i], factory[i], true);
    for (std::size_t i = 0; i < user.size(); ++i) {
        if (const CacheEntry* twin = twinOf(i)) {
            if (sameBytes(user[i], *twin))
                continue; // the installer's copy
            if (user[i].parsed && user[i].ok && user[i].soundKnown && twin->soundKnown && user[i].sound == twin->sound)
                continue; // a copy whose text was changed but not its sound
        }
        add(userFiles[i], user[i], false);
    }
    return out;
}

} // namespace

std::uint64_t soundHash(const Patch& patch) {
    Patch sound = patch;
    sound.meta = PatchMeta{};
    const std::string text = savePatch(sound);
    return fnv1a(text.data(), text.size());
}

bool readPresetInfo(const std::string& path, PresetInfo& out, std::string& error) {
    std::vector<std::uint8_t> bytes;
    if (!readFile(path, bytes, error))
        return false;
    const LoadResult loaded = loadPatch(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    if (!loaded.ok()) {
        error = loaded.issues.empty() ? "not a patch" : loaded.issues.front().message;
        return false;
    }
    out.path = path;
    out.meta = loaded.patch.meta;
    out.fileTime = timeOf(fs::path(path));
    return true;
}

std::vector<std::uint64_t> presetSoundHashes(const std::vector<PresetInfo>& presets) {
    std::vector<std::uint64_t> out(presets.size(), 0);
    std::vector<FileStamp> stamps(presets.size());
    std::vector<char> stamped(presets.size(), 0), loaded(presets.size(), 0);
    for (std::size_t i = 0; i < presets.size(); ++i)
        stamped[i] = stampOf(presets[i].path, stamps[i]) ? 1 : 0;
    std::vector<std::size_t> work;
    ScanCache& cache = scanCache();
    {
        const std::lock_guard<rt::Mutex> lock(cache.entriesLock);
        for (std::size_t i = 0; i < presets.size(); ++i) {
            const auto it = cache.entries.find(presets[i].path);
            if (stamped[i] && it != cache.entries.end() && it->second.soundKnown && trusted(it->second, stamps[i]))
                out[i] = it->second.sound;
            else
                work.push_back(i);
        }
    }
    parallelFor(work.size(), [&](std::size_t w) { loaded[work[w]] = soundOfFile(presets[work[w]].path, out[work[w]]) ? 1 : 0; });
    const std::lock_guard<rt::Mutex> lock(cache.entriesLock);
    for (const std::size_t i : work) {
        if (!loaded[i]) { // unreadable now: a hash of its own, so it is nobody's duplicate
            const std::string salted = "unreadable:" + presets[i].path;
            out[i] = fnv1a(salted.data(), salted.size());
            continue;
        }
        const auto it = cache.entries.find(presets[i].path);
        if (stamped[i] && it != cache.entries.end() && it->second.stamp == stamps[i]) {
            it->second.sound = out[i];
            it->second.soundKnown = true;
        }
    }
    return out;
}

std::uint64_t presetSoundHash(const PresetInfo& preset) { return presetSoundHashes({preset}).front(); }

std::vector<PresetInfo> scanPresets(const std::string& factoryDir, const std::string& userDir, std::vector<std::string>* problems) {
    return scanImpl(factoryDir, userDir, problems, nullptr);
}

void warmPresetIndex(const std::string& factoryDir, const std::string& userDir, const std::atomic<bool>& stop) {
    (void)scanImpl(factoryDir, userDir, nullptr, &stop);
}

void setPresetIndexFile(const std::string& path) {
    ScanCache& cache = scanCache();
    const std::lock_guard<rt::Mutex> lock(cache.entriesLock);
    if (path == cache.indexFile)
        return;
    // Another file is another account of the folders: start from it, not from what was read under
    // the last one (a host names one file for good; tests name one each).
    cache.entries.clear();
    cache.indexFile = path;
    cache.indexRead = false; // the next scan reads it
    cache.changed = true;    // and writes it
}

PresetQuery parsePresetQuery(std::string_view text) {
    PresetQuery q;
    for (const std::string& token : tokens(text)) {
        const auto colon = token.find(':');
        const std::string key = lower(colon == std::string::npos ? token : token.substr(0, colon));
        const std::string value = colon == std::string::npos ? std::string() : lower(token.substr(colon + 1));
        if (colon != std::string::npos && !value.empty()) {
            if (key == "tag" || key == "character") { q.tags.push_back(value); continue; }
            if (key == "type") { q.types.push_back(value); continue; }
            if (key == "genre") { q.genres.push_back(value); continue; }
            if (key == "pack") { q.packs.push_back(value); continue; }
            if (key == "author" || key == "by") { q.authors.push_back(value); continue; }
            if (key == "rating" || key == "stars") { q.minRating = std::clamp(std::atoi(value.c_str()), 0, 5); continue; }
        }
        if (colon == std::string::npos) {
            if (key == "fav" || key == "favourite" || key == "favourites" || key == "favorite") { q.favouritesOnly = true; continue; }
            if (key == "factory") { q.origin = 1; continue; }
            if (key == "user") { q.origin = 2; continue; }
        }
        q.words.push_back(lower(token));
    }
    return q;
}

bool presetMatches(const PresetInfo& p, const PresetQuery& q) {
    const PatchMeta& m = p.meta;
    if (q.favouritesOnly && !m.favourite) return false;
    if (m.rating < q.minRating) return false;
    if (q.origin == 1 && !p.factory) return false;
    if (q.origin == 2 && p.factory) return false;
    for (const auto& t : q.tags) if (!anyEquals(m.tags, t)) return false;
    for (const auto& g : q.genres) if (!anyEquals(m.genres, g)) return false;
    for (const auto& t : q.types) if (lower(m.type) != t) return false;
    for (const auto& pk : q.packs) if (lower(m.pack) != pk) return false;
    for (const auto& a : q.authors) if (!contains(m.author, a)) return false;
    for (const auto& w : q.words) {
        bool found = contains(m.name, w) || contains(m.author, w) || contains(m.pack, w) || contains(m.type, w) ||
                     contains(m.notes, w) || contains(p.folder, w);
        for (const auto& t : m.tags) found = found || contains(t, w);
        for (const auto& g : m.genres) found = found || contains(g, w);
        if (!found)
            return false;
    }
    return true;
}

void sortPresets(const std::vector<PresetInfo>& presets, std::vector<int>& items, PresetSort key, bool descending,
                 PresetSort secondary) {
    std::stable_sort(items.begin(), items.end(), [&](int ia, int ib) {
        const PresetInfo& a = presets[static_cast<std::size_t>(ia)];
        const PresetInfo& b = presets[static_cast<std::size_t>(ib)];
        int c = compare(a, b, key);
        if (descending)
            c = -c;
        if (c == 0)
            c = compare(a, b, secondary);
        if (c == 0)
            c = compare(a, b, PresetSort::Name);
        return c < 0;
    });
}

std::map<std::string, int> presetFacet(const std::vector<PresetInfo>& presets, const std::vector<int>& items, std::string_view facet) {
    std::map<std::string, int> counts;
    for (const int i : items) {
        const PatchMeta& m = presets[static_cast<std::size_t>(i)].meta;
        if (facet == "type") { if (!m.type.empty()) ++counts[m.type]; }
        else if (facet == "pack") { if (!m.pack.empty()) ++counts[m.pack]; }
        else if (facet == "author") { if (!m.author.empty()) ++counts[m.author]; }
        else if (facet == "tag") { for (const auto& t : m.tags) ++counts[t]; }
        else if (facet == "genre") { for (const auto& g : m.genres) ++counts[g]; }
    }
    return counts;
}

std::vector<std::vector<int>> duplicatePresets(const std::vector<PresetInfo>& presets) {
    const std::vector<std::uint64_t> sounds = presetSoundHashes(presets);
    std::unordered_map<std::uint64_t, std::vector<int>> byHash;
    for (int i = 0; i < static_cast<int>(presets.size()); ++i)
        byHash[sounds[static_cast<std::size_t>(i)]].push_back(i);
    std::vector<std::vector<int>> groups;
    for (auto& [hash, list] : byHash)
        if (list.size() > 1)
            groups.push_back(std::move(list));
    std::sort(groups.begin(), groups.end());
    return groups;
}

} // namespace zed

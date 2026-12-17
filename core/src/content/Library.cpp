#include "zederia/content/Library.h"

#include "zederia/audio/WavFile.h"
#include "zederia/render/OfflineRenderer.h"

#include <algorithm>
#include <cstdlib>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <thread>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#include <knownfolders.h>
#endif

namespace zed {
namespace {

namespace fs = std::filesystem;

// One of the few places that asks the operating system anything.
std::string environment(const char* name) {
#if defined(_MSC_VER)
    char* value = nullptr;
    std::size_t length = 0;
    if (_dupenv_s(&value, &length, name) != 0 || value == nullptr)
        return {};
    std::string out(value);
    std::free(value);
    return out;
#else
    const char* value = std::getenv(name);
    return value != nullptr ? std::string(value) : std::string();
#endif
}

// The user's home folder, exactly (a name outside this system's narrow encoding included).
fs::path homePath() {
#if defined(_MSC_VER)
    wchar_t* value = nullptr;
    std::size_t length = 0;
    fs::path out;
    if (_wdupenv_s(&value, &length, L"USERPROFILE") == 0 && value != nullptr)
        out = fs::path(std::wstring(value));
    std::free(value);
    if (!out.empty())
        return out;
#endif
    const std::string home = environment("USERPROFILE").empty() ? environment("HOME") : environment("USERPROFILE");
    return home.empty() ? fs::path() : fs::path(home);
}

// The Documents folder as the shell has it: OneDrive's while OneDrive keeps Documents. Windows
// keeps where it is in the registry; %USERPROFILE%\Documents is only where it starts out.
fs::path documentsPath() {
#if defined(_WIN32)
    PWSTR wide = nullptr;
    fs::path out;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &wide)) && wide != nullptr)
        out = fs::path(std::wstring(wide));
    CoTaskMemFree(wide);
    if (!out.empty())
        return out;
#endif
    const fs::path home = homePath();
    return home.empty() ? home : home / "Documents";
}

bool sameBytes(const fs::path& a, const fs::path& b) {
    std::error_code ec;
    const auto size = fs::file_size(a, ec);
    if (ec || size != fs::file_size(b, ec) || ec)
        return false;
    std::ifstream fa(a, std::ios::binary), fb(b, std::ios::binary);
    if (!fa || !fb)
        return false;
    std::vector<char> ba(1 << 16), bb(1 << 16);
    while (fa && fb) {
        fa.read(ba.data(), static_cast<std::streamsize>(ba.size()));
        fb.read(bb.data(), static_cast<std::streamsize>(bb.size()));
        if (fa.gcount() != fb.gcount() || !std::equal(ba.begin(), ba.begin() + fa.gcount(), bb.begin()))
            return false;
    }
    return fa.eof() && fb.eof();
}

// `inner` is `outer` or a folder somewhere inside it (both canonical).
bool within(const fs::path& inner, const fs::path& outer) {
    auto i = inner.begin();
    for (auto o = outer.begin(); o != outer.end(); ++o, ++i) {
        if (i == inner.end())
            return false;
#if defined(_WIN32)
        if (_wcsicmp(i->c_str(), o->c_str()) != 0) // Windows' names ignore case
            return false;
#else
        if (*i != *o)
            return false;
#endif
    }
    return true;
}

// A link, a junction or another reparse point: never followed into, never moved.
bool isLink(const fs::directory_entry& entry, fs::file_type type) {
    if (type != fs::file_type::directory && type != fs::file_type::regular)
        return true;
#if defined(_WIN32)
    const DWORD attributes = GetFileAttributesW(entry.path().c_str());
    return attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
    (void)entry;
    return false;
#endif
}

// Moves one file, never over another, never leaving a half: false when it stays where it was.
bool moveFile(const fs::path& from, const fs::path& to) {
#if defined(_WIN32)
    // No MOVEFILE_REPLACE_EXISTING: a file already at `to` makes the move fail. Across drives the
    // file is copied and then removed.
    return MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_COPY_ALLOWED) != 0;
#else
    std::error_code ec;
    if (fs::exists(to, ec) || ec)
        return false;
    fs::rename(from, to, ec);
    return !ec;
#endif
}

bool isDirectory(const std::string& path) {
    std::error_code ec;
    return !path.empty() && fs::is_directory(fs::path(path), ec);
}

// Keeps a reference inside its root: no absolute parts, no "..".
bool safeRelative(std::string_view relative) {
    if (relative.empty() || relative.front() == '/' || relative.front() == '\\' || relative.find(':') != std::string_view::npos)
        return false;
    std::size_t start = 0;
    while (start <= relative.size()) {
        const std::size_t end = std::min(relative.find_first_of("/\\", start), relative.size());
        if (relative.substr(start, end - start) == "..")
            return false;
        start = end + 1;
    }
    return true;
}

std::string join(const std::string& a, std::string_view b) {
    return (fs::path(a) / fs::path(std::string(b))).string();
}

} // namespace

fs::path standardUserPath() {
    const fs::path documents = documentsPath();
    return documents.empty() ? documents : documents / "Zederia";
}

fs::path earlierUserPath() {
    const fs::path home = homePath();
    return home.empty() ? home : home / "Documents" / "Zederia";
}

UserFilesMove moveUserFiles(const fs::path& from, const fs::path& to) {
    UserFilesMove report;
    std::error_code ec;
    if (from.empty() || to.empty() || !fs::is_directory(from, ec))
        return report;
    if (fs::exists(to, ec)) {
        const bool same = fs::equivalent(from, to, ec);
        if (ec || same)
            return report; // one folder by two names
    }
    const fs::path source = fs::weakly_canonical(from, ec);
    if (ec)
        return report;
    const fs::path target = fs::weakly_canonical(to, ec);
    if (ec || within(source, target) || within(target, source))
        return report; // moving a folder into itself would never end

    // What there is first, then the moves: the folder does not change under its own listing.
    std::vector<fs::path> files, folders;
    for (fs::recursive_directory_iterator it(from, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
         it.increment(ec)) {
        std::error_code typeError;
        const fs::file_type type = it->symlink_status(typeError).type();
        if (typeError || isLink(*it, type)) {
            it.disable_recursion_pending(); // neither followed nor moved
            continue;
        }
        if (type == fs::file_type::directory)
            folders.push_back(it->path());
        else
            files.push_back(it->path());
    }
    const auto keep = [&report](const fs::path& file) {
        try {
            report.kept.push_back(file.string());
        } catch (const std::exception&) { // a name this system's narrow encoding cannot write
            report.kept.push_back("?");
        }
    };
    for (const fs::path& file : files) {
        const fs::path relative = file.lexically_relative(from);
        if (relative.empty() || *relative.begin() == "..") {
            keep(file);
            continue;
        }
        const fs::path destination = to / relative;
        std::error_code e;
        fs::create_directories(destination.parent_path(), e);
        if (!fs::exists(destination, e) && !e) {
            if (moveFile(file, destination)) {
                ++report.moved;
                continue;
            }
        } else if (!e && fs::is_regular_file(destination, e)) {
            // The same bytes are in the new folder already: the old copy goes, unless the two names
            // are one file.
            const bool one = fs::equivalent(file, destination, e);
            if (!e && !one && sameBytes(file, destination) && fs::remove(file, e)) {
                ++report.duplicates;
                continue;
            }
        }
        keep(file);
    }
    // Empty folders go, the deepest first; a folder that still holds something stays.
    std::sort(folders.begin(), folders.end(), [](const fs::path& a, const fs::path& b) {
        return std::distance(a.begin(), a.end()) > std::distance(b.begin(), b.end());
    });
    for (const fs::path& folder : folders) {
        std::error_code e;
        if (fs::is_empty(folder, e) && !e)
            fs::remove(folder, e);
    }
    std::error_code e;
    if (fs::is_empty(from, e) && !e)
        fs::remove(from, e);
    return report;
}

ContentLibrary ContentLibrary::standard() {
    ContentLibrary library;
    const std::string chosen = environment("ZEDERIA_FACTORY");
    if (isDirectory(chosen)) {
        library.factory_ = chosen;
    } else {
        const std::string machine = environment("PROGRAMDATA"), local = environment("LOCALAPPDATA");
        const std::string machineWide = machine.empty() ? std::string() : join(machine, "Zederia/Factory");
        const std::string perUser = local.empty() ? std::string() : join(local, "Zederia/Factory");
        library.factory_ = isDirectory(machineWide) ? machineWide : perUser;
    }
    try {
        library.user_ = standardUserPath().string();
    } catch (const std::exception&) {
        // A Documents folder this system's narrow encoding cannot write: the home's, as before 1.1.0.
        const std::string home = environment("USERPROFILE").empty() ? environment("HOME") : environment("USERPROFILE");
        if (!home.empty())
            library.user_ = join(home, "Documents/Zederia");
    }
    return library;
}

std::string ContentLibrary::path(std::string_view reference, std::string_view kindFolder, std::string_view presetDir) const {
    if (reference.empty())
        return {};
    const auto inRoot = [&](const std::string& root, std::string_view relative) {
        if (root.empty() || !safeRelative(relative))
            return std::string();
        std::string file = join(join(root, kindFolder), relative);
        if (file.size() < 4 || file.compare(file.size() - 4, 4, ".wav") != 0)
            file += ".wav";
        return file;
    };
    if (reference.substr(0, 8) == "factory:")
        return inRoot(factory_, reference.substr(8));
    if (reference.substr(0, 5) == "user:")
        return inRoot(user_, reference.substr(5));
    const fs::path given = fs::path(std::string(reference));
    if (given.is_absolute() || presetDir.empty())
        return given.string();
    return (fs::path(std::string(presetDir)) / given).string();
}

std::string ContentLibrary::tablePath(std::string_view reference, std::string_view presetDir) const {
    return path(reference, "Wavetables", presetDir);
}
std::string ContentLibrary::texturePath(std::string_view reference, std::string_view presetDir) const {
    return path(reference, "Textures", presetDir);
}

std::shared_ptr<const TableData> ContentLibrary::loadTable(std::string_view reference, std::string& error,
                                                           std::string_view presetDir) const {
    if (reference.empty())
        return TableData::builtin();
    const std::string file = tablePath(reference, presetDir);
    if (file.empty()) {
        error = "the wavetable reference \"" + std::string(reference) + "\" cannot be resolved (no such folder is set up)";
        return nullptr;
    }
    std::vector<std::uint8_t> bytes;
    Wavetable table;
    if (!readFile(file, bytes, error) || !decodeWavetable(bytes, table, error)) {
        error = "wavetable \"" + std::string(reference) + "\": " + error;
        return nullptr;
    }
    if (table.name.empty())
        table.name = fs::path(file).stem().string();
    return TableData::build(table);
}

std::shared_ptr<const SampleData> ContentLibrary::loadTexture(std::string_view reference, std::string& error,
                                                              std::string_view presetDir) const {
    if (reference.empty())
        return SampleData::builtin();
    const std::string file = texturePath(reference, presetDir);
    if (file.empty()) {
        error = "the sample reference \"" + std::string(reference) + "\" cannot be resolved (no such folder is set up)";
        return nullptr;
    }
    std::vector<std::uint8_t> bytes;
    WavData wav;
    if (!readFile(file, bytes, error) || !decodeWav(bytes, wav, error)) {
        error = "sample \"" + std::string(reference) + "\": " + error;
        return nullptr;
    }
    if (wav.frames() < 2) {
        error = "sample \"" + std::string(reference) + "\" holds no audio";
        return nullptr;
    }
    return SampleData::fromWav(wav, fs::path(file).stem().string());
}

std::vector<std::string> ContentLibrary::list(std::string_view kindFolder) const {
    std::vector<std::string> found;
    const auto scan = [&](const std::string& root, const char* prefix) {
        if (root.empty())
            return;
        const fs::path base = fs::path(join(root, kindFolder));
        std::error_code ec;
        if (!fs::is_directory(base, ec))
            return;
        for (fs::recursive_directory_iterator it(base, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
             it.increment(ec)) {
            if (!it->is_regular_file(ec))
                continue;
            try {
                std::string extension = it->path().extension().string();
                std::transform(extension.begin(), extension.end(), extension.begin(),
                               [](unsigned char c) { return static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c); });
                if (extension != ".wav")
                    continue;
                fs::path relative = fs::relative(it->path(), base, ec);
                relative.replace_extension();
                found.push_back(prefix + relative.generic_string());
            } catch (const std::exception&) {
                // A name that cannot be written in this system's narrow encoding is skipped.
            }
        }
    };
    scan(factory_, "factory:");
    scan(user_, "user:");
    std::sort(found.begin(), found.end());
    return found;
}

std::vector<std::string> ContentLibrary::listTables() const { return list("Wavetables"); }
std::vector<std::string> ContentLibrary::listTextures() const { return list("Textures"); }

std::array<std::shared_ptr<const TableData>, kNumOscs> loadPatchTables(const Patch& patch, const ContentLibrary& library,
                                                                      std::vector<std::string>& problems, std::string_view presetDir) {
    std::array<std::shared_ptr<const TableData>, kNumOscs> tables;
    std::array<std::string, kNumOscs> errors;
    // An oscillator that holds the same table as an earlier one shares its build.
    std::array<int, kNumOscs> sameAs;
    sameAs.fill(-1);
    for (std::size_t i = 0; i < kNumOscs; ++i)
        for (std::size_t j = 0; j < i && sameAs[i] < 0; ++j)
            if (patch.tableData[i] ? (patch.tableData[j] && patch.tableData[i] == patch.tableData[j])
                                   : (!patch.tableData[j] && patch.tables[i] == patch.tables[j]))
                sameAs[i] = static_cast<int>(j);
    const std::string folder(presetDir);
    const auto build = [&](std::size_t i) {
        try {
            if (const auto& data = patch.tableData[i]) // kept in the patch
                tables[i] = TableData::build(*data.table);
            else
                tables[i] = library.loadTable(patch.tables[i], errors[i], folder);
        } catch (const std::exception& e) { // out of memory, most likely
            tables[i] = nullptr;
            errors[i] = std::string("the table could not be built (") + e.what() + ")";
        }
    };
    // The built-in table needs no work; every other one gets a thread, the last on this one.
    std::vector<std::size_t> heavy;
    for (std::size_t i = 0; i < kNumOscs; ++i) {
        if (sameAs[i] >= 0)
            continue;
        if (patch.tableData[i] || !patch.tables[i].empty())
            heavy.push_back(i);
        else
            build(i);
    }
    std::vector<std::thread> workers;
    for (std::size_t k = 0; k + 1 < heavy.size(); ++k) {
        try {
            workers.emplace_back(build, heavy[k]);
        } catch (const std::exception&) { // no thread to be had: build it here instead
            build(heavy[k]);
        }
    }
    if (!heavy.empty())
        build(heavy.back());
    for (std::thread& w : workers)
        w.join();
    for (std::size_t i = 0; i < kNumOscs; ++i) {
        if (sameAs[i] >= 0) {
            tables[i] = tables[static_cast<std::size_t>(sameAs[i])];
            errors[i] = errors[static_cast<std::size_t>(sameAs[i])];
        }
        if (tables[i] == nullptr)
            problems.push_back("osc" + std::to_string(i + 1) + ": " + errors[i] + "; the built-in table is used instead");
    }
    return tables;
}

std::vector<std::string> applyPatchAssets(Engine& engine, const Patch& patch, const ContentLibrary& library,
                                          std::string_view presetDir) {
    std::vector<std::string> problems;
    const auto tables = loadPatchTables(patch, library, problems, presetDir);
    for (int i = 0; i < kNumOscs; ++i)
        engine.setTable(i, tables[static_cast<std::size_t>(i)]); // null selects the built-in table
    std::string error;
    auto sample = library.loadTexture(patch.textureSample, error, presetDir);
    if (sample == nullptr)
        problems.push_back("texture: " + error + "; the built-in noise is used instead");
    engine.setTexture(std::move(sample));
    return problems;
}

} // namespace zed

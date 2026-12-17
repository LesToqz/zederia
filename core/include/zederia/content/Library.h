// Finds the wavetables and textures a patch refers to (plan 4.5, 5.6) and loads them into the
// form the engine plays. A reference is one of
//   ""                          the built-in table or noise
//   "factory:Basics/Saw Morph"  <factory>/Wavetables/Basics/Saw Morph.wav (Textures for samples)
//   "user:My Tables/Growl"      <user>/Wavetables/My Tables/Growl.wav
//   a file path                 absolute, or relative to the folder of the preset that names it
// Loading touches files, so nothing here is for the audio thread.
#pragma once

#include "zederia/engine/Engine.h"
#include "zederia/engine/SampleData.h"
#include "zederia/patch/Patch.h"
#include "zederia/table/TableData.h"

#include <array>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace zed {

// Where the user's files go: Zederia inside the Documents folder as Windows' shell gives it, which is
// OneDrive's Documents while OneDrive keeps that folder. It is the folder the installer copies the
// factory presets into and file dialogs open in. Elsewhere $HOME/Documents/Zederia.
std::filesystem::path standardUserPath();

// Where versions before 1.1.0 kept them: %USERPROFILE%\Documents\Zederia, another folder than
// standardUserPath() once OneDrive keeps Documents.
std::filesystem::path earlierUserPath();

// What moveUserFiles did.
struct UserFilesMove {
    int moved = 0;                 // files now in the new folder
    int duplicates = 0;            // files the new folder already held byte for byte: removed from the old one
    std::vector<std::string> kept; // files left in the old folder: another file holds their place, or they would not move
};

// Moves every file under `from` to the same place under `to`. A file never replaces one already in
// `to`: a byte-for-byte copy of that file is removed from `from`, any other file stays where it is.
// Links and junctions inside `from` are neither followed nor moved. Folders left empty in `from` are
// removed, `from` too. Nothing happens when the two are one folder (through a junction, say) or one
// is inside the other.
UserFilesMove moveUserFiles(const std::filesystem::path& from, const std::filesystem::path& to);

class ContentLibrary {
public:
    // The usual folders (plan 5.6): the environment variable ZEDERIA_FACTORY when set, otherwise
    // the machine-wide factory folder and its per-user fallback; user content in standardUserPath().
    static ContentLibrary standard();

    void setFactoryDir(std::string dir) { factory_ = std::move(dir); }
    void setUserDir(std::string dir) { user_ = std::move(dir); }
    const std::string& factoryDir() const { return factory_; }
    const std::string& userDir() const { return user_; }

    // The file a reference points to; "" for the built-in reference or one that cannot be mapped.
    std::string tablePath(std::string_view reference, std::string_view presetDir = {}) const;
    std::string texturePath(std::string_view reference, std::string_view presetDir = {}) const;

    // Null with a message when the file is missing or unreadable. The empty reference gives the
    // built-in object.
    std::shared_ptr<const TableData> loadTable(std::string_view reference, std::string& error,
                                               std::string_view presetDir = {}) const;
    std::shared_ptr<const SampleData> loadTexture(std::string_view reference, std::string& error,
                                                  std::string_view presetDir = {}) const;

    // References to everything found in the factory and user folders, sorted.
    std::vector<std::string> listTables() const;
    std::vector<std::string> listTextures() const;

private:
    std::string path(std::string_view reference, std::string_view kindFolder, std::string_view presetDir) const;
    std::vector<std::string> list(std::string_view kindFolder) const;
    std::string factory_, user_;
};

// The tables a patch plays, from the tables it embeds or the references it names. The tables that
// need building are built at the same time on separate threads (a preset with three spectral
// tables loads in about the time of one), and oscillators holding the same table share one build.
// A table that cannot be loaded is null, with one message for it in `problems`.
std::array<std::shared_ptr<const TableData>, kNumOscs> loadPatchTables(const Patch& patch, const ContentLibrary& library,
                                                                      std::vector<std::string>& problems,
                                                                      std::string_view presetDir = {});

// Loads every table and the texture sample a patch names and hands them to the engine. What
// cannot be loaded falls back to the built-in object; one message per problem is returned.
std::vector<std::string> applyPatchAssets(Engine& engine, const Patch& patch, const ContentLibrary& library,
                                          std::string_view presetDir = {});

} // namespace zed

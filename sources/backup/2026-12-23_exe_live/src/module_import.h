// module_import.h - classic tracker modules (.mod, .it) as a new project, after the importers of the Tracker CE
// (core/FileManager/fileManagerImportMod.cpp and fileManagerImportIt.cpp, MIT, see licenses/LICENSE-TRACKER-CE.txt).
// Beyond the CE: other channel counts, finetune, samples at their full rate, the speed as part of the tempo.
#pragma once

#include "model.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace ptv {

struct ModuleReport {
    std::string kind;                    // "MOD", "IT"
    int patterns = 0, samples = 0, channels = 0;
    std::vector<std::string> lost;       // parts of the sound that are missing, one sentence each
    std::vector<std::string> notes;      // effects and tempo changes that play differently
};

// By the file name: "x.mod", "x.it" and the Amiga way "mod.x"
bool is_module_name(const std::wstring &path);

// title: used when the module has no name. wav_path gives the file for the sample of a slot (0-47); it is written here.
// On failure out is unchanged.
bool import_module(const std::vector<uint8_t> &file, const std::string &title,
                   const std::function<std::wstring(int slot)> &wav_path, Project &out, ModuleReport &rep, std::string &err);

} // namespace ptv

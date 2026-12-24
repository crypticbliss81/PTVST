// project_io.h - read a Tracker project folder (/Projects/<Name>) into a Project
//
// Reads project.mt, instruments/*.mti|*.pti (name and play mode only, no sample data)
// and patterns/pattern_NN.mtp. Never writes anything.
#pragma once

#include "model.h"

#include <string>
#include <vector>

namespace ptv {

struct LoadReport {
    int patterns = 0;            // pattern files read
    int instruments = 0;         // instrument files read
    int project_version = 0;
    std::vector<std::string> problems;   // files that could not be read, one line each
};

// dir: the project folder (the one holding project.mt). On failure out is unchanged.
bool load_project_folder(const std::wstring &dir, Project &out, LoadReport &rep, std::string &err);

std::string to_utf8(const std::wstring &s);
std::wstring from_utf8(const std::string &s);

} // namespace ptv

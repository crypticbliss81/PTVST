// project_io.h - read a Tracker project folder (/Projects/<Name>) into a Project
//
// Reads project.mt, instruments/*.mti|*.pti (parameters, no sample data)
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

// Write a Tracker project to a new folder, or update a folder created by PTVST.
bool save_project_folder(const std::wstring &dir, const Project &project, std::string &err);
bool export_samples(const std::wstring &dir, const Project &project, std::string &err);
bool export_stems(const std::wstring &dir, const Project &project, std::string &err);
bool export_instruments(const std::wstring &dir, const Project &project, std::string &err);   // a .pti each
// peak: 1 = full scale, louder parts were clipped
bool export_mixdown(const std::wstring &file, const Project &project, std::string &err, float &peak, double &seconds);
bool sample_peaks(const Project &project, int slot, std::vector<float> &peaks);

// Decoded stereo PCM at the Tracker's 44.1 kHz rate. Load outside the audio callback.
bool load_sample_audio(const Project &project, int slot, std::vector<float> &stereo);

// A name the Tracker and Windows take for a project: at most 32 ASCII characters, umlauts written out.
std::string tracker_name(const std::string &utf8);

std::string to_utf8(const std::wstring &s);
std::wstring from_utf8(const std::string &s);

} // namespace ptv

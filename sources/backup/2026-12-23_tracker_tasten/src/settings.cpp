// settings.cpp - see settings.h
#include "settings.h"
#include "log.h"

#include <windows.h>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <mutex>

namespace ptv {
namespace {

std::mutex g_m;
bool g_loaded = false;
Settings g_s;
wchar_t g_path[MAX_PATH] = L"";

const wchar_t *path_locked()
{
    if (g_path[0]) return g_path;
    wchar_t dir[MAX_PATH] = L"";
    DWORD n = GetEnvironmentVariableW(L"PTVST_SETTINGS_DIR", dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        n = GetEnvironmentVariableW(L"LOCALAPPDATA", dir, MAX_PATH);
        if (n == 0 || n >= MAX_PATH - 8) return g_path;
        wcscat(dir, L"\\PTVST");
    }
    CreateDirectoryW(dir, nullptr);
    _snwprintf(g_path, MAX_PATH - 1, L"%ls\\settings.ini", dir);
    return g_path;
}

void load_locked()
{
    if (g_loaded) return;
    g_loaded = true;
    FILE *f = _wfopen(path_locked(), L"r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        bool on = atoi(eq + 1) != 0;
        if (!strcmp(line, "pad_feedback")) g_s.pad_feedback = on;
        else if (!strcmp(line, "arrow_repeat")) g_s.arrow_repeat = on;
        else if (int n = atoi(eq + 1); !strcmp(line, "display_zoom")) g_s.display_zoom = n >= 100 && n <= 200 ? n : 0;
        else if (!strcmp(line, "edit_step")) g_s.edit_step = n >= 0 && n <= 16 ? n : 1;
        else if (!strcmp(line, "font_px")) g_s.font_px = n >= 8 && n <= 48 ? n : 0;
    }
    fclose(f);
}

} // namespace

Settings settings()
{
    std::lock_guard<std::mutex> l(g_m);
    load_locked();
    return g_s;
}

void set_settings(const Settings &s)
{
    std::lock_guard<std::mutex> l(g_m);
    load_locked();
    g_s = s;
    FILE *f = _wfopen(path_locked(), L"w");
    if (!f) {
        logf("settings", "cannot write the settings file");
        return;
    }
    fprintf(f, "# PTVST preferences\npad_feedback=%d\narrow_repeat=%d\ndisplay_zoom=%d\nfont_px=%d\nedit_step=%d\n", s.pad_feedback ? 1 : 0, s.arrow_repeat ? 1 : 0, s.display_zoom, s.font_px, s.edit_step);
    fclose(f);
    logf("settings", "saved: pad_feedback=%d arrow_repeat=%d display_zoom=%d font_px=%d edit_step=%d", s.pad_feedback ? 1 : 0, s.arrow_repeat ? 1 : 0, s.display_zoom, s.font_px, s.edit_step);
}

const wchar_t *settings_path()
{
    std::lock_guard<std::mutex> l(g_m);
    return path_locked();
}

} // namespace ptv

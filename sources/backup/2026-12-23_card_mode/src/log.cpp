// log.cpp - see log.h
#include "log.h"
#include "version.h"

#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <cwchar>

namespace ptv {

static CRITICAL_SECTION g_cs;
static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;
static FILE *g_file;
static wchar_t g_path[MAX_PATH];

static BOOL CALLBACK init_cs(PINIT_ONCE, PVOID, PVOID *)
{
    InitializeCriticalSection(&g_cs);
    return TRUE;
}

// Folder of this DLL, or the folder that holds the PTVST.vst3 bundle.
static void module_dir(wchar_t *out, size_t n)
{
    HMODULE m = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCWSTR)(void *)&module_dir, &m);
    wchar_t p[MAX_PATH] = {};
    GetModuleFileNameW(m, p, MAX_PATH);
    wchar_t *s = wcsrchr(p, L'\\');
    if (s) *s = 0;
    // ...\PTVST.vst3\Contents\x86_64-win -> folder above PTVST.vst3
    size_t l = wcslen(p);
    const wchar_t *tail = L"\\Contents\\x86_64-win";
    size_t tl = wcslen(tail);
    if (l > tl && !_wcsicmp(p + l - tl, tail)) {
        p[l - tl] = 0;
        s = wcsrchr(p, L'\\');
        if (s) *s = 0;
    }
    wcsncpy(out, p, n - 1);
    out[n - 1] = 0;
}

static FILE *open_in(const wchar_t *dir)
{
    wchar_t path[MAX_PATH], old[MAX_PATH];
    swprintf(path, MAX_PATH, L"%ls\\ptvst.log", dir);
    swprintf(old, MAX_PATH, L"%ls\\ptvst.log.old", dir);
    // Probe first so a read-only folder does not lose the old log.
    wchar_t probe[MAX_PATH];
    swprintf(probe, MAX_PATH, L"%ls\\ptvst.log.probe", dir);
    FILE *t = _wfopen(probe, L"wb");
    if (!t) return nullptr;
    fclose(t);
    DeleteFileW(probe);
    MoveFileExW(path, old, MOVEFILE_REPLACE_EXISTING);
    FILE *f = _wfopen(path, L"wb");
    if (f) wcsncpy(g_path, path, MAX_PATH - 1);
    return f;
}

static void open_log()
{
    wchar_t dir[MAX_PATH];
    if (!GetEnvironmentVariableW(L"PTVST_LOG_DIR", dir, MAX_PATH))   // tests log elsewhere
        module_dir(dir, MAX_PATH);
    g_file = open_in(dir);
    if (!g_file) {
        wchar_t la[MAX_PATH] = {};
        if (GetEnvironmentVariableW(L"LOCALAPPDATA", la, MAX_PATH)) {
            swprintf(dir, MAX_PATH, L"%ls\\PTVST", la);
            CreateDirectoryW(dir, nullptr);
            g_file = open_in(dir);
        }
    }
    if (g_file) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        fprintf(g_file, "PTVST %s log, started %04d-%02d-%02d %02d:%02d:%02d, process %lu\n", PTVST_VERSION,
                st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, GetCurrentProcessId());
        fflush(g_file);
    }
}

void logf(const char *tag, const char *fmt, ...)
{
    InitOnceExecuteOnce(&g_once, init_cs, nullptr, nullptr);
    EnterCriticalSection(&g_cs);
    static bool tried;
    if (!tried) {
        tried = true;
        open_log();
    }
    if (g_file) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        fprintf(g_file, "%02d:%02d:%02d.%03d [%s] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, tag);
        va_list ap;
        va_start(ap, fmt);
        vfprintf(g_file, fmt, ap);
        va_end(ap);
        fputc('\n', g_file);
        fflush(g_file);
    }
    LeaveCriticalSection(&g_cs);
}

const wchar_t *log_path() { return g_path; }

void log_close()
{
    InitOnceExecuteOnce(&g_once, init_cs, nullptr, nullptr);
    EnterCriticalSection(&g_cs);
    if (g_file) {
        fprintf(g_file, "log closed\n");
        fclose(g_file);
        g_file = nullptr;
    }
    LeaveCriticalSection(&g_cs);
}

} // namespace ptv

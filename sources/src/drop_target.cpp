// drop_target.cpp - see drop_target.h
#include "drop_target.h"
#include "log.h"
#include "midi_import.h"

#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>
#include <algorithm>
#include <cstring>
#include <new>

namespace ptv {
namespace {

constexpr size_t kMaxMidi = 16 << 20;

CLIPFORMAT descriptor_format() { static const UINT f = RegisterClipboardFormatW(CFSTR_FILEDESCRIPTORW); return (CLIPFORMAT)f; }
CLIPFORMAT contents_format() { static const UINT f = RegisterClipboardFormatW(CFSTR_FILECONTENTS); return (CLIPFORMAT)f; }

bool get_bytes(IDataObject *data, CLIPFORMAT format, LONG index, std::vector<uint8_t> &out)
{
    out.clear();
    FORMATETC f = {format, nullptr, DVASPECT_CONTENT, index, TYMED_HGLOBAL | TYMED_ISTREAM};
    STGMEDIUM m{};
    if (data->GetData(&f, &m) != S_OK) return false;
    if (m.tymed == TYMED_HGLOBAL && m.hGlobal) {
        const size_t n = GlobalSize(m.hGlobal);
        if (const void *p = n <= kMaxMidi ? GlobalLock(m.hGlobal) : nullptr) {
            out.assign((const uint8_t *)p, (const uint8_t *)p + n);
            GlobalUnlock(m.hGlobal);
        }
    } else if (m.tymed == TYMED_ISTREAM && m.pstm) {
        LARGE_INTEGER zero{};
        m.pstm->Seek(zero, STREAM_SEEK_SET, nullptr);
        uint8_t part[4096];
        for (ULONG got = 0; out.size() <= kMaxMidi && SUCCEEDED(m.pstm->Read(part, sizeof part, &got)) && got; got = 0) out.insert(out.end(), part, part + got);
        if (out.size() > kMaxMidi) out.clear();
    }
    ReleaseStgMedium(&m);
    return !out.empty();
}

std::vector<std::wstring> dropped_paths(IDataObject *data)
{
    std::vector<std::wstring> list;
    FORMATETC f = {CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM m{};
    if (data->GetData(&f, &m) != S_OK) return list;
    const HDROP drop = (HDROP)m.hGlobal;
    for (UINT i = 0, count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0); i < count; ++i) {
        const UINT n = DragQueryFileW(drop, i, nullptr, 0);
        std::wstring path((size_t)n + 1, 0);
        path.resize(DragQueryFileW(drop, i, &path[0], n + 1));
        if (!path.empty()) list.push_back(path);
    }
    ReleaseStgMedium(&m);
    return list;
}

// Files without a path, their content comes with the drag.
std::vector<std::wstring> described_names(IDataObject *data)
{
    std::vector<std::wstring> list;
    std::vector<uint8_t> b;
    if (!get_bytes(data, descriptor_format(), -1, b) || b.size() < sizeof(UINT)) return list;
    UINT count;
    memcpy(&count, b.data(), sizeof count);
    constexpr size_t head = offsetof(FILEGROUPDESCRIPTORW, fgd);
    for (UINT i = 0; i < count && head + (i+1)*sizeof(FILEDESCRIPTORW) <= b.size(); ++i) {
        FILEDESCRIPTORW fd;
        memcpy(&fd, b.data() + head + i*sizeof fd, sizeof fd);
        fd.cFileName[MAX_PATH-1] = 0;
        list.push_back(fd.cFileName);
    }
    return list;
}

std::vector<FORMATETC> formats(IDataObject *data)
{
    std::vector<FORMATETC> list;
    IEnumFORMATETC *e = nullptr;
    if (data->EnumFormatEtc(DATADIR_GET, &e) != S_OK || !e) return list;
    FORMATETC f{};
    while (list.size() < 64 && e->Next(1, &f, nullptr) == S_OK) {
        if (f.ptd) { CoTaskMemFree(f.ptd); f.ptd = nullptr; }
        list.push_back(f);
    }
    e->Release();
    return list;
}

// Some programs give the MIDI file under a name of their own.
bool find_midi(IDataObject *data, std::vector<uint8_t> &out)
{
    for (const FORMATETC &f : formats(data))
        if (f.cfFormat >= 0xC000 && (f.tymed & (TYMED_HGLOBAL | TYMED_ISTREAM)) && get_bytes(data, f.cfFormat, f.lindex, out) && out.size() > 14 && !memcmp(out.data(), "MThd", 4)) return true;
    out.clear();
    return false;
}

void log_formats(IDataObject *data)      // what a DAW offers is only known from here
{
    std::string line;
    for (const FORMATETC &f : formats(data)) {
        char name[80] = "";
        if (f.cfFormat < 0xC000 || !GetClipboardFormatNameA(f.cfFormat, name, sizeof name)) snprintf(name, sizeof name, "#%u", (unsigned)f.cfFormat);
        line += (line.empty() ? "" : ", ") + std::string(name);
    }
    static std::string last;
    if (line != last) logf("drop", "offered: %s", line.c_str());
    last = line;
}

bool read_file(const std::wstring &path, std::vector<uint8_t> &out)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    DWORD got = 0;
    bool ok = GetFileSizeEx(h, &size) && size.QuadPart <= (LONGLONG)kMaxMidi;
    if (ok) {
        out.resize((size_t)size.QuadPart);
        ok = ReadFile(h, out.data(), (DWORD)out.size(), &got, nullptr) && got == out.size();
    }
    CloseHandle(h);
    return ok;
}

class Target final : public IDropTarget {
public:
    Target(HWND w, DropHandler *h) : hwnd_(w), handler_(h) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **out) override
    {
        if (!out) return E_POINTER;
        if (IsEqualIID(id, IID_IUnknown) || IsEqualIID(id, IID_IDropTarget)) { *out = static_cast<IDropTarget *>(this); AddRef(); return S_OK; }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&refs_); }
    ULONG STDMETHODCALLTYPE Release() override { const LONG n = InterlockedDecrement(&refs_); if (!n) delete this; return (ULONG)n; }
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject *data, DWORD, POINTL pt, DWORD *effect) override
    {
        if (!data || !effect) return E_POINTER;
        log_formats(data);
        const std::vector<std::wstring> paths = dropped_paths(data);
        const std::vector<std::wstring> names = paths.empty() ? described_names(data) : paths;
        std::vector<uint8_t> bytes;
        midi_ = std::any_of(names.begin(), names.end(), is_midi_name) || (names.empty() && find_midi(data, bytes));
        useful_ = midi_ || !paths.empty();
        return DragOver(0, pt, effect);
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL pt, DWORD *effect) override
    {
        if (!effect) return E_POINTER;
        const bool yes = useful_ && handler_->over(client(pt), midi_);
        *effect = !yes ? DROPEFFECT_NONE : *effect & DROPEFFECT_COPY ? DROPEFFECT_COPY : *effect & DROPEFFECT_LINK;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override { handler_->leave(); return S_OK; }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject *data, DWORD key, POINTL pt, DWORD *effect) override
    {
        if (!data || !effect) return E_POINTER;
        DragOver(key, pt, effect);
        handler_->leave();
        if (*effect == DROPEFFECT_NONE) return S_OK;
        std::vector<std::wstring> files;
        std::vector<MidiBytes> midi;
        const std::vector<std::wstring> paths = dropped_paths(data);
        for (const std::wstring &path : paths) {
            if (!is_midi_name(path)) { files.push_back(path); continue; }
            MidiBytes m{path.substr(path.find_last_of(L"\\/") + 1), {}};
            if (!read_file(path, m.second)) logf("drop", "cannot read a dropped file (error %lu)", GetLastError());
            midi.push_back(std::move(m));
        }
        if (paths.empty()) {
            const std::vector<std::wstring> names = described_names(data);
            for (size_t i = 0; i < names.size(); ++i) if (is_midi_name(names[i])) {
                MidiBytes m{names[i], {}};
                get_bytes(data, contents_format(), (LONG)i, m.second);
                midi.push_back(std::move(m));
            }
            if (names.empty()) { MidiBytes m{L"MIDI", {}}; if (find_midi(data, m.second)) midi.push_back(std::move(m)); }
        }
        handler_->drop(client(pt), std::move(files), std::move(midi));
        return S_OK;
    }
private:
    ~Target() = default;
    POINT client(POINTL pt) const { POINT p = {pt.x, pt.y}; ScreenToClient(hwnd_, &p); return p; }
    HWND hwnd_;
    DropHandler *handler_;
    LONG refs_ = 1;
    bool midi_ = false, useful_ = false;
};
} // namespace

bool drop_target_add(HWND hwnd, DropHandler *handler)
{
    const HRESULT init = OleInitialize(nullptr);         // counted; kept until the window goes
    Target *t = SUCCEEDED(init) ? new (std::nothrow) Target(hwnd, handler) : nullptr;
    const HRESULT r = t ? RegisterDragDrop(hwnd, t) : init;
    if (t) t->Release();
    if (SUCCEEDED(init) && r != S_OK) OleUninitialize();
    if (r != S_OK) logf("drop", "no OLE drop target (0x%08lX), files only", (unsigned long)r);
    return r == S_OK;
}

void drop_target_remove(HWND hwnd)
{
    RevokeDragDrop(hwnd);
    OleUninitialize();
}

} // namespace ptv

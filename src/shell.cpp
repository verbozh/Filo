#include "remote.h"
#include <commctrl.h>
#include <winnetwk.h>
#include <lm.h>
#include <commoncontrols.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "uuid.lib")

HWND wakeWnd = nullptr;
static void wake() { PostMessageW(wakeWnd, WM_APP_WAKE, 0, 0); }
static wstring longPath(const wstring& p) { return p.size() < 240 || p.rfind(L"\\\\", 0) == 0 ? p : L"\\\\?\\" + p; }

// ================================================================ lecture d'un dossier
// Partages d'un serveur Windows, comme dans « Réseau » : ceux dont le nom finit par $ sont cachés.
static void listShares(const wstring& server, Listing& o) {
    NET_API_STATUS r; DWORD resume = 0;
    do {
        SHARE_INFO_1* b = nullptr; DWORD n = 0, total = 0; r = NetShareEnum((LPWSTR)server.c_str(), 1, (LPBYTE*)&b, MAX_PREFERRED_LENGTH, &n, &total, &resume);
        if (r == NERR_Success || r == ERROR_MORE_DATA) for (DWORD i = 0; i < n; i++) if ((b[i].shi1_type & 0xFF) == STYPE_DISKTREE) {
            Item it; it.name = b[i].shi1_netname; it.key = foldWide(it.name); it.hid = hashStr(it.name) | 1; it.dir = true; it.hidden = !it.name.empty() && it.name.back() == L'$'; o.items.push_back(std::move(it));
        }
        if (b) NetApiBufferFree(b);
    } while (r == ERROR_MORE_DATA);
    if (r != NERR_Success && o.items.empty()) o.err = r < NERR_BASE ? r : ERROR_BAD_NETPATH;
}
void listDir(const wstring& path, Listing& o) {
    if (isRemote(path)) { remoteList(path, o); return; }
    if (isServerRoot(path)) { o.path = path; o.items.clear(); o.err = 0; listShares(path, o); return; }
    o.path = path; o.items.clear(); o.err = 0;
    auto add = [&](const wchar_t* n, size_t len, DWORD a, u64 size, u64 mt, u32 id) {
        wstring_view v(n, len); if (v == L"." || v == L"..") return;
        Item i; i.name = v; i.key = foldWide(v); i.hid = hashStr(v) | 1; i.dir = a & FILE_ATTRIBUTE_DIRECTORY; i.hidden = a & FILE_ATTRIBUTE_HIDDEN; i.system = i.hidden && a & FILE_ATTRIBUTE_SYSTEM;  // comme l'Explorateur : « système » = caché et système
        if (!i.dir) i.ext = extOf(v), i.size = size, i.sized = true;
        i.mtime = ftToUnix(mt); i.id = id; o.items.push_back(std::move(i));
    };
    Handle h(CreateFileW(longPath(path).c_str(), FILE_LIST_DIRECTORY, 7, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!h) { o.err = GetLastError(); return; }
    BY_HANDLE_FILE_INFORMATION bi; if (GetFileInformationByHandle(h.h, &bi)) o.dirId = bi.nFileIndexLow;
    if (path.size() > 1 && path[1] == L':') o.letter = (wchar_t)towupper(path[0]);
    vector<char> buf(256 * 1024); bool any = false;
    while (GetFileInformationByHandleEx(h.h, FileIdBothDirectoryInfo, buf.data(), (DWORD)buf.size())) {
        any = true;
        for (char* p = buf.data();;) {
            auto* f = (FILE_ID_BOTH_DIR_INFO*)p;
            add(f->FileName, f->FileNameLength / 2, f->FileAttributes, f->EndOfFile.QuadPart, f->LastWriteTime.QuadPart, (u32)f->FileId.QuadPart);
            if (!f->NextEntryOffset) break;
            p += f->NextEntryOffset;
        }
    }
    DWORD e = GetLastError();
    if (!any && e != ERROR_NO_MORE_FILES) {  // certains partages réseau ne gèrent pas cette requête
        WIN32_FIND_DATAW d; HANDLE s = FindFirstFileExW((longPath(path) + L"\\*").c_str(), FindExInfoBasic, &d, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (s == INVALID_HANDLE_VALUE) { o.err = GetLastError(); if (o.err == ERROR_FILE_NOT_FOUND) o.err = 0; return; }
        do add(d.cFileName, wcslen(d.cFileName), d.dwFileAttributes, (u64)d.nFileSizeHigh << 32 | d.nFileSizeLow, (u64)d.ftLastWriteTime.dwHighDateTime << 32 | d.ftLastWriteTime.dwLowDateTime, 0); while (FindNextFileW(s, &d));
        FindClose(s);
    }
}
std::shared_ptr<ListJob> listAsync(const wstring& path) {
    auto j = std::make_shared<ListJob>(); j->l.path = path;
    std::thread([j, path] { listDir(path, j->l); SetEvent(j->ev); wake(); }).detach();
    return j;
}

// ================================================================ aperçu
std::shared_ptr<Preview> previewAsync(const wstring& path, bool dir) {
    auto p = std::make_shared<Preview>(); p->path = path;
    std::thread([p, dir] {
        if (dir) {
            Listing l; listDir(p->path, l); p->items = std::move(l.items);
            std::sort(p->items.begin(), p->items.end(), [](auto& a, auto& b) { return a.dir != b.dir ? a.dir : naturalCmp(a.key.c_str(), b.key.c_str()) < 0; });
            if (p->items.size() > 500) p->items.resize(500), p->truncated = true;
        } else {
            WIN32_FILE_ATTRIBUTE_DATA a{};  // ne pas télécharger un fichier OneDrive resté en ligne
            GetFileAttributesExW(longPath(p->path).c_str(), GetFileExInfoStandard, &a);
            Handle h; if (!isRemote(p->path) && !(a.dwFileAttributes & (FILE_ATTRIBUTE_OFFLINE | 0x00400000 /*RECALL_ON_DATA_ACCESS*/))) h.h = CreateFileW(longPath(p->path).c_str(), GENERIC_READ, 7, nullptr, OPEN_EXISTING, 0, nullptr);
            string b(128 * 1024, 0); DWORD n = 0; if (isRemote(p->path)) { string r; remoteHead(p->path, b.size(), r); n = (DWORD)r.size(); memcpy(b.data(), r.data(), n); } else if (h) ReadFile(h.h, b.data(), (DWORD)b.size(), &n, nullptr);
            p->truncated = n == b.size(); b.resize(n); wstring t;
            if (n >= 2 && (u8)b[0] == 0xFF && (u8)b[1] == 0xFE) t.assign((wchar_t*)(b.data() + 2), (n - 2) / 2), p->text = true;
            else if (n && b.find('\0') == string::npos) {
                p->text = true; size_t o = n >= 3 && !memcmp(b.data(), "\xEF\xBB\xBF", 3) ? 3 : 0;
                int w = MultiByteToWideChar(CP_UTF8, p->truncated ? 0 : MB_ERR_INVALID_CHARS, b.data() + o, (int)(n - o), nullptr, 0); UINT cp = w ? CP_UTF8 : 1252;
                w = MultiByteToWideChar(cp, 0, b.data() + o, (int)(n - o), nullptr, 0); t.resize(w); MultiByteToWideChar(cp, 0, b.data() + o, (int)(n - o), t.data(), w);
            }
            for (size_t i = 0; i < t.size() && p->lines.size() < 2000;) {
                size_t e = t.find(L'\n', i); if (e == wstring::npos) e = t.size();
                wstring l; for (size_t k = i; k < e && l.size() < 400; k++) if (t[k] == L'\t') l += L"    "; else if (t[k] >= 32) l += t[k];
                p->lines.push_back(std::move(l)); i = e + 1;
            }
        }
        p->done = true; wake();
    }).detach();
    return p;
}

// ================================================================ icônes et miniatures
namespace {
struct ImgEntry { Image img; bool ready = false, failed = false; u64 used = 0; u32 epoch = 0; Pixels px; };
struct Req { wstring key, path; int px; };  // px = 0 : petite icône, -1 : icône par extension, -2 : icône propre à un disque ou un dossier, -3 : serveur, sinon miniature
struct Res { wstring key; Pixels p; };
std::mutex im; std::condition_variable icv; vector<Req> queue_; vector<Res> results;
std::unordered_map<wstring, ImgEntry> images; u64 tick = 0;

bool fromBitmap(HBITMAP hb, Pixels& o) {
    BITMAP b; if (!GetObjectW(hb, sizeof b, &b) || b.bmWidth <= 0) return false;
    o.w = b.bmWidth; o.h = abs(b.bmHeight); o.px.resize((size_t)o.w * o.h);
    BITMAPINFO bi{}; bi.bmiHeader = {sizeof(BITMAPINFOHEADER), o.w, -o.h, 1, 32, BI_RGB};
    HDC dc = GetDC(nullptr); int n = GetDIBits(dc, hb, 0, o.h, o.px.data(), &bi, DIB_RGB_COLORS); ReleaseDC(nullptr, dc); return n == o.h;
}
void fixAlpha(Pixels& p, bool premul) {
    bool any = false; for (u32 c : p.px) if (c >> 24) { any = true; break; }
    for (u32& c : p.px) {
        if (!any) { c |= 0xFF000000; continue; }
        if (premul) { u32 a = c >> 24; c = a << 24 | ((c >> 16 & 255) * a / 255) << 16 | ((c >> 8 & 255) * a / 255) << 8 | (c & 255) * a / 255; }
    }
}
bool loadIcon(const Req& r, Pixels& p) {
    SHFILEINFOW fi{}; UINT fl = SHGFI_SYSICONINDEX | (r.px == -1 ? SHGFI_USEFILEATTRIBUTES : 0);
    bool dir = r.path.empty(); ComPtr<IImageList> il; HICON ic = nullptr;
    if (r.px == -3) { SHSTOCKICONINFO si{sizeof si}; if (FAILED(SHGetStockIconInfo(SIID_SERVER, SHGSI_SYSICONINDEX, &si))) return false; fi.iIcon = si.iSysImageIndex; }
    else if (r.px == -2) {
        // lecteur réseau : icône standard, sans attendre le serveur
        if (r.path.size() == 3 && GetDriveTypeW(r.path.c_str()) == DRIVE_REMOTE) { SHSTOCKICONINFO si{sizeof si}; if (FAILED(SHGetStockIconInfo(SIID_DRIVENET, SHGSI_SYSICONINDEX, &si))) return false; fi.iIcon = si.iSysImageIndex; }
        else { PIDLIST_ABSOLUTE id = nullptr; if (FAILED(SHParseDisplayName(r.path.c_str(), nullptr, &id, 0, nullptr))) return false; bool ok = SHGetFileInfoW((LPCWSTR)id, 0, &fi, sizeof fi, SHGFI_SYSICONINDEX | SHGFI_PIDL) != 0; CoTaskMemFree(id); if (!ok) return false; }
    } else if (!SHGetFileInfoW(dir ? L"dossier" : r.path.c_str(), dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL, &fi, sizeof fi, fl)) return false;
    if (FAILED(SHGetImageList(SHIL_EXTRALARGE, IID_PPV_ARGS(&il))) || FAILED(il->GetIcon(fi.iIcon, ILD_TRANSPARENT, &ic))) return false;
    ICONINFO ii{}; bool ok = GetIconInfo(ic, &ii) && ii.hbmColor && fromBitmap(ii.hbmColor, p);
    if (ok) {
        bool any = false; for (u32 c : p.px) if (c >> 24) { any = true; break; }
        if (!any && ii.hbmMask) { Pixels m; if (fromBitmap(ii.hbmMask, m) && m.w == p.w && m.h == p.h) for (size_t i = 0; i < p.px.size(); i++) p.px[i] = m.px[i] & 0xFFFFFF ? 0 : p.px[i] | 0xFF000000; }
        else fixAlpha(p, true);
    }
    if (ii.hbmColor) DeleteObject(ii.hbmColor); if (ii.hbmMask) DeleteObject(ii.hbmMask); DestroyIcon(ic); return ok;
}
bool loadThumb(const Req& r, Pixels& p) {
    ComPtr<IShellItemImageFactory> f; HBITMAP hb = nullptr;
    if (FAILED(SHCreateItemFromParsingName(r.path.c_str(), nullptr, IID_PPV_ARGS(&f)))) return false;
    if (FAILED(f->GetImage({r.px, r.px}, SIIGBF_RESIZETOFIT | SIIGBF_BIGGERSIZEOK, &hb))) return false;
    bool ok = fromBitmap(hb, p); DeleteObject(hb); if (ok) fixAlpha(p, false); return ok;
}
void worker() {
    (void)OleInitialize(nullptr); SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (;;) {
        Req r; { std::unique_lock l(im); icv.wait(l, [] { return !queue_.empty(); }); r = std::move(queue_.back()); queue_.pop_back(); }  // le plus récent (donc visible) d'abord
        Res o; o.key = r.key; if (!(r.px > 0 ? loadThumb(r, o.p) : loadIcon(r, o.p))) o.p = {};
        { std::lock_guard l(im); results.push_back(std::move(o)); } wake();
    }
}
const Image* request(const wstring& key, const wstring& path, int px, bool* failed) {
    auto [it, fresh] = images.try_emplace(key); ImgEntry& e = it->second; e.used = tick;
    if (fresh) { { std::lock_guard l(im); queue_.push_back({key, path, px}); if (queue_.size() > 600) { images.erase(queue_.front().key); queue_.erase(queue_.begin()); } } icv.notify_one(); return nullptr; }
    if (e.ready && e.epoch != gfx.epoch) { gfx.upload(e.px, e.img); e.epoch = gfx.epoch; }
    if (failed) *failed = e.failed;
    return e.ready ? &e.img : nullptr;
}
}
void imagesInit() { for (int i = 0; i < 4; i++) std::thread(worker).detach(); }
void imagesPump() {
    vector<Res> r; { std::lock_guard l(im); r.swap(results); } tick++;
    for (auto& x : r) {
        auto it = images.find(x.key); if (it == images.end()) continue;
        auto& e = it->second; e.epoch = gfx.epoch; e.ready = gfx.upload(x.p, e.img); e.failed = !e.ready;
        if (x.p.w <= 64) e.px = std::move(x.p); // les petites icônes survivent à une perte du GPU
        else if (e.ready) e.px = {};
    }
    if (images.size() > 1500) std::erase_if(images, [](auto& i) { return i.second.ready && tick - i.second.used > 300; });
}
static std::unordered_set<wstring> placeSet;
void iconPlaces(const vector<Place>& v) { for (auto& p : v) placeSet.insert(p.path); }
const Image* iconFor(const wstring& path, const wstring& ext, bool dir) {
    if (dir) {
        if (isZip(path) && path.size() == remoteRoot(path).size()) return request(L"e|zip", L"x.zip", -1, nullptr);
        if (isRemote(path) && (path.size() == remoteRoot(path).size() || path.ends_with(L"\\~"))) return request(L"p|serveur", L"serveur", -3, nullptr);
        // comme dans l'Explorateur : les disques et dossiers personnels ont leur icône, la maison de Windows 11 représente l'accueil (« Ce PC » avant)
        if (path.empty()) { bool none = false; auto* i = request(L"p|home", L"shell:::{f874310e-b6b7-47dc-bc84-b9e6b38f5903}", -2, &none); if (!none) return i; }
        if (path.empty()) return request(L"p|pc", L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}", -2, nullptr);
        if (path.size() == 3 || placeSet.count(path)) if (auto* i = request(L"p|" + path, path, -2, nullptr)) return i;
        return request(L"|dir", L"", -1, nullptr);
    }
    if (path.size() > 3 && !isRemote(path)) if (ext == L"exe" || ext == L"lnk" || ext == L"ico" || ext == L"url") if (auto* i = request(L"i|" + path, path, 0, nullptr)) return i;
    return request(L"e|" + ext, L"x." + ext, -1, nullptr);
}
const Image* thumbFor(const wstring& path, u32 mt, int px, bool* failed) {
    if (isRemote(path)) { if (failed) *failed = true; return nullptr; }
    const Image* i = request(L"t|" + std::to_wstring(px) + L"|" + std::to_wstring(mt) + L"|" + path, path, px, failed);
    return i && i->bmp ? i : nullptr;
}

// ================================================================ emplacements
vector<Drive> listDrives(bool quick) {
    vector<Drive> v; DWORD m = GetLogicalDrives();
    for (int i = 0; i < 26; i++) if (m >> i & 1) {
        Drive d; d.path = wstring(1, (wchar_t)('A' + i)) + L":\\"; d.type = GetDriveTypeW(d.path.c_str()); wchar_t n[64] = {}; ULARGE_INTEGER a, t, f;
        if (d.type == DRIVE_REMOTE) {  // « dossier partagé (N:) », le chemin complet va dans l'infobulle
            wchar_t dev[] = {d.path[0], L':', 0}, unc[1024]; DWORD k = 1024; if (WNetGetConnectionW(dev, unc, &k) == NO_ERROR) d.full = unc;
            d.label = (d.full.empty() ? wstring(tr(L"Réseau")) : leafOf(d.full)) + L" (" + dev + L")"; if (!quick && GetDiskFreeSpaceExW(d.path.c_str(), &a, &t, &f)) d.total = t.QuadPart, d.free = a.QuadPart;
            v.push_back(d); continue;
        }
        GetVolumeInformationW(d.path.c_str(), n, 64, nullptr, nullptr, nullptr, nullptr, 0);
        if (GetDiskFreeSpaceExW(d.path.c_str(), &a, &t, &f)) d.total = t.QuadPart, d.free = a.QuadPart;
        d.label = (*n ? wstring(n) : d.type == DRIVE_REMOVABLE ? tr(L"Amovible") : tr(L"Disque local")) + L" (" + d.path.substr(0, 2) + L")";
        v.push_back(d);
    }
    return v;
}
vector<Place> knownPlaces() {
    static const struct { const GUID* id; const wchar_t* n; } K[] = {
        {&FOLDERID_Profile, L""}, {&FOLDERID_Desktop, L"Bureau"}, {&FOLDERID_Downloads, L"Téléchargements"}, {&FOLDERID_Documents, L"Documents"},
        {&FOLDERID_Pictures, L"Images"}, {&FOLDERID_Music, L"Musique"}, {&FOLDERID_Videos, L"Vidéos"}};
    vector<Place> v;
    for (auto& k : K) { PWSTR p = nullptr; if (SUCCEEDED(SHGetKnownFolderPath(*k.id, 0, nullptr, &p)) && p) v.push_back({*k.n ? tr(k.n) : leafOf(p), p}); CoTaskMemFree(p); }
    for (auto* e : {L"OneDriveCommercial", L"OneDriveConsumer", L"OneDrive"}) {  // le compte réellement connecté, pas un ancien dossier
        wchar_t p[MAX_PATH * 2]; DWORD n = GetEnvironmentVariableW(e, p, MAX_PATH * 2); if (!n || n >= MAX_PATH * 2 || GetFileAttributesW(p) == INVALID_FILE_ATTRIBUTES) continue;
        if (std::none_of(v.begin(), v.end(), [&](auto& x) { return !lstrcmpiW(x.path.c_str(), p); })) v.push_back({leafOf(p), p});
    }
    return v;
}

// ================================================================ opérations
static ComPtr<IShellItem> itemOf(const wstring& p) { ComPtr<IShellItem> i; SHCreateItemFromParsingName(p.c_str(), nullptr, IID_PPV_ARGS(&i)); return i; }
static ComPtr<IShellItemArray> arrayOf(const vector<wstring>& v) {
    vector<PIDLIST_ABSOLUTE> ids; ComPtr<IShellItemArray> a;
    for (auto& p : v) { PIDLIST_ABSOLUTE id = nullptr; if (SUCCEEDED(SHParseDisplayName(p.c_str(), nullptr, &id, 0, nullptr))) ids.push_back(id); }
    if (!ids.empty()) SHCreateShellItemArrayFromIDLists((UINT)ids.size(), (LPCITEMIDLIST*)ids.data(), &a);
    for (auto id : ids) CoTaskMemFree(id);
    return a;
}
// Copies, déplacements et suppressions passent par Windows : corbeille, conflits, élévation et progression sont ceux du système.
void fileOp(HWND owner, Op op, vector<wstring> src, wstring dst) {
    if (src.empty()) return;
    std::thread([=] {
        (void)OleInitialize(nullptr);
        {
            ComPtr<IFileOperation> fo; auto a = arrayOf(src);
            if (a && SUCCEEDED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&fo)))) {
                DWORD fl = FOF_NOCONFIRMMKDIR;
                if (op == Op::Recycle) fl |= FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_WANTNUKEWARNING | FOFX_RECYCLEONDELETE;
                else if (op != Op::Erase) fl |= FOF_ALLOWUNDO | FOFX_ADDUNDORECORD;
                if (op == Op::Copy && !lstrcmpiW(parentOf(src[0]).c_str(), dst.c_str())) fl |= FOF_RENAMEONCOLLISION;
                fo->SetOperationFlags(fl); fo->SetOwnerWindow(owner);
                HRESULT hr = E_FAIL; auto d = op == Op::Copy || op == Op::Move ? itemOf(dst) : nullptr;
                if (op == Op::Copy && d) hr = fo->CopyItems(a.Get(), d.Get());
                else if (op == Op::Move && d) hr = fo->MoveItems(a.Get(), d.Get());
                else if (op == Op::Recycle || op == Op::Erase) hr = fo->DeleteItems(a.Get());
                if (SUCCEEDED(hr)) fo->PerformOperations();
            }
        }
        OleUninitialize(); wake();
    }).detach();
}
void openPath(HWND owner, const wstring& path, const wchar_t* verb) {
    std::thread([=, v = wstring(verb ? verb : L"")] {
        (void)OleInitialize(nullptr); wstring dir = parentOf(path); SHELLEXECUTEINFOW s{sizeof s};
        s.hwnd = owner; s.lpFile = path.c_str(); s.lpVerb = v.empty() ? nullptr : v.c_str(); s.lpDirectory = dir.c_str(); s.nShow = SW_SHOWNORMAL; s.fMask = SEE_MASK_NOASYNC;
        AllowSetForegroundWindow(ASFW_ANY); ShellExecuteExW(&s); OleUninitialize();
    }).detach();
}
void openTerminal(const wstring& dir) {
    wstring q = L"-d \"" + dir + (dir.back() == L'\\' ? L"\\\"" : L"\"");
    if ((INT_PTR)ShellExecuteW(nullptr, L"open", L"wt.exe", q.c_str(), dir.c_str(), SW_SHOWNORMAL) <= 32) ShellExecuteW(nullptr, L"open", L"powershell.exe", nullptr, dir.c_str(), SW_SHOWNORMAL);
}
void showProperties(HWND owner, const wstring& p) { SHObjectProperties(owner, SHOP_FILEPATH, p.c_str(), nullptr); }

static ComPtr<IContextMenu2> cm2; static ComPtr<IContextMenu3> cm3;
bool nativeMenuMsg(UINT m, WPARAM w, LPARAM l, LRESULT& r) {
    if (m != WM_INITMENUPOPUP && m != WM_DRAWITEM && m != WM_MEASUREITEM && m != WM_MENUCHAR) return false;
    if (cm3) return SUCCEEDED(cm3->HandleMenuMsg2(m, w, l, &r));
    if (cm2 && m != WM_MENUCHAR) { r = 0; return SUCCEEDED(cm2->HandleMenuMsg(m, w, l)); }
    return false;
}
void nativeMenu(HWND owner, POINT pt, const vector<wstring>& paths, const wstring& folder) {
    ComPtr<IContextMenu> cm;
    if (!paths.empty()) { if (auto a = arrayOf(paths)) a->BindToHandler(nullptr, BHID_SFUIObject, IID_PPV_ARGS(&cm)); }
    else if (auto i = itemOf(folder)) { ComPtr<IShellFolder> f; if (SUCCEEDED(i->BindToHandler(nullptr, BHID_SFObject, IID_PPV_ARGS(&f)))) f->CreateViewObject(owner, IID_PPV_ARGS(&cm)); }
    HMENU m = CreatePopupMenu();
    if (cm && SUCCEEDED(cm->QueryContextMenu(m, 0, 1, 0x7FFF, CMF_NORMAL | CMF_EXPLORE | (GetKeyState(VK_SHIFT) < 0 ? CMF_EXTENDEDVERBS : 0)))) {
        cm.As(&cm2); cm.As(&cm3);
        int id = TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, owner, nullptr);
        cm2.Reset(); cm3.Reset();
        if (id > 0) { CMINVOKECOMMANDINFOEX ci{sizeof ci}; ci.fMask = CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE; ci.hwnd = owner; ci.lpVerb = MAKEINTRESOURCEA(id - 1); ci.lpVerbW = MAKEINTRESOURCEW(id - 1); ci.nShow = SW_SHOWNORMAL; ci.ptInvoke = pt; cm->InvokeCommand((CMINVOKECOMMANDINFO*)&ci); }
    }
    DestroyMenu(m);
}

// ================================================================ presse-papiers
static UINT effectFormat() { static UINT f = RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT); return f; }
static bool openClip(HWND h) { for (int i = 0; i < 10; i++) { if (OpenClipboard(h)) return true; Sleep(10); } return false; }
static vector<wstring> fromHdrop(HDROP d) { vector<wstring> v; for (UINT i = 0, n = DragQueryFileW(d, 0xFFFFFFFF, nullptr, 0); i < n; i++) { wstring s(DragQueryFileW(d, i, nullptr, 0), 0); DragQueryFileW(d, i, s.data(), (UINT)s.size() + 1); v.push_back(s); } return v; }
void clipSetFiles(HWND h, const vector<wstring>& files, bool cut) {
    if (files.empty() || !openClip(h)) return;
    EmptyClipboard(); wstring all, txt; for (auto& f : files) { all += f; all += L'\0'; if (!txt.empty()) txt += L"\r\n"; txt += f; } all += L'\0';
    auto put = [](UINT fmt, const void* a, size_t na, const void* b, size_t nb) { HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, na + nb); if (!g) return; char* p = (char*)GlobalLock(g); memcpy(p, a, na); memcpy(p + na, b, nb); GlobalUnlock(g); if (!SetClipboardData(fmt, g)) GlobalFree(g); };
    DROPFILES df{sizeof df}; df.fWide = TRUE; DWORD e = cut ? DROPEFFECT_MOVE : DROPEFFECT_COPY | DROPEFFECT_LINK;
    put(CF_HDROP, &df, sizeof df, all.data(), all.size() * 2); put(effectFormat(), &e, 4, nullptr, 0); put(CF_UNICODETEXT, txt.c_str(), (txt.size() + 1) * 2, nullptr, 0);
    CloseClipboard();
}
bool clipHasFiles() { return IsClipboardFormatAvailable(CF_HDROP); }
bool clipGetFiles(HWND h, vector<wstring>& files, bool& cut) {
    cut = false; if (!clipHasFiles() || !openClip(h)) return false;
    if (HANDLE g = GetClipboardData(CF_HDROP)) files = fromHdrop((HDROP)g);
    if (HANDLE g = GetClipboardData(effectFormat())) if (auto* p = (DWORD*)GlobalLock(g)) { cut = *p & DROPEFFECT_MOVE; GlobalUnlock(g); }
    if (cut) EmptyClipboard();
    CloseClipboard(); return !files.empty();
}
void clipSetText(HWND h, const wstring& s) {
    if (!openClip(h)) return; EmptyClipboard(); HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (s.size() + 1) * 2);
    if (g) { memcpy(GlobalLock(g), s.c_str(), (s.size() + 1) * 2); GlobalUnlock(g); if (!SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g); } CloseClipboard();
}

// ================================================================ glisser-déposer
namespace {
struct DropSource : IDropSource {
    ULONG refs = 1;
    HRESULT __stdcall QueryInterface(REFIID i, void** o) override { if (i == IID_IUnknown || i == IID_IDropSource) { *o = this; AddRef(); return S_OK; } *o = nullptr; return E_NOINTERFACE; }
    ULONG __stdcall AddRef() override { return ++refs; }
    ULONG __stdcall Release() override { ULONG r = --refs; if (!r) delete this; return r; }
    HRESULT __stdcall QueryContinueDrag(BOOL esc, DWORD k) override { return esc || k & MK_RBUTTON ? DRAGDROP_S_CANCEL : k & MK_LBUTTON ? S_OK : DRAGDROP_S_DROP; }
    HRESULT __stdcall GiveFeedback(DWORD) override { return DRAGDROP_S_USEDEFAULTCURSORS; }
};
}
static HBITMAP dragBitmap(HWND owner, const wstring& path, const wstring& title, DragLook k, SIZE& sz) {
    int dpi = (int)GetDpiForWindow(owner); auto px = [&](int v) { return MulDiv(v, dpi, 96); };
    NONCLIENTMETRICSW nm{sizeof nm}; SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof nm, &nm, 0, dpi);
    HDC dc = CreateCompatibleDC(nullptr); HFONT font = CreateFontIndirectW(&nm.lfMessageFont); HGDIOBJ of = SelectObject(dc, font);
    SIZE ts{}; GetTextExtentPoint32W(dc, title.c_str(), (int)title.size(), &ts); int cw = std::min<int>(ts.cx + px(58), px(280)), ch = px(32), rad = px(6); sz = {cw, ch};
    BITMAPINFO bi{}; bi.bmiHeader = {sizeof(BITMAPINFOHEADER), cw, -ch, 1, 32, BI_RGB}; DWORD* bits = nullptr; HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void**)&bits, nullptr, 0);
    if (bm) {
        HGDIOBJ ob = SelectObject(dc, bm), op = SelectObject(dc, CreatePen(PS_SOLID, 1, k.line)), obr = SelectObject(dc, CreateSolidBrush(k.bg)); Rectangle(dc, 0, 0, cw, ch); RoundRect(dc, 0, 0, cw, ch, rad * 2, rad * 2);
        SHFILEINFOW fi{}; if (SHGetFileInfoW(path.c_str(), 0, &fi, sizeof fi, SHGFI_ICON | SHGFI_SMALLICON) && fi.hIcon) { DrawIconEx(dc, px(20), (ch - px(16)) / 2, fi.hIcon, px(16), px(16), 0, nullptr, DI_NORMAL); DestroyIcon(fi.hIcon); }
        RECT r{px(43), 0, cw - px(10), ch}; SetBkMode(dc, TRANSPARENT); SetTextColor(dc, k.text); DrawTextW(dc, title.c_str(), -1, &r, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX); GdiFlush();
        for (int y = 0; y < ch; y++) for (int x = 0; x < cw; x++) {  // GDI ignore l'alpha : tout est opaque, sauf hors des coins arrondis
            int dx = x < rad ? rad - x : x >= cw - rad ? x - (cw - rad - 1) : 0, dy = y < rad ? rad - y : y >= ch - rad ? y - (ch - rad - 1) : 0; DWORD& p = bits[y * cw + x]; p = dx * dx + dy * dy > rad * rad ? 0 : p | 0xFF000000;
        }
        DeleteObject(SelectObject(dc, op)); DeleteObject(SelectObject(dc, obr)); SelectObject(dc, ob);
    }
    SelectObject(dc, of); DeleteObject(font); DeleteDC(dc); return bm;
}
void dragFiles(HWND owner, const vector<wstring>& files, const wstring& title, DragLook look) {
    auto a = arrayOf(files); ComPtr<IDataObject> d; DWORD e = 0; if (!a || FAILED(a->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&d)))) return;
    ComPtr<IDragSourceHelper> help; SHDRAGIMAGE im{}; im.crColorKey = CLR_NONE;
    if (SUCCEEDED(CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&help))) && (im.hbmpDragImage = dragBitmap(owner, files[0], title, look, im.sizeDragImage)) && FAILED(help->InitializeFromBitmap(&im, d.Get()))) DeleteObject(im.hbmpDragImage);
    auto* s = new DropSource; DoDragDrop(d.Get(), s, DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK, &e); s->Release();
}
namespace {
struct DropTarget : IDropTarget {
    ULONG refs = 1; HWND h; DropFn fn; vector<wstring> files; ComPtr<IDropTargetHelper> help;
    DropTarget(HWND w, DropFn f) : h(w), fn(std::move(f)) { CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&help)); }
    HRESULT __stdcall QueryInterface(REFIID i, void** o) override { if (i == IID_IUnknown || i == IID_IDropTarget) { *o = this; AddRef(); return S_OK; } *o = nullptr; return E_NOINTERFACE; }
    ULONG __stdcall AddRef() override { return ++refs; }
    ULONG __stdcall Release() override { ULONG r = --refs; if (!r) delete this; return r; }
    DWORD go(DWORD k, POINTL p, int phase) { POINT c{p.x, p.y}; ScreenToClient(h, &c); return files.empty() && phase != 2 ? DROPEFFECT_NONE : fn(c, k, files, phase); }
    HRESULT __stdcall DragEnter(IDataObject* d, DWORD k, POINTL p, DWORD* e) override {
        FORMATETC f{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL}; STGMEDIUM m; files.clear();
        if (SUCCEEDED(d->GetData(&f, &m))) { files = fromHdrop((HDROP)m.hGlobal); ReleaseStgMedium(&m); }
        *e = go(k, p, 0); POINT s{p.x, p.y}; if (help) help->DragEnter(h, d, &s, *e); return S_OK;
    }
    HRESULT __stdcall DragOver(DWORD k, POINTL p, DWORD* e) override { *e = go(k, p, 0); POINT s{p.x, p.y}; if (help) help->DragOver(&s, *e); return S_OK; }
    HRESULT __stdcall DragLeave() override { go(0, {}, 2); if (help) help->DragLeave(); files.clear(); return S_OK; }
    HRESULT __stdcall Drop(IDataObject* d, DWORD k, POINTL p, DWORD* e) override {
        POINT s{p.x, p.y}; if (help) help->Drop(d, &s, *e);
        // Nous effectuons nous-mêmes le déplacement : ne jamais annoncer MOVE, sinon la source supprimerait ses fichiers.
        *e = go(k, p, 1) ? DROPEFFECT_COPY : DROPEFFECT_NONE; files.clear(); return S_OK;
    }
};
}
void registerDrop(HWND h, DropFn fn) { auto* t = new DropTarget(h, std::move(fn)); RegisterDragDrop(h, t); t->Release(); }

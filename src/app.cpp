#include "app.h"
#include "servers.h"
#include <shellapi.h>
#include <dbt.h>
#include <fstream>
#include <sstream>

App app;

// ================================================================ recherche en arrière-plan
// Un seul thread ; une nouvelle frappe annule la recherche en cours du même onglet.
namespace {
struct Searcher {
    std::mutex m; std::condition_variable cv, fin; std::unordered_map<int, std::pair<u64, SearchReq>> pending;
    std::unordered_map<int, std::pair<u64, std::shared_ptr<SearchRes>>> done; std::atomic<u64> running{0}; int runTab = -1; u64 gen = 0; bool started = false;
    u64 post(int tab, const SearchReq& r) {
        std::lock_guard l(m);
        if (!started) { started = true; std::thread([this] { run(); }).detach(); }
        pending[tab] = {++gen, r}; done.erase(tab); if (runTab == tab) running = 0;
        cv.notify_one(); return gen;
    }
    std::shared_ptr<SearchRes> take(int tab, int waitMs) {
        std::unique_lock l(m);
        if (waitMs) fin.wait_for(l, std::chrono::milliseconds(waitMs), [&] { return done.count(tab) != 0; });
        auto it = done.find(tab); if (it == done.end()) return nullptr;
        auto r = it->second.second; done.erase(it); return r;
    }
    bool busy(int tab) { std::lock_guard l(m); return runTab == tab || pending.count(tab); }
    void run() {
        std::unique_lock l(m);
        for (;;) {
            cv.wait(l, [&] { return !pending.empty(); });
            auto it = pending.begin(); int tab = it->first; auto [g, rq] = it->second; pending.erase(it);
            runTab = tab; running = g; l.unlock();
            auto r = std::make_shared<SearchRes>(); bool ok = app.engine.search(rq, *r, &running, g);
            l.lock(); runTab = -1;
            if (ok && !pending.count(tab)) { done[tab] = {g, r}; fin.notify_all(); PostMessageW(wakeWnd, WM_APP_WAKE, 0, 0); }
        }
    }
} searcher;
static wstring intoZip(const wstring& p) {  // « C:\a.zip\dossier » : le chemin dans l'archive
    for (size_t i = p.find(L'.'); i != wstring::npos; i = p.find(L'.', i + 1)) {
        const size_t e = i + 4; if (e > p.size() || _wcsnicmp(p.c_str() + i, L".zip", 4) || (e < p.size() && p[e] != L'\\')) continue;
        DWORD a = GetFileAttributesW(p.substr(0, e).c_str()); if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) return zipPath(p.substr(0, e)) + p.substr(e);
    }
    return p;
}
wstring normalize(wstring p) {
    if (isRemote(p)) { while (p.size() > remoteRoot(p).size() && p.back() == L'\\') p.pop_back(); return p; }
    while (!p.empty() && (p.back() == L' ' || p.back() == L'"')) p.pop_back();
    while (!p.empty() && (p[0] == L' ' || p[0] == L'"')) p.erase(0, 1);
    if (wstring u, pw; p.find(L"://") != wstring::npos && fromUrl(p, u, pw)) { if (!pw.empty()) setPassword(u, pw); if (u.size() == remoteRoot(u).size() && p.back() != L'/') u += L"\\~"; return u; }  // sans dossier : celui de la connexion
    for (auto& c : p) if (c == L'/') c = L'\\';
    if (p.find(L'%') != wstring::npos) { wchar_t b[4096]; if (ExpandEnvironmentStringsW(p.c_str(), b, 4096)) p = b; }
    if (p.size() == 2 && p[1] == L':') p += L'\\';
    while (p.size() > 3 && p.back() == L'\\') p.pop_back();
    if (p.size() > 1 && p[1] == L':') p[0] = (wchar_t)towupper(p[0]);
    return intoZip(p);
}
}
bool same(const wstring& a, const wstring& b) { if (isRemote(a) || isRemote(b)) return a == b; return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL; }
// Commence le chemin au dossier connu le plus proche ; self : un dossier connu se réduit à son propre nom.
wstring shortPath(const wstring& p, bool self) {
    if (isZip(p)) return shortPath(zipFile(p), false) + prettyName(p.substr(remoteRoot(p).size()));
    if (isRemote(p)) { if (!cfg.shortPaths) return toUrl(p); wstring r = p.substr(remoteRoot(p).size()); for (auto& c : r) if (c == L'\\') c = L'/'; return showLeaf(remoteRoot(p)) + prettyName(r); }
    if (!cfg.shortPaths) return p;
    static vector<Place> roots; if (roots.empty()) { roots = app.places; for (auto* e : {L"LOCALAPPDATA", L"APPDATA"}) { wchar_t b[MAX_PATH]; DWORD n = GetEnvironmentVariableW(e, b, MAX_PATH); if (n && n < MAX_PATH) roots.push_back({leafOf(b), b}); } }
    const Place* best = nullptr;
    for (auto& r : roots) { size_t n = r.path.size(); if (p.size() < n || (p.size() == n ? !self : p[n] != L'\\') || (best && best->path.size() >= n)) continue; if (CompareStringOrdinal(p.c_str(), (int)n, r.path.c_str(), (int)n, TRUE) == CSTR_EQUAL) best = &r; }
    return best ? best->name + p.substr(best->path.size()) : p;
}
static const std::unordered_map<wstring, wstring>& aliases() {
    static std::unordered_map<wstring, wstring> m; if (!m.empty() || app.places.empty()) return m;
    for (auto& p : app.places) if (p.name != leafOf(p.path)) m[foldWide(p.path)] = p.name;
    wstring users = parentOf(app.places[0].path); vector<wstring> sys{users}; for (auto* e : {L"ProgramFiles", L"ProgramFiles(x86)"}) { wchar_t b[MAX_PATH]; DWORD n = GetEnvironmentVariableW(e, b, MAX_PATH); if (n && n < MAX_PATH) sys.push_back(b); }
    for (auto& p : sys) { SHFILEINFOW f{}; if (p.size() > 3 && SHGetFileInfoW(p.c_str(), 0, &f, sizeof f, SHGFI_DISPLAYNAME) && *f.szDisplayName && leafOf(p) != f.szDisplayName) m[foldWide(p)] = f.szDisplayName; }
    if (m.empty()) m[L"?"] = L""; return m;
}
const wstring& aliasOf(const wstring& p) { static const wstring none; auto& m = aliases(); auto i = m.find(foldWide(p)); return i == m.end() ? none : i->second; }
bool isLink(const Row& r) { return !r.isDir && (r.ext == L"lnk" || r.ext == L"url"); }
wstring showLeaf(const wstring& p) {
    if (isRemote(p)) { wstring r = remoteRoot(p); if (p.size() > r.size() && !p.ends_with(L"\\~")) return prettyName(leafOf(p)); if (isZip(p)) return leafOf(zipFile(p)); auto* s = siteOf(p); Address a; return s && !s->name.empty() ? s->name : addressOf(p, a) ? a.host : leafOf(r); }
    auto& a = aliasOf(p); return a.empty() ? leafOf(p) : a; }
wstring withoutExt(const wstring& n) { size_t d = n.rfind(L'.'); return d == wstring::npos || d == 0 ? n : n.substr(0, d); }
wstring tabTitle(const Tab& t) { if (t.path.empty()) return tr(L"Accueil"); if (t.path.size() == 3) for (auto& d : app.drives) if (same(d.path, t.path)) return d.label; return showLeaf(t.path); }

// ================================================================ surveillance des dossiers
static void CALLBACK onFsChange(void* ctx, BOOLEAN) { PostMessageW(wakeWnd, WM_APP_FS, (WPARAM)(INT_PTR)ctx, 0); }
static void unwatch(Tab& t) {
    if (t.wait) UnregisterWaitEx(t.wait, INVALID_HANDLE_VALUE);
    if (t.watch) FindCloseChangeNotification(t.watch);
    t.wait = t.watch = nullptr;
}
static void watch(Tab& t) {
    unwatch(t); if (t.path.empty() || isRemote(t.path)) return;
    HANDLE h = FindFirstChangeNotificationW(t.path.c_str(), !t.subs.empty(), FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_ATTRIBUTES);
    if (h == INVALID_HANDLE_VALUE) return;
    t.watch = h; RegisterWaitForSingleObject(&t.wait, h, onFsChange, (void*)(INT_PTR)t.id, INFINITE, WT_EXECUTEONLYONCE);
}
static void rewatch(Tab& t) {
    if (!t.watch) return;
    if (t.wait) UnregisterWaitEx(t.wait, INVALID_HANDLE_VALUE), t.wait = nullptr;
    if (FindNextChangeNotification(t.watch)) RegisterWaitForSingleObject(&t.wait, t.watch, onFsChange, (void*)(INT_PTR)t.id, INFINITE, WT_EXECUTEONLYONCE);
}
Tab::~Tab() { unwatch(*this); }

// ================================================================ navigation
std::unique_ptr<Tab> newTab(const wstring& path) { auto t = std::make_unique<Tab>(); t->id = app.nextTab++; navigate(*t, path, false); return t; }

static void takeList(Tab& t) {
    t.list = std::move(t.job->l); t.job = nullptr; t.loaded = true;
    if (isRemote(t.path) && t.list.path != t.path) { for (auto& r : app.recents) if (r == t.path) r = t.list.path; t.path = t.list.path; }  // « ~ » devient le vrai dossier
    t.sizeVersion = 0; t.base = t.list.items.size();
    rebuild(t);
    if (!t.sel.empty() && !t.res) {  // les éléments disparus quittent la sélection
        std::unordered_set<u64> keep; for (int i = 0, n = rowCount(t); i < n; i++) if (u64 k = rowKey(t, i); t.sel.count(k)) keep.insert(k);
        t.sel = std::move(keep); t.selVersion++;
    }
    if (!t.wantSelect.empty()) {
        std::unordered_set<wstring> want, loose; for (auto& n : t.wantSelect) want.insert(n), loose.insert(foldWide(n));
        bool first = true;
        for (int pass = 0; pass < 2 && first; pass++) for (int i = 0, n = rowCount(t); i < n && !t.res; i++) if (auto& it = t.list.items[t.order[i]]; pass ? loose.count(it.key) : want.count(it.name)) {  // nom exact, sinon sans tenir compte de la casse
            if (first) { t.sel.clear(); t.cursor = t.anchor = i; t.cursorKey = rowKey(t, i); reveal(t, i); first = false; }
            t.sel.insert(rowKey(t, i)); t.selVersion++;
        }
        if (!first) t.wantSelect.clear(); else if (nowMs() - t.jobAt > 4000) t.wantSelect.clear(), t.wantRename = false;
    }
    if (!t.refreshing) { t.scroll = t.target; }
    t.refreshing = false;
}
void navigate(Tab& t, wstring path, bool push) {
    path = normalize(path); wstring from = t.path;
    if (push && (t.loaded || t.path.empty()) && !same(from, path)) { t.back.push_back(from); t.fwd.clear(); if (t.back.size() > 100) t.back.erase(t.back.begin()); }
    t.path = path; t.sel.clear(); t.selVersion++; t.cursor = t.anchor = -1; t.cursorKey = 0; t.scroll = t.target = 0; t.query.set(L""); t.flat = false; t.kinds.clear(); t.res = nullptr; t.editPath = false; t.renaming = 0; t.refreshing = false; t.wantRename = false;
    t.wantSelect.clear(); if (!from.empty() && same(parentOf(from), path)) t.wantSelect = {isZip(from) && from.size() == remoteRoot(from).size() ? leafOf(zipFile(from)) : leafOf(from)};
    t.list = {}; t.subs.clear(); t.base = 0; t.pressKey = 0; t.order.clear(); t.loaded = false; t.job = nullptr; t.jobAt = nowMs();
    watch(t);
    if (path.empty()) { t.loaded = true; return; }
    if (isRemote(path) && !isZip(path) && app.restoring) { t.loaded = true; t.list.path = path; t.list.offline = true; return; }  // au démarrage, on ne se connecte à rien sans demande
    std::erase_if(app.recents, [&](auto& r) { return same(r, path); }); app.recents.insert(app.recents.begin(), path); if (app.recents.size() > 20) app.recents.resize(20);
    t.job = listAsync(path);
    // un dossier local répond en 1 ou 2 ms : on l'affiche dès la première image, sans clignotement
    if (WaitForSingleObject(t.job->ev, 30) == WAIT_OBJECT_0) takeList(t);
}
void goBack(Tab& t) { if (clearStep(t)) return; if (t.back.empty()) return; wstring p = t.back.back(), cur = t.path; t.back.pop_back(); t.fwd.push_back(cur); auto f = t.fwd; navigate(t, p, false); t.fwd = f; }
void goFwd(Tab& t) { if (t.fwd.empty()) return; wstring p = t.fwd.back(); t.fwd.pop_back(); t.back.push_back(t.path); auto f = t.fwd; navigate(t, p, false); t.fwd = f; }
void goUp(Tab& t) { if (!t.path.empty()) navigate(t, parentOf(t.path)); }
void refresh(Tab& t) {
    if (t.path.empty()) { refreshDrives(); return; }
    if (t.job) { t.refreshAt = nowMs() + 100; return; }
    if (t.list.offline) t.list = {}, t.base = 0, t.loaded = false, rebuild(t);
    t.refreshAt = 0; t.refreshing = true; t.jobAt = nowMs(); rewatch(t); t.job = listAsync(t.path);
    for (auto& [k, s] : t.subs) if (!s.job) s.job = listAsync(s.path);
}
void openTab(Win& w, Panel& p, const wstring& path, bool front) { p.tabs.insert(p.tabs.begin() + std::min<size_t>(p.cur + 1, p.tabs.size()), newTab(path)); if (front) p.cur = std::min(p.cur + 1, (int)p.tabs.size() - 1), w.focus = &p; }

void activate(Win& w, Tab& t, const Row& r) {
    if (r.isDir) { navigate(t, r.path); return; }
    openFile(w, r.path);
}
void openFile(Win& w, const wstring& p) {
    std::erase_if(app.recentFiles, [&](auto& r) { return same(r, p); }); app.recentFiles.insert(app.recentFiles.begin(), p); if (app.recentFiles.size() > 40) app.recentFiles.resize(40);
    if (cfg.recentFirst) rebuildAll(); if (isRemote(p)) remoteOpen(w, p); else if (extOf(p) == L"zip") navigate(w.tab(), zipPath(p)); else openPath(w.h, p);
}

// ================================================================ lignes affichées
int rowCount(const Tab& t) { return t.res ? (int)t.res->refs.size() : (int)t.order.size(); }
u64 rowKey(const Tab& t, int i) { return t.res ? (u64)t.res->refs[i] + 1 : t.list.items[t.order[i]].hid; }
Row rowAt(const Tab& t, int i) {
    Row r; r.key = rowKey(t, i);
    if (t.res) {
        u32 ref = t.res->refs[i], e = SearchRes::ent(ref); const Volume& v = t.res->vol(ref); ReadGuard g(app.engine.lock);
        r.name = toWide(v.name(e)); r.dir = v.dirPath(e); r.path = joinPath(r.dir, r.name); r.size = v.size[e]; r.files = v.files[e]; r.mtime = v.mtime[e];
        r.isDir = v.attr[e] & A_DIR; r.hidden = v.attr[e] & (A_HIDDEN | A_DEAD); r.sized = !(v.attr[e] & A_LOCKED); if (!r.isDir) r.ext = extOf(r.name);
    } else {
        auto& it = t.list.items[t.order[i]]; r.name = it.name; r.ext = it.ext; r.path = it.target.empty() ? joinPath(t.path, it.name) : it.target; r.dir = it.depth ? parentOf(r.path) : t.path; r.depth = it.depth; r.recent = it.recent && cfg.recentFirst; r.open = it.dir && !t.subs.empty() && t.subs.count(keyOf(r.path));
        r.size = it.size; r.files = it.files; r.mtime = it.mtime; r.isDir = it.dir; r.hidden = it.hidden; r.sized = it.sized; r.link = it.link; r.mode = it.mode; if (isRemote(t.path)) { if (wstring n = prettyName(it.name); n != it.name) r.alias = n; } else if (t.aliased && it.dir) r.alias = aliasOf(r.path);
    }
    return r;
}
// ================================================================ accueil
static Hub hub;
static wstring hubPlaces() { wstring s; for (auto& b : app.bookmarks) s += b + L"|"; return s; }
bool hubStale() { return app.indexTotal && hub.version != app.engine.version && nowMs() - hub.at > 5000; }
const Hub& hubInfo() {
    static wstring marks; const int SLOT = 0;  // aucun onglet ne porte le numéro 0
    if (auto r = searcher.take(SLOT, 0)) {
        hub.fresh.clear(); ReadGuard g(app.engine.lock);
        for (size_t i = 0; i < r->refs.size() && i < 2000 && hub.fresh.size() < 12; i++) { const Volume& v = r->vol(r->refs[i]); u32 e = SearchRes::ent(r->refs[i]); Row x; x.name = toWide(v.name(e)); x.path = v.path(e); x.mtime = v.mtime[e]; if (x.path.find(L"\\.") != wstring::npos) continue; hub.fresh.push_back(std::move(x)); }  // sans les dossiers d'outils (.vscode, .nuget...)
    }
    if (app.places.empty() || !app.indexTotal || !(hubStale() || marks != hubPlaces())) return hub;
    marks = hubPlaces(); hub.version = app.engine.version; hub.at = nowMs(); hub.sizes.clear();
    auto locate = [](const wstring& p, const Volume*& v) -> u32 {
        v = p.size() > 3 && p[1] == L':' ? app.engine.volume((wchar_t)towupper(p[0])) : nullptr; if (!v) return NONE; if (!v->ntfs) return v->findPath(wstring_view(p).substr(3));
        Handle h(CreateFileW(p.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr)); BY_HANDLE_FILE_INFORMATION bi; return h && GetFileInformationByHandle(h.h, &bi) ? v->find(bi.nFileIndexLow) : NONE; };
    SearchReq q; q.text = L"date:mois !node_modules !appdata"; q.sort = Sort::Date; q.desc = true; q.flat = q.noHidden = q.noSystem = q.scoped = true;
    for (auto* e : {"pdf", "doc", "docx", "docm", "xls", "xlsx", "xlsm", "ppt", "pptx", "odt", "ods", "odp", "txt", "md", "rtf", "csv", "msg", "eml", "one", "vsdx", "jpg", "jpeg", "png", "gif", "webp", "heic", "psd", "ai", "svg", "mp4", "mov", "mkv", "mp3", "wav", "m4a", "zip", "7z", "rar", "cpp", "h", "c", "cs", "py", "js", "ts", "tsx", "html", "css", "sql", "ps1", "java", "go", "rs", "php", "vb"}) q.kinds.push_back(e);  // ce qu'on ouvre soi-même, pas ce que les programmes écrivent
    ReadGuard g(app.engine.lock); const Volume* v;
    auto size = [&](const wstring& p) { if (u32 e = locate(p, v); e != NONE && v->attr[e] & A_DIR && !(v->attr[e] & A_LOCKED)) hub.sizes[p] = v->files[e] ? fmtCount(v->files[e]) + tr(v->files[e] > 1 ? L" fichiers, " : L" fichier, ") + fmtSize(v->size[e]) : wstring(tr(L"Vide")); };
    if (cfg.folderSize < 2) { for (auto& p : app.places) size(p.path); for (auto& b : app.bookmarks) size(b); }
    if (u32 e = locate(app.places[0].path, v); e != NONE) { q.scopeVol = (wchar_t)towupper(app.places[0].path[0]); q.scopeId = v->id[e]; searcher.post(SLOT, q); }
    else if (!v) hub.at -= 4700;  // ce disque n'est pas encore prêt : on réessaie vite
    return hub;
}
static void sortOrder(Tab& t) {
    auto& I = t.list.items; Sort s = t.sort; bool d = t.desc;
    std::unordered_map<u32, wstring> named; if (t.aliased) for (u32 i : t.order) if (I[i].dir) if (auto& a = aliasOf(I[i].target.empty() ? joinPath(t.path, I[i].name) : I[i].target); !a.empty()) named[i] = foldWide(a);  // triés au nom affiché
    auto key = [&](u32 i) { if (!named.empty()) if (auto k = named.find(i); k != named.end()) return k->second.c_str(); return I[i].key.c_str(); };
    auto name = [&](u32 a, u32 b) { int c = naturalCmp(key(a), key(b)); return c ? c : I[a].name.compare(I[b].name); };
    auto less = [&](u32 x, u32 y) {
        const Item &a = I[x], &b = I[y]; int c = 0;
        if (cfg.recentFirst && a.recent != b.recent) return a.recent;
        if (s != Sort::Size && a.dir != b.dir) return a.dir;  // la taille des dossiers étant connue, elle se trie avec les fichiers
        switch (s) {
        case Sort::Size: c = a.size < b.size ? -1 : a.size > b.size; break;
        case Sort::Date: c = a.mtime < b.mtime ? -1 : a.mtime > b.mtime; break;
        case Sort::Type: c = a.ext == b.ext ? 0 : CompareStringOrdinal(typeName(a.ext).c_str(), -1, typeName(b.ext).c_str(), -1, TRUE) - CSTR_EQUAL; if (!c) c = a.ext.compare(b.ext); break;
        default: c = name(x, y);
        }
        if (!c) { c = name(x, y); return c < 0; }
        return d ? c > 0 : c < 0;
    };
    if (I.size() == t.base) { std::sort(t.order.begin(), t.order.end(), less); return; }
    // dossiers dépliés : chaque fratrie est triée à part, puis placée sous son parent
    std::unordered_map<u32, vector<u32>> kids; vector<u32> top; for (u32 i : t.order) (I[i].depth ? kids[I[i].parent] : top).push_back(i); t.order.clear();
    std::function<void(vector<u32>&)> emit = [&](vector<u32>& v) { std::sort(v.begin(), v.end(), less); for (u32 i : v) { t.order.push_back(i); if (auto k = kids.find(i); k != kids.end()) emit(k->second); } };
    emit(top);
}
static void restoreCursor(Tab& t) {
    t.cursor = -1; if (!t.cursorKey) return;
    for (int i = 0, n = std::min(rowCount(t), 300000); i < n; i++) if (rowKey(t, i) == t.cursorKey) { t.cursor = i; break; }
    t.anchor = t.cursor;
}
bool isHidden(const Item& i) { return i.system ? !cfg.showSystem : i.hidden && !cfg.showHidden; }
void rebuild(Tab& t) {
    auto& I = t.list.items; I.resize(std::min(I.size(), t.base)); t.order.clear(); wstring f = foldWide(t.query.s);  // filtre local : dossiers non indexés (réseau...)
    auto pathOf = [&](const Item& i) { return i.target.empty() ? joinPath(t.path, i.name) : i.target; };
    if (!t.subs.empty()) for (u32 i = 0; i < I.size(); i++) if (I[i].dir && I[i].depth < 60) {
        wstring p = pathOf(I[i]); auto s = t.subs.find(keyOf(p)); if (s == t.subs.end()) continue; u8 depth = I[i].depth + 1;
        for (auto& it : s->second.items) { Item c = it; c.depth = depth; c.parent = i; if (c.target.empty()) c.target = joinPath(p, c.name); c.hid = hashStr(c.target) | 1; I.push_back(std::move(c)); }
        t.sizeVersion = 0;
    }
    if (cfg.recentFirst) { std::unordered_set<wstring> rec; for (auto* v : {&app.recents, &app.recentFiles}) for (auto& p : *v) rec.insert(foldWide(p)); for (auto& i : I) i.recent = rec.count(foldWide(pathOf(i))) != 0; }
    for (u32 i = 0; i < I.size(); i++) { auto& it = I[i]; if (isHidden(it) || (!f.empty() && !t.res && it.key.find(f) == wstring::npos)) continue;
        if (!t.kinds.empty() && !(it.dir && !t.subs.empty()) && !t.kinds.count(it.dir ? tr(L"Dossier") : typeName(it.ext))) continue; t.order.push_back(i); }
    t.aliased = !t.subs.empty(); if (!t.aliased && !t.path.empty()) { wstring k = foldWide(t.path); if (k.back() != L'\\') k += L'\\'; for (auto& [p, n] : aliases()) if (p.size() > k.size() && !p.compare(0, k.size(), k) && p.find(L'\\', k.size()) == wstring::npos) { t.aliased = true; break; } }
    t.nameNeed = 0; sortOrder(t); restoreCursor(t);
}
void rebuildAll() {
    for (auto& x : app.wins) eachPanel(x->root.get(), [](Panel& p) { for (auto& t : p.tabs) { if (cfg.folderSize) for (auto& i : t->list.items) if (i.dir) i.size = 0, i.sized = false; t->sizeVersion = 0; rebuild(*t); } });
}
// Oublie la sélection des éléments qui ne sont plus affichés (dossier replié).
static void pruneSel(Tab& t) { std::unordered_set<u64> k; for (int i = 0, n = rowCount(t); i < n && !t.sel.empty(); i++) if (u64 x = rowKey(t, i); t.sel.count(x)) k.insert(x); t.sel = std::move(k); t.selVersion++; }
void toggleExpand(Win& w, Tab& t, const wstring& path) {
    if (t.res) return; bool was = !t.subs.empty(); wstring k = keyOf(path);
    if (t.view != View::Details && t.view != View::List) { toast(w, tr(L"Passez en vue Détails ou Liste pour déplier un dossier")); return; }
    if (t.subs.count(k)) { k += L'\\'; std::erase_if(t.subs, [&](auto& s) { return (s.first + L'\\').rfind(k, 0) == 0; }); }
    else { auto& s = t.subs[k]; s.path = path; s.job = listAsync(path); WaitForSingleObject(s.job->ev, 30); }
    if (was != !t.subs.empty()) watch(t);  // avec des dossiers dépliés, la surveillance couvre l'arborescence
    rebuild(t); pruneSel(t);
}
float zoomOf(const Tab& t) { return t.view == View::Details ? 0.f : t.view == View::List ? 10.f : t.view == View::Columns ? 20.f : 30 + (t.icon - 48) / (256 - 48) * 70; }
// Ce qui prend de la place : détails, du plus gros au plus petit. Les tailles des dossiers viennent de l'index.
void spaceView(Tab& t) { setZoom(t, 0); if (t.res) { t.rdesc = true; t.rsort = Sort::Size; runSearch(t, false); } else { t.desc = true; t.sort = Sort::Size; rebuild(t); } }
// ================================================================ nouvelle version
// version.txt : date de la dernière consultation, dernière version vue, version dont on ne parle plus.
static std::mutex verM;
static vector<wstring> verState() { vector<wstring> v; std::wifstream in((appDataDir(false) + L"\\version.txt").c_str()); for (wstring l; v.size() < 3 && std::getline(in, l);) v.push_back(l); v.resize(3); return v; }
static void verSave(const vector<wstring>& v) { std::wofstream o((appDataDir(false) + L"\\version.txt").c_str()); for (auto& l : v) o << l << L"\n"; }
void watchUpdates() {
    std::thread([] {
        Sleep(20000);
        for (;; Sleep(3600 * 1000)) {
            if (!cfg.updates) continue; wstring tag;
            { std::lock_guard g(verM); auto v = verState(); long long now = (long long)time(nullptr), last = _wtoi64(v[0].c_str()); tag = v[1];
              if (now - last >= 86400 || now < last) { v[0] = std::to_wstring(now); verSave(v); wstring t = latestRelease(); if (!t.empty()) v[1] = tag = t; verSave(v); }
              if (!newerVersion(tag, APP_VERSION) || tag == v[2]) continue; }
            onUi([tag] { app.newVersion = tag; invalidateAll(); });
        }
    }).detach();
}
void openNewVersion() {
    ShellExecuteW(nullptr, L"open", L"https://github.com/verbozh/Filo/releases/latest", nullptr, nullptr, SW_SHOWNORMAL);
    { std::lock_guard g(verM); auto v = verState(); v[2] = app.newVersion; verSave(v); } app.newVersion.clear(); invalidateAll();
}

void setZoom(Tab& t, float z) {
    z = std::clamp(z, 0.f, 100.f); t.view = z < 5 ? View::Details : z < 15 ? View::List : z < 25 ? View::Columns : View::Grid; if (t.view == View::Grid) t.icon = 48 + (std::max(z, 30.f) - 30) / 70 * (256 - 48);
    if (z >= 15 && !t.subs.empty()) { t.subs.clear(); watch(t); rebuild(t); pruneSel(t); }
    t.wantReveal = true;
}
bool clearStep(Tab& t) {
    if (t.searching()) { t.query.set(L""); runSearch(t, true); return true; }
    if (!t.kinds.empty()) { t.kinds.clear(); kindsChanged(t); return true; }
    if (t.flat) { t.flat = false; runSearch(t, true); return true; }
    return false;
}
void kindsChanged(Tab& t) { t.target = 0; if (t.viaIndex()) runSearch(t, false); if (!t.res) rebuild(t); }
void setFlat(Win& w, Tab& t, bool on) {
    if (t.path.empty() || t.flat == on) return; t.flat = on; if (on) t.everywhere = false; runSearch(t, true);
    if (on && !t.flat) toast(w, app.engine.scanning > 0 ? tr(L"Ce disque est en cours d'indexation, réessayez dans un instant") : tr(L"Ce dossier n'est pas dans l'index : ses sous-dossiers ne peuvent pas être mis à plat"), true);
}
void openKinds(Win& w, Tab& t, float x, float y) { w.overlay = Overlay::Kinds; w.zoomTab = &t; w.menuX = x; w.menuY = y; w.kindQ.set(L""); w.kindSel = 0; w.kindScroll = w.kindTarget = 0; w.ui.focus = uid(&w, 601); if (t.viaIndex()) runSearch(t, false); }
void runSearch(Tab& t, bool typed) {
    if (!t.viaIndex()) { if (t.res || typed) { t.res = nullptr; t.sel.clear(); t.selVersion++; t.cursorKey = 0; t.target = 0; rebuild(t); } return; }
    SearchReq r; r.text = t.query.s; r.sort = t.rsort; r.desc = t.rdesc; r.flat = t.flat; r.noHidden = !cfg.showHidden; r.noSystem = !cfg.showSystem;
    for (auto& k : t.kinds) if (k == tr(L"Dossier")) r.kinds.push_back("/"); else for (auto& e : extsNamed(k)) r.kinds.push_back(toUtf8(e));
    for (auto& w : app.wins) r.tally |= w->overlay == Overlay::Kinds && w->zoomTab == &t;
    if (!t.everywhere && !t.path.empty()) {
        r.scoped = true; r.scopeVol = t.list.letter; r.scopeId = t.list.dirId; bool known = false;
        { ReadGuard g(app.engine.lock); if (auto* v = app.engine.volume(r.scopeVol)) { if (!v->ntfs) { u32 e = v->findPath(wstring_view(t.path).substr(3)); r.scopeId = e == NONE ? 0 : v->id[e]; } known = r.scopeId && v->find(r.scopeId) != NONE; } }
        if (!known) { if (t.loaded) t.flat = false; t.res = nullptr; rebuild(t); return; }  // dossier non indexé : filtre local
    }
    if (typed) { t.target = t.scroll = 0; t.sel.clear(); t.selVersion++; t.cursorKey = 0; }
    t.resAt = nowMs(); searcher.post(t.id, r);
    if (auto res = searcher.take(t.id, typed ? 16 : 0)) { t.res = res; t.resVersion = res->version; restoreCursor(t); }  // presque toujours prêt dans la même image
}
void poll(Win& w, Tab& t) {
    double now = nowMs();
    if (t.job && t.job->done()) { takeList(t); if (t.viaIndex() && !t.res) runSearch(t, false); }
    if (t.refreshAt && now >= t.refreshAt) refresh(t);
    if (!t.subs.empty()) {
        bool ch = false; for (auto& [k, s] : t.subs) if (s.job && s.job->done()) { s.items = std::move(s.job->l.items); s.loaded = ch = true; s.job = nullptr; }
        if (ch) rebuild(t);
    }
    if (t.viaIndex()) {
        if (auto r = searcher.take(t.id, 0)) { t.res = r; t.resVersion = r->version; restoreCursor(t); }
        else if (t.resVersion != app.engine.version && now - t.resAt > 1000 && !searcher.busy(t.id)) runSearch(t, false);
    }
    // tailles de dossiers instantanées, fournies par l'index
    if (t.loaded && !t.res && t.list.letter && cfg.folderSize < 2 && t.sizeVersion != app.engine.version && now - t.sizeAt > 400) {
        t.sizeVersion = app.engine.version; t.sizeAt = now; bool ch = false;
        ReadGuard g(app.engine.lock);
        if (auto* v = app.engine.volume(t.list.letter); v && (v->ntfs || !cfg.folderSize)) {
            u32 here = v->ntfs || t.path.size() < 3 ? NONE : v->findPath(wstring_view(t.path).substr(3));  // hors NTFS, l'index a ses propres numéros
            for (auto& i : t.list.items) if (i.dir) {
                u32 e = v->ntfs ? v->find(i.id) : i.depth ? v->findPath(wstring_view(i.target).substr(3)) : here == NONE ? NONE : v->child(v->id[here], toUtf8(i.name)); if (e == NONE || !(v->attr[e] & A_DIR) || v->attr[e] & A_LOCKED) continue;
                if (!i.sized || v->size[e] != i.size || v->files[e] != i.files) i.size = v->size[e], i.files = v->files[e], i.sized = ch = true;
            }
        }
        if (ch && t.sort == Sort::Size && !t.refreshing) { sortOrder(t); restoreCursor(t); }
    }
    if (t.wantRename && t.loaded && !t.sel.empty() && !t.renaming && t.wantSelect.empty()) { t.wantRename = false; startRename(w, t); }
}

// ================================================================ sélection
void reveal(Tab& t, int i) {
    if (i < 0 || t.viewH <= 0) return;
    float y = (i / std::max(1, t.cols)) * t.rowH;
    if (y < t.target) t.target = y; else if (y + t.rowH > t.target + t.viewH) t.target = y + t.rowH - t.viewH;
}
void selectOnly(Tab& t, int i) { t.sel.clear(); if (i >= 0 && i < rowCount(t)) { t.sel.insert(rowKey(t, i)); t.cursor = t.anchor = i; t.cursorKey = rowKey(t, i); } t.selVersion++; }
void setCursor(Tab& t, int i, bool extend, bool keep) {
    int n = rowCount(t); if (!n) return; i = std::clamp(i, 0, n - 1);
    if (extend) {
        if (t.anchor < 0) t.anchor = std::max(0, t.cursor);
        if (!keep) t.sel.clear();
        for (int k = std::min(i, t.anchor); k <= std::max(i, t.anchor); k++) t.sel.insert(rowKey(t, k));
        t.cursor = i; t.cursorKey = rowKey(t, i); t.selVersion++;
    } else selectOnly(t, i);
    reveal(t, i);
}
vector<wstring> selectedPaths(const Tab& t) {
    vector<wstring> v; if (t.sel.empty()) return v;
    for (int i = 0, n = rowCount(t); i < n && v.size() < t.sel.size(); i++) if (t.sel.count(rowKey(t, i))) v.push_back(rowAt(t, i).path);
    return v;
}

// ================================================================ panneaux
void eachPanel(Node* n, const std::function<void(Panel&)>& f) { if (!n) return; if (n->panel) f(*n->panel); else { eachPanel(n->a.get(), f); eachPanel(n->b.get(), f); } }
static Node* findNode(Node* n, Panel* p) { if (!n) return nullptr; if (n->panel) return n->panel.get() == p ? n : nullptr; if (auto* x = findNode(n->a.get(), p)) return x; return findNode(n->b.get(), p); }
static Node* findParent(Node* n, Node* c) { if (!n || n->panel) return nullptr; if (n->a.get() == c || n->b.get() == c) return n; if (auto* x = findParent(n->a.get(), c)) return x; return findParent(n->b.get(), c); }
static void dropPanel(Win& w, Panel* p) {
    Node* n = findNode(w.root.get(), p); Node* par = findParent(w.root.get(), n);
    if (!par) { w.closing = true; return; }
    auto keep = std::move(par->a.get() == n ? par->b : par->a); *par = std::move(*keep);
    Panel* first = nullptr; bool alive = false; eachPanel(w.root.get(), [&](Panel& q) { if (!first) first = &q; if (&q == w.focus) alive = true; });
    if (!alive) { Panel* near_ = nullptr; eachPanel(par, [&](Panel& q) { if (!near_) near_ = &q; }); w.focus = near_ ? near_ : first; }
}
void closeTab(Win& w, Panel& p, int i) {
    p.tabs.erase(p.tabs.begin() + i);
    if (p.tabs.empty()) { dropPanel(w, &p); return; }
    if (p.cur > i || p.cur >= (int)p.tabs.size()) p.cur--;
}
Panel* split(Win& w, Panel* p, int side, std::unique_ptr<Tab> t) {
    Node* n = findNode(w.root.get(), p); if (!n) return nullptr;
    auto old = std::make_unique<Node>(), neu = std::make_unique<Node>();
    old->panel = std::move(n->panel); neu->panel = std::make_unique<Panel>(); neu->panel->tabs.push_back(std::move(t)); Panel* r = neu->panel.get();
    n->horiz = side < 2; n->ratio = .5f; bool first = side == 0 || side == 2;
    n->a = std::move(first ? neu : old); n->b = std::move(first ? old : neu); w.focus = r; return r;
}
void closeTabs(Win& w, Panel& p, int from, int to) {
    for (int i = (int)p.tabs.size() - 1; i >= 0; i--) if (i < from || i >= to) p.tabs.erase(p.tabs.begin() + i);
    if (p.tabs.empty() && !w.root->panel) { dropPanel(w, &p); return; }
    if (p.tabs.empty()) p.tabs.push_back(newTab(L""));  // dernier panneau : on garde la fenêtre ouverte sur l'accueil
    p.cur = std::min(p.cur, (int)p.tabs.size() - 1);
}
std::unique_ptr<Tab> cloneTab(const Tab& o) {
    auto t = newTab(o.path); t->view = o.view; t->icon = o.icon; t->sort = o.sort; t->desc = o.desc; t->rsort = o.rsort; t->rdesc = o.rdesc; t->query = o.query; t->everywhere = o.everywhere; t->flat = o.flat; t->kinds = o.kinds; t->back = o.back; t->fwd = o.fwd;
    rebuild(*t); if (t->viaIndex()) runSearch(*t, false); return t;
}
void moveTab(Win& src, Panel* from, int idx, Win& dst, Panel* to, int zone, int at, bool copy) {  // zone 4 = dans la barre d'onglets
    if (idx < 0 || idx >= (int)from->tabs.size()) return;
    if (copy) {
        auto t = cloneTab(*from->tabs[idx]); if (zone != 4) { split(dst, to, zone, std::move(t)); return; }
        at = std::clamp(at, 0, (int)to->tabs.size()); to->tabs.insert(to->tabs.begin() + at, std::move(t)); to->cur = at; dst.focus = to; return;
    }
    if ((from == to && from->tabs.size() == 1 && zone != 4)) return;
    auto t = std::move(from->tabs[idx]); from->tabs.erase(from->tabs.begin() + idx);
    if (from == to && zone == 4 && at > idx) at--;
    if (!from->tabs.empty()) from->cur = std::clamp(from->cur > idx ? from->cur - 1 : from->cur, 0, (int)from->tabs.size() - 1);
    if (zone == 4) { at = std::clamp(at, 0, (int)to->tabs.size()); to->tabs.insert(to->tabs.begin() + at, std::move(t)); to->cur = at; dst.focus = to; }
    else split(dst, to, zone, std::move(t));
    if (from->tabs.empty()) { Panel* f = dst.focus; dropPanel(src, from); if (&src == &dst) dst.focus = f; }
}

// ================================================================ divers
void invalidate(Win& w) { InvalidateRect(w.h, nullptr, FALSE); }
void invalidateAll() { for (auto& w : app.wins) invalidate(*w); }
void toast(Win& w, const wstring& s, bool err) { w.toast = s; w.toastAt = nowMs(); w.toastErr = err; invalidate(w); }
bool isBookmark(const wstring& p) { return std::any_of(app.bookmarks.begin(), app.bookmarks.end(), [&](auto& b) { return same(b, p); }); }
void toggleBookmark(const wstring& p) { if (p.empty()) return; if (isBookmark(p)) std::erase_if(app.bookmarks, [&](auto& b) { return same(b, p); }); else app.bookmarks.push_back(p); saveSession(); }
void refreshDrives() {
    static std::atomic<bool> first{true}, busy{false};
    if (busy.exchange(true)) return;  // un serveur éteint peut faire attendre longtemps
    std::thread([] {
        auto post = [](bool quick) { auto* d = new vector<Drive>(listDrives(quick)); if (!PostMessageW(wakeWnd, WM_APP_WAKE, 1, (LPARAM)d)) delete d; };
        (void)CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED); if (first.exchange(false)) post(true); post(false); CoUninitialize(); busy = false;
    }).detach();
}
void turboIndex(Win& w) {
    HWND h = w.h;
    std::thread([h] {
        (void)CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED); double t = nowMs(); wstring err; bool ok = app.engine.turbo(h, err); double d = (nowMs() - t) / 1000;
        wchar_t b[200]; swprintf_s(b, ok ? tr(L"Index reconstruit depuis la MFT en %.1f s") : tr(L"Indexation turbo impossible"), d);
        auto* s = new wstring(b); if (!ok && !err.empty()) *s += L" : " + err;
        if (!PostMessageW(h, WM_APP_WAKE, ok ? 2 : 3, (LPARAM)s)) delete s;
    }).detach();
    toast(w, tr(L"Lecture de la table NTFS en cours..."));
}

// ================================================================ fichiers
void paste(Win& w, Tab& t) {
    vector<wstring> f; bool cut; if (t.path.empty() || !pasteFrom(w, f, cut)) return;
    app.cut.clear(); t.wantSelect.clear(); for (auto& x : f) t.wantSelect.push_back(leafOf(x));
    t.jobAt = nowMs(); runOp(w, cut ? Op::Move : Op::Copy, f, t.path);
}
void remove(Win& w, Tab& t, bool forever) { runOp(w, forever ? Op::Erase : Op::Recycle, selectedPaths(t)); }
DWORD dropEffect(const vector<wstring>& f, const wstring& dir, DWORD k) {
    if (f.empty() || dir.empty()) return DROPEFFECT_NONE;
    for (auto& x : f) if (same(x, dir) || (dir.size() > x.size() && dir[x.size()] == L'\\' && same(dir.substr(0, x.size()), x))) return DROPEFFECT_NONE;  // dossier dans lui-même
    DWORD e = k & MK_CONTROL ? DROPEFFECT_COPY : k & MK_SHIFT ? DROPEFFECT_MOVE : isRemote(f[0]) || isRemote(dir) ? (remoteRoot(f[0]) == remoteRoot(dir) ? DROPEFFECT_MOVE : DROPEFFECT_COPY) : towupper(f[0][0]) == towupper(dir[0]) ? DROPEFFECT_MOVE : DROPEFFECT_COPY;
    if (e == DROPEFFECT_MOVE && same(parentOf(f[0]), dir)) return DROPEFFECT_NONE;
    return e;
}
void dropFiles(Win& w, const vector<wstring>& f, const wstring& dir, DWORD k) { DWORD e = dropEffect(f, dir, k); if (e) runOp(w, e == DROPEFFECT_MOVE ? Op::Move : Op::Copy, f, dir); }

void openDropped(Win& w, Panel* to, int zone, const vector<wstring>& dirs) {
    if (!to || dirs.empty()) return; size_t i = 0; int first = to->cur + 1;
    if (zone < 4) { to = split(w, to, zone, newTab(dirs[i++])); first = 0; if (!to) return; }
    for (; i < dirs.size() && i < 15; i++) openTab(w, *to, dirs[i]);
    to->cur = std::clamp(first, 0, (int)to->tabs.size() - 1); w.focus = to;
}
static void create(Win& w, Tab& t, bool dir) {
    if (t.path.empty()) return; wstring base = dir ? tr(L"Nouveau dossier") : tr(L"Nouveau fichier"), ext = dir ? L"" : L".txt", n, p; DWORD e = 0;
    if (isRemote(t.path)) { if (!t.list.offline && !zipLocked(w, t.path)) remoteCreate(w, t.path, base + ext, dir); return; }
    for (int i = 1; i < 1000; i++) {
        n = base + (i > 1 ? L" (" + std::to_wstring(i) + L")" : L"") + ext; p = joinPath(t.path, n); e = 0;
        if (dir) { if (CreateDirectoryW(p.c_str(), nullptr)) break; e = GetLastError(); }
        else { Handle h(CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr)); if (h) break; e = GetLastError(); }
        if (e != ERROR_ALREADY_EXISTS && e != ERROR_FILE_EXISTS) break;
    }
    if (e) { toast(w, trf(L"Création impossible : {}", {lastErrorText(e)}), true); return; }
    while (clearStep(t)) {}
    t.wantSelect = {n}; t.wantRename = true; refresh(t);
}
void startRename(Win& w, Tab& t) {
    if (zipLocked(w, t.path)) return; if (t.sel.size() > 1) { openBatchRename(w); return; }
    if (t.sel.empty()) return; u64 k = *t.sel.begin();
    if (t.cursorKey != k) t.cursorKey = k, restoreCursor(t);
    if (t.cursor < 0 || t.cursor >= rowCount(t)) return;
    Row r = rowAt(t, t.cursor); t.renaming = k; t.rename.set(isLink(r) ? withoutExt(r.name) : isRemote(r.path) ? prettyName(r.name) : r.name); t.rename.anchor = 0; t.rename.caret = (int)(r.isDir ? r.name : withoutExt(r.name)).size();
    w.ui.focus = uid(&t, 77); reveal(t, t.cursor);
}
void commitRename(Win& w, Tab& t) {
    u64 k = t.renaming; t.renaming = 0; w.ui.focus = 0; if (t.cursor < 0 || t.cursor >= rowCount(t) || rowKey(t, t.cursor) != k) return;
    Row r = rowAt(t, t.cursor); wstring n = t.rename.s;
    if (isRemote(r.path)) {  // seul « / » est interdit
        if (n.empty() || n == prettyName(r.name)) return; if (n.find(L'/') != wstring::npos || n == L"." || n == L"..") { toast(w, tr(L"Un nom ne peut pas contenir /"), true); return; }
        remoteRename(w, r.path, nameFromServer(toUtf8(n))); return;
    }
    while (!n.empty() && (n.back() == L' ' || n.back() == L'.')) n.pop_back();
    if (!n.empty() && isLink(r)) n += r.name.substr(withoutExt(r.name).size());  // extension masquée : on la garde, sinon le raccourci serait cassé
    if (n.empty() || n == r.name) return;
    if (n.find_first_of(L"\\/:*?\"<>|") != wstring::npos) { toast(w, tr(L"Un nom ne peut pas contenir \\ / : * ? \" < > |"), true); return; }
    if (!MoveFileW(r.path.c_str(), joinPath(r.dir, n).c_str())) { toast(w, trf(L"Renommage impossible : {}", {lastErrorText(GetLastError())}), true); return; }
    if (!t.res) t.wantSelect = {n}, refresh(t);
}

// ================================================================ renommage par lot
void openBatchRename(Win& w) {
    Tab& t = w.tab(); w.brPaths.clear(); w.brInfo.clear(); for (int i = 0, n = rowCount(t); i < n && w.brPaths.size() < t.sel.size(); i++) if (t.sel.count(rowKey(t, i))) { Row r = rowAt(t, i); w.brPaths.push_back(r.path); w.brInfo.push_back({r.isDir, r.mtime}); } if (w.brPaths.empty()) return;
    w.brFind.set(L""); w.brRepl.set(L""); w.brTpl.set(tr(L"{nom}")); w.brScroll = w.brTarget = 0; w.overlay = Overlay::BatchRename; w.ui.focus = uid(&w, 301); }
vector<wstring> batchNames(Win& w, bool& ok) {
    vector<wstring> v; ok = true; int n = 1; std::unordered_set<wstring> seen;
    for (auto& p : w.brPaths) {
        wstring leaf = leafOf(p); auto [dir, mtime] = w.brInfo[v.size()];
        wstring base = dir ? leaf : withoutExt(leaf), ext = leaf.substr(base.size()), o;
        if (!w.brFind.s.empty()) for (size_t i = 0; (i = base.find(w.brFind.s, i)) != wstring::npos; i += w.brRepl.s.size()) base.replace(i, w.brFind.s.size(), w.brRepl.s);
        const wstring& t = w.brTpl.s;
        for (size_t i = 0; i < t.size();) {
            size_t e = t[i] == L'{' ? t.find(L'}', i) : wstring::npos;
            if (e == wstring::npos) { o += t[i++]; continue; }
            wstring k = foldWide(t.substr(i + 1, e - i - 1)); i = e + 1;
            if (k == L"nom" || k == L"name") o += base;
            else if (k[0] == L'n') { int d = k.size() > 2 ? _wtoi(k.c_str() + 2) : 1; wchar_t b[32]; swprintf_s(b, L"%0*d", std::clamp(d, 1, 9), n); o += b; }
            else if (k == L"date") { wstring s = fmtDate(mtime); if (s.size() > 9) o += s.substr(6, 4) + L"-" + s.substr(3, 2) + L"-" + s.substr(0, 2); }
        }
        o += ext; n++;
        if (o == ext || o.find_first_of(isRemote(p) ? L"\\/" : L"\\/:*?\"<>|") != wstring::npos || !seen.insert(keyOf(parentOf(p) + L"\\" + o)).second) ok = false;
        v.push_back(o);
    }
    return v;
}
void applyBatchRename(Win& w) {
    bool ok; auto names = batchNames(w, ok); if (!ok) return;
    if (isRemote(w.brPaths[0])) { vector<std::pair<wstring, wstring>> v; for (size_t i = 0; i < names.size(); i++) if (leafOf(w.brPaths[i]) != names[i]) v.push_back({w.brPaths[i], names[i]}); w.overlay = Overlay::None; w.ui.focus = 0; remoteBatch(w, std::move(v)); return; }
    // deux passes : « a→b, b→a » fonctionne, et rien n'est jamais écrasé
    vector<std::pair<wstring, wstring>> step; int fail = 0; Tab& t = w.tab(); t.wantSelect.clear();
    for (size_t i = 0; i < names.size(); i++) {
        auto& p = w.brPaths[i]; if (leafOf(p) == names[i]) continue;
        wstring tmp = joinPath(parentOf(p), L"~filo" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(i));
        if (MoveFileW(p.c_str(), tmp.c_str())) step.push_back({tmp, p + L"|" + names[i]}); else fail++;
    }
    int done = 0;
    for (auto& [tmp, info] : step) {
        size_t s = info.rfind(L'|'); wstring old = info.substr(0, s), neu = info.substr(s + 1);
        if (MoveFileW(tmp.c_str(), joinPath(parentOf(old), neu).c_str())) done++, t.wantSelect.push_back(neu); else { MoveFileW(tmp.c_str(), old.c_str()); fail++; }
    }
    w.overlay = Overlay::None; w.ui.focus = 0; refresh(t);
    toast(w, trf(L"{} élément(s) renommé(s)", {std::to_wstring(done)}) + (fail ? trf(L", {} échec(s)", {std::to_wstring(fail)}) : L""), fail > 0);
}

// ================================================================ menus
void openMenu(Win& w, vector<MenuItem> m, float x, float y) { w.menu = std::move(m); w.menuFilter.set(L""); w.menuSel = -1; w.menuX = x; w.menuY = y; w.overlay = Overlay::Menu; w.ui.focus = uid(&w, 201); invalidate(w); }
void fileMenu(Win& w, Tab& t, float x, float y, bool bg) {
    if (t.path.empty() && !t.res) return;
    vector<MenuItem> m; auto sep = [&] { m.push_back({.sep = true}); }; Win* W = &w; Tab* T = &t;
    auto paths = bg ? vector<wstring>{} : selectedPaths(t); Row r; if (!paths.empty() && t.cursor >= 0 && t.cursor < rowCount(t)) r = rowAt(t, t.cursor);
    POINT sp{(LONG)(x * w.scale), (LONG)(y * w.scale)}; ClientToScreen(w.h, &sp); wstring folder = t.path; const bool remote = isRemote(folder);
    if (!paths.empty()) {
        bool one = paths.size() == 1; wstring p0 = paths[0];
        m.push_back({L"", tr(L"Ouvrir"), L"Entrée", [=] { for (size_t i = 0; i < paths.size() && i < 15; i++) if (one && r.isDir) navigate(*T, p0); else openFile(*W, paths[i]); }});
        if (r.isDir) {
            m.push_back({IC_ADD, tr(L"Ouvrir dans un nouvel onglet"), L"Ctrl+Entrée|Clic milieu", [=] { openTab(*W, *W->focus, p0); }});
            m.push_back({IC_SPLITR, tr(L"Ouvrir dans un panneau à côté"), L"", [=] { split(*W, W->focus, 1, newTab(p0)); }});
            if (!t.res && (t.view == View::Details || t.view == View::List)) m.push_back({IC_TREE, r.open ? tr(L"Replier") : tr(L"Déplier sur place"), L"Ctrl+E", [=] { toggleExpand(*W, *T, p0); }});
        }
        if (t.res) m.push_back({IC_FOLDER, tr(L"Afficher dans son dossier"), L"", [=] { openTab(*W, *W->focus, r.dir); Tab& n = W->tab(); n.wantSelect = {r.name}; refresh(n); }});
        sep();
        m.push_back({IC_CUT, tr(L"Couper"), L"Ctrl+X", [=] { copyPaths(*W, paths, true); }});
        m.push_back({IC_COPY, tr(L"Copier"), L"Ctrl+C", [=] { copyPaths(*W, paths, false); }});
        if (one && r.isDir) m.push_back({IC_PASTE, tr(L"Coller dans ce dossier"), L"", [=] { vector<wstring> f; bool c; if (pasteFrom(*W, f, c)) runOp(*W, c ? Op::Move : Op::Copy, f, p0); }, false, pasteReady()});
        m.push_back({IC_LINK, one ? tr(L"Copier le chemin") : tr(L"Copier les chemins"), L"Ctrl+Maj+C", [=] { wstring s; for (auto& p : paths) s += (s.empty() ? L"" : L"\r\n") + toUrl(p); clipSetText(W->h, s); toast(*W, tr(L"Chemin copié")); }});
        if (std::none_of(paths.begin(), paths.end(), [](auto& p) { return isRemote(p); })) {
            const bool zips = paths.size() <= 50 && std::all_of(paths.begin(), paths.end(), [](auto& p) { DWORD a = GetFileAttributesW(p.c_str()); return extOf(p) == L"zip" && a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY); });
            if (zips) m.push_back({IC_ZIP, tr(L"Extraire ici"), L"", [=] { extractHere(*W, paths); }});
            m.push_back({IC_ZIP, tr(L"Compresser en .zip"), L"", [=] { compressZip(*W, paths); }});
        }
        sep();
        m.push_back({IC_RENAME, one ? tr(L"Renommer") : tr(L"Renommer par lot..."), L"F2", [=] { startRename(*W, *T); }});
        m.push_back({IC_DELETE, tr(L"Supprimer"), L"Suppr", [=] { runOp(*W, Op::Recycle, paths); }, false, true, true});
        sep();
        if (one && r.isDir) { m.push_back({isBookmark(p0) ? IC_STARF : IC_STAR, isBookmark(p0) ? tr(L"Retirer des signets") : tr(L"Ajouter aux signets"), L"", [=] { toggleBookmark(p0); }}); if (!remote || p0[0] == L's') m.push_back({IC_TERMINAL, tr(L"Ouvrir un terminal ici"), L"", [=] { remote ? remoteTerminal(*W, p0) : openTerminal(p0); }}); }
        if (one && remote && !isZip(p0)) { m.push_back({IC_PROPS, tr(L"Droits..."), L"Alt+Entrée", [=] { remoteMode(*W, p0, r.mode); }}); } else
        if (one && (r.ext == L"exe" || r.ext == L"msi" || r.ext == L"bat" || r.ext == L"cmd")) m.push_back({L"", tr(L"Exécuter en administrateur"), L"", [=] { openPath(W->h, p0, L"runas"); }});
        if (one && !remote) m.push_back({IC_PROPS, tr(L"Propriétés"), L"Alt+Entrée", [=] { showProperties(W->h, p0); }});
    } else {
        m.push_back({IC_NEWFOLDER, tr(L"Nouveau dossier"), L"Ctrl+Maj+N", [=] { create(*W, *T, true); }});
        m.push_back({IC_DOC, tr(L"Nouveau fichier texte"), L"", [=] { create(*W, *T, false); }});
        m.push_back({IC_PASTE, tr(L"Coller"), L"Ctrl+V", [=] { paste(*W, *T); }, false, pasteReady()});
        sep();
        static const struct { const wchar_t* n; Sort s; bool desc; } S[] = {{L"Trier par nom", Sort::Name, false}, {L"Trier par date", Sort::Date, true}, {L"Trier par type", Sort::Type, false}, {L"Trier par taille", Sort::Size, true}, {L"Trier par dossier", Sort::Path, false}};
        for (auto& s : S) { if (s.s == Sort::Path && !t.res) continue; bool res = t.res != nullptr, on = (res ? t.rsort : t.sort) == s.s, down = res ? t.rdesc : t.desc; m.push_back({.icon = IC_SORT, .label = wstring(tr(s.n)) + (on ? down ? tr(L" (décroissant)") : tr(L" (croissant)") : L""), .fn = [=, &s] { bool d = on ? !down : s.desc; if (res) T->rdesc = d, T->rsort = s.s, runSearch(*T, false); else T->desc = d, T->sort = s.s, rebuild(*T); }, .on = on}); }
        sep(); auto flag = [&](const wchar_t* l, const wchar_t* k, bool Settings::*b) { m.push_back({.label = l, .keys = k, .fn = [=] { cfg.*b = !(cfg.*b); applySettings(); saveSettings(); }, .on = cfg.*b}); };
        flag(tr(L"Extensions des fichiers"), L"", &Settings::showExt); flag(tr(L"Fichiers cachés"), L"Ctrl+H", &Settings::showHidden); flag(tr(L"Fichiers système"), L"", &Settings::showSystem); flag(tr(L"Récents en tête"), L"", &Settings::recentFirst); sep();
        m.push_back({IC_REFRESH, tr(L"Actualiser"), L"F5", [=] { refresh(*T); }});
        if (canCompare(w)) m.push_back({IC_SPLITR, tr(L"Comparer avec le panneau voisin"), L"", [=] { compareFolders(*W); }});
        if (!remote || folder[0] == L's') m.push_back({IC_TERMINAL, tr(L"Ouvrir un terminal ici"), L"", [=] { remote ? remoteTerminal(*W, folder) : openTerminal(folder); }});
        if (remote && !isZip(folder) && !siteOf(folder)) m.push_back({IC_ADD, tr(L"Enregistrer ce serveur..."), L"", [=] { editServer(*W, -2); }});
        m.push_back({isBookmark(folder) ? IC_STARF : IC_STAR, isBookmark(folder) ? tr(L"Retirer des signets") : tr(L"Ajouter aux signets"), L"Ctrl+B", [=] { toggleBookmark(folder); }});
        if (!remote) m.push_back({IC_PROPS, tr(L"Propriétés"), L"", [=] { showProperties(W->h, folder); }});
    }
    if (bg && remote) m.insert(m.begin() + 4, {{.icon = IC_FILTER, .label = tr(L"Filtrer par type..."), .keys = L"Ctrl+K", .fn = [=] { openKinds(*W, *T, x, y); }}, {.sep = true}});
    else if (bg && !t.path.empty()) { m.insert(m.begin() + 4, {{.icon = IC_FLAT, .label = tr(L"Tous les fichiers des sous-dossiers"), .keys = L"Ctrl+Maj+E", .fn = [=] { setFlat(*W, *T, !T->flat); }, .on = t.flat}, {.icon = IC_FILTER, .label = tr(L"Filtrer par type..."), .keys = L"Ctrl+K", .fn = [=] { openKinds(*W, *T, x, y); }}, {.sep = true}}); }
    if (!remote && (!paths.empty() || !t.res)) { sep(); m.push_back({IC_MORE, tr(L"Menu Windows complet..."), L"", [=] { nativeMenu(W->h, sp, paths, folder); }}); }
    openMenu(w, std::move(m), x, y);
}

static void detachTab(Win& w, Panel& p, int i) { if (w.root->panel && p.tabs.size() == 1) return; auto t = std::move(p.tabs[i]); p.tabs[i] = newTab(L""); closeTab(w, p, i); createWindow(nullptr, std::move(t)); }
static void shiftTab(Panel& p, int i, int d) { int j = i + d; if (j < 0 || j >= (int)p.tabs.size()) return; std::swap(p.tabs[i], p.tabs[j]); if (p.cur == i) p.cur = j; else if (p.cur == j) p.cur = i; }
void tabMenu(Win& w, Panel& p, int i, float x, float y) {
    int n = (int)p.tabs.size(); Win* W = &w; Panel* P = &p; vector<MenuItem> m; auto add = [&](const wchar_t* ic, const wchar_t* l, const wchar_t* k, bool en, std::function<void()> f) { m.push_back({ic, l, k, std::move(f), false, en}); }; auto sep = [&] { m.push_back({.sep = true}); };
    add(IC_SHIFTL, tr(L"Décaler à gauche"), L"Ctrl+Maj+PgPréc", i > 0, [=] { shiftTab(*P, i, -1); }); add(IC_SHIFTR, tr(L"Décaler à droite"), L"Ctrl+Maj+PgSuiv", i + 1 < n, [=] { shiftTab(*P, i, 1); }); sep();
    add(IC_COPY, tr(L"Dupliquer"), L"", true, [=] { P->tabs.insert(P->tabs.begin() + i + 1, cloneTab(*P->tabs[i])); P->cur = i + 1; }); add(IC_WINDOW, tr(L"Ouvrir dans une fenêtre"), L"", n > 1 || !w.root->panel, [=] { detachTab(*W, *P, i); }); sep();
    add(IC_CLOSE, tr(L"Fermer"), L"Clic milieu|Ctrl+W|Ctrl+F4", true, [=] { closeTab(*W, *P, i); }); add(nullptr, tr(L"Fermer les autres"), L"", n > 1, [=] { closeTabs(*W, *P, i, i + 1); }); add(nullptr, tr(L"Fermer ceux de droite"), L"", i + 1 < n, [=] { closeTabs(*W, *P, 0, i + 1); }); add(nullptr, tr(L"Fermer tous les onglets"), L"Ctrl+Maj+W", true, [=] { closeTabs(*W, *P, 0, 0); });
    openMenu(w, std::move(m), x, y);
}

// ================================================================ commandes
static void flip(bool Settings::*b) { cfg.*b = !(cfg.*b); applySettings(); saveSettings(); }
const vector<Cmd> commands = {
    {IC_SEARCH, tr(L"Rechercher dans ce dossier"), L"Ctrl+F", 'F', M_CTRL, [](Win& w) { w.tab().everywhere = w.tab().path.empty(); w.ui.focus = uid(&w.tab(), 5); w.tab().query.anchor = 0; w.tab().query.caret = (int)w.tab().query.s.size(); if (w.tab().searching()) runSearch(w.tab(), false); }},
    {IC_GLOBE, tr(L"Rechercher sur tous les disques"), L"Ctrl+Maj+F", 'F', M_CTRL | M_SHIFT, [](Win& w) { w.tab().everywhere = true; w.tab().flat = false; w.ui.focus = uid(&w.tab(), 5); if (w.tab().searching()) runSearch(w.tab(), false); }},
    {IC_FLAT, tr(L"Afficher ou non tous les fichiers des sous-dossiers"), L"Ctrl+Maj+E", 'E', M_CTRL | M_SHIFT, [](Win& w) { setFlat(w, w.tab(), !w.tab().flat); }},
    {IC_FILTER, tr(L"Filtrer par type"), L"Ctrl+K", 'K', M_CTRL, [](Win& w) { Rect r = w.focus->rect; if (!w.tab().path.empty() || w.tab().searching()) openKinds(w, w.tab(), r.r() - 316, r.y + 74); }},
    {IC_RIGHT, tr(L"Aller à..."), L"Ctrl+P", 'P', M_CTRL, [](Win& w) { openPalette(w, L""); }},
    {IC_CMD, tr(L"Palette de commandes"), L"Ctrl+Maj+P", 'P', M_CTRL | M_SHIFT, [](Win& w) { openPalette(w, L">"); }},
    {IC_ADD, tr(L"Nouvel onglet"), L"Ctrl+T", 'T', M_CTRL, [](Win& w) { wstring p = cfg.newTab ? w.tab().path : L""; w.focus->cur = (int)w.focus->tabs.size() - 1; openTab(w, *w.focus, p); }},
    {IC_CLOSE, tr(L"Fermer l'onglet"), L"Ctrl+W|Ctrl+F4", 'W', M_CTRL, [](Win& w) { closeTab(w, *w.focus, w.focus->cur); }},
    {IC_CLOSE, nullptr, L"", VK_F4, M_CTRL, [](Win& w) { closeTab(w, *w.focus, w.focus->cur); }},  // sans nom : second raccourci
    {IC_CLOSE, tr(L"Fermer les autres onglets"), L"", 0, 0, [](Win& w) { closeTabs(w, *w.focus, w.focus->cur, w.focus->cur + 1); }},
    {IC_CLOSE, tr(L"Fermer tous les onglets"), L"Ctrl+Maj+W", 'W', M_CTRL | M_SHIFT, [](Win& w) { closeTabs(w, *w.focus, 0, 0); }},
    {IC_COPY, tr(L"Dupliquer l'onglet"), L"", 0, 0, [](Win& w) { Panel& p = *w.focus; int i = p.cur; p.tabs.insert(p.tabs.begin() + i + 1, cloneTab(*p.tabs[i])); p.cur = i + 1; }},
    {IC_WINDOW, tr(L"Ouvrir l'onglet dans une fenêtre"), L"", 0, 0, [](Win& w) { detachTab(w, *w.focus, w.focus->cur); }},
    {IC_SHIFTL, tr(L"Décaler l'onglet à gauche"), L"Ctrl+Maj+PgPréc", VK_PRIOR, M_CTRL | M_SHIFT, [](Win& w) { shiftTab(*w.focus, w.focus->cur, -1); }},
    {IC_SHIFTR, tr(L"Décaler l'onglet à droite"), L"Ctrl+Maj+PgSuiv", VK_NEXT, M_CTRL | M_SHIFT, [](Win& w) { shiftTab(*w.focus, w.focus->cur, 1); }},
    {IC_GEAR, tr(L"Options"), L"Ctrl+,", VK_OEM_COMMA, M_CTRL, [](Win& w) { openOptions(w); }},
    {IC_RIGHT, tr(L"Onglet suivant"), L"Ctrl+Tab", VK_TAB, M_CTRL, [](Win& w) { w.focus->cur = (w.focus->cur + 1) % (int)w.focus->tabs.size(); }},
    {IC_BACK, tr(L"Onglet précédent"), L"Ctrl+Maj+Tab", VK_TAB, M_CTRL | M_SHIFT, [](Win& w) { int n = (int)w.focus->tabs.size(); w.focus->cur = (w.focus->cur + n - 1) % n; }},
    {IC_WINDOW, tr(L"Nouvelle fenêtre"), L"Ctrl+N", 'N', M_CTRL, [](Win& w) { wstring p = w.tab().path; w.deferred.push_back([p] { createWindow(&p); }); }},
    {IC_SPLITR, tr(L"Diviser à droite"), L"Ctrl+D", 'D', M_CTRL, [](Win& w) { split(w, w.focus, 1, newTab(w.tab().path)); }},
    {IC_SPLITB, tr(L"Diviser en bas"), L"Ctrl+Maj+D", 'D', M_CTRL | M_SHIFT, [](Win& w) { split(w, w.focus, 3, newTab(w.tab().path)); }},
    {IC_RIGHT, tr(L"Panneau suivant"), L"F6", VK_F6, 0, [](Win& w) { vector<Panel*> v; eachPanel(w.root.get(), [&](Panel& p) { v.push_back(&p); }); auto i = std::find(v.begin(), v.end(), w.focus) - v.begin(); w.focus = v[(i + 1) % v.size()]; w.ui.focus = 0; }},
    {IC_SPLITR, tr(L"Comparer avec le panneau voisin"), L"", 0, 0, [](Win& w) { compareFolders(w); }},
    {IC_PANE, tr(L"Afficher ou masquer la barre latérale"), L"Ctrl+Maj+B", 'B', M_CTRL | M_SHIFT, [](Win& w) { w.sidebar = !w.sidebar; }},
    {IC_INFO, tr(L"Afficher ou masquer l'inspecteur"), L"Espace", VK_SPACE, 0, [](Win& w) { w.inspector = !w.inspector; }},
    {IC_LIST, tr(L"Vue détails"), L"Ctrl+1", '1', M_CTRL, [](Win& w) { setZoom(w.tab(), 0); }},
    {IC_SORT, tr(L"Voir ce qui prend de la place"), L"", 0, 0, [](Win& w) { spaceView(w.tab()); }},
    {IC_GRID, tr(L"Vue icônes"), L"Ctrl+2", '2', M_CTRL, [](Win& w) { setZoom(w.tab(), w.tab().view == View::Grid ? zoomOf(w.tab()) : 30 + (w.tab().icon - 48) / 208 * 70); }},
    {IC_ROWS, tr(L"Vue liste"), L"Ctrl+3", '3', M_CTRL, [](Win& w) { setZoom(w.tab(), 10); }},
    {IC_COLUMNS, tr(L"Vue colonnes"), L"Ctrl+4", '4', M_CTRL, [](Win& w) { setZoom(w.tab(), 20); }},
    {IC_TREE, tr(L"Déplier ou replier le dossier sur place"), L"Ctrl+E", 'E', M_CTRL, [](Win& w) { Tab& t = w.tab(); if (t.cursor >= 0 && t.cursor < rowCount(t)) if (Row r = rowAt(t, t.cursor); r.isDir) toggleExpand(w, t, r.path); }, true},
    {IC_ADD, tr(L"Ouvrir la sélection dans de nouveaux onglets"), L"Ctrl+Entrée", VK_RETURN, M_CTRL, [](Win& w) { Tab& t = w.tab(); vector<wstring> d; for (int i = 0, n = rowCount(t); i < n && d.size() < 15; i++) if (t.sel.count(rowKey(t, i))) if (Row r = rowAt(t, i); r.isDir) d.push_back(r.path); for (auto& p : d) openTab(w, *w.focus, p); }, true},
    {L"", tr(L"Afficher ou masquer les extensions"), L"", 0, 0, [](Win&) { flip(&Settings::showExt); }},
    {L"", tr(L"Afficher ou masquer les fichiers système"), L"", 0, 0, [](Win&) { flip(&Settings::showSystem); }},
    {IC_CLOCK, tr(L"Placer ou non les récents en tête"), L"", 0, 0, [](Win&) { flip(&Settings::recentFirst); }},
    {L"", tr(L"Afficher ou masquer les fichiers cachés"), L"Ctrl+H", 'H', M_CTRL, [](Win&) { flip(&Settings::showHidden); }},
    {IC_BACK, tr(L"Précédent"), L"Alt+Gauche", VK_LEFT, M_ALT, [](Win& w) { goBack(w.tab()); }},
    {IC_FWD, tr(L"Suivant"), L"Alt+Droite", VK_RIGHT, M_ALT, [](Win& w) { goFwd(w.tab()); }},
    {IC_UP, tr(L"Dossier parent"), L"Alt+Haut", VK_UP, M_ALT, [](Win& w) { goUp(w.tab()); }},
    {IC_HOME, tr(L"Accueil"), L"Alt+Origine", VK_HOME, M_ALT, [](Win& w) { navigate(w.tab(), L""); }},
    {IC_RENAME, tr(L"Modifier l'adresse"), L"Ctrl+L", 'L', M_CTRL, [](Win& w) { Tab& t = w.tab(); t.editPath = true; t.pathEdit.set(toUrl(t.path), true); w.ui.focus = uid(&t, 4); }},
    {IC_GLOBE, tr(L"Ajouter un serveur (SFTP, FTP)"), L"", 0, 0, [](Win& w) { editServer(w, -1); }},
    {IC_NET, tr(L"Connecter un lecteur réseau..."), L"", 0, 0, [](Win& w) { connectDrive(w); }},
    {IC_REFRESH, tr(L"Actualiser"), L"F5", VK_F5, 0, [](Win& w) { refresh(w.tab()); if (w.tab().viaIndex()) runSearch(w.tab(), false); }},
    {IC_NEWFOLDER, tr(L"Nouveau dossier"), L"Ctrl+Maj+N", 'N', M_CTRL | M_SHIFT, [](Win& w) { create(w, w.tab(), true); }},
    {IC_STAR, tr(L"Ajouter ou retirer le signet du dossier"), L"Ctrl+B", 'B', M_CTRL, [](Win& w) { toggleBookmark(w.tab().path); }},
    {IC_TERMINAL, tr(L"Ouvrir un terminal ici"), L"", 0, 0, [](Win& w) { auto& p = w.tab().path; if (isZip(p)) openTerminal(parentOf(zipFile(p))); else if (isRemote(p)) remoteTerminal(w, p); else if (!p.empty()) openTerminal(p); }},
    {IC_RENAME, tr(L"Renommer"), L"F2", VK_F2, 0, [](Win& w) { startRename(w, w.tab()); }, true},
    {IC_COPY, tr(L"Copier"), L"Ctrl+C", 'C', M_CTRL, [](Win& w) { copyPaths(w, selectedPaths(w.tab()), false); }, true},
    {IC_CUT, tr(L"Couper"), L"Ctrl+X", 'X', M_CTRL, [](Win& w) { copyPaths(w, selectedPaths(w.tab()), true); }, true},
    {IC_PASTE, tr(L"Coller"), L"Ctrl+V", 'V', M_CTRL, [](Win& w) { paste(w, w.tab()); }, true},
    {IC_LINK, tr(L"Copier le chemin"), L"Ctrl+Maj+C", 'C', M_CTRL | M_SHIFT, [](Win& w) { wstring s; for (auto& p : selectedPaths(w.tab())) s += (s.empty() ? L"" : L"\r\n") + toUrl(p); if (s.empty()) s = toUrl(w.tab().path); clipSetText(w.h, s); toast(w, tr(L"Chemin copié")); }, true},
    {IC_DELETE, tr(L"Supprimer (corbeille)"), L"Suppr", VK_DELETE, 0, [](Win& w) { remove(w, w.tab(), false); }, true},
    {IC_DELETE, tr(L"Supprimer définitivement"), L"Maj+Suppr", VK_DELETE, M_SHIFT, [](Win& w) { remove(w, w.tab(), true); }, true},
    {IC_CHECK, tr(L"Tout sélectionner"), L"Ctrl+A", 'A', M_CTRL, [](Win& w) { Tab& t = w.tab(); t.sel.clear(); int n = rowCount(t); t.sel.reserve(n); for (int i = 0; i < n; i++) t.sel.insert(rowKey(t, i)); t.selVersion++; }, true},
    {IC_PROPS, tr(L"Propriétés"), L"Alt+Entrée", VK_RETURN, M_ALT, [](Win& w) { Tab& t = w.tab(); if (isRemote(t.path)) { if (!isZip(t.path) && t.cursor >= 0 && t.cursor < rowCount(t) && !t.sel.empty()) { Row r = rowAt(t, t.cursor); remoteMode(w, r.path, r.mode); } return; } auto p = selectedPaths(t); if (p.empty()) p.push_back(w.tab().path); if (!p[0].empty()) w.deferred.push_back([h = w.h, s = p[0]] { showProperties(h, s); }); }, true},
    {IC_THEME, tr(L"Thème clair / sombre"), L"", 0, 0, [](Win&) { cfg.system = false; cfg.scheme = th.dark ? cfg.light : cfg.dark; applySettings(); saveSettings(); }},
    {IC_THEME, tr(L"Changer la couleur d'accent"), L"", 0, 0, [](Win&) { static const u32 C[] = {0x2E8BC9, 0xF2A626, 0x8B6CEF, 0x2FA572, 0xE0607E}; int i = 0; for (int k = 0; k < 5; k++) if (C[k] == (u32)cfg.accent) i = k; cfg.accent = (int)C[(i + 1) % 5]; applySettings(); saveSettings(); }},
    {IC_NET, tr(L"Activer ou désactiver l'index des lecteurs réseau"), L"", 0, 0, [](Win& w) {
        app.engine.network = !app.engine.network; toast(w, app.engine.network ? tr(L"Les lecteurs réseau sont indexés") : tr(L"Les lecteurs réseau ne sont plus indexés")); saveSession(); std::thread([] { app.engine.rescanDrives(); }).detach(); }},
    {IC_BOLT, tr(L"Indexation turbo (lecture de la MFT, administrateur)"), L"", 0, 0, [](Win& w) { turboIndex(w); }},
    {IC_INFO, tr(L"Afficher les performances"), L"F12", VK_F12, 0, [](Win& w) { w.hud = !w.hud; }},
};

// ================================================================ palette
int fuzzy(const wstring& q, const wstring& s) {  // sous-séquence ; plus petit = meilleur, -1 = non
    if (q.empty()) return 0; size_t at = s.find(q); if (at != wstring::npos) return (int)at;
    size_t i = 0, last = 0; int gap = 0; for (size_t k = 0; k < s.size() && i < q.size(); k++) if (s[k] == q[i]) { if (i && k != last + 1) gap += 4; last = k; i++; }
    return i == q.size() ? 100 + gap : -1;
}
static bool isPathQuery(const wstring& q) { return (q.size() > 1 && (q[1] == L':' || q.rfind(L"\\\\", 0) == 0)) || (!q.empty() && q[0] == L'%'); }
void openPalette(Win& w, const wstring& s) { w.pal.set(s); w.palBack.clear(); w.palFwd.clear(); w.palJob = nullptr; w.palScroll = 0; w.overlay = Overlay::Palette; w.ui.focus = uid(&w, 101); fillPalette(w); }
void fillPalette(Win& w, const wstring& want) {
    auto& L = w.palItems; L.clear(); w.palSel = 0; w.palTarget = 0; w.palReveal = true; w.palWait = false; w.palTerms.clear(); w.palVersion = app.engine.version; const wstring q = w.pal.s, f = foldWide(q); Win* W = &w;
    struct Done { Win& w; const wstring& want; ~Done() {  // sélection de départ : l'élément demandé, sinon le premier qui n'est pas un titre
        auto& L = w.palItems; for (int i = 0; i < (int)L.size(); i++) if (!want.empty() && same(L[i].path, want)) { w.palSel = i; return; }
        for (int i = 0; i < (int)L.size(); i++) if (L[i].sec < 0) { w.palSel = i; return; } } } done{w, want};
    auto item = [&](const wstring& title, const wstring& p, bool dir, const wstring& sub, bool dim = false) { L.push_back({nullptr, title, sub, p, L"", dir, [=] { if (dir) navigate(W->tab(), p); else openFile(*W, p); }, -1, dim}); };
    auto cmds = [&](const wstring& f, size_t max) {
        vector<std::pair<int, const Cmd*>> v; for (auto& c : commands) if (c.label) { int s = fuzzy(f, foldWide(c.label)); if (s >= 0) v.push_back({s, &c}); }
        std::stable_sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.first < b.first; });
        for (size_t i = 0; i < v.size() && i < max; i++) if (max > 5 || v[i].first < 100) L.push_back({v[i].second->icon, v[i].second->label, L"", L"", v[i].second->keys, false, [=, c = v[i].second] { c->fn(*W); }});
    };
    if (!q.empty() && q[0] == L'>') { w.palTerms = {f.substr(1)}; cmds(f.substr(1), 200); return; }
    if (q.empty()) {  // rubriques repliables
        auto sec = [&](int i, const wchar_t* ic, const wchar_t* name, size_t n) { if (n) L.push_back({ic, name, L"", L"", L"", false, nullptr, i}); return n && !(app.palClosed & 1 << i); };
        if (sec(0, IC_FOLDER, tr(L"Emplacements"), 1)) { item(tr(L"Accueil"), L"", true, L""); for (auto& p : app.places) if (!isProfile(p)) item(p.name, p.path, true, shortPath(p.path)); }
        if (sec(1, IC_DRIVE, tr(L"Disques"), app.drives.size())) for (auto& d : app.drives) item(d.label, d.path, true, d.full.empty() ? d.path : d.full);
        if (sec(5, IC_GLOBE, tr(L"Serveurs"), sites.size())) for (auto& s : sites) item(showLeaf(rootOf(s.at)), sitePath(s), true, toUrl(rootOf(s.at)));
        if (sec(2, IC_STARF, tr(L"Signets"), app.bookmarks.size())) for (auto& b : app.bookmarks) item(showLeaf(b), b, true, shortPath(b));
        if (sec(3, IC_CLOCK, tr(L"Dossiers récents"), app.recents.size())) for (auto& r : app.recents) item(showLeaf(r), r, true, shortPath(r));
        if (sec(4, IC_DOC, tr(L"Fichiers récents"), app.recentFiles.size())) for (auto& r : app.recentFiles) item(leafOf(r), r, false, shortPath(r));
        return;
    }
    if (wstring u, pw; f.rfind(L"sftp:", 0) == 0 || f.rfind(L"ftp:", 0) == 0 || f.rfind(L"ftps:", 0) == 0) { if (q.find(L"//") != wstring::npos && fromUrl(q, u, pw)) L.push_back({IC_GLOBE, trf(L"Se connecter à {}", {showLeaf(remoteRoot(u))}), L"", L"", L"Entrée", false, [=] { navigate(W->tab(), q); }}); return; }  // on ne se connecte pas pendant la frappe
    if (isPathQuery(q)) {  // saisie d'un chemin : contenu du dossier, filtré par ce qui suit le dernier séparateur
        size_t s = q.find_last_of(L"\\/"); wstring dir = normalize(s == wstring::npos ? q : q.substr(0, s + 1)), part = s == wstring::npos ? L"" : foldWide(q.substr(s + 1)); if (!part.empty()) w.palTerms = {part};
        if (!w.palJob || w.palDir != dir) w.palDir = dir, w.palJob = listAsync(dir);
        if (WaitForSingleObject(w.palJob->ev, 40) != WAIT_OBJECT_0) { w.palWait = true; return; }  // serveur lent : la liste se remplira à l'arrivée de la réponse
        vector<std::pair<int, const Item*>> v;
        for (auto& i : w.palJob->l.items) {
            if (part.empty() && (i.system ? !cfg.showSystem : i.hidden && !cfg.showHidden)) continue;
            int k = part.empty() ? 0 : fuzzy(part, i.key); if (k < 0 || (k >= 100 && part.size() < 2)) continue; v.push_back({k == 0 ? 0 : k < 100 ? 1 : 2, &i});
        }
        std::sort(v.begin(), v.end(), [](auto& a, auto& b) { if (a.first != b.first) return a.first < b.first; if (a.second->dir != b.second->dir) return a.second->dir; return naturalCmp(a.second->key.c_str(), b.second->key.c_str()) < 0; });
        for (auto& [k, i] : v) if (L.size() < 3000) item(i->name, joinPath(dir, i->name), i->dir, L"", i->hidden);
        return;
    }
    for (size_t i = 0; i < f.size();) {  // mots à surligner
        size_t e = f.find_first_of(L" \\\"*", i); if (e == wstring::npos) e = f.size(); wstring t = f.substr(i, e - i); i = e + 1; if (!t.empty() && t[0] != L'!' && t.find(L':') == wstring::npos) w.palTerms.push_back(t);
    }
    // d'abord ce que l'utilisateur connaît : emplacements, signets, récents
    std::unordered_set<wstring> seen; struct Hit { int score; wstring title, path; bool dir; }; vector<Hit> hits;
    auto known = [&](const wstring& title, const wstring& p, bool dir) { if (!seen.insert(foldWide(p)).second) return; int a = fuzzy(f, foldWide(title)), s = a == 0 ? 0 : a > 0 && a < 100 ? 1 : foldWide(shortPath(p)).find(f) != wstring::npos ? 2 : a >= 0 && f.size() > 2 ? 3 : -1; if (s >= 0) hits.push_back({s, title, p, dir}); else seen.erase(foldWide(p)); };
    for (auto& s : sites) known(showLeaf(rootOf(s.at)), sitePath(s), true); for (auto& p : app.places) known(p.name, p.path, true); for (auto& d : app.drives) known(d.label, d.path, true); for (auto& b : app.bookmarks) known(showLeaf(b), b, true); for (auto& r : app.recents) known(showLeaf(r), r, true); for (auto& r : app.recentFiles) known(leafOf(r), r, false);
    std::stable_sort(hits.begin(), hits.end(), [](auto& a, auto& b) { return a.score < b.score; }); if (hits.size() > 6) { for (size_t i = 6; i < hits.size(); i++) seen.erase(foldWide(hits[i].path)); hits.resize(6); }
    for (auto& h : hits) item(h.title, h.path, h.dir, shortPath(h.path));
    if (f.size() > 2) cmds(f, 3);
    SearchReq r; r.text = q; SearchRes res; app.engine.search(r, res); ReadGuard g(app.engine.lock);
    for (size_t i = 0; i < res.refs.size() && i < 100; i++) {
        const Volume& v = res.vol(res.refs[i]); u32 e = SearchRes::ent(res.refs[i]); wstring p = v.path(e); if (seen.count(foldWide(p))) continue;
        item(toWide(v.name(e)), p, v.attr[e] & A_DIR, shortPath(p), v.attr[e] & A_HIDDEN);
    }
}
static PalState palNow(Win& w) { return {w.pal.s, w.palSel < (int)w.palItems.size() ? w.palItems[w.palSel].path : L""}; }
void palGo(Win& w, const wstring& s, const wstring& sel) { w.palBack.push_back(palNow(w)); w.palFwd.clear(); w.pal.set(s); w.palScroll = 0; fillPalette(w, sel); }
void palStep(Win& w, int dir) {
    auto &a = dir < 0 ? w.palBack : w.palFwd, &b = dir < 0 ? w.palFwd : w.palBack; if (a.empty()) return;
    PalState s = a.back(); a.pop_back(); b.push_back(palNow(w)); w.pal.set(s.text); w.palScroll = 0; fillPalette(w, s.sel);
}
void palUp(Win& w) {
    wstring q = w.pal.s; if (!isPathQuery(q)) { if (!q.empty()) palGo(w, L""); return; }
    q = normalize(q); size_t s = q.find_last_of(L'\\'); bool root = q.size() <= 3 || s == wstring::npos || (q.rfind(L"\\\\", 0) == 0 && std::count(q.begin(), q.end(), L'\\') <= 3);
    if (root) palGo(w, L"", q); else palGo(w, q.substr(0, s + 1), q);
}

// ================================================================ session
static wstring sessionFile() { return appDataDir(false) + L"\\session.txt"; }
static void writeNode(std::ostream& o, Node* n) {
    if (!n->panel) { o << "split " << (n->horiz ? 1 : 0) << ' ' << n->ratio << '\n'; writeNode(o, n->a.get()); writeNode(o, n->b.get()); return; }
    o << "panel " << n->panel->cur << ' ' << n->panel->tabs.size() << '\n';
    for (auto& t : n->panel->tabs) o << "tab " << (int)t->view << ' ' << t->icon << ' ' << (int)t->sort << ' ' << t->desc << ' ' << toUtf8(t->path) << '\n';
}
void writeFile(const wstring& f, const string& s) {
    wstring tmp = f + L".tmp"; bool ok; { Handle h(CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr)); DWORD n; ok = h && WriteFile(h.h, s.data(), (DWORD)s.size(), &n, nullptr); }
    if (ok) MoveFileExW(tmp.c_str(), f.c_str(), MOVEFILE_REPLACE_EXISTING);
}
static void writeWindows(std::ostream& o) {
    for (auto& w : app.wins) {
        WINDOWPLACEMENT p{sizeof p}; GetWindowPlacement(w->h, &p); auto& r = p.rcNormalPosition;
        o << "window " << r.left << ' ' << r.top << ' ' << r.right - r.left << ' ' << r.bottom - r.top << ' ' << (p.showCmd == SW_SHOWMAXIMIZED) << ' ' << w->sidebar << ' ' << w->sideW << ' ' << w->inspector << ' ' << w->inspW << ' ' << w->inspH << '\n';
        writeNode(o, w->root.get());
    }
}
void saveSession() {
    if (app.wins.empty()) return; std::ostringstream o;
    o << "filo 1\nnetwork " << app.engine.network << "\ncols " << app.colDate << ' ' << app.colType << ' ' << app.colSize << ' ' << app.colName << "\nsections " << app.secClosed << ' ' << app.palClosed << '\n';
    for (auto& b : app.bookmarks) o << "bookmark " << toUtf8(b) << '\n';
    for (auto& b : app.recents) o << "recent " << toUtf8(b) << '\n';
    for (auto& b : app.recentFiles) o << "recentfile " << toUtf8(b) << '\n';
    writeWindows(o); writeFile(sessionFile(), o.str());
}
static wstring layoutFile() { return appDataDir(false) + L"\\layout.txt"; }
void saveLayout() { std::ostringstream o; o << "filo 1\n"; writeWindows(o); writeFile(layoutFile(), o.str()); }
static std::unique_ptr<Node> readNode(std::istream& in, int depth) {
    string l; auto n = std::make_unique<Node>(); if (depth > 12 || !std::getline(in, l)) return nullptr; std::istringstream s(l); string k; s >> k;
    if (k == "split") { s >> n->horiz >> n->ratio; n->ratio = std::clamp(n->ratio, .1f, .9f); n->a = readNode(in, depth + 1); n->b = readNode(in, depth + 1); return n->a && n->b ? std::move(n) : nullptr; }
    int cur = 0, c = 0; if (k != "panel" || !(s >> cur >> c) || c < 1 || c > 200) return nullptr;
    n->panel = std::make_unique<Panel>();
    for (int i = 0; i < c; i++) {
        if (!std::getline(in, l)) return nullptr; std::istringstream q(l); int v = 0, so = 1; float ic = 96; bool d = false; string p; q >> k >> v >> ic >> so >> d; if (k != "tab") return nullptr;
        q.get(); std::getline(q, p); auto t = newTab(toWide(p)); t->view = (View)std::clamp(v, 0, 3); t->icon = std::clamp(ic, 48.f, 256.f); t->sort = (Sort)std::clamp(so, 1, 5); t->desc = d; rebuild(*t); n->panel->tabs.push_back(std::move(t));
    }
    n->panel->cur = std::clamp(cur, 0, c - 1); return n;
}
// Lit les fenêtres jusqu'à la fin du fichier ; first = suite de la première ligne « window ».
static void readWindows(std::istream& in, string first) {
    for (string l = std::move(first);;) {
        std::istringstream s(l); int x = 0, y = 0, cw = 0, ch = 0; bool mx = false, sb = true, ins = false; float sw = 208, iw = 300, ih = 260; s >> x >> y >> cw >> ch >> mx >> sb >> sw >> ins >> iw; if (!(s >> ih)) ih = 260;
        auto root = readNode(in, 0); if (!root) return;
        Win* w = createWindow(nullptr, newTab(L""), false); w->root = std::move(root); w->focus = nullptr; eachPanel(w->root.get(), [&](Panel& p) { if (!w->focus) w->focus = &p; });
        w->sidebar = sb; w->sideW = std::clamp(sw, 140.f, 500.f); w->inspector = ins; w->inspW = std::clamp(iw, 180.f, 900.f); w->inspH = std::clamp(ih, 120.f, 900.f);
        RECT r{x, y, x + std::max(cw, 500), y + std::max(ch, 320)};
        // taille appliquée avant le premier affichage, dans le même repère que GetWindowPlacement
        WINDOWPLACEMENT wp{sizeof wp}; GetWindowPlacement(w->h, &wp); if (MonitorFromRect(&r, MONITOR_DEFAULTTONULL)) wp.rcNormalPosition = r;
        wp.showCmd = mx ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL; SetWindowPlacement(w->h, &wp);
        do if (!std::getline(in, l)) return; while (l.rfind("window ", 0)); l = l.substr(7);
    }
}
bool loadSession() {
    std::ifstream in(sessionFile().c_str(), std::ios::binary); string l; if (!in || !std::getline(in, l) || l.rfind("filo 1", 0)) return false;
    vector<wstring> saved, files; bool old = GetFileAttributesW((appDataDir(false) + L"\\options.txt").c_str()) == INVALID_FILE_ATTRIBUTES;  // avant les options, le thème était dans la session
    while (std::getline(in, l)) {
        size_t sp = l.find(' '); string k = l.substr(0, sp), v = sp == string::npos ? "" : l.substr(sp + 1); std::istringstream s(v);
        if (k == "theme" && old) { bool d = true; u32 a = 0; s >> d >> a; cfg.scheme = d ? cfg.dark : cfg.light; if (a) cfg.accent = (int)a; applySettings(); } else if (k == "hidden" && old) s >> cfg.showHidden;
        else if (k == "network") { bool on = true; s >> on; app.engine.network = on; } else if (k == "cols") { s >> app.colDate >> app.colType >> app.colSize; if (!(s >> app.colName)) app.colName = 0, app.colType = std::max(app.colType, 104.f); }  // avant : types plus courts
        else if (k == "sections") s >> app.secClosed >> app.palClosed;
        else if (k == "bookmark") app.bookmarks.push_back(toWide(v)); else if (k == "recent") saved.push_back(toWide(v)); else if (k == "recentfile") files.push_back(toWide(v));
        else if (k == "window") { app.recentFiles = files; if (!cfg.startup) readWindows(in, v); break; }
    }
    if (!saved.empty()) app.recents = saved;
    return !app.wins.empty();
}
bool loadLayout() {
    std::ifstream in(layoutFile().c_str(), std::ios::binary); string l; if (!in || !std::getline(in, l) || l.rfind("filo 1", 0) || !std::getline(in, l) || l.rfind("window ", 0)) return false;
    auto keep = app.recents; readWindows(in, l.substr(7)); if (!keep.empty()) app.recents = keep; return !app.wins.empty();
}

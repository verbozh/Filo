// Filo - transferts avec les serveurs et modification de fichiers distants.
#include "servers.h"
#include <cmath>
#include <map>
#include <set>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <winnetwk.h>

static wstring longPath(const wstring& p) { return p.size() < 240 || p.rfind(L"\\\\", 0) == 0 ? p : L"\\\\?\\" + p; }
static wstring plural(u64 n, const wchar_t* one, const wchar_t* many) { return fmtCount(n) + L" " + tr((english() ? n != 1 : n > 1) ? many : one); }
static RemoteError stopped() { return {L"Interrompu", false, true}; }
static u64 ftOf(const FILETIME& f) { return (u64)f.dwHighDateTime << 32 | f.dwLowDateTime; }

// ================================================================ état d'un transfert
namespace {
struct Job {
    Op op = Op::Copy; vector<wstring> src; wstring dst, exact, title; std::function<void(bool)> after;  // exact : un seul fichier, vers ce chemin local
    wstring zipTo; vector<wstring> made, rels; bool renameAfter = false, fresh = false;  // rels : chemin d'arrivée de chaque source, relatif à dst, sans demander avant de remplacer  // fresh : arriver sous un nom libre, sans fusionner  // zipTo : archive à créer ; made : noms arrivés dans dst, à sélectionner
    std::atomic<bool> cancel{false}; std::atomic<u64> done{0}, total{0}; std::atomic<int> n{0}, files{0}; std::atomic<bool> over{false};
    std::mutex m; wstring now; vector<wstring> errs; vector<Conn*> live;
    double born = nowMs(), cancelAt = 0, lastAt = 0, speed = 0; u64 lastDone = 0;  // thread d'interface
    void error(const wstring& what, const wstring& why) { std::lock_guard g(m); if (errs.size() < 200) errs.push_back(what + (english() ? L": " : L" : ") + tr(why.c_str())); }
    size_t errors() { std::lock_guard g(m); return errs.size(); }
};
vector<std::shared_ptr<Job>> jobs; constexpr int PARALLEL = 3;
std::mutex slotM; std::condition_variable slotC; int running = 0;

// ================================================================ exécution, dans son propre thread
struct Runner {
    Job& j; std::unordered_map<wstring, std::unique_ptr<Lease>> leases; enum { ASK, REPLACE, SKIP, BOTH } policy = ASK; size_t left = 0;
    void check() const { if (j.cancel) throw stopped(); }
    void reg(Conn* c, bool on) { std::lock_guard g(j.m); if (on) { j.live.push_back(c); if (j.cancel) c->abort(); } else std::erase(j.live, c); }
    Conn& conn(const wstring& path) {
        check(); auto& l = leases[remoteRoot(path)]; if (l) return *l->c; Conn* opening = nullptr;
        try { l = std::make_unique<Lease>(remoteRoot(path), [&](Conn* c) { if (opening) reg(opening, false); opening = c; if (c) reg(c, true); }); } catch (...) { if (opening) reg(opening, false); throw; }
        if (!opening) reg(l->c.get(), true); return *l->c;
    }
    void dropAll(bool bad) { for (auto& [k, l] : leases) if (l) { reg(l->c.get(), false); l->bad = bad; } leases.clear(); }
    ~Runner() { dropAll(j.cancel); }
    // Refait f si la connexion tombe, avec une attente croissante.
    template <class F> void retry(F f) {
        for (int k = 0;; k++) try { f(); return; } catch (RemoteError& e) {
            if (e.lost) dropAll(true); if (j.cancel) throw stopped(); if (!e.lost || e.canceled || e.auth || k == 3) throw;
            { std::lock_guard g(j.m); j.now = tr(L"Reconnexion..."); } for (int t = 0; t < (20 << k); t++) { Sleep(100); check(); }
        }
    }

    // --- inventaire
    struct Ent { wstring src, rel; bool dir = false; u64 size = 0; u32 mtime = 0; int top = 0; };
    vector<Ent> plan; std::unordered_map<wstring, std::unordered_set<wstring>> used;  // noms locaux déjà pris, par dossier : « README » et « readme » ne doivent pas s'écraser
    wstring localName(const wstring& parent, const wstring& name) { wstring n = safeLocalName(name), base = n; auto& u = used[parent]; for (int i = 2; !u.insert(foldWide(n)).second; i++) n = numbered(base, i); return n; }
    static wstring numbered(const wstring& n, int i) { wstring b = withoutExt(n); return b + L" (" + std::to_wstring(i) + L")" + n.substr(b.size()); }
    void add(Ent e) { if (!e.dir) j.total += e.size, j.files++; plan.push_back(std::move(e)); }
    void walkLocal(const wstring& p, const wstring& rel, int top) {
        check(); WIN32_FIND_DATAW d; HANDLE h = FindFirstFileExW((longPath(p) + L"\\*").c_str(), FindExInfoBasic, &d, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH); if (h == INVALID_HANDLE_VALUE) { if (GetLastError() != ERROR_FILE_NOT_FOUND) j.error(p, lastErrorText(GetLastError())); return; }
        vector<wstring> sub; do {
            wstring n = d.cFileName; if (n == L"." || n == L"..") continue; bool dir = d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
            if (d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT && IsReparseTagNameSurrogate(d.dwReserved0)) { j.error(joinPath(p, n), L"lien ignoré"); continue; }
            add({joinPath(p, n), rel + L"\\" + n, dir, (u64)d.nFileSizeHigh << 32 | d.nFileSizeLow, ftToUnix(ftOf(d.ftLastWriteTime)), top}); if (dir) sub.push_back(n);
        } while (FindNextFileW(h, &d)); FindClose(h); for (auto& n : sub) walkLocal(joinPath(p, n), rel + L"\\" + n, top);
    }
    void walkRemote(const wstring& p, const wstring& rel, int top, bool toLocal) {
        check(); vector<RItem> v; retry([&] { v = conn(p).list(serverPath(p)); }); vector<std::pair<wstring, wstring>> sub;
        for (auto& i : v) { wstring n = nameFromServer(i.name), s = joinPath(p, n); bool link = i.link; if (i.dir && !link) retry([&] { link = conn(s).junction(serverPath(s)); }); if (link && i.dir) { j.error(prettyName(rel + L"\\" + n), L"lien vers un dossier ignoré"); continue; } wstring r = rel + L"\\" + (toLocal ? localName(rel, n) : n); add({s, r, i.dir, i.size, i.mtime, top}); if (i.dir) sub.push_back({s, r}); }
        for (auto& [s, r] : sub) walkRemote(s, r, top, toLocal);
    }

    // --- destination
    std::unordered_map<wstring, std::map<wstring, RItem>> seen;  // contenu des dossiers distants d'arrivée, lu une seule fois
    std::map<wstring, RItem>& content(const wstring& dir) { auto it = seen.find(dir); if (it != seen.end()) return it->second; std::map<wstring, RItem> m; retry([&] { m.clear(); for (auto& i : conn(dir).list(serverPath(dir))) m[nameFromServer(i.name)] = i; }); return seen[dir] = std::move(m); }
    bool existing(const wstring& p, RItem& o) {
        if (isRemote(p)) { auto& m = content(parentOf(p)); auto i = m.find(leafOf(p)); if (i == m.end() && serverPath(p).find(':') == 2) { for (i = m.begin(); i != m.end() && lstrcmpiW(i->first.c_str(), leafOf(p).c_str()); ++i) {} }  // serveur Windows : « Note » et « note » sont le même fichier
            if (i == m.end()) return false; o = i->second; return true; }
        WIN32_FILE_ATTRIBUTE_DATA a; if (!GetFileAttributesExW(longPath(p).c_str(), GetFileExInfoStandard, &a)) return false; o = {}; o.dir = a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY; o.size = (u64)a.nFileSizeHigh << 32 | a.nFileSizeLow; o.mtime = ftToUnix(ftOf(a.ftLastWriteTime)); return true;
    }
    wstring freeName(const wstring& p) { RItem x; for (int i = 2;; i++) { wstring q = joinPath(parentOf(p), numbered(leafOf(p), i)); if (!existing(q, x)) return q; } }
    void makeDir(const wstring& p) {
        if (isRemote(p)) { retry([&] { conn(p).mkdir(serverPath(p)); }); RItem d; d.dir = true; content(parentOf(p))[leafOf(p)] = d; seen[p] = {}; }
        else if (!CreateDirectoryW(longPath(p).c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) throw RemoteError{lastErrorText(GetLastError())};
    }
    // Un fichier de ce nom existe : remplacer, garder les deux ou ignorer. Renvoie faux pour l'ignorer.
    bool settle(const Ent& e, wstring& to, RItem& old, bool& replace) {
        replace = false; if (!existing(to, old)) return true; if (old.dir) throw RemoteError{L"un dossier porte déjà ce nom"};
        auto p = policy; if (p == ASK) {
            auto info = [](u64 s, u32 t) { return fmtSize(s) + (t ? trf(L", modifié le {}", {fmtDate(t)}) : L""); }; auto a = makeAsk(trf(L"{} existe déjà", {q(prettyName(leafOf(to)))}), trf(L"À remplacer : {}\nNouveau : {}", {info(old.size, old.mtime), info(e.size, e.mtime)}), {tr(L"Remplacer"), tr(L"Garder les deux"), tr(L"Ignorer"), tr(L"Arrêter")}); if (left) a->check = tr(L"Faire de même pour les suivants");
            bool all = false; int b = askWait(a, nullptr, &all); if (b < 0) { j.cancel = true; throw stopped(); } p = b == 0 ? REPLACE : b == 1 ? BOTH : SKIP; if (all) policy = p;
        }
        if (p == SKIP) return false; if (p == BOTH) to = freeName(to); else replace = true; return true;
    }

    // --- copie d'un fichier
    void download(const wstring& from, const wstring& to, u32 mtime) {
        const wstring tmp = to + L".filopart"; const u64 base = j.done; struct Rm { wstring p; ~Rm() { if (!p.empty()) DeleteFileW(p.c_str()); } } rm{longPath(tmp)};
        bool again = false; retry([&] {  // après une coupure, on repart de ce qui est déjà arrivé si le fichier n'a pas changé entre-temps
            j.done = base; Handle h(CreateFileW(longPath(tmp).c_str(), GENERIC_WRITE, 0, nullptr, again ? OPEN_ALWAYS : CREATE_ALWAYS, 0, nullptr)); if (!h) throw RemoteError{lastErrorText(GetLastError())}; DWORD bad = 0;
            LARGE_INTEGER have{}; u64 at = 0; if (again && GetFileSizeEx(h.h, &have) && have.QuadPart > 0) { j.done = base + (u64)have.QuadPart; RItem i; if (conn(from).stat(serverPath(from), i) && i.mtime == mtime && i.size >= (u64)have.QuadPart) at = (u64)have.QuadPart; }
            again = true; LARGE_INTEGER o; o.QuadPart = (LONGLONG)at; SetFilePointerEx(h.h, o, nullptr, FILE_BEGIN); SetEndOfFile(h.h); j.done = base + at;
            conn(from).get(serverPath(from), [&](const char* p, size_t n) { DWORD k; if (j.cancel) return false; if (!WriteFile(h.h, p, (DWORD)n, &k, nullptr)) { bad = GetLastError(); return false; } j.done += n; return true; }, at); check(); if (bad) throw RemoteError{lastErrorText(bad)};
            if (mtime) { u64 v = unixToFt(mtime); FILETIME f{(DWORD)v, (DWORD)(v >> 32)}; SetFileTime(h.h, nullptr, nullptr, &f); }
        });
        if (!MoveFileExW(longPath(tmp).c_str(), longPath(to).c_str(), MOVEFILE_REPLACE_EXISTING)) throw RemoteError{lastErrorText(GetLastError())}; rm.p.clear();
    }
    void upload(const wstring& from, const wstring& to, u32 mtime, const RItem* old) {
        const u64 base = j.done; bool sent = false; retry([&] {
            bool first = true; Handle h(CreateFileW(longPath(from).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr)); if (!h) throw RemoteError{lastErrorText(GetLastError())};
            Conn::Resume resume = [&](u64 n) { LARGE_INTEGER sz, o; o.QuadPart = (LONGLONG)n; if (!GetFileSizeEx(h.h, &sz) || n > (u64)sz.QuadPart || !SetFilePointerEx(h.h, o, nullptr, FILE_BEGIN)) return false; j.done = base + n; first = false; return true; };
            Conn& c = conn(to); c.put(serverPath(to), [&](char* p, size_t n) -> size_t { check(); if (first) first = false, j.done = base; DWORD k = 0; if (!ReadFile(h.h, p, (DWORD)n, &k, nullptr)) throw RemoteError{lastErrorText(GetLastError())}; j.done += k; if (k) sent = true; return k; }, old, sent ? resume : Conn::Resume{});  // déjà commencé : le serveur garde la partie reçue
            if (mtime) try { c.touch(serverPath(to), mtime); } catch (RemoteError& e) { if (e.lost) throw; }
        });
        RItem i; i.size = j.done - base; i.mtime = mtime; if (old) i.mode = old->mode, i.uid = old->uid, i.gid = old->gid, i.link = old->link; content(parentOf(to))[leafOf(to)] = i;
    }
    void copyFile(const Ent& e, const wstring& to, const RItem* old) {
        const bool a = isRemote(e.src), b = isRemote(to); if (!a && !b) { localCopy(e.src, to); return; } if (a && !b) { download(e.src, to, e.mtime); return; } if (!a) { upload(e.src, to, e.mtime, old); return; }
        wchar_t d[MAX_PATH], f[MAX_PATH]; GetTempPathW(MAX_PATH, d); if (!GetTempFileNameW(d, L"flo", 0, f)) throw RemoteError{lastErrorText(GetLastError())}; struct Rm { wstring p; ~Rm() { DeleteFileW(p.c_str()); } } rm{f};  // d'un serveur à l'autre, en passant par ce PC
        download(e.src, f, 0); upload(f, to, e.mtime, old);
    }

    static DWORD CALLBACK copied(LARGE_INTEGER, LARGE_INTEGER done, LARGE_INTEGER, LARGE_INTEGER, DWORD, DWORD, HANDLE, HANDLE, LPVOID p) { auto* x = (std::pair<Job*, u64>*)p; x->first->done = x->second + (u64)done.QuadPart; return x->first->cancel ? PROGRESS_CANCEL : PROGRESS_CONTINUE; }
    void localCopy(const wstring& from, const wstring& to) {  // d'un dossier de ce PC à un autre ; la date de modification suit
        std::pair<Job*, u64> x{&j, j.done}; if (!CopyFileExW(longPath(from).c_str(), longPath(to).c_str(), copied, &x, nullptr, 0)) { DWORD e = GetLastError(); check(); throw RemoteError{lastErrorText(e)}; }
    }

    // --- suppression : un lien est retiré, jamais suivi
    bool erase(Conn& c, const string& p, const RItem& i) {
        check(); { std::lock_guard g(j.m); j.now = prettyName(nameFromServer(p.substr(p.rfind('/') + 1))); } bool ok = true;
        if (i.dir && !i.link && !c.junction(p)) { for (auto& k : c.list(p)) ok &= erase(c, joinServer(p, k.name), k); if (!ok) return false; }
        try { if (i.dir && !i.link) c.rmdir(p); else try { c.unlink(p); } catch (RemoteError& e) { if (e.lost || !i.link) throw; c.rmdir(p); }  // serveur Windows : un lien vers un dossier se retire comme un dossier vide
            j.n++; return true; } catch (RemoteError& e) { if (e.lost) throw; j.error(prettyName(nameFromServer(p.substr(above))), e.text); return false; }
    }
    size_t above = 0;  // longueur du chemin au-dessus de l'élément choisi, inutile dans les messages
    void eraseTop(const wstring& p) { above = serverPath(p).rfind('/') + 1; retry([&] { Conn& c = conn(p); c.strict = true; RItem i; if (c.stat(serverPath(p), i, false)) erase(c, serverPath(p), i); c.strict = false; }); }

    // --- création d'une archive .zip à partir de fichiers de ce PC
    void makeZip() {
        for (auto& s : j.src) { check(); RItem i; if (!existing(s, i)) { j.error(leafOf(s), L"introuvable"); continue; } wstring n = leafOf(s); add({s, n, i.dir, i.size, i.mtime}); if (i.dir) walkLocal(s, n, 0); }
        const wstring tmp = j.zipTo + L".filopart"; struct Rm { wstring p; ~Rm() { if (!p.empty()) DeleteFileW(p.c_str()); } } rm{longPath(tmp)};
        {
            Handle h(CreateFileW(longPath(tmp).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr)); if (!h) throw RemoteError{lastErrorText(GetLastError())}; ZipWriter z(h.h);
            for (auto& e : plan) {
                check(); { std::lock_guard g(j.m); j.now = leafOf(e.src); } string name = toUtf8(e.rel); for (auto& c : name) if (c == '\\') c = '/';
                if (e.dir) { z.dir(name + "/", e.mtime); continue; }
                const u64 base = j.done; Handle f(CreateFileW(longPath(e.src).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
                try { if (!f) throw RemoteError{lastErrorText(GetLastError())}; z.file(name, e.mtime, f.h, j.cancel, [&](u64 k) { j.done += k; }); } catch (RemoteError& x) { if (x.canceled) throw; j.error(e.rel, x.text); }
                j.done = base + e.size; j.n++;
            }
            z.finish();
        }
        if (!MoveFileExW(longPath(tmp).c_str(), longPath(j.zipTo).c_str(), 0)) throw RemoteError{lastErrorText(GetLastError())}; rm.p.clear();
    }

    void run() {
        if (!j.zipTo.empty()) { makeZip(); return; }
        if (!j.exact.empty()) { const wstring& s = j.src[0]; RItem i; { std::lock_guard g(j.m); j.now = prettyName(leafOf(s)); } retry([&] { if (!conn(s).stat(serverPath(s), i)) throw RemoteError{L"introuvable"}; }); j.total = i.size; j.files = 1; download(s, j.exact, i.mtime); j.n = 1; return; }
        if (!j.rels.empty()) policy = REPLACE;  // le sens de chaque copie a été choisi en comparant
        if (j.op == Op::Erase) { for (auto& s : j.src) { check(); eraseTop(s); } return; }
        if (isRemote(j.dst)) retry([&] { j.dst = resolveHome(conn(j.dst), j.dst); }); const bool toLocal = !isRemote(j.dst), move = j.op == Op::Move; vector<char> keep(j.src.size(), 0), whole(j.src.size(), 0); std::unordered_set<wstring> topNames;
        // même serveur : déplacer, c'est renommer
        if (move && !toLocal && remoteRoot(j.src[0]) == remoteRoot(j.dst)) {
            j.files = (int)j.src.size(); for (auto& s : j.src) {
                check(); left = j.src.size() - j.n - 1; { std::lock_guard g(j.m); j.now = prettyName(leafOf(s)); } if (parentOf(s) == j.dst || s == j.dst || j.dst.rfind(s + L"\\", 0) == 0) { j.n++; continue; }
                try { wstring to = joinPath(j.dst, leafOf(s)); RItem i, old; bool rep; retry([&] { if (!conn(s).stat(serverPath(s), i, false)) throw RemoteError{L"introuvable"}; }); Ent e{s, L"", i.dir, i.size, i.mtime}; if (i.dir && existing(to, old)) throw RemoteError{L"un élément porte déjà ce nom"}; if (!settle(e, to, old, rep)) { j.n++; continue; }
                    retry([&] { Conn& c = conn(s); if (rep) c.unlink(serverPath(to)); c.rename(serverPath(s), serverPath(to)); }); content(j.dst)[leafOf(to)] = i; } catch (RemoteError& e) { if (e.lost || e.canceled) throw; j.error(prettyName(leafOf(s)), e.text); }
                j.n++; }
            return;
        }
        for (int t = 0; t < (int)j.src.size(); t++) {  // inventaire : donne le total, donc la progression
            wstring s = j.src[t];
            if (j.fresh && isZip(s) && s == remoteRoot(s)) { vector<RItem> v; retry([&] { v = conn(s).list("/"); }); if (v.size() == 1 && v[0].dir) s = joinPath(s, nameFromServer(v[0].name)); }  // un seul dossier dans l'archive : il sort tel quel
            if (!toLocal || isRemote(s)) { if (j.dst == s || j.dst.rfind(s + L"\\", 0) == 0) { j.error(prettyName(leafOf(s)), L"ne peut pas être copié dans lui-même"); keep[t] = 1; continue; } } { std::lock_guard g(j.m); j.now = prettyName(leafOf(s)); }
            try {
                RItem i; if (isRemote(s)) retry([&] { if (!conn(s).stat(serverPath(s), i)) throw RemoteError{L"introuvable"}; }); else if (!existing(s, i)) throw RemoteError{L"introuvable"};
                wstring n = isZip(s) && s == remoteRoot(s) ? withoutExt(leafOf(zipFile(s))) : leafOf(s.size() == 3 ? s.substr(0, 1) : s);  // une archive entière arrive dans un dossier à son nom
                if (!j.rels.empty()) { n = j.rels[t]; if (toLocal) { size_t k = n.rfind(L'\\'); n = n.substr(0, k + 1) + safeLocalName(n.substr(k + 1)); } }  // le dossier parent existe déjà de ce côté, sous son propre nom
                else { if (toLocal) n = localName(L"", n); if (parentOf(s) == j.dst || j.fresh) { wstring q = joinPath(j.dst, n); RItem x; if (existing(q, x)) q = freeName(q); n = leafOf(q); } j.made.push_back(n); }  // copie sur place
                size_t before = j.errors(); add({s, n, i.dir, i.size, i.mtime, t}); if (i.dir) { if (isRemote(s)) walkRemote(s, n, t, toLocal); else walkLocal(s, n, t); } if (j.errors() > before) keep[t] = 1;
            } catch (RemoteError& e) { if (e.lost || e.canceled) throw; j.error(prettyName(leafOf(s)), e.text); keep[t] = 1; }
        }
        if (isRemote(j.dst) && isRemote(j.src[0])) j.total = j.total * 2;
        std::unordered_set<wstring> dead; left = j.files;
        for (auto& e : plan) {
            check(); { std::lock_guard g(j.m); j.now = prettyName(leafOf(e.src)); } const u64 base = j.done, cost = e.size * (isRemote(j.dst) && isRemote(e.src) ? 2 : 1); if (!e.dir && left) left--;
            if (!dead.empty()) { bool in = false; for (wstring p = parentOf(L"C:\\" + e.rel); p.size() > 3 && !in; p = parentOf(p)) in = dead.count(p.substr(3)) != 0; if (in) { if (!e.dir) j.done += cost, j.n++; continue; } }  // son dossier n'a pas pu être créé
            try {
                wstring to = joinPath(j.dst, e.rel); RItem old; if (e.dir) { if (!existing(to, old)) makeDir(to); else if (!old.dir) throw RemoteError{L"un fichier porte déjà ce nom"}; continue; }
                bool rep; if (!settle(e, to, old, rep)) keep[e.top] = 1; else copyFile(e, to, rep ? &old : nullptr);
            } catch (RemoteError& x) { if (x.lost || x.canceled) throw; j.error(prettyName(e.rel), x.text); keep[e.top] = 1; if (e.dir) dead.insert(e.rel); }
            if (!e.dir) j.done = base + cost, j.n++;
        }
        if (move) { vector<wstring> local; for (size_t t = 0; t < j.src.size(); t++) if (!keep[t]) { if (isRemote(j.src[t])) eraseTop(j.src[t]); else local.push_back(j.src[t]); } if (!local.empty()) onUi([local] { if (Win* w = frontWin()) fileOp(w->h, Op::Recycle, local); }); }  // la source ne part que si tout est arrivé
    }
};

void finish(std::shared_ptr<Job> j, bool ok) {  // thread d'interface
    std::unordered_set<wstring> dirs; if (j->op != Op::Copy) for (auto& s : j->src) dirs.insert(parentOf(s)); vector<wstring> names = j->made; if (names.empty() && j->op != Op::Erase && j->exact.empty()) for (auto& s : j->src) names.push_back(leafOf(s));
    for (auto& d : dirs) if (isRemote(d)) showIn(d, {}); if (j->exact.empty() && !j->dst.empty()) showIn(j->dst, names, j->renameAfter && ok && !j->errors());
    const size_t errs = j->errors(); if (!errs) std::erase(jobs, j); Win* w = frontWin(); if (w && ok && !errs && j->exact.empty() && nowMs() - j->born > 1500) toast(*w, trf(L"{} : terminé", {j->title})); if (j->after) j->after(ok && !errs); invalidateAll();
}
void start(std::shared_ptr<Job> j) {
    jobs.push_back(j); invalidateAll(); std::thread([j] {
        bool ok = false; { std::unique_lock l(slotM); while (running >= PARALLEL && !j->cancel) slotC.wait_for(l, std::chrono::milliseconds(300)); running++; }
        try { Runner r{*j}; r.run(); ok = true; } catch (RemoteError& e) { if (!e.canceled) j->error(j->title, e.text); } catch (std::exception&) { j->error(j->title, L"erreur inattendue"); }
        { std::lock_guard l(slotM); running--; } slotC.notify_one(); j->over = true; onUi([j, ok] { finish(j, ok); });
    }).detach();
}
}

// ================================================================ opérations demandées par l'interface
void showIn(const wstring& dir, const vector<wstring>& names, bool rename) {
    Win* f = frontWin(); for (auto& w : app.wins) eachPanel(w->root.get(), [&](Panel& p) { for (auto& t : p.tabs) {
        if (t->list.offline || !t->loaded) continue; bool sub = false; for (auto& [k, s] : t->subs) sub |= same(s.path, dir); bool here = same(t->path, dir); if (!here && !sub) continue;
        if (here && !names.empty() && w.get() == f && &p.tab() == t.get()) { while (rename && clearStep(*t)) {} t->wantSelect = names; t->wantRename = rename; } refresh(*t); } });
}
bool zipLocked(Win& w, const wstring& p) { if (!isZip(p)) return false; toast(w, tr(L"Une archive .zip s'ouvre en lecture seule : copiez son contenu ailleurs pour le modifier"), true); return true; }
void runOp(Win& w, Op op, vector<wstring> src, const wstring& dst) {
    if (zipLocked(w, dst) || ((op == Op::Recycle || op == Op::Erase) && std::any_of(src.begin(), src.end(), [&](auto& s) { return zipLocked(w, s); }))) return;
    if (op == Op::Move && std::any_of(src.begin(), src.end(), [](auto& s) { return isZip(s); })) op = Op::Copy;  // l'archive reste intacte
    vector<wstring> away, here_; for (auto& s : src) (isRemote(s) ? away : here_).push_back(s); if (away.empty() && !isRemote(dst)) { fileOp(w.h, op, src, dst); return; }
    std::map<wstring, vector<wstring>> by; for (auto& s : src) by[remoteRoot(s)].push_back(s);
    if (op == Op::Recycle || op == Op::Erase) {
        if (!here_.empty()) fileOp(w.h, op, here_); auto a = makeAsk(trf(L"Supprimer {} du serveur ?", {away.size() == 1 ? q(prettyName(leafOf(away[0]))) : plural(away.size(), L"élément", L"éléments")}), tr(L"Un serveur n'a pas de corbeille : la suppression est définitive."), {tr(L"Supprimer"), tr(L"Annuler")}, true);
        a->done = [by](int b, const wstring&, bool) { if (!b) for (auto& [root, v] : by) if (!root.empty()) { auto j = std::make_shared<Job>(); j->op = Op::Erase; j->src = v; j->title = trf(L"Suppression sur {}", {siteName(root)}); start(j); } }; ask(a); return;
    }
    for (auto& [root, v] : by) { auto j = std::make_shared<Job>(); j->op = op; j->src = v; j->dst = dst; j->title = isZip(root) ? trf(L"Extraction de {}", {siteName(root)}) : !isRemote(dst) ? trf(L"Téléchargement depuis {}", {siteName(root)}) : root == remoteRoot(dst) ? trf(op == Op::Move ? L"Déplacement sur {}" : L"Copie sur {}", {siteName(root)}) : trf(L"Envoi vers {}", {siteName(dst)}); start(j); }
}
// ================================================================ comparaison de deux dossiers
namespace {
struct CmpEnt { wstring name; bool dir = false; u64 size = 0; u32 mtime = 0; };
struct CmpSide {
    wstring root; std::unique_ptr<Lease> l; bool hidden = false, system = false;
    vector<CmpEnt> list(const wstring& rel, const std::atomic<bool>& stop) {  // lève RemoteError
        const wstring p = rel.empty() ? root : joinPath(root, rel); vector<CmpEnt> v;
        if (!isRemote(p)) {
            WIN32_FIND_DATAW d; HANDLE h = FindFirstFileExW((longPath(p) + L"\\*").c_str(), FindExInfoBasic, &d, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
            if (h == INVALID_HANDLE_VALUE) { DWORD e = GetLastError(); if (e == ERROR_FILE_NOT_FOUND) return v; throw RemoteError{lastErrorText(e)}; }
            do {
                wstring n = d.cFileName; DWORD a = d.dwFileAttributes; if (n == L"." || n == L"..") continue;
                if ((a & FILE_ATTRIBUTE_HIDDEN && !hidden) || (a & FILE_ATTRIBUTE_SYSTEM && !system) || (a & FILE_ATTRIBUTE_REPARSE_POINT && IsReparseTagNameSurrogate(d.dwReserved0))) continue;  // ce que les options masquent, et les liens
                v.push_back({n, (a & FILE_ATTRIBUTE_DIRECTORY) != 0, (u64)d.nFileSizeHigh << 32 | d.nFileSizeLow, ftToUnix(ftOf(d.ftLastWriteTime))});
            } while (FindNextFileW(h, &d));
            FindClose(h); return v;
        }
        for (int k = 0;; k++) try {
            if (!l) l = std::make_unique<Lease>(remoteRoot(root));
            for (auto& i : l->c->list(serverPath(p))) if (!i.link && (hidden || i.name[0] != '.')) v.push_back({nameFromServer(i.name), i.dir, i.size, i.mtime});
            return v;
        } catch (RemoteError& e) { if (e.lost && l) { l->bad = true; l.reset(); } if (!e.lost || e.auth || e.canceled || k == 2 || stop) throw; v.clear(); Sleep(1000); }
    }
};
bool sameTime(u32 a, u32 b) { u32 d = a > b ? a - b : b - a; return d <= 2 || ((a % 60 == 0 || b % 60 == 0) && d < 60); }  // FAT : à 2 s près ; FTP sans MLSD : à la minute

void compareRun(Compare& c) {
    CmpSide s[2]; auto fail = [&](const wstring& where, const wstring& why) { if (c.errs.size() < 200) c.errs.push_back(where + (english() ? L": " : L" : ") + tr(why.c_str())); };
    for (int k = 0; k < 2; k++) {
        s[k].hidden = c.hidden; s[k].system = c.system; c.real[k] = c.root[k];
        if (isRemote(c.root[k])) try { s[k].l = std::make_unique<Lease>(remoteRoot(c.root[k])); c.real[k] = resolveHome(*s[k].l->c, c.root[k]); } catch (RemoteError& e) { fail(siteName(c.root[k]), e.text); return; }
        s[k].root = c.real[k]; if (s[k].l && !s[k].l->c->exactTimes()) c.rough = true;
    }
    const bool fold = !isRemote(c.real[0]) || !isRemote(c.real[1]);  // Windows ne distingue pas « Note » de « note »
    const int toR = isZip(c.real[1]) ? 0 : 1, toL = isZip(c.real[0]) ? 0 : 2;  // une archive ne se modifie pas
    struct Dir { wstring rel[2]; int depth = 0; }; vector<Dir> todo(1); vector<CmpRow> rows;
    while (!todo.empty() && !c.stop) {
        Dir d = std::move(todo.back()); todo.pop_back(); vector<CmpEnt> v[2]; bool bad = false;
        for (int k = 0; k < 2; k++) try { v[k] = s[k].list(d.rel[k], c.stop); } catch (RemoteError& e) { fail(d.rel[k].empty() ? prettyName(leafOf(c.real[k])) : prettyName(d.rel[k]), e.text); bad = true; }
        c.dirs++; if (bad) continue;
        auto rel = [&](int k, const wstring& n) { return d.rel[k].empty() ? n : d.rel[k] + L"\\" + n; };
        auto row = [&](const CmpEnt* a, const CmpEnt* b) {  // de chaque côté : son propre nom, ou celui qu'aura la copie
            CmpRow r; const CmpEnt* e[2] = {a, b};
            for (int k = 0; k < 2; k++) { r.path[k] = rel(k, (e[k] ? e[k] : e[1 - k])->name); if (e[k]) r.has[k] = true, r.dir[k] = e[k]->dir, r.size[k] = e[k]->size, r.mtime[k] = e[k]->mtime; }
            r.rel = r.path[a ? 0 : 1]; return r;
        };
        std::unordered_map<wstring, size_t> at; for (size_t i = 0; i < v[0].size(); i++) at[fold ? foldWide(v[0][i].name) : v[0][i].name] = i; vector<char> used(v[0].size());
        for (auto& b : v[1]) {
            auto it = at.find(fold ? foldWide(b.name) : b.name); if (it == at.end() || used[it->second]) { CmpRow r = row(nullptr, &b); r.can = toL; r.way = toL ? -1 : 0; rows.push_back(std::move(r)); continue; }
            auto& a = v[0][it->second]; used[it->second] = 1;
            if (a.dir && b.dir) { if (d.depth < 64) todo.push_back({{rel(0, a.name), rel(1, b.name)}, d.depth + 1}); continue; }
            if (a.dir != b.dir) { rows.push_back(row(&a, &b)); continue; }  // un fichier d'un côté, un dossier de l'autre : rien à proposer
            const u32 gap = a.mtime > b.mtime ? a.mtime - b.mtime : b.mtime - a.mtime; const bool st = c.rough ? a.size == b.size || gap < 26 * 3600 : sameTime(a.mtime, b.mtime);  // dates imprécises : seul un jour d'écart compte
            if (c.rough ? a.size == b.size : st && a.size == b.size) continue;
            CmpRow r = row(&a, &b); r.can = toR | toL; r.way = st ? 0 : a.mtime > b.mtime ? (toR ? 1 : 0) : (toL ? -1 : 0); rows.push_back(std::move(r));  // le plus récent remplace l'autre ; même date et tailles différentes : à l'utilisateur de choisir
        }
        for (size_t i = 0; i < v[0].size(); i++) if (!used[i]) { CmpRow r = row(&v[0][i], nullptr); r.can = toR; r.way = toR ? 1 : 0; rows.push_back(std::move(r)); }
    }
    std::sort(rows.begin(), rows.end(), [](const CmpRow& x, const CmpRow& y) { return _wcsicmp(x.rel.c_str(), y.rel.c_str()) < 0; }); c.rows = std::move(rows);
}
}
static Panel* neighbour(Win& w) { Panel* o = nullptr; eachPanel(w.root.get(), [&](Panel& p) { if (&p != w.focus && !o && !p.tab().path.empty()) o = &p; }); return o; }
bool canCompare(Win& w) { return !w.tab().path.empty() && neighbour(w); }
void compareFolders(Win& w) {
    Panel* o = neighbour(w); if (w.tab().path.empty() || !o) { toast(w, tr(L"Ouvrez l'autre dossier dans un panneau à côté (Ctrl+D), puis comparez")); return; }
    Panel *a = w.focus, *b = o; if (b->rect.x < a->rect.x - 1 || (std::abs(b->rect.x - a->rect.x) <= 1 && b->rect.y < a->rect.y)) std::swap(a, b);  // à gauche, ou en haut
    const wstring p = a->tab().path, q = b->tab().path; if (same(p, q)) { toast(w, tr(L"Les deux panneaux montrent le même dossier"), true); return; }
    auto inside = [](const wstring& x, const wstring& y) { return y.size() > x.size() && same(y.substr(0, x.size()), x) && (x.back() == L'\\' || y[x.size()] == L'\\'); };
    if (inside(p, q) || inside(q, p)) { toast(w, tr(L"Un des dossiers est à l'intérieur de l'autre"), true); return; }
    for (Panel* x : {a, b}) if (x->tab().list.offline) { toast(w, trf(L"Connectez-vous d'abord à {}", {siteName(x->tab().path)}), true); return; }  // la demande de mot de passe resterait cachée sous la comparaison
    if (w.cmp) w.cmp->stop = true; auto c = std::make_shared<Compare>(); c->root[0] = p; c->root[1] = q; c->hidden = cfg.showHidden; c->system = cfg.showSystem;
    w.cmp = c; w.overlay = Overlay::Compare; w.ui.focus = 0; invalidate(w);
    std::thread([c] { try { compareRun(*c); } catch (RemoteError& e) { c->errs.push_back(tr(e.text.c_str())); } catch (std::exception&) { c->errs.push_back(tr(L"erreur inattendue")); } c->done = true; onUi([] { invalidateAll(); }); }).detach();
}
void copyDifferences(Win& w) {
    auto c = w.cmp; if (!c || !c->done) return;
    for (int way : {1, -1}) {
        const int from = way > 0 ? 0 : 1, to = 1 - from; auto j = std::make_shared<Job>(); std::set<wstring> top;
        for (auto& r : c->rows) if (r.way == way) { j->src.push_back(joinPath(c->real[from], r.path[from])); j->rels.push_back(r.path[to]); top.insert(r.path[to].substr(0, r.path[to].find(L'\\'))); }
        if (j->src.empty()) continue; const wstring& d = c->real[to];
        j->dst = d; j->made.assign(top.begin(), top.end()); j->title = trf(L"Copie des différences vers {}", {isRemote(d) && d == remoteRoot(d) ? siteName(d) : prettyName(leafOf(d))}); start(j);
    }
}

// ================================================================ lecteurs réseau, par les fenêtres de Windows
void connectDrive(Win& w) { if (WNetConnectionDialog(w.h, RESOURCETYPE_DISK) == NO_ERROR) { refreshDrives(); std::thread([] { app.engine.rescanDrives(); }).detach(); } }
static void disconnectDrive(const wstring& path, const wstring& label) {
    auto a = makeAsk(trf(L"Déconnecter {} ?", {q(label)}), tr(L"Le lecteur disparaît aussi de l'Explorateur. Les fichiers restent sur le serveur, et « Connecter un lecteur réseau » le remet."), {tr(L"Déconnecter"), tr(L"Annuler")});
    a->done = [path](int b, const wstring&, bool) { if (b) return; wstring dev = path.substr(0, 2); std::thread([dev] {
        DWORD e = WNetCancelConnection2W(dev.c_str(), CONNECT_UPDATE_PROFILE, FALSE);  // sans forcer : refusé si des fichiers sont ouverts
        onUi([e] { if (!e) { refreshDrives(); std::thread([] { app.engine.rescanDrives(); }).detach(); } else if (Win* w = frontWin()) toast(*w, e == ERROR_OPEN_FILES || e == ERROR_DEVICE_IN_USE ? wstring(tr(L"Des fichiers de ce lecteur sont ouverts : fermez-les, puis réessayez")) : trf(L"Déconnexion impossible : {}", {lastErrorText(e)}), true); });
    }).detach(); };
    ask(a);
}
void driveMenu(Win& w, const wstring& path, float x, float y) {
    const Drive* d = nullptr; for (auto& k : app.drives) if (same(k.path, path)) d = &k; const bool net = d && d->type == DRIVE_REMOTE; const wstring label = d ? d->label : path;
    Win* W = &w; vector<MenuItem> m; POINT sp{(LONG)(x * w.scale), (LONG)(y * w.scale)}; ClientToScreen(w.h, &sp);
    m.push_back({L"", tr(L"Ouvrir"), L"", [=] { navigate(W->tab(), path); }});
    m.push_back({IC_ADD, tr(L"Ouvrir dans un nouvel onglet"), L"Clic milieu", [=] { openTab(*W, *W->focus, path); }});
    m.push_back({IC_SORT, tr(L"Voir ce qui prend de la place"), L"", [=] { Tab& t = W->tab(); navigate(t, path); spaceView(t); }});
    m.push_back({.sep = true});
    if (net) m.push_back({IC_CLOSE, tr(L"Déconnecter le lecteur..."), L"", [=] { disconnectDrive(path, label); }});
    m.push_back({IC_NET, tr(L"Connecter un lecteur réseau..."), L"", [=] { connectDrive(*W); }});
    m.push_back({.sep = true});
    m.push_back({IC_PROPS, tr(L"Propriétés"), L"", [=] { showProperties(W->h, path); }});
    m.push_back({IC_MORE, tr(L"Menu Windows complet..."), L"", [=] { nativeMenu(W->h, sp, {path}, L""); }});
    openMenu(w, std::move(m), x, y);
}
// ================================================================ archives .zip
void compressZip(Win&, const vector<wstring>& src) {
    if (src.empty()) return; const wstring dir = parentOf(src[0]); if (dir.empty() || isRemote(dir)) return;
    const DWORD a = GetFileAttributesW(longPath(src[0]).c_str()); wstring base = src.size() > 1 ? leafOf(dir) : a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) ? leafOf(src[0]) : withoutExt(leafOf(src[0]));
    if (base.empty() || base.find_first_of(L":\\") != wstring::npos) base = L"Archive";
    wstring to = joinPath(dir, base + L".zip"); for (int i = 2; GetFileAttributesW(longPath(to).c_str()) != INVALID_FILE_ATTRIBUTES; i++) to = joinPath(dir, base + L" (" + std::to_wstring(i) + L").zip");
    auto j = std::make_shared<Job>(); j->src = src; j->dst = dir; j->zipTo = to; j->made = {leafOf(to)}; j->renameAfter = true; j->title = trf(L"Création de {}", {leafOf(to)}); start(j);
}
void extractHere(Win&, const vector<wstring>& zips) {
    for (auto& z : zips) { auto j = std::make_shared<Job>(); j->src = {zipPath(z)}; j->dst = parentOf(z); j->fresh = true; j->title = trf(L"Extraction de {}", {leafOf(z)}); start(j); }
}
// Petites opérations : un thread, une connexion de la réserve, et un message si cela échoue.
static void quick(const wstring& what, std::function<void()> f) {
    std::thread([=] { try { f(); } catch (RemoteError& e) { if (!e.canceled) onUi([=] { if (Win* w = frontWin()) toast(*w, what + (english() ? L": " : L" : ") + tr(e.text.c_str()), true); }); } catch (std::exception&) {} }).detach();
}
void remoteRename(Win& w, const wstring& from, const wstring& name) {
    if (zipLocked(w, from)) return;
    quick(tr(L"Renommage impossible"), [=] {
        wstring to = joinPath(parentOf(from), name); withConn(from, [&](Conn& c) { RItem x; bool sameCase = isRemote(from) && from[0] == L's' && foldWide(from) == foldWide(to); if (!sameCase && c.stat(serverPath(to), x, false)) throw RemoteError{L"ce nom existe déjà"}; c.rename(serverPath(from), serverPath(to)); });
        onUi([=] { showIn(parentOf(from), {name}); }); });
}
void remoteBatch(Win& w, vector<std::pair<wstring, wstring>> v) {
    if (v.empty() || zipLocked(w, v[0].first)) return; quick(tr(L"Renommage impossible"), [=] {
        int done = 0, fail = 0; vector<wstring> names; withConn(v[0].first, [&](Conn& c) {  // deux passes, comme en local
            vector<size_t> step; auto tmp = [&](size_t i) { return joinServer(serverPath(parentOf(v[i].first)), "~filo" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(i)); }; RItem x;
            for (size_t i = 0; i < v.size(); i++) try { c.rename(serverPath(v[i].first), tmp(i)); step.push_back(i); } catch (RemoteError& e) { if (e.lost) throw; fail++; }
            for (size_t i : step) { string to = serverPath(joinPath(parentOf(v[i].first), v[i].second)); try { if (c.stat(to, x, false)) throw RemoteError{L"existe"}; c.rename(tmp(i), to); names.push_back(v[i].second); done++; } catch (RemoteError& e) { if (e.lost) throw; fail++; c.rename(tmp(i), serverPath(v[i].first)); } } });
        onUi([=] { std::unordered_set<wstring> d; for (auto& [p, n] : v) if (d.insert(parentOf(p)).second) showIn(parentOf(p), names); if (Win* w = frontWin()) toast(*w, trf(L"{} élément(s) renommé(s)", {std::to_wstring(done)}) + (fail ? trf(L", {} échec(s)", {std::to_wstring(fail)}) : L""), fail > 0); }); });
}
void remoteCreate(Win&, const wstring& dir, const wstring& name, bool folder) {
    quick(tr(L"Création impossible"), [=] {
        wstring n = name; withConn(dir, [&](Conn& c) { std::unordered_set<wstring> have; for (auto& i : c.list(serverPath(dir))) have.insert(foldWide(nameFromServer(i.name))); for (int i = 2; have.count(foldWide(n)); i++) n = Runner::numbered(name, i); string p = serverPath(joinPath(dir, n)); if (folder) c.mkdir(p); else c.put(p, [](char*, size_t) -> size_t { return 0; }, nullptr); });
        onUi([=] { showIn(dir, {n}, true); }); });
}
wstring modeText(u16 m) { wstring s; for (int i = 8; i >= 0; i--) s += m >> i & 1 ? L"xwr"[i % 3] : L'-'; return s; }
void remoteMode(Win&, const wstring& path, u16 mode) {
    wchar_t b[16]; swprintf_s(b, L"%03o", mode); auto a = makeAsk(trf(L"Droits de {}", {q(prettyName(leafOf(path)))}), mode ? trf(L"Actuellement {} : propriétaire, groupe, autres (4 lire, 2 écrire, 1 exécuter).", {modeText(mode)}) : wstring(tr(L"Ce serveur n'indique pas les droits actuels.")), {tr(L"Appliquer"), tr(L"Annuler")}); a->hasEdit = true; a->label = tr(L"Droits, en octal"); a->edit.set(mode ? b : L"644", true);
    a->done = [=](int r, const wstring& t, bool) { if (r) return; if (t.size() < 3 || t.size() > 4 || t.find_first_not_of(L"01234567") != wstring::npos) { if (Win* w = frontWin()) toast(*w, tr(L"Droits attendus en octal, par exemple 644 ou 755"), true); return; } u32 m = wcstoul(t.c_str(), nullptr, 8); quick(tr(L"Droits inchangés"), [=] { withConn(path, [&](Conn& c) { c.chmod(serverPath(path), m); }); onUi([=] { showIn(parentOf(path), {leafOf(path)}); }); }); }; ask(a);
}
void remoteTerminal(Win& w, const wstring& path) {
    Address a; if (!addressOf(path, a) || a.proto != Proto::Sftp) { toast(w, tr(L"Le terminal demande une connexion SFTP"), true); return; } auto* s = siteOf(path); wstring host = a.host[0] == L'[' ? a.host.substr(1, a.host.size() - 2) : a.host, args = L"-t"; if (a.port) args += L" -p " + std::to_wstring(a.port); if (!a.user.empty()) args += L" -l \"" + a.user + L"\""; if (s && !s->key.empty()) args += L" -i \"" + s->key + L"\""; args += L" -- " + host;
    wstring dir = toWide(serverPath(path)); if (path.find(L"\\~") == wstring::npos && dir != L"/" && std::all_of(dir.begin(), dir.end(), [](wchar_t c) { return iswalnum(c) || wcschr(L"/._-+@ ", c); })) args += L" \"cd '" + dir + L"' && exec $SHELL -l\"";  // seulement un nom sans caractère spécial : il part dans une ligne de commande
    if ((INT_PTR)ShellExecuteW(nullptr, L"open", L"wt.exe", (L"ssh " + args).c_str(), nullptr, SW_SHOWNORMAL) <= 32) ShellExecuteW(nullptr, L"open", L"ssh.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
}

// ================================================================ presse-papiers : un fichier distant n'existe pas pour Windows, Filo retient la liste
static struct { vector<wstring> v; bool cut = false; DWORD seq = 0; } held;
void copyPaths(Win& w, const vector<wstring>& v, bool cut) {
    if (v.empty()) return; app.cut = cut ? v : vector<wstring>{}; if (std::none_of(v.begin(), v.end(), [](auto& p) { return isRemote(p); })) { clipSetFiles(w.h, v, cut); return; }
    wstring s; for (auto& p : v) s += (s.empty() ? L"" : L"\r\n") + toUrl(p); clipSetText(w.h, s); held = {v, cut, GetClipboardSequenceNumber()};
}
static bool isHeld() { return !held.v.empty() && held.seq == GetClipboardSequenceNumber(); }
bool pasteReady() { return isHeld() || clipHasFiles(); }
bool pasteFrom(Win& w, vector<wstring>& v, bool& cut) { if (!isHeld()) return clipGetFiles(w.h, v, cut); v = held.v; cut = held.cut; if (cut) held.v.clear(); return true; }

// ================================================================ modification sur place : le fichier est téléchargé, ouvert, et renvoyé à chaque enregistrement
namespace {
struct Edit { wstring remote, local; u64 rsize = 0; u32 rtime = 0; u64 lsize = 0, ltime = 0, seenSize = 0, seenTime = 0, badTime = 0; bool busy = false, dirty = false; };
std::mutex em; vector<std::shared_ptr<Edit>> edits; bool watching = false;
bool stamp(const wstring& p, u64& size, u64& time) { WIN32_FILE_ATTRIBUTE_DATA a; if (!GetFileAttributesExW(longPath(p).c_str(), GetFileExInfoStandard, &a)) return false; size = (u64)a.nFileSizeHigh << 32 | a.nFileSizeLow; time = ftOf(a.ftLastWriteTime); return true; }
void sendBack(std::shared_ptr<Edit> e) {
    const wstring name = prettyName(leafOf(e->remote)), who = siteName(e->remote); u64 ls, lt; bool ok = false; wstring err;
    try {
        if (!stamp(e->local, ls, lt)) throw RemoteError{L"copie locale introuvable"};
        for (int k = 0; !ok; k++) try { withConn(e->remote, [&](Conn& c) {
            const string p = serverPath(e->remote); RItem now, old; bool there = c.stat(p, now); if (!there || now.size != e->rsize || now.mtime != e->rtime) { auto a = makeAsk(trf(L"{} a changé sur le serveur", {q(name)}), tr(there ? L"Il a été modifié depuis que vous l'avez ouvert. Votre version le remplacera." : L"Il n'y est plus. Votre version le recréera."), {tr(L"Envoyer ma version"), tr(L"Ne pas envoyer")}); if (askWait(a)) throw RemoteError{L"non envoyé", false, true}; }
            if (there) c.stat(p, old, false); Handle h(CreateFileW(longPath(e->local).c_str(), GENERIC_READ, 7, nullptr, OPEN_EXISTING, 0, nullptr)); if (!h) throw RemoteError{lastErrorText(GetLastError())};
            c.put(p, [&](char* b, size_t n) -> size_t { DWORD g = 0; if (!ReadFile(h.h, b, (DWORD)n, &g, nullptr)) throw RemoteError{lastErrorText(GetLastError())}; return g; }, there ? &old : nullptr); if (c.stat(p, now)) { std::lock_guard g(em); e->rsize = now.size; e->rtime = now.mtime; } }); ok = true; }
        catch (RemoteError& x) { if (!x.lost || x.canceled || k) throw; }
    } catch (RemoteError& x) { err = x.canceled ? L"" : wstring(tr(x.text.c_str())); }
    { std::lock_guard g(em); e->busy = false; if (ok) e->lsize = ls, e->ltime = lt, e->dirty = false; else e->badTime = lt; }
    onUi([=] { Win* w = frontWin(); if (ok) showIn(parentOf(e->remote), {}); if (w && (ok || !err.empty())) toast(*w, ok ? trf(L"{} envoyé sur {}", {q(name), who}) : trf(L"{} n'a pas été envoyé : {}. Enregistrez-le à nouveau pour réessayer.", {q(name), err}), !ok); });
}
void watchEdits() {
    for (;; Sleep(700)) {
        vector<std::shared_ptr<Edit>> go; { std::lock_guard g(em); for (auto& e : edits) { u64 s, t; if (e->busy || !stamp(e->local, s, t)) continue; if (s == e->lsize && t == e->ltime) { e->dirty = false; continue; } e->dirty = true; bool calm = s == e->seenSize && t == e->seenTime; e->seenSize = s; e->seenTime = t; if (!calm || t == e->badTime) continue;
            Handle h(CreateFileW(longPath(e->local).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr)); if (h) e->busy = true, go.push_back(e); } }  // encore verrouillé : l'éditeur n'a pas fini d'écrire
        for (auto& e : go) std::thread(sendBack, e).detach();
    }
}
void markFromWeb(const wstring& p) {  // comme un téléchargement de navigateur : Windows prévient avant d'exécuter
    if (!AssocIsDangerous((L"." + extOf(p)).c_str())) return; Handle z(CreateFileW((longPath(p) + L":Zone.Identifier").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr)); const char s[] = "[ZoneTransfer]\r\nZoneId=3\r\n"; DWORD k; if (z) WriteFile(z.h, s, sizeof s - 1, &k, nullptr);
}
// Un script s'ouvre dans un éditeur, jamais dans son interpréteur ; un programme demande confirmation.
void openLocal(const wstring& p, const wstring& host) {
    Win* w = frontWin(); if (!w) return; wstring ext = L"." + extOf(p); wchar_t exe[MAX_PATH] = {}; DWORD n = MAX_PATH; bool has = ext.size() > 1 && SUCCEEDED(AssocQueryStringW(ASSOCF_INIT_IGNOREUNKNOWN, ASSOCSTR_EXECUTABLE, ext.c_str(), L"open", exe, &n)) && *exe; wstring run = foldWide(withoutExt(leafOf(exe)));
    static const std::unordered_set<wstring> script = {L".js", L".jse", L".mjs", L".vbs", L".vbe", L".wsf", L".wsh", L".ps1", L".psm1", L".psd1", L".bat", L".cmd", L".reg", L".inf"}, interp = {L"wscript", L"cscript", L"powershell", L"pwsh", L"cmd", L"python", L"pythonw", L"py", L"pyw", L"node", L"bash", L"git-bash", L"sh", L"mintty", L"ruby", L"rubyw", L"perl", L"php", L"mshta", L"regedit", L"autohotkey", L"autohotkeyu64", L"lua"};
    const bool editor = run.find(L"code") != wstring::npos || run.find(L"notepad") != wstring::npos || run.find(L"sublime") != wstring::npos;
    if (!has || (script.count(ext) && !editor) || interp.count(run)) { if (has || !AssocIsDangerous(ext.c_str())) { wchar_t d[MAX_PATH]; GetSystemDirectoryW(d, MAX_PATH); ShellExecuteW(w->h, L"open", (wstring(d) + L"\\notepad.exe").c_str(), (L"\"" + p + L"\"").c_str(), nullptr, SW_SHOWNORMAL); return; } }
    if (!AssocIsDangerous(ext.c_str())) { openPath(w->h, p); return; }
    auto a = makeAsk(trf(L"Ouvrir {} ?", {q(leafOf(p))}), trf(L"Ce type de fichier peut exécuter un programme sur ce PC. Il vient de {}.", {host}), {tr(L"Ouvrir"), tr(L"Annuler")}, true); a->done = [p](int b, const wstring&, bool) { if (Win* w = frontWin(); w && !b) openPath(w->h, p); }; ask(a);
}
}
void remoteOpen(Win& w, const wstring& path) {
    wchar_t id[24]; swprintf_s(id, L"%016llx", hashStr(path)); wstring dir = appDataDir(true) + L"\\distant"; CreateDirectoryW(dir.c_str(), nullptr); dir += L"\\"; dir += id; CreateDirectoryW(dir.c_str(), nullptr); wstring local = joinPath(dir, safeLocalName(leafOf(path))); const wstring host = siteName(path);
    { std::lock_guard g(em); for (auto& e : edits) if (e->remote == path) { u64 s, t; if (e->busy || (stamp(local, s, t) && (s != e->lsize || t != e->ltime))) { w.deferred.push_back([=] { openLocal(local, host); }); return; } } }  // modifications pas encore envoyées : on les garde
    for (auto& j : jobs) if (j->exact == local && !j->over) return; auto j = std::make_shared<Job>(); j->src = {path}; j->exact = local; j->title = trf(L"Ouverture de {}", {q(prettyName(leafOf(path)))});
    j->after = [=](bool ok) { if (!ok) return; quick(tr(L"Ouverture impossible"), [=] {
        markFromWeb(local); if (extOf(local) == L"zip") { onUi([=] { if (Win* w = frontWin()) navigate(w->tab(), zipPath(local)); }); return; }  // une archive s'ouvre dans Filo
        if (isZip(path)) { onUi([=] { openLocal(local, host); }); return; }  // rien à renvoyer
        RItem i; withConn(path, [&](Conn& c) { c.stat(serverPath(path), i); }); { std::lock_guard g(em); std::erase_if(edits, [&](auto& e) { return e->remote == path; }); auto e = std::make_shared<Edit>(); e->remote = path; e->local = local; e->rsize = i.size; e->rtime = i.mtime; stamp(local, e->lsize, e->ltime); edits.push_back(e); if (!watching) watching = true, std::thread(watchEdits).detach(); }
        onUi([=] { openLocal(local, host); }); }); };
    start(j);
}

// ================================================================ suivi
static bool shown(const Job& j) { return nowMs() - j.born > 400 || j.over; }
bool serversBusy(wstring& why) {
    size_t n = 0; for (auto& j : jobs) n += !j->over; if (n) { why = plural(n, L"transfert est en cours.", L"transferts sont en cours."); return true; }
    std::lock_guard g(em); for (auto& e : edits) if (e->busy || e->dirty) { why = trf(L"{} n'a pas encore été envoyé sur le serveur.", {q(prettyName(leafOf(e->remote)))}); return true; } return false;
}
void serversExit() {
    for (auto& j : jobs) j->cancel = true; const double t0 = nowMs();  // le temps de retirer les fichiers incomplets
    for (bool cut = false; nowMs() - t0 < 2500 && std::any_of(jobs.begin(), jobs.end(), [](auto& j) { return !j->over; }); Sleep(30)) if (!cut && nowMs() - t0 > 1200) { cut = true; for (auto& j : jobs) { std::lock_guard g(j->m); for (auto* c : j->live) c->abort(); } }
    std::lock_guard g(em); for (auto& e : edits) { u64 s, t; if (!e->busy && stamp(e->local, s, t) && s == e->lsize && t == e->ltime) DeleteFileW(longPath(e->local).c_str()), RemoveDirectoryW(parentOf(e->local).c_str()); } }
bool serversTick() {
    closeOldConns(); double now = nowMs(); bool any = false; for (auto& j : jobs) {
        if (j->over) continue; any = true; if (j->cancel && !j->cancelAt) j->cancelAt = now; if (j->cancelAt && now - j->cancelAt > 2500) { std::lock_guard g(j->m); for (auto* c : j->live) c->abort(); }  // arrêt propre d'abord, puis on coupe
        if (now - j->lastAt > 500) { u64 d = j->done; double v = j->lastAt && d >= j->lastDone ? (d - j->lastDone) * 1000.0 / (now - j->lastAt) : 0; j->speed = j->speed ? j->speed * .7 + v * .3 : v; j->lastAt = now; j->lastDone = d; } }
    return any;
}
static constexpr float LINE = 34;
float transfersHeight() { int n = 0; for (auto& j : jobs) n += shown(*j); return n ? std::min(n, 4) * LINE + 8 : 0; }
void drawTransfers(Win& w, Rect r) {
    gfx.fill(r, th.side, 8); gfx.stroke(r, th.line, 8); r = r.inset(12, 4); int more = -4; for (auto& j : jobs) more += shown(*j); int k = 0;
    for (auto& j : jobs) {
        if (!shown(*j)) continue; if (++k > 4) break; Rect x = r.cutT(LINE); wstring now; size_t errs; { std::lock_guard g(j->m); now = j->now; errs = j->errs.size(); } const bool over = j->over; const u64 d = j->done, t = j->total; const int n = j->n, files = j->files;
        Rect c = x.cutR(26); c = {c.x, c.y + 5, 24, 24}; if (ui->button(uid(j.get(), 1), c, IC_CLOSE)) w.deferred.push_back([j] { if (j->over) std::erase(jobs, j); else j->cancel = true; invalidateAll(); }); ui->tooltip(c, over ? tr(L"Fermer") : tr(L"Arrêter")); x.cutR(8);
        if (over) { Rect b = x.cutR(88).inset(0, 4); if (ui->button(uid(j.get(), 2), b, nullptr, tr(L"Détails"))) w.deferred.push_back([j] { wstring s; { std::lock_guard g(j->m); for (size_t i = 0; i < j->errs.size() && i < 12; i++) s += (i ? L"\n" : L"") + j->errs[i]; if (j->errs.size() > 12) s += L"\n" + trf(L"et {} autres.", {std::to_wstring(j->errs.size() - 12)}); } auto a = makeAsk(j->title, s, {tr(L"Fermer")}); a->done = [j](int, const wstring&, bool) { std::erase(jobs, j); }; ask(a); }); x.cutR(10);
            gfx.text(x.cutL(22), IC_INFO, F_ICON_S, th.danger); float tw = gfx.text(x, j->title, F_UI, th.text); x.cutL(tw + 12); gfx.text(x, plural(errs, L"élément n'a pas été traité", L"éléments n'ont pas été traités"), F_SMALL, th.danger); continue; }
        wstring info = j->cancel ? tr(L"Arrêt...") : j->op == Op::Erase ? (n ? plural(n, L"supprimé", L"supprimés") : L"") : (files > 1 ? fmtCount(std::min(n + 1, files)) + L" / " + fmtCount(files) + L"   " : L"") + (t ? fmtSize(std::min(d, t)) + tr(L" sur ") + fmtSize(t) : L"");
        if (!j->cancel && t && j->speed > 1) { double s = (t - std::min(d, t)) / j->speed; info += L"   " + fmtSize((u64)j->speed) + L"/s" + (s > 5 && s < 86400 ? L", " + (s < 60 ? std::to_wstring((int)s) + L" s" : s < 3600 ? std::to_wstring((int)(s / 60) + 1) + L" min" : std::to_wstring((int)(s / 3600)) + L" h") : L""); }
        if (k == 4 && more > 0) info += L"   (+" + std::to_wstring(more) + L")"; if (x.w > 420) { Rect i = x.cutR(std::min(gfx.width(info, F_SMALL) + 6, x.w * .42f)); gfx.text(i, info, F_SMALL, th.dim, A_RIGHT); x.cutR(12); }
        if (j->op != Op::Erase) { Rect g = x.cutR(std::min(180.f, x.w * .35f)); x.cutR(12); g.y += LINE / 2 - 2; g.h = 4; gfx.fill(g, mix(th.bg, th.text, .16f), 2); if (t) g.w = std::max(4.f, g.w * (float)std::min(1.0, (double)d / t)), gfx.fill(g, th.accent, 2); }
        float tw = gfx.text(x, j->title, F_UI, th.text); x.cutL(tw + 10); if (x.w > 50 && !now.empty() && j->exact.empty()) gfx.text(x, now, F_SMALL, th.faint);
    }
}

// Filo - stockage de l'index : construction, mises à jour, cache disque, suivi du journal NTFS.
#include "index.h"
#include <execution>
#include <winnetwk.h>
#pragma comment(lib, "mpr.lib")

u8 attrFromWin(DWORD a) {
    return (a & FILE_ATTRIBUTE_DIRECTORY ? A_DIR : 0) | (a & FILE_ATTRIBUTE_HIDDEN ? A_HIDDEN : 0) |
           (a & FILE_ATTRIBUTE_SYSTEM ? A_SYSTEM : 0) | (a & FILE_ATTRIBUTE_REPARSE_POINT ? A_REPARSE : 0);
}

// ================================================================ Volume
u8 Volume::noisy(u32 parentId, string_view f, u8 a) const {
    if (!(a & A_DIR) || f.empty()) return 0;
    if (f == "$recycle.bin") return A_TRASH | A_NOISY;
    if (a & A_HIDDEN || f[0] == '.' || f[0] == '$' || f == "node_modules" || f == "__pycache__") return A_NOISY;
    if (parentId == ROOT_ID && (f == "windows" || f == "program files" || f == "program files (x86)" || f == "programdata")) return A_NOISY;
    return 0;
}

int Volume::reach(u32 e, u32 scopeId) const {
    int r = attr[e] & A_NOISY ? 2 : 1;
    bool in = scopeId == ROOT_ID;
    if (attr[e] & A_TRASH) return 0;
    for (int depth = 0; depth < 256; depth++) {
        u32 p = parent[e];
        if (p == scopeId) in = true;
        if (p == ROOT_ID) return in ? r : 0;
        e = find(p);
        if (e == NONE || attr[e] & (A_DEAD | A_TRASH)) return 0;
        if (attr[e] & A_NOISY && (!in || scopeId == ROOT_ID)) r = 2;  // chercher DANS un dossier bruyant ne pénalise pas son contenu
    }
    return 0;
}

static int ancestors(const Volume& v, u32 e, u32* chain, int max) {
    int n = 0;
    for (u32 p = v.parent[e]; p != ROOT_ID && n < max;) {
        u32 pe = v.find(p);
        if (pe == NONE) break;
        chain[n++] = pe;
        p = v.parent[pe];
    }
    return n;
}
wstring Volume::dirPath(u32 e) const {
    u32 chain[256]; int n = ancestors(*this, e, chain, 256);
    wstring s(1, letter); s += L":\\";
    while (n--) { s += toWide(name(chain[n])); if (n) s += L'\\'; }
    return s;
}
wstring Volume::path(u32 e) const {
    if (id[e] == ROOT_ID) return wstring(1, letter) + L":\\";
    return joinPath(dirPath(e), toWide(name(e)));
}
string Volume::foldPath(u32 e) const {
    u32 chain[256]; int n = ancestors(*this, e, chain, 256);
    string s(1, (char)(letter | 32)); s += ":\\";
    while (n--) { s += fold(chain[n]); s += '\\'; }
    s += fold(e);
    return s;
}

void Volume::build(vector<Batch>& bs) {
    size_t nb = bs.size(), n = 1, nn = 2, ff = 3; u32 maxId = ROOT_ID;
    vector<string> fb(nb); vector<vector<u32>> fl(nb); vector<u32> mx(nb);
    parallelFor((int)nb, [&](int b) {
        auto& B = bs[b]; u32 m = 0; const char* p = B.names.data();
        fb[b].reserve(B.names.size() + B.recs.size()); fl[b].reserve(B.recs.size());
        for (auto& r : B.recs) {
            fl[b].push_back((u32)fb[b].size());
            foldAppend(fb[b], {p, r.nameLen}); fb[b] += '\0';
            p += r.nameLen; m = std::max(m, std::max(r.id, r.parent));
        }
        mx[b] = m;
    });
    vector<size_t> eo(nb), no(nb), fo(nb);
    for (size_t b = 0; b < nb; b++) {
        eo[b] = n; no[b] = nn; fo[b] = ff;
        n += bs[b].recs.size(); nn += bs[b].names.size(); ff += fb[b].size(); maxId = std::max(maxId, mx[b]);
    }
    // marge de 1/16 pour absorber les ajouts sans réallocation
    auto fit = [&](auto& v, size_t k) { v.clear(); v.reserve(k + k / 16 + 65536); v.resize(k); };
    fit(nameOff, n); fit(foldOff, n + 1); fit(nameLen, n); fit(id, n); fit(parent, n); fit(mtime, n); fit(size, n); fit(files, n); fit(attr, n);
    fit(names, nn); fit(folds, ff);
    idToEntry.assign((size_t)maxId + 1 + 65536, NONE); dead = 0;

    // entrée 0 : la racine du disque
    names[0] = (char)letter; names[1] = ':'; folds[0] = (char)(letter | 32); folds[1] = ':'; folds[2] = 0;
    nameLen[0] = 2; id[0] = parent[0] = ROOT_ID; attr[0] = A_DIR;

    parallelFor((int)nb, [&](int b) {
        auto& B = bs[b]; size_t e = eo[b], np = no[b];
        memcpy(names.data() + np, B.names.data(), B.names.size());
        memcpy(folds.data() + fo[b], fb[b].data(), fb[b].size());
        for (size_t i = 0; i < B.recs.size(); i++, e++) {
            auto& r = B.recs[i];
            nameOff[e] = (u32)np; nameLen[e] = r.nameLen; np += r.nameLen;
            foldOff[e] = (u32)(fo[b] + fl[b][i]);
            id[e] = r.id; parent[e] = r.parent; mtime[e] = r.mtime; size[e] = r.attr & A_DIR ? 0 : r.size;
        }
        B.names = {}; fb[b] = {};
    });
    foldOff[n] = (u32)ff;
    for (size_t b = 0; b < nb; b++) {
        u32 e = (u32)eo[b];
        for (auto& r : bs[b].recs) { attr[e] = r.attr | noisy(r.parent, fold(e), r.attr); idToEntry[r.id] = e++; }
        bs[b].recs = {};
    }
    for (auto& b : bs) for (u32 x : b.locked) if (u32 e = find(x); e != NONE) attr[e] |= A_LOCKED;
    idToEntry[ROOT_ID] = 0;
    for (u32 e = 1; e < count(); e++) if (!(attr[e] & A_DIR)) bubble(parent[e], (i64)size[e], 1);
    buildRanks(); if (!kids.empty()) indexKids();
}

static size_t kidHash(u32 parentId, string_view f) { u64 h = 14695981039346656037ull ^ parentId * 0x9E3779B97F4A7C15ull; for (char c : f) h = (h ^ (u8)c) * 1099511628211ull; return (size_t)(h ^ h >> 29); }
void Volume::indexKids() {
    size_t cap = 1024; while (cap < (size_t)live() * 2) cap *= 2;
    kids.assign(cap, NONE); kidsUsed = 0; nextId = 16;
    for (u32 e = 1; e < count(); e++) { nextId = std::max(nextId, id[e] + 1); if (!(attr[e] & A_DEAD)) addKid(e); }
}
void Volume::addKid(u32 e) {
    size_t m = kids.size() - 1, i = kidHash(parent[e], fold(e)) & m; while (kids[i] != NONE) i = (i + 1) & m;
    kids[i] = e; kidsUsed++;
}
u32 Volume::child(u32 parentId, string_view nm) const {
    if (kids.empty()) return NONE;
    string f; foldAppend(f, nm); size_t m = kids.size() - 1; u32 close = NONE; wstring w;
    for (size_t i = kidHash(parentId, f) & m; kids[i] != NONE; i = (i + 1) & m) {
        u32 e = kids[i]; if (parent[e] != parentId || attr[e] & A_DEAD || fold(e) != f) continue;
        if (name(e) == nm) return e;
        if (w.empty()) w = toWide(nm);  // « Été » et « ete » se replient pareil mais sont deux fichiers différents
        wstring n = toWide(name(e)); if (CompareStringOrdinal(n.data(), (int)n.size(), w.data(), (int)w.size(), TRUE) == CSTR_EQUAL) close = e;
    }
    return close;
}
u32 Volume::findPath(wstring_view rel) const {
    u32 e = 0;
    while (!rel.empty()) {
        size_t k = rel.find(L'\\'); wstring_view part = rel.substr(0, k); rel = k == rel.npos ? wstring_view{} : rel.substr(k + 1);
        if (part.empty()) continue;
        if ((e = child(id[e], toUtf8(part))) == NONE) return NONE;
    }
    return e;
}
u32 Volume::prune() {
    vector<u8> st(count()); vector<u32> chain; u32 n = 0; st[0] = 1;  // 1 : rattaché à la racine, 2 : perdu
    for (u32 e = 1; e < count(); e++) {
        if (attr[e] & A_DEAD || st[e]) continue;
        u32 x = e; chain.clear(); while (x != NONE && !st[x] && chain.size() < 4096) { chain.push_back(x); x = find(parent[x]); }
        u8 r = x != NONE && st[x] == 1 ? 1 : 2; for (u32 c : chain) st[c] = r;
    }
    for (u32 e = 1; e < count(); e++) if (st[e] == 2 && !(attr[e] & A_DEAD)) { attr[e] |= A_DEAD; dead++; n++; if (find(id[e]) == e) idToEntry[id[e]] = NONE; }
    return n;
}

void Volume::bubble(u32 p, i64 ds, i32 df) {
    for (int d = 0; d < 256; d++) {
        u32 e = find(p);
        if (e == NONE) return;
        size[e] += ds; files[e] += df;
        if (p == ROOT_ID) return;
        p = parent[e];
    }
}

void Volume::buildRanks() {
    struct K { u64 k; u32 e; };
    u32 n = count(); vector<K> ks(n);
    parallelFor((n + 65535) / 65536, [&](int c) {
        for (u32 e = c * 65536u, end = std::min(n, e + 65536u); e < end; e++) {
            auto f = fold(e); u64 k = 0; memcpy(&k, f.data(), std::min<size_t>(8, f.size()));
            ks[e] = {_byteswap_uint64(k), e};
        }
    });
    std::sort(std::execution::par, ks.begin(), ks.end(), [&](const K& a, const K& b) {
        if (a.k != b.k) return a.k < b.k;
        int c = fold(a.e).compare(fold(b.e));
        return c ? c < 0 : a.e < b.e;
    });
    order.resize(n); rank.clear(); rank.reserve(n + n / 16 + 65536); rank.resize(n);
    for (u32 i = 0; i < n; i++) { order[i] = ks[i].e; rank[ks[i].e] = i; }
}

u32 Volume::append(const Delta& d, u64 sz, u32 nf) {
    u32 e = count();
    nameOff.push_back((u32)names.size()); nameLen.push_back((u16)d.name.size()); names += d.name;
    foldAppend(folds, d.name); folds += '\0'; foldOff.push_back((u32)folds.size());
    id.push_back(d.id); parent.push_back(d.parent); mtime.push_back(d.mtime); size.push_back(sz); files.push_back(nf);
    attr.push_back(0); attr[e] = d.attr | noisy(d.parent, fold(e), d.attr);
    auto it = std::lower_bound(order.begin(), order.end(), fold(e), [&](u32 a, string_view f) { return fold(a) < f; });
    rank.push_back((u32)(it - order.begin()));
    if (d.id >= idToEntry.size()) idToEntry.resize((size_t)d.id + 65536, NONE);
    idToEntry[d.id] = e;
    if (!kids.empty()) { nextId = std::max(nextId, d.id + 1); if ((size_t)kidsUsed * 4 > kids.size() * 3) indexKids(); else addKid(e); }
    return e;
}
void Volume::kill(u32 e) {
    if (attr[e] & A_DEAD) return;
    attr[e] |= A_DEAD; dead++;
    bubble(parent[e], -(i64)size[e], attr[e] & A_DIR ? -(i32)files[e] : -1);
    if (idToEntry[id[e]] == e) idToEntry[id[e]] = NONE;
}
void Volume::apply(const Delta& d) {
    if (d.id < 16) return;  // métafichiers NTFS et racine
    u32 e = find(d.id);
    if (d.removed) { if (e != NONE) kill(e); return; }
    if (e != NONE && (d.metaOnly || (parent[e] == d.parent && name(e) == d.name))) {
        mtime[e] = d.mtime;
        if (!(attr[e] & A_DIR) && size[e] != d.size) { bubble(parent[e], (i64)d.size - (i64)size[e], 0); size[e] = d.size; }
        attr[e] = d.attr | noisy(parent[e], fold(e), d.attr) | (attr[e] & A_LOCKED);
        return;
    }
    if (d.metaOnly || d.name.empty()) return;
    u64 sz = d.attr & A_DIR ? 0 : d.size; u32 nf = 0; u8 keep = 0;
    if (e != NONE) {
        // un dossier déplacé garde son contenu, sauf si le numéro a été réutilisé pour un nouveau dossier
        if (d.attr & attr[e] & A_DIR && !d.created) sz = size[e], nf = files[e], keep = attr[e] & A_LOCKED;
        kill(e);
    }
    attr[append(d, sz, nf)] |= keep;
    bubble(d.parent, (i64)sz, d.attr & A_DIR ? (i32)nf : 1);
}
void Volume::compact() {
    if (!dead) return;
    u32 n = count(); vector<Batch> b(1 + n / 65536);
    parallelFor((int)b.size(), [&](int c) {
        for (u32 e = std::max(1u, c * 65536u), end = std::min(n, (c + 1) * 65536u); e < end; e++) {
            if (attr[e] & A_DEAD) continue;
            b[c].recs.push_back({size[e], id[e], parent[e], mtime[e], nameLen[e], (u8)(attr[e] & ~(A_NOISY | A_TRASH)), 0});
            b[c].names += name(e);
        }
    });
    build(b);
}

// ---------------------------------------------------------------- cache disque
namespace {
struct CacheHead { char magic[8]; u64 namesN, foldsN, journal; i64 usn; u32 version, n, idN, orderN, serial, dead, letter, ntfs; };
constexpr u32 CACHE_VERSION = 5;
bool writeAll(HANDLE h, const void* p, u64 n) {
    for (const char* c = (const char*)p; n;) {
        DWORD w, k = (DWORD)std::min<u64>(n, 64 << 20);
        if (!WriteFile(h, c, k, &w, nullptr) || w != k) return false;
        c += k; n -= k;
    }
    return true;
}
bool readAll(HANDLE h, void* p, u64 n) {
    for (char* c = (char*)p; n;) {
        DWORD r, k = (DWORD)std::min<u64>(n, 64 << 20);
        if (!ReadFile(h, c, k, &r, nullptr) || !r) return false;
        c += r; n -= r;
    }
    return true;
}
}
bool Volume::save(const wstring& file) const {
    wstring tmp = file + L".tmp"; bool ok;
    {
        Handle h(CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr));
        if (!h) return false;
        CacheHead H{{'F', 'I', 'L', 'O', 'I', 'D', 'X', 0}, names.size(), folds.size(), journalId, nextUsn, CACHE_VERSION, count(), (u32)idToEntry.size(), (u32)order.size(), serial, dead, (u32)letter, ntfs};
        auto W = [&](auto& v) { return writeAll(h.h, v.data(), v.size() * sizeof(v[0])); };
        ok = writeAll(h.h, &H, sizeof H) && W(nameOff) && W(foldOff) && W(nameLen) && W(id) && W(parent) && W(mtime) && W(rank) && W(size) && W(files) && W(attr) && W(names) && W(folds) && W(idToEntry) && W(order);
    }
    if (!ok) { DeleteFileW(tmp.c_str()); return false; }
    return MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING);
}
bool Volume::load(const wstring& file) {
    Handle h(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!h) return false;
    CacheHead H; LARGE_INTEGER fs;
    if (!readAll(h.h, &H, sizeof H) || memcmp(H.magic, "FILOIDX", 8) || H.version != CACHE_VERSION || H.serial != serial || !H.n || !GetFileSizeEx(h.h, &fs)) return false;
    if (H.namesN > 0xFFFFFFFF || H.foldsN > 0xFFFFFFFF) return false;
    u64 perEntry = 4 * 7 + 2 + 8 + 1;  // 7 tableaux u32, nameLen, size, attr
    if ((u64)fs.QuadPart != sizeof H + H.n * perEntry + 4 + H.namesN + H.foldsN + ((u64)H.idN + H.orderN) * 4) return false;
    auto R = [&](auto& v, u64 n) { v.reserve(n + n / 16 + 65536); v.resize(n); return readAll(h.h, v.data(), n * sizeof(v[0])); };
    if (!(R(nameOff, H.n) && R(foldOff, (u64)H.n + 1) && R(nameLen, H.n) && R(id, H.n) && R(parent, H.n) && R(mtime, H.n) && R(rank, H.n) && R(size, H.n) && R(files, H.n) && R(attr, H.n) && R(names, H.namesN) && R(folds, H.foldsN) && R(idToEntry, H.idN) && R(order, H.orderN))) return false;
    // un fichier abîmé ne doit jamais provoquer d'accès hors limites
    std::atomic<bool> good{foldOff[H.n] == H.foldsN && H.idN > ROOT_ID};
    parallelFor((H.n + 65535) / 65536, [&](int c) {
        for (u32 e = c * 65536u, end = std::min(H.n, e + 65536u); e < end; e++)
            if ((u64)nameOff[e] + nameLen[e] > H.namesN || foldOff[e] >= foldOff[e + 1] || foldOff[e + 1] > H.foldsN || folds[foldOff[e + 1] - 1] || id[e] >= H.idN) { good = false; return; }
    });
    for (u32 x : idToEntry) if (x != NONE && x >= H.n) good = false;
    for (u32 x : order) if (x >= H.n) good = false;
    if (!good) return false;
    journalId = H.journal; nextUsn = H.usn; dead = H.dead; ntfs = H.ntfs != 0;
    return true;
}

// ================================================================ Engine
wstring Engine::cacheFile(const Slot& s) { wchar_t b[40]; swprintf_s(b, s.net ? L"\\index-net-%08X.bin" : L"\\index-%08X.bin", (DWORD)s.serial); return appDataDir(true) + b; }

u64 Engine::total() { ReadGuard g(lock); u64 n = 0; for (auto& v : vols) n += v->live(); return n; }
vector<VolStatus> Engine::status() {
    vector<VolStatus> r; std::lock_guard g(slotsM);
    for (auto& s : slots) r.push_back({s->letter, s->state, s->vol ? s->vol->live() : 0, s->live, s->buildMs, s->fromCache, s->net, s->offline, s->busy, s->progress});
    return r;
}
u32 Engine::scanned() { std::lock_guard g(slotsM); u32 n = 0; for (auto& s : slots) if (s->busy) n += s->progress; return n; }
const Volume* Engine::volume(wchar_t letter) { for (auto& v : vols) if (v->letter == letter) return v.get(); return nullptr; }
void Engine::start() { foldTable(); rescanDrives(); }

// Les partages d'un même serveur annoncent souvent le même numéro de série : on les identifie par leur chemin réseau.
static DWORD shareKey(wchar_t letter) {
    wchar_t dev[] = {letter, ':', 0}, unc[1024]; DWORD n = 1024;
    if (WNetGetConnectionW(dev, unc, &n) != NO_ERROR) return 0;
    CharLowerW(unc); u32 h = 2166136261u; for (wchar_t* c = unc; *c; c++) h = (h ^ *c) * 16777619u;
    return h | 1;
}

void Engine::rescanDrives() {
    static std::mutex one; std::lock_guard serialized(one);
    DWORD mask = GetLogicalDrives(); vector<SlotPtr> fresh; bool gone = false;
    {
        std::lock_guard g(slotsM);
        for (int i = 0; i < 26; i++) {
            wchar_t root[] = {(wchar_t)('A' + i), ':', '\\', 0}, fs[32] = {}; DWORD serial = 0;
            auto it = std::find_if(slots.begin(), slots.end(), [&](auto& s) { return s->letter == root[0]; });
            UINT t = mask >> i & 1 && (!only || only == root[0]) ? GetDriveTypeW(root) : DRIVE_NO_ROOT_DIR;
            bool net = t == DRIVE_REMOTE || root[0] == pretendNet;  // ne jamais interroger un partage ici : un serveur éteint bloquerait plusieurs secondes
            if (net) serial = !network ? 0 : root[0] == pretendNet ? 1 : shareKey(root[0]);
            bool ok = net ? serial != 0 : (t == DRIVE_FIXED || t == DRIVE_REMOVABLE) && GetVolumeInformationW(root, nullptr, 0, &serial, nullptr, nullptr, fs, 32);
            if (it != slots.end() && (!ok || (*it)->serial != serial)) {
                WriteGuard w(lock); std::erase(vols, (*it)->vol);
                (*it)->serial = 0; slots.erase(it); it = slots.end(); gone = true;
            }
            if (ok && serial && it == slots.end() && slots.size() < 15) {
                auto s = std::make_shared<Slot>();
                s->letter = root[0]; s->serial = serial; s->net = net; s->ntfs = !wcscmp(fs, L"NTFS");
                slots.push_back(s); fresh.push_back(s);
            }
        }
    }
    for (auto& s : fresh) std::thread([this, s] { s->net ? netThread(s) : thread(s); }).detach();
    if (gone) { version++; if (onChange) onChange(); }
}

VolPtr Engine::current(Slot& s) { std::lock_guard g(slotsM); return s.vol; }
void Engine::install(Slot& s, VolPtr v, double ms, bool cached) {
    std::lock_guard g(slotsM);
    if (!s.serial) return;  // disque retiré entre-temps
    {
        WriteGuard w(lock);
        auto it = std::find(vols.begin(), vols.end(), s.vol);
        if (s.vol && it != vols.end()) *it = v; else vols.push_back(v);
    }
    s.vol = v; s.state = VolState::Ready; s.buildMs = ms; s.fromCache = cached; version++;
}

void Engine::thread(SlotPtr s) {
    auto fresh = [&] { auto v = std::make_shared<Volume>(); v->letter = s->letter; v->serial = s->serial; v->ntfs = s->ntfs; return v; };
    auto notify = [&] { if (onChange) onChange(); };
    double t0 = nowMs(); bool need = true;
    if (auto v = fresh(); v->load(cacheFile(*s))) { if (!s->ntfs) v->indexKids(); install(*s, v, nowMs() - t0, true); notify(); need = !s->ntfs; }
    while (s->serial) {
        if (need) {
            auto v = fresh(); vector<Batch> b; i64 first; Handle j; bool had = current(*s) != nullptr;
            scanning++; s->progress = 0; s->busy = true;
            { std::lock_guard g(slotsM); if (s->state == VolState::Empty) s->state = VolState::Scanning; }
            notify(); t0 = nowMs();
            if (s->ntfs) openJournal(s->letter, j, v->journalId, first, v->nextUsn);  // position AVANT le scan
            bool ok = walkVolume(s->letter, s->ntfs, had ? std::max(2, cpuCount() / 3) : cpuCount(), b, &s->progress);
            if (ok) { v->build(b); if (!s->ntfs) v->indexKids(); install(*s, v, nowMs() - t0, false); notify(); ReadGuard g(lock); v->save(cacheFile(*s)); }
            scanning--; s->busy = false; notify();
            if (!ok) return;
        }
        if (!s->ntfs || !follow(*s)) return;
        need = true;  // journal perdu ou recréé : scan complet, l'ancien index reste utilisable pendant ce temps
    }
}

namespace {
struct Touched { u64 frn = 0, parent = 0; DWORD reason = 0; bool deleted = false, reused = false; };
// Le journal « non privilégié » ne donne pas les noms : on rouvre chaque fichier par son identifiant.
// Renvoie false si l'on n'a rien pu apprendre (accès refusé).
bool resolve(HANDLE root, u32 id, const Touched& t, Delta& d) {
    d.id = id; d.parent = (u32)t.parent; d.created = (t.reason & USN_REASON_FILE_CREATE) != 0;
    if (t.deleted) return d.removed = true;
    FILE_ID_DESCRIPTOR fd{sizeof fd, FileIdType}; fd.FileId.QuadPart = t.frn;
    Handle h(OpenFileById(root, &fd, FILE_READ_ATTRIBUTES, 7, nullptr, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT));
    if (!h) {
        // NTFS réutilise vite les numéros : si ce fichier vient d'être créé mais reste illisible,
        // l'entrée que nous connaissons sous ce numéro désigne un fichier disparu.
        DWORD e = GetLastError();
        return d.removed = e == ERROR_INVALID_PARAMETER || e == ERROR_FILE_NOT_FOUND || t.reused || d.created;
    }
    BY_HANDLE_FILE_INFORMATION bi;
    if (!GetFileInformationByHandle(h.h, &bi)) return false;
    d.size = (u64)bi.nFileSizeHigh << 32 | bi.nFileSizeLow;
    d.mtime = ftToUnix((u64)bi.ftLastWriteTime.dwHighDateTime << 32 | bi.ftLastWriteTime.dwLowDateTime);
    d.attr = attrFromWin(bi.dwFileAttributes);
    // lien physique multiple : le nom renvoyé peut être celui d'un autre lien
    if (bi.nNumberOfLinks > 1 && !(d.attr & A_DIR) && !(t.reason & (USN_REASON_FILE_CREATE | USN_REASON_RENAME_NEW_NAME))) return d.metaOnly = true;
    alignas(8) char buf[sizeof(FILE_NAME_INFO) + 65536]; auto* ni = (FILE_NAME_INFO*)buf;
    if (!GetFileInformationByHandleEx(h.h, FileNameInfo, ni, sizeof buf)) return d.metaOnly = true;
    wstring_view p(ni->FileName, ni->FileNameLength / 2);
    if (size_t i = p.find_last_of(L'\\'); i != p.npos) p.remove_prefix(i + 1);
    appendUtf8(d.name, p.data(), p.size());
    return !d.name.empty();
}
}

// Rattrape puis suit le journal. Renvoie false si ce disque ne peut pas être suivi, true s'il faut rescanner.
bool Engine::follow(Slot& s) {
    Handle h; u64 jid; i64 first, next; VolPtr v = current(s);
    if (!openJournal(s.letter, h, jid, first, next)) return false;
    if (v->journalId != jid || v->nextUsn < first || v->nextUsn > next) return true;
    vector<char> buf(1 << 20); i64 usn = v->nextUsn;
    while (s.serial) {
        if (VolPtr c = current(s); c != v) { v = c; usn = v->nextUsn; }  // index remplacé par une lecture MFT
        std::unordered_map<u32, Touched> touched;
        while (touched.size() < 200000) {
            READ_USN_JOURNAL_DATA_V0 r{}; DWORD n; r.StartUsn = usn; r.UsnJournalID = jid;
            r.ReasonMask = USN_REASON_DATA_EXTEND | USN_REASON_DATA_OVERWRITE | USN_REASON_DATA_TRUNCATION | USN_REASON_FILE_CREATE | USN_REASON_FILE_DELETE | USN_REASON_RENAME_NEW_NAME | USN_REASON_BASIC_INFO_CHANGE | USN_REASON_HARD_LINK_CHANGE | USN_REASON_CLOSE;
            if (!DeviceIoControl(h.h, FSCTL_READ_UNPRIVILEGED_USN_JOURNAL, &r, sizeof r, buf.data(), (DWORD)buf.size(), &n, nullptr)) { s.live = false; return s.serial != 0; }
            if (n < 8) break;
            usn = *(i64*)buf.data();
            for (DWORD o = 8; o + sizeof(USN_RECORD_V2) <= n;) {
                auto* u = (USN_RECORD_V2*)(buf.data() + o);
                if (!u->RecordLength) break;
                o += u->RecordLength;
                if (u->MajorVersion != 2) continue;
                auto& t = touched[(u32)u->FileReferenceNumber];
                if (t.frn && t.frn != u->FileReferenceNumber) t = {}, t.reused = true;
                t.frn = u->FileReferenceNumber; t.parent = u->ParentFileReferenceNumber; t.reason |= u->Reason;
                t.deleted = (u->Reason & USN_REASON_FILE_DELETE) != 0;
            }
            if (n == 8) break;
        }
        if (!touched.empty()) {
            vector<std::pair<u32, Touched>> todo(touched.begin(), touched.end());
            vector<Delta> ds(todo.size()); vector<char> ok(todo.size());
            parallelFor((int)(todo.size() + 255) / 256, [&](int c) {
                for (size_t i = c * 256ull, e = std::min(todo.size(), i + 256); i < e; i++) ok[i] = resolve(h.h, todo[i].first, todo[i].second, ds[i]);
            });
            // les dossiers d'abord : les tailles remontent alors dans des parents déjà connus
            vector<u32> ord; for (u32 i = 0; i < ds.size(); i++) if (ok[i]) ord.push_back(i);
            std::stable_partition(ord.begin(), ord.end(), [&](u32 i) { return (ds[i].attr & A_DIR) != 0; });
            for (size_t i = 0; i < ord.size();) {  // par petits lots : l'interface ne doit jamais attendre le verrou
                WriteGuard w(lock);
                for (size_t e = std::min(ord.size(), i + 512); i < e; i++) v->apply(ds[ord[i]]);
            }
            s.dirty = true; version++;
        }
        { WriteGuard w(lock); v->nextUsn = usn; }
        if (!s.live || !touched.empty()) { s.live = true; if (onChange) onChange(); }
        if (v->dead > 50000 && v->dead > v->count() / 4) {
            auto c = std::make_shared<Volume>(*v); c->compact();
            if (current(s) == v) { install(s, c, s.buildMs, s.fromCache); v = c; }
        }
        Sleep(200);
    }
    return true;
}

void Engine::saveAll() {
    vector<std::pair<SlotPtr, VolPtr>> ss;
    { std::lock_guard g(slotsM); for (auto& s : slots) if (s->vol) ss.push_back({s, s->vol}); }
    ReadGuard g(lock);
    for (auto& [s, v] : ss) if (s->dirty.exchange(false)) v->save(cacheFile(*s));
}

bool Engine::turbo(HWND owner, wstring& err) {
    vector<SlotPtr> ss; { std::lock_guard g(slotsM); ss = slots; }
    bool any = false;
    for (auto& s : ss) {
        if (!s->ntfs || !s->serial) continue;
        auto v = std::make_shared<Volume>(); v->letter = s->letter; v->serial = s->serial;
        i64 first; Handle j; vector<Batch> b; double t0 = nowMs();
        openJournal(s->letter, j, v->journalId, first, v->nextUsn);
        scanning++;
        bool ok = mftFromHelper(owner, s->letter, b, err);
        if (ok) { v->build(b); install(*s, v, nowMs() - t0, false); s->dirty = true; any = true; }
        scanning--; if (onChange) onChange();
        if (!ok) break;
    }
    if (any) saveAll();
    return any;
}

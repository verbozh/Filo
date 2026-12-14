// Filo - lecteurs réseau : scan ménagé, suivi par notifications, reprise après coupure.
// Un partage n'a pas de journal : on écoute ReadDirectoryChangesW, puis on relit l'état réel de chaque chemin signalé.
#include "index.h"
#include <set>

namespace {
constexpr int SCAN_THREADS = 6, STAT_THREADS = 4;     // ménager le serveur : il est partagé
constexpr double RETRY_MS = 30000, RESCAN_MIN_MS = 5 * 60000, POLL_MS = 30 * 60000;
constexpr size_t LOG_MAX = 20000;                     // au-delà, un nouveau scan coûte moins cher

struct Event { wstring path, to; };                   // `to` non vide : renommage
wstring_view parentRel(wstring_view p) { size_t i = p.rfind(L'\\'); return i == p.npos ? wstring_view{} : p.substr(0, i); }
wstring_view leafRel(wstring_view p) { size_t i = p.rfind(L'\\'); return i == p.npos ? p : p.substr(i + 1); }

struct Watcher {
    Handle dir, ev; OVERLAPPED ov{}; vector<DWORD> buf; bool armed = false, overflow = false, broken = false; wstring oldName; vector<Event> log;
    Watcher() : buf(63 * 256) {}                      // 63 Ko : le réseau refuse plus de 64 Ko
    ~Watcher() { if (armed) { DWORD n; CancelIoEx(dir.h, &ov); GetOverlappedResult(dir.h, &ov, &n, TRUE); } }
    bool open(const wstring& root) {
        dir.h = CreateFileW(root.c_str(), FILE_LIST_DIRECTORY, 7, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
        if (dir) ev.h = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        return (bool)dir;
    }
    bool arm() {
        ov = {}; ov.hEvent = ev.h; ResetEvent(ev.h);
        return armed = ReadDirectoryChangesW(dir.h, buf.data(), (DWORD)buf.size() * 4, TRUE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE, nullptr, &ov, nullptr);
    }
    void poll(DWORD ms) {
        if (!armed) { Sleep(ms); return; }
        while (WaitForSingleObject(ev.h, ms) == WAIT_OBJECT_0) {
            DWORD n = 0; ms = 0; armed = false;
            if (!GetOverlappedResult(dir.h, &ov, &n, FALSE)) { if (GetLastError() == ERROR_NOTIFY_ENUM_DIR) overflow = true; else { broken = true; return; } }
            else if (!n) overflow = true;
            else for (char* p = (char*)buf.data();;) {
                auto* i = (FILE_NOTIFY_INFORMATION*)p; wstring name(i->FileName, i->FileNameLength / 2);
                if (i->Action == FILE_ACTION_RENAMED_OLD_NAME) { push(name); oldName = name; }
                else if (i->Action == FILE_ACTION_RENAMED_NEW_NAME && !oldName.empty()) { log.push_back({oldName, name}); oldName.clear(); }
                else push(name);
                if (!i->NextEntryOffset) break;
                p += i->NextEntryOffset;
            }
            if (log.size() > LOG_MAX) overflow = true, log.clear();
            if (!arm()) { broken = true; return; }
        }
    }
    void push(const wstring& n) { if (log.empty() || log.back().path != n || !log.back().to.empty()) log.push_back({n, L""}); }
};

enum class Seen : u8 { Unknown, Missing, Present, Lost };
struct Stat { wstring path; Seen seen = Seen::Unknown; Delta d; };
void statPath(const wstring& root, Stat& s) {
    WIN32_FIND_DATAW f; HANDLE h = FindFirstFileExW((L"\\\\?\\" + root + s.path).c_str(), FindExInfoBasic, &f, FindExSearchNameMatch, nullptr, 0);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        s.seen = e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND || e == ERROR_DELETE_PENDING ? Seen::Missing : isNetError(e) ? Seen::Lost : Seen::Unknown;
        return;
    }
    FindClose(h); s.seen = Seen::Present; appendUtf8(s.d.name, f.cFileName, wcslen(f.cFileName));
    s.d.attr = attrFromWin(f.dwFileAttributes); s.d.size = (u64)f.nFileSizeHigh << 32 | f.nFileSizeLow;
    s.d.mtime = ftToUnix((u64)f.ftLastWriteTime.dwHighDateTime << 32 | f.ftLastWriteTime.dwLowDateTime);
    if (s.d.attr & A_REPARSE && f.dwReserved0 & 0x20000000) s.d.metaOnly = true;  // jonction : on n'y descend pas
}

// Applique un lot de changements. Renvoie false si la connexion est tombée (l'index est alors à revérifier).
bool reconcile(RWLock& lock, Volume& v, const wstring& root, const vector<Event>& log, const std::atomic<DWORD>& alive) {
    // 1) renommages, dans l'ordre : un dossier renommé garde son contenu sans rien relire
    std::set<wstring> paths;
    {
        WriteGuard w(lock);
        for (auto& e : log) {
            paths.insert(e.path); if (e.to.empty()) continue;
            paths.insert(e.to); u32 x = v.findPath(e.path), p = v.findPath(parentRel(e.to)), y = v.findPath(e.to);
            if (x == NONE || !x || p == NONE) continue;
            if (y != NONE && y != x) { Delta r; r.id = v.id[y]; r.removed = true; v.apply(r); }
            Delta d; d.id = v.id[x]; d.parent = v.id[p]; d.size = v.size[x]; d.mtime = v.mtime[x]; d.attr = v.attr[x] & ~(A_NOISY | A_TRASH); d.name = toUtf8(leafRel(e.to)); v.apply(d);
        }
    }
    // 2) état réel de chaque chemin, sans tenir le verrou
    vector<Stat> st; for (auto& p : paths) if (!p.empty()) st.push_back({p});
    std::atomic<size_t> next{0}; std::atomic<bool> lost{false}; vector<std::thread> ts;
    auto work = [&] { for (size_t i; (i = next++) < st.size() && !lost && alive;) { statPath(root, st[i]); if (st[i].seen == Seen::Lost) lost = true; } };
    for (int i = 1; i < (int)std::min<size_t>(STAT_THREADS, st.size()); i++) ts.emplace_back(work);
    work(); for (auto& t : ts) t.join();
    if (lost) return false;
    // 3) disparitions (les plus profondes d'abord), puis ajouts et mises à jour (les parents d'abord)
    bool holes = false; vector<std::pair<wstring, u32>> fresh;
    auto under = [&](const wstring& p) { for (auto& f : fresh) if (p.size() > f.first.size() && p[f.first.size()] == L'\\' && !p.compare(0, f.first.size(), f.first)) return true; return false; };
    for (size_t i = st.size(); i;) {
        WriteGuard w(lock);
        for (size_t k = 0; k < 256 && i; k++) {
            auto& s = st[--i]; if (s.seen != Seen::Missing) continue;
            u32 e = v.findPath(s.path); if (e == NONE || !e) continue;
            if (v.attr[e] & A_DIR) holes = true;
            Delta d; d.id = v.id[e]; d.removed = true; v.apply(d);
        }
    }
    for (size_t i = 0; i < st.size();) {
        WriteGuard w(lock);
        for (size_t k = 0; k < 256 && i < st.size(); k++) {
            auto& s = st[i++]; if (s.seen != Seen::Present || under(s.path)) continue;
            u32 p = v.findPath(parentRel(s.path)); if (p == NONE) continue;
            bool link = s.d.metaOnly; s.d.metaOnly = false; u32 e = v.child(v.id[p], s.d.name);
            if (e != NONE && (v.attr[e] ^ s.d.attr) & A_DIR) { Delta r; r.id = v.id[e]; r.removed = true; v.apply(r); e = NONE; holes = true; }
            s.d.parent = v.id[p]; s.d.id = e == NONE ? v.nextId : v.id[e]; v.apply(s.d);
            if (e == NONE && s.d.attr & A_DIR && !link) fresh.push_back({s.path, s.d.id});
        }
    }
    // 4) un dossier apparu peut arriver déjà plein (déplacement) : Windows ne signale pas son contenu
    for (auto& f : fresh) {
        vector<Batch> b; if (!walkShare(root + f.first, f.second, v.nextId, 1, b, nullptr, &alive)) return false;
        for (auto& x : b) {
          for (size_t i = 0, at = 0; i < x.recs.size();) {
            WriteGuard w(lock);
            for (size_t e = std::min(x.recs.size(), i + 512); i < e; i++) {
                auto& r = x.recs[i]; Delta d; d.id = r.id; d.parent = r.parent; d.size = r.size; d.mtime = r.mtime; d.attr = r.attr; d.name = x.names.substr(at, r.nameLen); at += r.nameLen; v.apply(d);
            }
          }
          WriteGuard w(lock); for (u32 id : x.locked) if (u32 e = v.find(id); e != NONE) v.attr[e] |= A_LOCKED;
        }
    }
    if (holes) { WriteGuard w(lock); v.prune(); }
    return true;
}
}

void Engine::netThread(SlotPtr s) {
    static std::mutex oneScan;  // un seul partage scanné à la fois : ils sont souvent sur le même serveur
    const wstring root = {s->letter, L':', L'\\'};
    auto notify = [&] { if (onChange) onChange(); };
    auto fresh = [&] { auto v = std::make_shared<Volume>(); v->letter = s->letter; v->serial = s->serial; v->ntfs = false; return v; };
    auto nap = [&](double ms) { for (double t = nowMs(); s->serial && nowMs() - t < ms;) Sleep(200); };
    double t0 = nowMs(), lastScan = -1e12; VolPtr v;
    if (auto c = fresh(); c->load(cacheFile(*s))) { c->indexKids(); install(*s, v = c, nowMs() - t0, true); notify(); nap(3000); }  // laisse le disque local passer d'abord
    while (s->serial) {
        Watcher w;
        if (!w.open(root)) { s->offline = true; s->live = false; notify(); nap(RETRY_MS); continue; }
        bool watching = w.arm(), need = true; s->offline = false;  // l'écoute commence AVANT le scan : rien ne se perd entre les deux
        std::thread th; std::atomic<int> scan{0}; VolPtr got; double firstEvent = 0; vector<Event> todo, replay;
        while (s->serial && !w.broken) {
            w.poll(200); double now = nowMs();
            if (w.overflow) w.overflow = false, w.log.clear(), need = true;
            if (!watching && now - lastScan > POLL_MS) need = true;  // serveur sans notifications : on repasse régulièrement
            if (need && !scan && (!v || now - lastScan > RESCAN_MIN_MS)) {
                need = false; scan = 1; replay.clear(); if (v) s->busy = true;
                th = std::thread([&, s] {
                    std::lock_guard one(oneScan); double t = nowMs(); vector<Batch> b; auto n = fresh();
                    { std::lock_guard g(slotsM); if (s->state == VolState::Empty) s->state = VolState::Scanning; }
                    bool first = !v; if (first) scanning++;  // une simple vérification reste discrète
                    s->progress = 0; s->busy = true; notify();
                    if (s->serial && walkShare(root, ROOT_ID, 16, SCAN_THREADS, b, &s->progress, &s->serial)) { n->build(b); n->indexKids(); got = n; t0 = nowMs() - t; }
                    if (first) scanning--;
                    s->busy = false; scan = 2; notify();
                });
            }
            if (scan == 2) {
                th.join(); scan = 0; lastScan = nowMs(); if (!got) { w.broken = true; break; }
                replay.insert(replay.end(), w.log.begin(), w.log.end()); w.log.swap(replay); replay.clear();
                install(*s, v = std::move(got), t0, false); got = nullptr; notify();
                { ReadGuard g(lock); v->save(cacheFile(*s)); }
            }
            if (!s->live && v && watching && !scan && !need) { s->live = true; notify(); }
            if (w.log.empty()) { firstEvent = 0; continue; }
            if (!v) continue;
            if (!firstEvent) { firstEvent = now; continue; }
            if (now - firstEvent < 600) continue;  // regroupe les rafales
            todo.swap(w.log); w.log.clear(); firstEvent = 0;
            if (scan) replay.insert(replay.end(), todo.begin(), todo.end());  // à rejouer sur l'index en construction
            if (!reconcile(lock, *v, root, todo, s->serial)) { w.broken = true; break; }
            todo.clear(); s->dirty = true; version++; notify();
            if (v->dead > 50000 && v->dead > v->count() / 4) { auto c = std::make_shared<Volume>(*v); c->compact(); install(*s, c, s->buildMs, s->fromCache); v = c; }
        }
        if (th.joinable()) th.join();
        s->live = false; s->busy = false; if (s->serial) { s->offline = true; notify(); nap(5000); }
        lastScan = std::min(lastScan, nowMs() - RESCAN_MIN_MS + RETRY_MS);  // après une coupure, revérifier sans attendre 5 minutes
    }
}

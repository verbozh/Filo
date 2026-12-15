// Filo - lecture des disques :
//   1. parcours parallèle des dossiers (aucun droit particulier)
//   2. lecture directe de la MFT NTFS (processus élevé, relié par un tube nommé)
#include "index.h"
#include <objbase.h>
#include <shellapi.h>
#include <winternl.h>
#include <deque>
#pragma comment(lib, "ntdll.lib")

extern "C" NTSTATUS NTAPI NtQueryDirectoryFile(HANDLE, HANDLE, PIO_APC_ROUTINE, PVOID, PIO_STATUS_BLOCK, PVOID, ULONG, ULONG, BOOLEAN, PUNICODE_STRING, BOOLEAN);

bool openJournal(wchar_t letter, Handle& h, u64& journalId, i64& firstUsn, i64& nextUsn) {
    wchar_t p[] = {letter, ':', '\\', 0}; DWORD n;
    h.close();
    h.h = CreateFileW(p, FILE_TRAVERSE | SYNCHRONIZE, 7, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    USN_JOURNAL_DATA_V0 j{};
    if (!h || !DeviceIoControl(h.h, FSCTL_QUERY_USN_JOURNAL, nullptr, 0, &j, sizeof j, &n, nullptr)) return false;
    journalId = j.UsnJournalID; firstUsn = j.FirstUsn; nextUsn = j.NextUsn;
    return true;
}

// ================================================================ parcours parallèle
namespace {
constexpr u32 ALIAS_ID = 6;  // numéro d'un métafichier NTFS : jamais parent de personne
struct DirInfo {  // FILE_ID_FULL_DIR_INFORMATION
    ULONG next, index; LARGE_INTEGER created, accessed, written, changed, eof, alloc;
    ULONG attr, nameLen, eaSize; LARGE_INTEGER id; WCHAR name[1];
};
// Sauvegardes exposées par certains serveurs : le même contenu, des dizaines de fois.
bool isSnapshot(wstring_view n) { return n == L"~snapshot" || n == L".snapshot" || n == L"#snapshot" || n == L".zfs"; }
struct Walker {
    struct Dir { wstring path; u32 id; size_t rec = 0; };
    std::mutex m; std::condition_variable cv; std::deque<Dir> q; int busy = 0; bool end = false;
    vector<bool> seen;
    bool ntfs; std::atomic<u32> nextId{16}; std::atomic<u32>* progress;
    bool net = false; wstring top; const std::atomic<DWORD>* alive = nullptr; std::atomic<bool> lost{false};  // partages réseau

    // Coupure : on laisse deux chances au serveur, puis on abandonne tout plutôt que de publier un index à trous.
    bool retry(NTSTATUS st, int& tries) {
        if (!net || lost || !isNetError(RtlNtStatusToDosError(st))) return false;
        if (tries++ < 2) { Sleep(700); return true; }
        if (GetFileAttributesW(top.c_str()) == INVALID_FILE_ATTRIBUTES) lost = true;
        return false;
    }

    void run(Batch& out) {
        vector<char> buf(256 * 1024); vector<Dir> found;
        std::unique_lock l(m);
        for (;;) {
            cv.wait(l, [&] { return end || !q.empty(); });
            if (lost || (alive && !*alive)) { lost = true; end = true; q.clear(); cv.notify_all(); }
            if (q.empty()) return;
            Dir d = std::move(q.back()); q.pop_back(); busy++;  // LIFO : garde la file courte
            l.unlock();
            size_t before = out.recs.size();
            list(d, out, found, buf);
            if (progress) *progress += (u32)(out.recs.size() - before);
            l.lock();
            busy--;
            for (auto& x : found) {
                // Un même dossier physique peut apparaître à deux endroits (AppData virtualisé des applications
                // empaquetées, montages) : on garde le premier, sinon la chaîne des parents pourrait boucler.
                if (net) { q.push_back(std::move(x)); continue; }
                if (x.id >= seen.size()) seen.resize(x.id + 65536ull);
                if (seen[x.id]) { out.recs[x.rec].id = ALIAS_ID; continue; }
                seen[x.id] = true;
                q.push_back(std::move(x));
            }
            if (found.size() == 1) cv.notify_one(); else if (!found.empty()) cv.notify_all();
            found.clear();
            if (!busy && q.empty()) { end = true; cv.notify_all(); return; }
        }
    }
    void list(const Dir& d, Batch& out, vector<Dir>& found, vector<char>& buf) {
        UNICODE_STRING us{(USHORT)(d.path.size() * 2), (USHORT)(d.path.size() * 2), (PWSTR)d.path.c_str()};
        OBJECT_ATTRIBUTES oa; InitializeObjectAttributes(&oa, &us, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
        IO_STATUS_BLOCK io; HANDLE raw = nullptr; NTSTATUS st; int tries = 0; size_t recs0 = out.recs.size(), names0 = out.names.size(), found0 = found.size();
        if (d.path.size() > 32000) return;
    again:
        while ((st = NtOpenFile(&raw, FILE_LIST_DIRECTORY | SYNCHRONIZE, &oa, &io, 7, FILE_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT | FILE_OPEN_FOR_BACKUP_INTENT)) < 0) if (!retry(st, tries)) { if (st == (NTSTATUS)0xC0000022 /*ACCESS_DENIED*/) out.locked.push_back(d.id); return; }
        Handle h(raw);
        for (;;) {
            st = NtQueryDirectoryFile(raw, nullptr, nullptr, nullptr, &io, buf.data(), (ULONG)buf.size(), 38 /*FileIdFullDirectoryInformation*/, FALSE, nullptr, FALSE);
            if (st < 0 && retry(st, tries)) { out.recs.resize(recs0); out.names.resize(names0); found.resize(found0); goto again; }
            if (st < 0 || !io.Information) break;
            for (char* p = buf.data();;) {
                auto* i = (DirInfo*)p; wstring_view n(i->name, i->nameLen / 2);
                if (n != L"." && n != L"..") {
                    u32 id = ntfs ? (u32)i->id.QuadPart : nextId++;
                    size_t at = out.names.size(); appendUtf8(out.names, n.data(), n.size());
                    u8 a = attrFromWin(i->attr);
                    out.recs.push_back({(u64)i->eof.QuadPart, id, d.id, ftToUnix(i->written.QuadPart), (u16)(out.names.size() - at), a, 0});
                    // on n'entre pas dans les jonctions / liens symboliques (bit « name surrogate »), mais bien dans OneDrive
                    if (a & A_DIR && !(a & A_REPARSE && i->eaSize & 0x20000000) && !(net && isSnapshot(n))) found.push_back({d.path + (d.path.back() == L'\\' ? L"" : L"\\") + wstring(n), id, out.recs.size() - 1});
                }
                if (!i->next) break;
                p += i->next;
            }
        }
    }
};
}
bool walkVolume(wchar_t letter, bool ntfs, int threads, vector<Batch>& out, std::atomic<u32>* progress) {
    Walker w; w.ntfs = ntfs; w.progress = progress;
    w.q.push_back({wstring(L"\\??\\") + letter + L":\\", ROOT_ID});
    out.assign(threads, {}); vector<std::thread> ts;
    for (int i = 0; i < threads; i++) ts.emplace_back([&, i] { w.run(out[i]); });
    for (auto& t : ts) t.join();
    size_t n = 0; for (auto& b : out) n += b.recs.size();
    return n > 0;
}

bool isNetError(DWORD e) {
    switch (e) {
    case ERROR_BAD_NETPATH: case ERROR_NETNAME_DELETED: case ERROR_BAD_NET_NAME: case ERROR_UNEXP_NET_ERR: case ERROR_NETWORK_BUSY: case ERROR_DEV_NOT_EXIST: case ERROR_REM_NOT_LIST:
    case ERROR_SEM_TIMEOUT: case ERROR_NETWORK_UNREACHABLE: case ERROR_HOST_UNREACHABLE: case ERROR_CONNECTION_REFUSED: case ERROR_CONNECTION_ABORTED: case ERROR_GRACEFUL_DISCONNECT:
    case ERROR_NO_NET_OR_BAD_PATH: case ERROR_CONNECTION_UNAVAIL: case ERROR_NOT_READY: case ERROR_NETWORK_ACCESS_DENIED: case ERROR_VC_DISCONNECTED: case ERROR_PIPE_NOT_CONNECTED: return true;
    }
    return false;
}
bool walkShare(const wstring& dir, u32 rootId, u32 firstId, int threads, vector<Batch>& out, std::atomic<u32>* progress, const std::atomic<DWORD>* alive) {
    Walker w; w.ntfs = false; w.net = true; w.top = L"\\\\?\\" + dir; w.nextId = firstId; w.progress = progress; w.alive = alive;
    if (GetFileAttributesW(w.top.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    w.q.push_back({L"\\??\\" + dir, rootId}); out.assign(threads, {}); vector<std::thread> ts;
    for (int i = 0; i < threads; i++) ts.emplace_back([&, i] { w.run(out[i]); });
    for (auto& t : ts) t.join();
    return !w.lost;
}

// ================================================================ MFT
namespace {
#pragma pack(push, 1)
struct FileRecord { u32 magic; u16 usaOfs, usaCount; u64 lsn; u16 seq, links, attrOfs, flags; u32 used, alloc; u64 base; };
struct AttrHead { u32 type, len; u8 nonRes, nameLen; u16 nameOfs, flags, id; };
struct AttrRes { AttrHead h; u32 vlen; u16 vofs; };
struct AttrNon { AttrHead h; u64 vcn0, vcn1; u16 runOfs; u8 pad[6]; u64 alloc, size, init; };
struct FileNameAttr { u64 parent, created, modified, changed, accessed, alloc, size; u32 flags, ea; u8 len, ns; };
struct StdInfo { u64 created, modified, changed, accessed; u32 attr; };
#pragma pack(pop)

bool fixup(char* r, u32 recSize, u32 sector) {  // restaure les 2 derniers octets de chaque secteur
    auto* f = (FileRecord*)r;
    if (f->magic != 0x454C4946 || f->usaOfs + f->usaCount * 2u > recSize || (f->usaCount - 1u) * sector > recSize) return false;
    u16* usa = (u16*)(r + f->usaOfs);
    for (int i = 1; i < f->usaCount; i++) { u16* t = (u16*)(r + i * sector - 2); if (*t != usa[0]) return false; *t = usa[i]; }
    return true;
}
template <class F> void eachAttr(char* r, u32 recSize, F&& f) {
    auto* h = (FileRecord*)r; u32 end = std::min(h->used, recSize);
    for (u32 o = h->attrOfs; o + sizeof(AttrHead) <= end;) {
        auto* a = (AttrHead*)(r + o);
        if (a->type == 0xFFFFFFFF || a->len < sizeof(AttrRes) || o + a->len > end) break;
        f(a); o += a->len;
    }
}
struct Run { u64 vcn, lcn, len; };
bool decodeRuns(const AttrNon* a, vector<Run>& out) {
    const u8 *p = (const u8*)a + a->runOfs, *e = (const u8*)a + a->h.len; u64 vcn = a->vcn0; i64 lcn = 0;
    while (p < e && *p) {
        int nl = *p & 15, no = *p >> 4; p++;
        if (nl > 8 || no > 8 || p + nl + no > e) return false;
        u64 len = 0; i64 ofs = 0;
        for (int i = 0; i < nl; i++) len |= (u64)*p++ << (8 * i);
        for (int i = 0; i < no; i++) ofs |= (i64)*p++ << (8 * i);
        if (no && no < 8 && p[-1] & 0x80) ofs |= -1ll << (8 * no);
        lcn += ofs; if (no) out.push_back({vcn, (u64)lcn, len});
        vcn += len;
    }
    return true;
}
bool readAt(HANDLE h, u64 ofs, void* p, u32 n) { OVERLAPPED o{}; o.Offset = (DWORD)ofs; o.OffsetHigh = (DWORD)(ofs >> 32); DWORD r; return ReadFile(h, p, n, &r, &o) && r == n; }
}

bool readMft(wchar_t letter, const std::function<bool(Batch&)>& sink, wstring& err) {
    wchar_t dev[] = {'\\', '\\', '.', '\\', letter, ':', 0}; DWORD n;
    auto open = [&] { return CreateFileW(dev, GENERIC_READ, 7, nullptr, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING, nullptr); };
    Handle h(open());
    if (!h) { err = trf(L"Volume inaccessible : {}", {lastErrorText(GetLastError())}); return false; }
    NTFS_VOLUME_DATA_BUFFER nv;
    if (!DeviceIoControl(h.h, FSCTL_GET_NTFS_VOLUME_DATA, nullptr, 0, &nv, sizeof nv, &n, nullptr)) { err = tr(L"Ce volume n'est pas au format NTFS."); return false; }
    const u32 RS = nv.BytesPerFileRecordSegment, SEC = nv.BytesPerSector; const u64 CL = nv.BytesPerCluster;
    auto alloc = [](size_t s) { return std::unique_ptr<char, void (*)(char*)>((char*)VirtualAlloc(nullptr, s, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE), [](char* p) { VirtualFree(p, 0, MEM_RELEASE); }); };

    // 1) l'enregistrement 0 décrit où se trouve la MFT elle-même
    vector<Run> runs; u64 mftSize = nv.MftValidDataLength.QuadPart;
    auto head = alloc(65536);
    if (!readAt(h.h, nv.MftStartLcn.QuadPart * CL, head.get(), 65536) || !fixup(head.get(), RS, SEC)) { err = tr(L"MFT illisible."); return false; }
    u64 listed = 0;
    eachAttr(head.get(), RS, [&](AttrHead* a) { if (a->type == 0x80 && a->nonRes && !a->nameLen) { decodeRuns((AttrNon*)a, runs); } });
    for (auto& r : runs) listed += r.len * CL;
    if (listed < mftSize) {  // MFT très fragmentée : le système donne la liste complète des extensions
        runs.clear(); wchar_t mp[] = {letter, ':', '\\', '$', 'M', 'F', 'T', 0};
        Handle mh(CreateFileW(mp, FILE_READ_ATTRIBUTES, 7, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
        STARTING_VCN_INPUT_BUFFER in{}; vector<char> rb(1 << 20); auto* rp = (RETRIEVAL_POINTERS_BUFFER*)rb.data();
        if (mh && DeviceIoControl(mh.h, FSCTL_GET_RETRIEVAL_POINTERS, &in, sizeof in, rp, (DWORD)rb.size(), &n, nullptr)) {
            u64 v = rp->StartingVcn.QuadPart;
            for (DWORD i = 0; i < rp->ExtentCount; i++) { runs.push_back({v, (u64)rp->Extents[i].Lcn.QuadPart, (u64)rp->Extents[i].NextVcn.QuadPart - v}); v = rp->Extents[i].NextVcn.QuadPart; }
        }
        if (runs.empty()) { err = tr(L"Extensions de la MFT illisibles."); return false; }
    }

    // 2) lecture et analyse en parallèle, par blocs de 4 Mo
    struct Piece { u64 rec, disk; u32 bytes; }; vector<Piece> pieces; const u64 BLK = 4 << 20; u64 total = mftSize / RS;
    for (auto& r : runs) for (u64 o = 0, len = r.len * CL; o < len; o += BLK) {
        u64 at = r.vcn * CL + o; if (at >= mftSize) break;
        pieces.push_back({at / RS, r.lcn * CL + o, (u32)std::min(BLK, len - o)});
    }
    vector<u64> size(total + 1); vector<u32> mtime(total + 1), attrs(total + 1); vector<u8> isDir(total + 1);
    vector<Batch> batches(pieces.size()); std::atomic<size_t> nextPiece{0}; std::atomic<bool> bad{false};
    auto work = [&] {
        Handle th(open()); auto buf = alloc(BLK);
        for (size_t pi; (pi = nextPiece++) < pieces.size() && !bad;) {
            auto& p = pieces[pi]; auto& out = batches[pi];
            if (!readAt(th.h, p.disk, buf.get(), p.bytes)) { bad = true; return; }
            for (u32 i = 0; i + RS <= p.bytes; i += RS) {
                char* r = buf.get() + i; auto* f = (FileRecord*)r; u64 rec = p.rec + i / RS;
                if (rec >= total || f->magic != 0x454C4946 || !(f->flags & 1) || !fixup(r, RS, SEC)) continue;
                u64 base = f->base & 0xFFFFFFFFFFFFull, id = base ? base : rec;  // extension : rattachée à son enregistrement de base
                if (id >= total) continue;
                if (!base) isDir[id] = (f->flags & 2) != 0;
                eachAttr(r, RS, [&](AttrHead* a) {
                    auto* res = (AttrRes*)a; char* val = (char*)a + res->vofs;
                    bool fits = !a->nonRes && res->vofs + (u64)res->vlen <= a->len;
                    if (a->type == 0x10 && fits && res->vlen >= sizeof(StdInfo)) { auto* s = (StdInfo*)val; mtime[id] = ftToUnix(s->modified); attrs[id] = s->attr; }
                    else if (a->type == 0x80 && !a->nameLen) { if (!a->nonRes) size[id] = res->vlen; else if (a->len >= sizeof(AttrNon) && !((AttrNon*)a)->vcn0) size[id] = ((AttrNon*)a)->size; }
                    else if (a->type == 0x30 && fits && res->vlen >= sizeof(FileNameAttr) && id >= 24) {
                        auto* fn = (FileNameAttr*)val;
                        if (fn->ns == 2 || sizeof(FileNameAttr) + fn->len * 2u > res->vlen) return;  // nom court 8.3
                        size_t at = out.names.size(); appendUtf8(out.names, (wchar_t*)(val + sizeof(FileNameAttr)), fn->len);
                        out.recs.push_back({0, (u32)id, (u32)fn->parent, 0, (u16)(out.names.size() - at), 0, 0});
                    }
                });
            }
        }
    };
    vector<std::thread> ts; for (int i = 0; i < std::min(8, cpuCount()); i++) ts.emplace_back(work);
    for (auto& t : ts) t.join();
    if (bad) { err = tr(L"Erreur de lecture du disque."); return false; }
    for (auto& b : batches) {
        for (auto& r : b.recs) { r.size = isDir[r.id] ? 0 : size[r.id]; r.mtime = mtime[r.id]; r.attr = (attrFromWin(attrs[r.id]) & ~A_DIR) | (isDir[r.id] ? A_DIR : 0); }
        if (!b.recs.empty() && !sink(b)) { err = tr(L"Connexion perdue."); return false; }
        b = {};
    }
    return true;
}

// ---------------------------------------------------------------- liaison avec le processus élevé
// L'application (droits normaux) crée un tube au nom aléatoire ; le processus élevé s'y connecte, envoie la MFT et se termine.
namespace {
struct WireHead { u32 magic, recs, names; };
constexpr u32 WIRE = 0x31474C46;
bool putAll(HANDLE h, const void* p, size_t n) { for (auto* c = (const char*)p; n;) { DWORD w, k = (DWORD)std::min<size_t>(n, 1 << 20); if (!WriteFile(h, c, k, &w, nullptr)) return false; c += w; n -= w; } return true; }
bool getAll(HANDLE h, void* p, size_t n) { for (auto* c = (char*)p; n;) { DWORD r, k = (DWORD)std::min<size_t>(n, 1 << 20); if (!ReadFile(h, c, k, &r, nullptr) || !r) return false; c += r; n -= r; } return true; }
}
int mftHelperMain(wchar_t letter, const wchar_t* pipe) {
    if (letter < 'A' || letter > 'Z' || wcsncmp(pipe, L"\\\\.\\pipe\\", 9)) return 2;
    Handle h(CreateFileW(pipe, GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr));
    if (!h) return 3;
    wstring err;
    bool ok = readMft(letter, [&](Batch& b) {
        WireHead w{WIRE, (u32)b.recs.size(), (u32)b.names.size()};
        return putAll(h.h, &w, sizeof w) && putAll(h.h, b.recs.data(), b.recs.size() * sizeof(Rec)) && putAll(h.h, b.names.data(), b.names.size());
    }, err);
    string e = toUtf8(err); WireHead w{WIRE, 0, (u32)e.size()};  // fin : recs = 0, names = longueur du message d'erreur
    putAll(h.h, &w, sizeof w); putAll(h.h, e.data(), e.size()); FlushFileBuffers(h.h);
    return ok ? 0 : 1;
}
bool mftFromHelper(HWND owner, wchar_t letter, vector<Batch>& out, wstring& err) {
    GUID g; wchar_t name[128], exe[MAX_PATH * 4], args[256]; CoCreateGuid(&g);
    swprintf_s(name, L"\\\\.\\pipe\\" APP_NAME L"-%08lX%04X%04X%016llX", g.Data1, g.Data2, g.Data3, *(u64*)g.Data4);
    Handle p(CreateNamedPipeW(name, PIPE_ACCESS_INBOUND | FILE_FLAG_FIRST_PIPE_INSTANCE | FILE_FLAG_OVERLAPPED, PIPE_REJECT_REMOTE_CLIENTS, 1, 0, 4 << 20, 0, nullptr));
    if (!p) { err = lastErrorText(GetLastError()); return false; }
    GetModuleFileNameW(nullptr, exe, MAX_PATH * 4); swprintf_s(args, L"--mft %c %s", letter, name);
    SHELLEXECUTEINFOW si{sizeof si}; si.fMask = SEE_MASK_NOCLOSEPROCESS; si.hwnd = owner; si.lpVerb = L"runas"; si.lpFile = exe; si.lpParameters = args; si.nShow = SW_HIDE;
    if (!ShellExecuteExW(&si)) { DWORD e = GetLastError(); err = e == ERROR_CANCELLED ? tr(L"Élévation refusée.") : lastErrorText(e); return false; }
    Handle proc(si.hProcess), ev(CreateEventW(nullptr, TRUE, FALSE, nullptr)); OVERLAPPED ov{}; ov.hEvent = ev.h;
    if (!ConnectNamedPipe(p.h, &ov) && GetLastError() == ERROR_IO_PENDING) {
        HANDLE w[] = {ev.h, proc.h};
        if (WaitForMultipleObjects(2, w, FALSE, 30000) != WAIT_OBJECT_0) { CancelIo(p.h); err = tr(L"Le lecteur de MFT n'a pas répondu."); return false; }
    }
    auto get = [&](void* d, size_t n) {
        for (auto* c = (char*)d; n;) {
            OVERLAPPED o{}; o.hEvent = ev.h; ResetEvent(ev.h); DWORD r = 0, k = (DWORD)std::min<size_t>(n, 4 << 20);
            if (!ReadFile(p.h, c, k, nullptr, &o) && GetLastError() != ERROR_IO_PENDING) return false;
            if (!GetOverlappedResult(p.h, &o, &r, TRUE) || !r) return false;
            c += r; n -= r;
        }
        return true;
    };
    for (;;) {
        WireHead w;
        if (!get(&w, sizeof w) || w.magic != WIRE || w.recs > 50000000 || w.names > 1u << 30) { err = tr(L"Flux MFT interrompu."); return false; }
        if (!w.recs) { string e(w.names, 0); get(e.data(), e.size()); err = toWide(e); return e.empty() && !out.empty(); }
        Batch b; b.recs.resize(w.recs); b.names.resize(w.names);
        if (!get(b.recs.data(), w.recs * sizeof(Rec)) || !get(b.names.data(), w.names)) { err = tr(L"Flux MFT interrompu."); return false; }
        u64 sum = 0; for (auto& r : b.recs) sum += r.nameLen;
        if (sum != w.names) { err = tr(L"Flux MFT incohérent."); return false; }
        out.push_back(std::move(b));
    }
}

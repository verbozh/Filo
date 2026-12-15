// Filo - archives .zip ouvertes comme des dossiers, en lecture seule.
// Une archive se présente comme un serveur (« zip:\\C:\dossier\a.zip\sous-dossier ») : copie, ouverture et aperçu passent par Conn.
#include "remote.h"
#include <array>
#include <unordered_map>

namespace {
RemoteError readOnly() { return {L"une archive .zip ne se modifie pas"}; }
wstring longName(const wstring& p) { return p.size() < 240 || p.rfind(L"\\\\", 0) == 0 ? p : L"\\\\?\\" + p; }

// ================================================================ décompression : Deflate et Deflate64 (RFC 1951)
struct Huff {
    u16 count[16]{}, sym[320]{}, fast[1 << 10]{};  // fast : (longueur << 9) | symbole, 0 = chercher bit à bit
    bool build(const u8* len, int n) {
        memset(count, 0, sizeof count); memset(fast, 0, sizeof fast); for (int i = 0; i < n; i++) count[len[i]]++;
        int left = 1; for (int l = 1; l < 16; l++) { left = (left << 1) - count[l]; if (left < 0) return false; }  // trop de codes
        u16 offs[16]{}; for (int l = 1; l < 15; l++) offs[l + 1] = offs[l] + count[l];
        for (int i = 0; i < n; i++) if (len[i]) sym[offs[len[i]]++] = (u16)i;
        int code = 0, k = 0;
        for (int l = 1; l < 16; l++, code <<= 1) for (int c = 0; c < count[l]; c++, code++, k++) if (l <= 10) {
            int r = 0; for (int b = 0; b < l; b++) r |= (code >> b & 1) << (l - 1 - b);
            for (int f = r; f < 1 << 10; f += 1 << l) fast[f] = (u16)(l << 9 | sym[k]);
        }
        return true;
    }
};
struct Bad {};  // flux invalide

struct Inflate {
    HANDLE h; u64 left; const std::atomic<bool>& stop; bool d64;
    vector<u8> in = vector<u8>(256 * 1024); size_t ip = 0, iend = 0, extra = 0; u64 bits = 0; int nb = 0;
    vector<u8> out; size_t pos = 0, sent = 0; u64 total = 0; u32 crc = ~0u; const Conn::Sink& sink; bool enough = false;
    Inflate(HANDLE h_, u64 n, const std::atomic<bool>& s, bool d, const Conn::Sink& k) : h(h_), left(n), stop(s), d64(d), sink(k) { out.resize((1 << 20) + (1 << 17)); }

    void fill() {
        while (nb <= 56) {
            if (ip == iend) {
                DWORD want = (DWORD)std::min<u64>(in.size(), left), got = 0;
                if (!want) { if (++extra > 8) throw Bad{}; nb += 8; continue; }  // au-delà de la fin : des zéros, une erreur s'ils servent vraiment
                if (!ReadFile(h, in.data(), want, &got, nullptr)) throw RemoteError{lastErrorText(GetLastError())}; if (!got) throw RemoteError{L"archive tronquée"};
                ip = 0; iend = got; left -= got;
            }
            bits |= (u64)in[ip++] << nb; nb += 8;
        }
    }
    u32 get(int n) { if (nb < n) fill(); u32 v = (u32)(bits & ((1ull << n) - 1)); bits >>= n; nb -= n; return v; }
    int decode(const Huff& t) {
        if (nb < 15) fill();
        if (u16 f = t.fast[bits & 1023]) { int l = f >> 9; bits >>= l; nb -= l; return f & 511; }
        int code = 0, first = 0, index = 0;
        for (int l = 1; l < 16; l++) { code |= (int)(bits >> (l - 1) & 1); int c = t.count[l]; if (code - first < c) { bits >>= l; nb -= l; return t.sym[index + code - first]; } index += c; first += c; first <<= 1; code <<= 1; }
        throw Bad{};
    }
    void flush(bool last) {
        static const auto table = [] { std::array<u32, 256> t{}; for (u32 i = 0; i < 256; i++) { u32 c = i; for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320 ^ c >> 1 : c >> 1; t[i] = c; } return t; }();
        for (size_t i = sent; i < pos; i++) crc = table[(crc ^ out[i]) & 255] ^ crc >> 8;
        if (pos > sent && !enough && !sink((const char*)out.data() + sent, pos - sent)) enough = true; sent = pos;
        if (stop) throw RemoteError{L"Interrompu", false, true};
        if (const size_t keep = 1 << 16; !last && pos > keep) { memmove(out.data(), out.data() + pos - keep, keep); pos = sent = keep; }
    }
    void put(u8 b) { out[pos++] = b; total++; }
    void copy(size_t len, size_t dist) {
        if (dist > total || dist > (d64 ? 65536u : 32768u)) throw Bad{}; total += len;
        u8* d = out.data() + pos; const u8* s = d - dist; if (dist >= len) memcpy(d, s, len); else for (size_t i = 0; i < len; i++) d[i] = s[i]; pos += len;
    }
    void run() {
        static const u16 LB[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
        static const u8 LE[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        static const u32 DB[32] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577, 32769, 49153};
        static const u8 DE[32] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13, 14, 14};
        static const u8 ORD[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
        const size_t high = out.size() - 66000; Huff lit, dist;
        for (bool last = false; !last && !enough;) {
            last = get(1); const u32 type = get(2);
            if (type == 0) {
                get(nb & 7); const u32 n = get(16); if ((get(16) ^ 0xFFFF) != n) throw Bad{};
                for (u32 i = 0; i < n; i++) { put((u8)get(8)); if (pos >= high) flush(false); }
                continue;
            }
            if (type == 1) { u8 l[320]; for (int i = 0; i < 288; i++) l[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8; for (int i = 0; i < 32; i++) l[288 + i] = 5; lit.build(l, 288); dist.build(l + 288, 32); }
            else if (type == 2) {
                const int nl = get(5) + 257, nd = get(5) + 1, nc = get(4) + 4; if (nl > 286 && !d64) throw Bad{};
                u8 cl[19]{}, l[320]{}; for (int i = 0; i < nc; i++) cl[ORD[i]] = (u8)get(3); Huff c; if (!c.build(cl, 19)) throw Bad{};
                for (int i = 0; i < nl + nd;) {
                    int s = decode(c), rep = 0; u8 v = 0;
                    if (s < 16) { l[i++] = (u8)s; continue; }
                    if (s == 16) { if (!i) throw Bad{}; v = l[i - 1]; rep = 3 + get(2); } else rep = s == 17 ? 3 + get(3) : 11 + get(7);
                    if (i + rep > nl + nd) throw Bad{}; while (rep--) l[i++] = v;
                }
                if (!l[256] || !lit.build(l, nl)) throw Bad{}; u8 dl[32]{}; memcpy(dl, l + nl, nd); if (!dist.build(dl, 32)) throw Bad{};
            } else throw Bad{};
            for (;;) {
                const int s = decode(lit);
                if (s < 256) { put((u8)s); }
                else if (s == 256) break;
                else {
                    const int k = s - 257; if (k >= 29) throw Bad{};
                    const size_t len = d64 && k == 28 ? 3 + get(16) : LB[k] + get(LE[k]);
                    const int dc = decode(dist); if (dc >= (d64 ? 32 : 30)) throw Bad{};
                    copy(len, DB[dc] + get(DE[dc]));
                }
                if (pos >= high) flush(false);
            }
        }
        flush(true);
    }
};

// ================================================================ table des matières
struct Entry { u64 off = 0, csize = 0, usize = 0; u32 crc = 0, mtime = 0; u16 method = 0, flags = 0; bool dir = false; };
struct Index { u64 size = 0, time = 0; std::unordered_map<string, Entry> at; std::unordered_map<string, vector<string>> kids; };  // clés : « /a/b »

u16 r16(const u8* p) { return (u16)(p[0] | p[1] << 8); }
u32 r32(const u8* p) { return (u32)r16(p) | (u32)r16(p + 2) << 16; }
u64 r64(const u8* p) { return (u64)r32(p) | (u64)r32(p + 4) << 32; }
bool stampOf(const wstring& f, u64& size, u64& time) {
    WIN32_FILE_ATTRIBUTE_DATA a; if (!GetFileAttributesExW(longName(f).c_str(), GetFileExInfoStandard, &a) || (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return false;
    size = (u64)a.nFileSizeHigh << 32 | a.nFileSizeLow; time = (u64)a.ftLastWriteTime.dwHighDateTime << 32 | a.ftLastWriteTime.dwLowDateTime; return true;
}
void readAt(HANDLE h, u64 off, void* b, size_t n) {
    LARGE_INTEGER l; l.QuadPart = (LONGLONG)off; DWORD got = 0;
    if (!SetFilePointerEx(h, l, nullptr, FILE_BEGIN) || !ReadFile(h, b, (DWORD)n, &got, nullptr)) throw RemoteError{lastErrorText(GetLastError())};
    if (got != n) throw RemoteError{L"archive tronquée"};
}
u32 dosTime(u16 t, u16 d) {
    SYSTEMTIME s{(WORD)(1980 + (d >> 9)), (WORD)(d >> 5 & 15), 0, (WORD)(d & 31), (WORD)(t >> 11), (WORD)(t >> 5 & 63), (WORD)((t & 31) * 2), 0}, u; FILETIME f;
    if (!TzSpecificLocalTimeToSystemTime(nullptr, &s, &u) || !SystemTimeToFileTime(&u, &f)) return 0;  // heure locale de celui qui a fait l'archive
    return ftToUnix((u64)f.dwHighDateTime << 32 | f.dwLowDateTime);
}
string nameOf(const u8* p, size_t n, u16 flags, const u8* ex, size_t m) {
    for (size_t i = 0; i + 4 <= m;) {  // nom Unicode ajouté par Info-ZIP, s'il correspond encore au nom d'origine
        u16 id = r16(ex + i), k = r16(ex + i + 2); if (i + 4 + k > m) break;
        if (id == 0x7075 && k > 5 && ex[i + 4] == 1) {
            u32 c = ~0u; for (size_t j = 0; j < n; j++) { c ^= p[j]; for (int b = 0; b < 8; b++) c = c & 1 ? 0xEDB88320 ^ c >> 1 : c >> 1; }
            if (~c == r32(ex + i + 5)) return string((const char*)ex + i + 9, k - 5);
        }
        i += 4 + k;
    }
    string s((const char*)p, n); if (flags & 0x800) return s;
    bool ascii = std::all_of(s.begin(), s.end(), [](char c) { return (u8)c < 0x80; }); if (ascii) return s;
    int w = MultiByteToWideChar(CP_OEMCP, 0, s.data(), (int)n, nullptr, 0); wstring o(w, 0); MultiByteToWideChar(CP_OEMCP, 0, s.data(), (int)n, o.data(), w); return toUtf8(o);  // comme l'Explorateur
}

std::shared_ptr<const Index> load(const wstring& file) {
    auto x = std::make_shared<Index>(); if (!stampOf(file, x->size, x->time)) throw RemoteError{L"archive introuvable"};
    Handle h(CreateFileW(longName(file).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!h) throw RemoteError{lastErrorText(GetLastError())};
    const RemoteError bad{L"ce fichier n'est pas une archive .zip lisible"};
    const size_t tail = (size_t)std::min<u64>(x->size, 65535 + 22); if (tail < 22) throw bad;
    vector<u8> t(tail); readAt(h.h, x->size - tail, t.data(), tail);
    size_t e = tail - 22; while (r32(&t[e]) != 0x06054b50) { if (!e--) throw bad; }  // fin de la table, en partant de la fin : le commentaire peut contenir n'importe quoi
    const u64 eocd = x->size - tail + e; u64 count = r16(&t[e + 10]), cdSize = r32(&t[e + 12]), cdOff = r32(&t[e + 16]);
    if (r16(&t[e + 4]) != r16(&t[e + 6])) throw RemoteError{L"archive en plusieurs morceaux, non prise en charge"};
    u64 shift = 0;  // données placées avant l'archive (fichier auto-extractible)
    if (eocd >= 20 && (count == 0xFFFF || cdSize == 0xFFFFFFFF || cdOff == 0xFFFFFFFF)) {
        u8 l[20]; readAt(h.h, eocd - 20, l, 20);
        if (r32(l) == 0x07064b50) { u8 z[56]; readAt(h.h, r64(l + 8), z, 56); if (r32(z) != 0x06064b50) throw bad; count = r64(z + 32); cdSize = r64(z + 40); cdOff = r64(z + 48); }
    } else if (eocd >= cdSize + cdOff) shift = eocd - cdSize - cdOff;
    if (cdOff + shift + cdSize > x->size || cdSize > (1ull << 31)) throw bad;
    vector<u8> cd((size_t)cdSize); if (cdSize) readAt(h.h, cdOff + shift, cd.data(), cd.size());
    x->kids["/"];
    auto addDir = [&](const string& p, u32 mtime) {  // et tous ses parents, qui n'ont pas toujours leur propre entrée
        for (string d = p; d != "/";) {
            auto [it, fresh] = x->at.try_emplace(d); if (!fresh) { if (it->second.dir && mtime && !it->second.mtime) it->second.mtime = mtime; return; }
            it->second.dir = true; it->second.mtime = mtime; mtime = 0; x->kids[d]; string up = parentServer(d); x->kids[up].push_back(d.substr(up.size() == 1 ? 1 : up.size() + 1)); d = up;
        }
    };
    for (size_t i = 0, n = 0; n < count; n++) {
        if (i + 46 > cd.size() || r32(&cd[i]) != 0x02014b50) throw bad;
        const u8* c = &cd[i]; const size_t nl = r16(c + 28), xl = r16(c + 30), cl = r16(c + 32); if (i + 46 + nl + xl + cl > cd.size()) throw bad;
        Entry en; en.flags = r16(c + 8); en.method = r16(c + 10); en.crc = r32(c + 16); en.csize = r32(c + 20); en.usize = r32(c + 24); en.off = r32(c + 42); en.mtime = dosTime(r16(c + 12), r16(c + 14));
        const u8* ex = c + 46 + nl;
        for (size_t k = 0; k + 4 <= xl;) {
            const u16 id = r16(ex + k), sz = r16(ex + k + 2); const u8* d = ex + k + 4; if (k + 4 + sz > xl) break; size_t j = 0;
            if (id == 0x0001) {  // zip64 : seules les valeurs saturées sont présentes, dans cet ordre
                if (en.usize == 0xFFFFFFFF && j + 8 <= sz) en.usize = r64(d + j), j += 8;
                if (en.csize == 0xFFFFFFFF && j + 8 <= sz) en.csize = r64(d + j), j += 8;
                if (en.off == 0xFFFFFFFF && j + 8 <= sz) en.off = r64(d + j), j += 8;
            } else if (id == 0x5455 && sz >= 5 && (d[0] & 1)) en.mtime = r32(d + 1);
            else if (id == 0x000a && sz >= 32 && r16(d + 4) == 1 && r16(d + 6) >= 24) { u32 m = ftToUnix(r64(d + 8)); if (m) en.mtime = m; }
            k += 4 + sz;
        }
        string name = nameOf(c + 46, nl, en.flags, ex, xl); i += 46 + nl + xl + cl;
        for (auto& ch : name) if (ch == '\\') ch = '/';  // certains outils Windows
        string p; size_t s = 0; for (;;) { size_t e2 = name.find('/', s); string part = name.substr(s, e2 == string::npos ? e2 : e2 - s); if (!part.empty() && part != "." && part != "..") p += "/" + part; if (e2 == string::npos) break; s = e2 + 1; }
        if (p.empty()) continue; en.off += shift; en.dir = !name.empty() && name.back() == '/';
        if (en.dir) { addDir(p, en.mtime); continue; }
        string up = parentServer(p); addDir(up, 0);
        auto [it, fresh] = x->at.try_emplace(p, en); if (!fresh) { if (it->second.dir) continue; it->second = en; continue; }  // même nom deux fois : la dernière entrée gagne, comme à l'extraction
        x->kids[up].push_back(p.substr(up.size() == 1 ? 1 : up.size() + 1));
    }
    return x;
}
// Quelques archives gardées : les connexions parallèles d'une copie lisent la même table.
std::shared_ptr<const Index> cached(const wstring& file) {
    static std::mutex m; static vector<std::pair<wstring, std::shared_ptr<const Index>>> keep; u64 s, t; if (!stampOf(file, s, t)) throw RemoteError{L"archive introuvable"};
    { std::lock_guard g(m); for (auto& [f, x] : keep) if (f == file && x->size == s && x->time == t) return x; }
    auto x = load(file); std::lock_guard g(m); std::erase_if(keep, [&](auto& k) { return k.first == file; }); keep.insert(keep.begin(), {file, x}); if (keep.size() > 4) keep.pop_back(); return x;
}

struct ZipConn : Conn {
    wstring file; std::shared_ptr<const Index> x;
    explicit ZipConn(const wstring& f) : file(f) {}
    void open() override { x = cached(file); }
    void abort() override { aborted = true; }
    string home() override { x = cached(file); return "/"; }
    vector<RItem> list(const string& dir) override {
        x = cached(file); auto k = x->kids.find(dir); if (k == x->kids.end()) throw RemoteError{L"dossier introuvable dans l'archive"};
        vector<RItem> v; v.reserve(k->second.size()); for (auto& n : k->second) { RItem i; stat(joinServer(dir, n), i); v.push_back(std::move(i)); } return v;
    }
    bool stat(const string& p, RItem& o, bool = true) override {
        o = {}; o.name = p.substr(p.rfind('/') + 1); if (p == "/") { o.dir = true; return true; }
        auto i = x->at.find(p); if (i == x->at.end()) return false; o.dir = i->second.dir; o.size = i->second.usize; o.mtime = i->second.mtime; return true;
    }
    void mkdir(const string&) override { throw readOnly(); }
    void rmdir(const string&) override { throw readOnly(); }
    void unlink(const string&) override { throw readOnly(); }
    void rename(const string&, const string&) override { throw readOnly(); }
    void chmod(const string&, u32) override { throw readOnly(); }
    void touch(const string&, u32) override { throw readOnly(); }
    void put(const string&, const Source&, const RItem*) override { throw readOnly(); }
    void get(const string& p, const Sink& to) override {
        x = cached(file); auto i = x->at.find(p); if (i == x->at.end() || i->second.dir) throw RemoteError{L"introuvable dans l'archive"}; const Entry& e = i->second;
        if (e.flags & 1) throw RemoteError{L"fichier protégé par un mot de passe, non pris en charge"};
        if (e.method != 0 && e.method != 8 && e.method != 9) throw RemoteError{trf(L"méthode de compression non prise en charge ({})", {std::to_wstring(e.method)})};
        Handle h(CreateFileW(longName(file).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
        if (!h) throw RemoteError{lastErrorText(GetLastError())};
        u8 l[30]; readAt(h.h, e.off, l, 30); if (r32(l) != 0x04034b50) throw RemoteError{L"archive endommagée"};
        LARGE_INTEGER at; at.QuadPart = (LONGLONG)(e.off + 30 + r16(l + 26) + r16(l + 28)); SetFilePointerEx(h.h, at, nullptr, FILE_BEGIN);
        Inflate z(h.h, e.csize, aborted, e.method == 9, to);
        try {
            if (e.method == 0) for (u64 n = e.usize; n && !z.enough;) {  // stocké tel quel
                DWORD k = (DWORD)std::min<u64>(n, z.out.size() - z.pos), got = 0; if (!ReadFile(h.h, z.out.data() + z.pos, k, &got, nullptr)) throw RemoteError{lastErrorText(GetLastError())}; if (!got) throw RemoteError{L"archive tronquée"};
                z.pos += got; z.total += got; n -= got; z.flush(n == 0);
            }
            else z.run();
        } catch (Bad&) { throw RemoteError{L"archive endommagée"}; }
        if (!z.enough && (z.total != e.usize || ~z.crc != e.crc)) throw RemoteError{L"archive endommagée (contrôle différent)"};
    }
};
}
std::unique_ptr<Conn> zipConn(const wstring& file) { return std::make_unique<ZipConn>(file); }

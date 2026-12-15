// Filo - archives .zip ouvertes comme des dossiers, en lecture seule.
// Une archive se présente comme un serveur (« zip:\\C:\dossier\a.zip\sous-dossier ») : copie, ouverture et aperçu passent par Conn.
#include "remote.h"
#include <array>
#include <bit>
#include <queue>
#include <unordered_map>

// Contrôle CRC-32, huit octets à la fois.
u32 crc32(u32 c, const void* data, size_t n) {
    static const auto T = [] {
        std::array<std::array<u32, 256>, 8> t{}; for (u32 i = 0; i < 256; i++) { u32 c = i; for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320 ^ c >> 1 : c >> 1; t[0][i] = c; }
        for (int k = 1; k < 8; k++) for (u32 i = 0; i < 256; i++) t[k][i] = t[k - 1][i] >> 8 ^ t[0][t[k - 1][i] & 255]; return t;
    }();
    const u8* p = (const u8*)data; c = ~c;
    for (; n >= 8; p += 8, n -= 8) { u32 a, b; memcpy(&a, p, 4); memcpy(&b, p + 4, 4); a ^= c; c = T[7][a & 255] ^ T[6][a >> 8 & 255] ^ T[5][a >> 16 & 255] ^ T[4][a >> 24] ^ T[3][b & 255] ^ T[2][b >> 8 & 255] ^ T[1][b >> 16 & 255] ^ T[0][b >> 24]; }
    while (n--) c = T[0][(c ^ *p++) & 255] ^ c >> 8;
    return ~c;
}

namespace {
// Codes de longueur et de distance (RFC 1951) ; les deux dernières distances n'existent qu'en Deflate64.
const u16 LB[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
const u8 LE[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
const u32 DB[32] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577, 32769, 49153};
const u8 DE[32] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13, 14, 14};
const u8 ORD[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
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
    vector<u8> out; size_t pos = 0, sent = 0; u64 total = 0; u32 crc = 0; const Conn::Sink& sink; bool enough = false;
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
        crc = crc32(crc, out.data() + sent, pos - sent);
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

// ================================================================ compression Deflate
// LZ77 par chaînes de hachage avec un pas d'attente, comme le niveau 6 de zlib. Chaque bloc prend le plus court
// des trois codages : Huffman calculé, Huffman fixe, ou stocké tel quel (données déjà compressées).
struct Bits {
    vector<u8>& o; u64 acc = 0; int n = 0;
    void put(u32 v, int k) { acc |= (u64)v << n; n += k; if (n >= 32) { u32 w = (u32)acc; size_t s = o.size(); o.resize(s + 4); memcpy(&o[s], &w, 4); acc >>= 32; n -= 32; } }
    void align() { put(0, (8 - n % 8) % 8); for (; n > 0; n -= 8) o.push_back((u8)acc), acc >>= 8; n = 0; acc = 0; }
};
// Longueurs des codes de Huffman, au plus maxLen bits.
void huffLengths(const u32* freq, int n, int maxLen, u8* len) {
    memset(len, 0, n); int used[320], m = 0; for (int i = 0; i < n; i++) if (freq[i]) used[m++] = i;
    if (m == 1) len[used[0]] = 1; if (m < 2) return;
    vector<int> parent(2 * m, -1); using E = std::pair<u64, int>; std::priority_queue<E, vector<E>, std::greater<E>> q;
    for (int i = 0; i < m; i++) q.push({freq[used[i]], i});
    for (int next = m; q.size() > 1; next++) { auto a = q.top(); q.pop(); auto b = q.top(); q.pop(); parent[a.second] = parent[b.second] = next; q.push({a.first + b.first, next}); }
    int count[64]{}; for (int i = 0; i < m; i++) { int d = 0; for (int p = parent[i]; p >= 0; p = parent[p]) d++; count[std::min(d, 63)]++; }
    for (int i = maxLen + 1; i < 64; i++) count[maxLen] += count[i], count[i] = 0;  // trop longs : ramenés à maxLen, puis l'arbre est rééquilibré (méthode de miniz)
    u32 total = 0; for (int i = maxLen; i > 0; i--) total += (u32)count[i] << (maxLen - i);
    for (; total != 1u << maxLen; total--) { count[maxLen]--; for (int i = maxLen - 1; i > 0; i--) if (count[i]) { count[i]--; count[i + 1] += 2; break; } }
    std::sort(used, used + m, [&](int a, int b) { return freq[a] != freq[b] ? freq[a] > freq[b] : a < b; });  // les plus fréquents ont les codes les plus courts
    for (int l = 1, k = 0; l <= maxLen; l++) for (int c = 0; c < count[l]; c++) len[used[k++]] = (u8)l;
}
void huffCodes(const u8* len, int n, u16* code) {  // codes canoniques, bits inversés pour l'écriture
    int count[16]{}, next[16]{}; for (int i = 0; i < n; i++) count[len[i]]++; count[0] = 0;
    for (int b = 1, c = 0; b < 16; b++) { c = (c + count[b - 1]) << 1; next[b] = c; }
    for (int i = 0; i < n; i++) if (int l = len[i]) { u32 v = next[l]++, r = 0; for (int b = 0; b < l; b++) r |= (v >> b & 1) << (l - 1 - b); code[i] = (u16)r; }
}
struct Syms { u8 len[259]{}, lo[512]{}, hi[128]{}; };
const Syms& syms() {
    static const Syms t = [] { Syms t; for (int c = 0; c < 29; c++) for (int l = LB[c]; l < (c == 28 ? 259 : LB[c + 1]); l++) t.len[l] = (u8)c;
        for (int c = 0; c < 30; c++) for (u32 d = DB[c]; d < DB[c] + (1u << DE[c]); d++) { if (d <= 512) t.lo[d - 1] = (u8)c; else t.hi[(d - 1) >> 8] = (u8)c; } return t; }();
    return t;
}
int distSym(u32 d) { return d <= 512 ? syms().lo[d - 1] : syms().hi[(d - 1) >> 8]; }
struct Sym { u16 a, d; };  // d = 0 : l'octet a ; sinon longueur a, distance d

void writeBlock(Bits& b, const vector<Sym>& s, const u8* raw, size_t rawLen, bool last) {
    const Syms& T = syms(); u32 lf[286]{}, df[30]{}; u64 extra = 0;
    for (auto& x : s) if (!x.d) lf[x.a]++; else { int l = T.len[x.a], d = distSym(x.d); lf[257 + l]++; df[d]++; extra += LE[l] + DE[d]; }
    lf[256] = 1;
    // codes calculés ; au moins deux symboles par arbre, pour des codes complets
    u32 lf2[286], df2[30]; memcpy(lf2, lf, sizeof lf); memcpy(df2, df, sizeof df);
    if (std::count_if(lf2, lf2 + 286, [](u32 f) { return f; }) < 2) lf2[0] = 1;
    for (int k = (int)std::count_if(df2, df2 + 30, [](u32 f) { return f; }), i = 0; k < 2; i++) if (!df2[i]) df2[i] = 1, k++;
    u8 ll[286], dl[30]; huffLengths(lf2, 286, 15, ll); huffLengths(df2, 30, 15, dl);
    int nl = 286; while (nl > 257 && !ll[nl - 1]) nl--; int nd = 30; while (nd > 1 && !dl[nd - 1]) nd--;
    u8 all[316]; memcpy(all, ll, nl); memcpy(all + nl, dl, nd); const int na = nl + nd;
    struct Rle { u8 s, x; }; vector<Rle> rle; u32 cf[19]{}; auto push = [&](int s, int x) { rle.push_back({(u8)s, (u8)x}); cf[s]++; };
    for (int i = 0; i < na;) {  // longueurs transmises avec leurs répétitions
        u8 v = all[i]; int r = 1; while (i + r < na && all[i + r] == v) r++;
        if (v == 0 && r >= 3) { for (; r >= 3; ) { int k = std::min(r, 138); if (k >= 11) push(18, k - 11); else push(17, k - 3); r -= k; i += k; } continue; }
        if (v != 0 && r >= 4) { push(v, 0); i++; r--; for (; r >= 3; ) { int k = std::min(r, 6); push(16, k - 3); r -= k; i += k; } continue; }
        push(v, 0); i++;
    }
    for (int k = (int)std::count_if(cf, cf + 19, [](u32 f) { return f; }), i = 0; k < 2; i++) if (!cf[i]) cf[i] = 1, k++;
    u8 cl[19]; huffLengths(cf, 19, 7, cl); int nc = 19; while (nc > 4 && !cl[ORD[nc - 1]]) nc--;
    u64 dyn = 3 + 14 + 3 * nc + extra; for (auto& x : rle) dyn += cl[x.s] + (x.s == 16 ? 2 : x.s == 17 ? 3 : x.s == 18 ? 7 : 0);
    for (int i = 0; i < 286; i++) dyn += (u64)lf[i] * ll[i]; for (int i = 0; i < 30; i++) dyn += (u64)df[i] * dl[i];
    static const auto FL = [] { std::array<u8, 288> l{}; for (int i = 0; i < 288; i++) l[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8; return l; }();
    u64 fix = 3 + extra; for (int i = 0; i < 286; i++) fix += (u64)lf[i] * FL[i]; for (int i = 0; i < 30; i++) fix += (u64)df[i] * 5;
    const u64 sto = (rawLen / 65535 + 1) * 40 + rawLen * 8;
    if (sto < dyn && sto < fix) {  // stocké, par tranches de 64 Ko
        size_t off = 0; do { size_t k = std::min<size_t>(rawLen - off, 65535); b.put(last && off + k == rawLen, 1); b.put(0, 2); b.align(); u8 h[4] = {(u8)k, (u8)(k >> 8), (u8)~k, (u8)(~k >> 8)}; b.o.insert(b.o.end(), h, h + 4); b.o.insert(b.o.end(), raw + off, raw + off + k); off += k; } while (off < rawLen);
        return;
    }
    u8 L[288]{}, D[30]; u16 lc[288]{}, dc[30]{}; b.put(last, 1);
    if (fix <= dyn) { b.put(1, 2); memcpy(L, FL.data(), 288); memset(D, 5, 30); huffCodes(L, 288, lc); huffCodes(D, 30, dc); }
    else {
        b.put(2, 2); b.put(nl - 257, 5); b.put(nd - 1, 5); b.put(nc - 4, 4); for (int i = 0; i < nc; i++) b.put(cl[ORD[i]], 3);
        u16 cc[19]{}; huffCodes(cl, 19, cc); for (auto& x : rle) { b.put(cc[x.s], cl[x.s]); if (x.s == 16) b.put(x.x, 2); else if (x.s == 17) b.put(x.x, 3); else if (x.s == 18) b.put(x.x, 7); }
        memcpy(L, ll, 286); memcpy(D, dl, 30); huffCodes(L, 286, lc); huffCodes(D, 30, dc);
    }
    for (auto& x : s) {
        if (!x.d) { b.put(lc[x.a], L[x.a]); continue; }
        int l = T.len[x.a], d = distSym(x.d); b.put(lc[257 + l], L[257 + l]); if (LE[l]) b.put(x.a - LB[l], LE[l]);
        b.put(dc[d], D[d]); if (DE[d]) b.put(x.d - DB[d], DE[d]);
    }
    b.put(lc[256], L[256]);
}

// Compresse buf[dict, n) ; les dict premiers octets ne servent que de dictionnaire. La sortie finit sur un octet entier,
// pour que les morceaux compressés en parallèle se mettent bout à bout.
void deflatePiece(const u8* buf, size_t dict, size_t n, bool last, vector<u8>& out) {
    constexpr int NICE = 128, LAZY = 16, GOOD = 8; constexpr size_t BLOCK = 32768;
    thread_local vector<int> head, prev; head.assign(1 << 16, -1); prev.resize(32768);
    auto hash = [&](size_t p) { return (u32)(buf[p] | buf[p + 1] << 8 | buf[p + 2] << 16) * 2654435761u >> 16; };
    auto insert = [&](size_t p) { if (p + 2 < n) { u32 h = hash(p); prev[p & 32767] = head[h]; head[h] = (int)p; } };
    auto longest = [&](size_t p, int maxLen, int chain, int& dist) {
        u32 h = hash(p); int cand = head[h], best = 2; prev[p & 32767] = cand; head[h] = (int)p; const int limit = p > 32768 ? (int)(p - 32768) : 0; const u8* c = buf + p;
        for (; cand >= limit && chain-- > 0; ) {
            const u8* a = buf + cand;
            if (a[best] == c[best] && a[0] == c[0] && a[1] == c[1]) {
                int l = 0; for (; l + 8 <= maxLen; l += 8) { u64 x, y; memcpy(&x, a + l, 8); memcpy(&y, c + l, 8); if (x != y) { l += std::countr_zero(x ^ y) >> 3; break; } }
                if (l + 8 > maxLen) while (l < maxLen && a[l] == c[l]) l++;
                if (l > best) { best = l; dist = (int)(p - cand); if (l >= NICE || l >= maxLen) break; }
            }
            int nx = prev[cand & 32767]; if (nx >= cand) break; cand = nx;
        }
        return best >= 3 ? best : 0;
    };
    for (size_t p = dict > 32768 ? dict - 32768 : 0; p < dict; p++) insert(p);
    Bits b{out}; vector<Sym> s; s.reserve(BLOCK + 2); size_t i = dict, from = dict; int pl = 0, pd = 0; bool have = false;
    auto cut = [&](bool fin) { size_t upto = have ? i - 1 : i; writeBlock(b, s, buf + from, upto - from, fin); s.clear(); from = upto; };
    while (i < n) {
        if (have && pl >= LAZY) { s.push_back({(u16)pl, (u16)pd}); for (size_t k = i; k < i - 1 + pl; k++) insert(k); i = i - 1 + pl; have = false; }
        else {
            int maxLen = (int)std::min<size_t>(258, n - i), l = 0, d = 0;
            if (maxLen >= 3) { l = longest(i, maxLen, have && pl >= GOOD ? 16 : 64, d); if (l == 3 && d > 4096) l = 0; }
            if (have && pl >= 3 && pl >= l) { s.push_back({(u16)pl, (u16)pd}); for (size_t k = i + 1; k < i - 1 + pl; k++) insert(k); i = i - 1 + pl; have = false; }
            else { if (have) s.push_back({buf[i - 1], 0}); pl = l; pd = d; have = true; i++; }
        }
        if (s.size() >= BLOCK) cut(false);
    }
    if (have) s.push_back({buf[n - 1], 0}), have = false;
    cut(last);
    if (last) b.align(); else { b.put(0, 3); b.align(); out.insert(out.end(), {0, 0, 0xFF, 0xFF}); }  // bloc vide : la suite commence sur un octet entier
}

void dosStamp(u32 t, u16& time, u16& date) {  // heure locale, comme l'Explorateur
    SYSTEMTIME u, s; u64 v = unixToFt(t); FILETIME f{(DWORD)v, (DWORD)(v >> 32)}; time = 0; date = 33;  // 1er janvier 1980
    if (!t || !FileTimeToSystemTime(&f, &u) || !SystemTimeToTzSpecificLocalTime(nullptr, &u, &s) || s.wYear < 1980 || s.wYear > 2107) return;
    time = (u16)(s.wHour << 11 | s.wMinute << 5 | s.wSecond / 2); date = (u16)((s.wYear - 1980) << 9 | s.wMonth << 5 | s.wDay);
}
struct Out { vector<u8> v; Out& w16(u32 x) { v.push_back((u8)x); v.push_back((u8)(x >> 8)); return *this; } Out& w32(u32 x) { return w16(x & 0xFFFF).w16(x >> 16); } Out& w64(u64 x) { return w32((u32)x).w32((u32)(x >> 32)); } Out& str(const string& s) { v.insert(v.end(), s.begin(), s.end()); return *this; } };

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
            if (crc32(0, p, n) == r32(ex + i + 5)) return string((const char*)ex + i + 9, k - 5);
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
    void put(const string&, const Source&, const RItem*, const Resume&) override { throw readOnly(); }
    void get(const string& p, const Sink& all, u64 from) override {
        u64 skip = from; Sink to = !from ? all : Sink([&](const char* b, size_t n) { size_t k = (size_t)std::min<u64>(skip, n); skip -= k; return n == k || all(b + k, n - k); });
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
        if (!z.enough && (z.total != e.usize || z.crc != e.crc)) throw RemoteError{L"archive endommagée (contrôle différent)"};
    }
};
}
std::unique_ptr<Conn> zipConn(const wstring& file) { return std::make_unique<ZipConn>(file); }

// ================================================================ écriture d'une archive
void ZipWriter::write(const void* p, size_t n) {
    for (const u8* c = (const u8*)p; n;) { DWORD k = (DWORD)std::min<size_t>(n, 1 << 24), got = 0; if (!WriteFile(h, c, k, &got, nullptr) || got != k) throw RemoteError{lastErrorText(GetLastError())}; c += k; n -= k; at += k; }
}
void ZipWriter::seek(u64 p) { LARGE_INTEGER l; l.QuadPart = (LONGLONG)p; if (!SetFilePointerEx(h, l, nullptr, FILE_BEGIN)) throw RemoteError{lastErrorText(GetLastError())}; at = p; }
void ZipWriter::dir(const string& name, u32 mtime) {
    Cd c; c.name = name; c.off = at; c.mtime = mtime; c.dir = true; u16 t, d; dosStamp(mtime, t, d);
    Out o; o.w32(0x04034b50).w16(20).w16(0x800).w16(0).w16(t).w16(d).w32(0).w32(0).w32(0).w16((u32)name.size()).w16(0).str(name); write(o.v.data(), o.v.size()); cd.push_back(c);
}
void ZipWriter::file(const string& name, u32 mtime, HANDLE src, const std::atomic<bool>& stop, const std::function<void(u64)>& step) {
    LARGE_INTEGER sz{}; GetFileSizeEx(src, &sz); const bool big = (u64)sz.QuadPart >= 0xFF000000ull;  // zip64 dès l'en-tête local : la taille compressée peut dépasser un peu l'originale
    Cd c; c.name = name; c.off = at; c.mtime = mtime; c.method = 8; u16 t, d; dosStamp(mtime, t, d);
    Out o; o.w32(0x04034b50).w16(big ? 45 : 20).w16(0x800).w16(8).w16(t).w16(d).w32(0).w32(big ? 0xFFFFFFFF : 0).w32(big ? 0xFFFFFFFF : 0).w16((u32)name.size()).w16(big ? 20 : 0).str(name);
    if (big) o.w16(1).w16(16).w64(0).w64(0);
    try {
        write(o.v.data(), o.v.size());
        constexpr size_t P = 1 << 20; const int N = std::clamp(cpuCount(), 1, 16); vector<vector<u8>> in(N), out(N); vector<size_t> dict(N); vector<u8> tail; bool ended = false;
        while (!ended) {  // N morceaux lus, compressés en parallèle, écrits dans l'ordre ; chacun reprend les 32 Ko précédents comme dictionnaire
            int k = 0;
            for (; k < N && !ended; k++) {
                auto& v = in[k]; dict[k] = tail.size(); v.assign(tail.begin(), tail.end()); v.resize(dict[k] + P); size_t got = 0;
                while (got < P) { DWORD r = 0; if (!ReadFile(src, v.data() + dict[k] + got, (DWORD)(P - got), &r, nullptr)) throw RemoteError{lastErrorText(GetLastError())}; if (!r) break; got += r; }
                v.resize(dict[k] + got); ended = got < P; c.crc = crc32(c.crc, v.data() + dict[k], got); c.usize += got;
                const size_t keep = std::min<size_t>(32768, v.size()); tail.assign(v.end() - keep, v.end());
                if (stop) throw RemoteError{L"Interrompu", false, true};
            }
            if (!c.usize) { c.method = 0; break; }  // fichier vide
            parallelFor(k, [&](int i) { out[i].clear(); deflatePiece(in[i].data(), dict[i], in[i].size(), ended && i == k - 1, out[i]); });
            u64 batch = 0; for (int i = 0; i < k; i++) { write(out[i].data(), out[i].size()); c.csize += out[i].size(); batch += in[i].size() - dict[i]; }
            step(batch);
        }
        if (!big && (c.usize >= 0xFFFFFFFF || c.csize >= 0xFFFFFFFF)) throw RemoteError{L"fichier modifié pendant la lecture"};
        const u64 end = at; Out p; p.w16(c.method).w16(t).w16(d).w32(c.crc).w32(big ? 0xFFFFFFFF : (u32)c.csize).w32(big ? 0xFFFFFFFF : (u32)c.usize);
        seek(c.off + 8); write(p.v.data(), p.v.size());
        if (big) { Out z; z.w64(c.usize).w64(c.csize); seek(c.off + 30 + name.size() + 4); write(z.v.data(), z.v.size()); }
        seek(end);
    } catch (...) { try { seek(c.off); SetEndOfFile(h); } catch (...) {} throw; }
    cd.push_back(c);
}
void ZipWriter::finish() {
    const u64 start = at; Out o;
    for (auto& c : cd) {
        u16 t, d; dosStamp(c.mtime, t, d); const bool bu = c.usize >= 0xFFFFFFFF, bc = c.csize >= 0xFFFFFFFF, bo = c.off >= 0xFFFFFFFF, z = bu || bc || bo;
        Out x; if (z) { x.w16(1).w16((bu + bc + bo) * 8); if (bu) x.w64(c.usize); if (bc) x.w64(c.csize); if (bo) x.w64(c.off); }
        if (c.mtime) { u64 f = unixToFt(c.mtime); x.w16(0x000a).w16(32).w32(0).w16(1).w16(24).w64(f).w64(f).w64(f); }  // date exacte, en UTC
        o.w32(0x02014b50).w16(z ? 45 : 20).w16(z ? 45 : 20).w16(0x800).w16(c.method).w16(t).w16(d).w32(c.crc).w32(bc ? 0xFFFFFFFF : (u32)c.csize).w32(bu ? 0xFFFFFFFF : (u32)c.usize)
         .w16((u32)c.name.size()).w16((u32)x.v.size()).w16(0).w16(0).w16(0).w32(c.dir ? 0x10 : 0x20).w32(bo ? 0xFFFFFFFF : (u32)c.off).str(c.name);
        o.v.insert(o.v.end(), x.v.begin(), x.v.end()); if (o.v.size() > (1 << 20)) { write(o.v.data(), o.v.size()); o.v.clear(); }
    }
    write(o.v.data(), o.v.size()); o.v.clear(); const u64 size = at - start, n = cd.size();
    if (n >= 0xFFFF || start >= 0xFFFFFFFF || size >= 0xFFFFFFFF) { const u64 z = at; o.w32(0x06064b50).w64(44).w16(45).w16(45).w32(0).w32(0).w64(n).w64(n).w64(size).w64(start).w32(0x07064b50).w32(0).w64(z).w32(1); }
    o.w32(0x06054b50).w16(0).w16(0).w16((u32)std::min<u64>(n, 0xFFFF)).w16((u32)std::min<u64>(n, 0xFFFF)).w32((u32)std::min<u64>(size, 0xFFFFFFFF)).w32((u32)std::min<u64>(start, 0xFFFFFFFF)).w16(0);
    write(o.v.data(), o.v.size());
}

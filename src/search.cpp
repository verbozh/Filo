// Filo - recherche : analyse de la requête, balayage vectoriel (AVX2) des noms, filtres et tri.
#include "index.h"
#include <execution>
#include <immintrin.h>
#include <intrin.h>

namespace {
bool hasAvx2() {
    static const bool v = [] {
        int r[4]; __cpuid(r, 0); if (r[0] < 7) return false;
        __cpuidex(r, 1, 0); if (!(r[2] & (1 << 27)) || (_xgetbv(0) & 6) != 6) return false;
        __cpuidex(r, 7, 0); return (r[1] & (1 << 5)) != 0;
    }();
    return v;
}

// Parcourt [p,end) à la recherche de nd ; hit(pos) renvoie la position où reprendre.
// Test vectoriel sur le premier ET le dernier octet du motif, puis vérification complète.
template <class F> void scanText(const char* p, const char* end, const char* nd, size_t n, F&& hit) {
    if (n == 0 || (size_t)(end - p) < n) return;
    const char a = nd[0], z = nd[n - 1];
    const char* last = end - n;  // dernière position possible
    if (hasAvx2()) {
        const __m256i A = _mm256_set1_epi8(a), Z = _mm256_set1_epi8(z);
        while (p + 31 <= last) {
            __m256i x = _mm256_cmpeq_epi8(A, _mm256_loadu_si256((const __m256i*)p));
            __m256i y = _mm256_cmpeq_epi8(Z, _mm256_loadu_si256((const __m256i*)(p + n - 1)));
            u32 m = (u32)_mm256_movemask_epi8(_mm256_and_si256(x, y));
            const char* next = p + 32;
            while (m) {
                const char* q = p + _tzcnt_u32(m);
                m &= m - 1;
                if (n > 2 && memcmp(q + 1, nd + 1, n - 2)) continue;
                const char* r = hit(q);
                if (r >= p + 32) { next = r; break; }
                m &= ~0u << (r - p);
            }
            p = next;
        }
    }
    while (p <= last) { if (*p == a && p[n - 1] == z && !memcmp(p, nd, n)) p = hit(p); else p++; }
}

bool contains(string_view h, string_view n) { return h.find(n) != string_view::npos; }
bool glob(const char* s, const char* se, const char* p, const char* pe) {
    const char *ss = nullptr, *sp = nullptr;
    while (s < se) {
        if (p < pe && *p == '*') sp = ++p, ss = s;
        else if (p < pe && (*p == '?' || *p == *s)) s++, p++;
        else if (sp) p = sp, s = ++ss;
        else return false;
    }
    while (p < pe && *p == '*') p++;
    return p == pe;
}

struct Term { string s; bool neg = false; enum Kind { Sub, Glob, Path, Ext } kind = Sub; vector<string> exts; };
struct Query {
    vector<Term> terms; int driver = -1;
    int only = 0;  // 1 = fichiers, 2 = dossiers
    u64 szMin = 0, szMax = ~0ull; u32 tMin = 0, tMax = 0xFFFFFFFF; bool sized = false, dated = false;
};

u32 localMidnight(int y, int m, int d) {
    SYSTEMTIME s{}, u; u64 f; s.wYear = (WORD)y; s.wMonth = (WORD)m; s.wDay = (WORD)d;
    if (!TzSpecificLocalTimeToSystemTime(nullptr, &s, &u) || !SystemTimeToFileTime(&u, (FILETIME*)&f)) return 0;
    return ftToUnix(f);
}
int takeCompare(string& v) {  // ">x" / "<x" -> 1 / -1
    int op = v[0] == '>' ? 1 : v[0] == '<' ? -1 : 0;
    if (op) v.erase(0, v.size() > 1 && v[1] == '=' ? 2 : 1);
    return op;
}
bool oneSize(string s, double& o) {
    for (char& c : s) if (c == ',') c = '.';
    char* e; o = strtod(s.c_str(), &e);
    if (e == s.c_str()) return false;
    switch (*e) { case 'k': o *= 1 << 10; break; case 'm': o *= 1 << 20; break; case 'g': o *= 1 << 30; break; case 't': o *= 1099511627776.0; }
    return true;
}
void parseSize(string v, Query& q) {
    if (v.empty()) return;
    int op = takeCompare(v); double a, b; size_t r = v.find("..");
    if (r != string::npos) { if (!oneSize(v.substr(0, r), a) || !oneSize(v.substr(r + 2), b)) return; q.szMin = (u64)a; q.szMax = (u64)b; }
    else if (!oneSize(v, a)) return;
    else if (op > 0) q.szMin = (u64)a;
    else if (op < 0) q.szMax = (u64)a;
    else q.szMin = (u64)(a * .95), q.szMax = (u64)(a * 1.05);
    q.sized = true;
}
void parseDate(string v, Query& q) {
    if (v.empty()) return;
    int op = takeCompare(v); const u32 D = 86400;
    SYSTEMTIME n; GetLocalTime(&n); u32 today = localMidnight(n.wYear, n.wMonth, n.wDay), a = 0, b = 0xFFFFFFFF;
    if (v == "aujourdhui" || v == "aujourd'hui" || v == "today" || v == "jour") a = today;
    else if (v == "hier" || v == "yesterday") a = today - D, b = today - 1;
    else if (v == "semaine" || v == "week") a = today - 7 * D;
    else if (v == "mois" || v == "month") a = today - 30 * D;
    else if (v == "annee" || v == "year") a = today - 365 * D;
    else {
        int y = 0, m = 0, d = 0, k = sscanf_s(v.c_str(), "%d-%d-%d", &y, &m, &d);
        if (k < 1 || y < 1970 || y > 2100 || (k > 1 && (m < 1 || m > 12)) || (k > 2 && (d < 1 || d > 31))) return;
        a = localMidnight(y, k > 1 ? m : 1, k > 2 ? d : 1);
        b = (k == 1 ? localMidnight(y + 1, 1, 1) : k == 2 ? localMidnight(m == 12 ? y + 1 : y, m == 12 ? 1 : m + 1, 1) : a + D) - 1;
    }
    if (op > 0) q.tMin = a; else if (op < 0) q.tMax = a; else q.tMin = a, q.tMax = b;
    q.dated = true;
}
const char* typeExts(const string& t) {
    static const struct { const char *name, *exts; } T[] = {
        {"image", "jpg;jpeg;png;gif;webp;bmp;svg;ico;tif;tiff;heic;avif;raw;psd"},
        {"video", "mp4;mkv;avi;mov;webm;wmv;flv;m4v;mpg;mpeg"},
        {"audio", "mp3;wav;flac;ogg;m4a;aac;wma;opus"},
        {"doc", "pdf;doc;docx;xls;xlsx;ppt;pptx;odt;ods;odp;txt;md;rtf;csv"},
        {"code", "c;cpp;h;hpp;cs;js;ts;tsx;jsx;py;go;rs;java;php;html;css;json;xml;yml;yaml;sql;sh;ps1;bat"},
        {"archive", "zip;rar;7z;tar;gz;bz2;xz;iso;cab"},
        {"exe", "exe;msi;bat;cmd;ps1;com"}};
    for (auto& x : T) if (t == x.name || t == string(x.name) + "s") return x.exts;
    return nullptr;
}
void splitExts(const string& v, vector<string>& o) {
    string c;
    for (char ch : v + ";") {
        if (ch != ';' && ch != ',') { if (ch != '.' || !c.empty()) c += ch; continue; }
        if (!c.empty()) o.push_back(c);
        c.clear();
    }
}

Query parse(const wstring& text) {
    Query q; string t = foldUtf8(text); size_t i = 0;
    while (i < t.size()) {
        if (t[i] == ' ') { i++; continue; }
        Term m; bool quoted = false; string w;
        if (t[i] == '!') m.neg = true, i++;
        for (; i < t.size() && (quoted || t[i] != ' '); i++) if (t[i] == '"') quoted = !quoted; else w += t[i];
        if (w.empty()) continue;
        size_t c = w.find(':'); string k, v;
        if (c != string::npos && c > 1) k = w.substr(0, c), v = w.substr(c + 1);
        if (k == "ext") { splitExts(v, m.exts); m.kind = Term::Ext; if (!m.exts.empty()) q.terms.push_back(m); continue; }
        if (k == "type") {
            if (auto e = typeExts(v)) { splitExts(e, m.exts); m.kind = Term::Ext; q.terms.push_back(m); }
            else if (v.rfind("doss", 0) == 0 || v == "folder") q.only = 2;
            else if (v.rfind("fich", 0) == 0 || v == "file") q.only = 1;
            continue;
        }
        if (k == "taille" || k == "size") { parseSize(v, q); continue; }
        if (k == "date" || k == "dm") { parseDate(v, q); continue; }
        if (k == "dossier" || k == "folder") q.only = 2, w = v;
        else if (k == "fichier" || k == "file") q.only = 1, w = v;
        if (w.empty()) continue;
        for (char& ch : w) if (ch == '/') ch = '\\';
        if (contains(w, "\\")) m.kind = Term::Path;
        else if (w.find_first_of("*?") != string::npos) {
            if (w.size() > 2 && w.rfind("*.", 0) == 0 && w.find_first_of("*?.", 2) == string::npos) m.kind = Term::Ext, m.exts = {w.substr(2)};
            else m.kind = Term::Glob;
        }
        m.s = w; q.terms.push_back(m);
    }
    // le motif le plus long (donc le plus sélectif) pilote le balayage du texte
    for (int k = 0; k < (int)q.terms.size(); k++)
        if (q.terms[k].kind == Term::Sub && !q.terms[k].neg && (q.driver < 0 || q.terms[k].s.size() > q.terms[q.driver].s.size())) q.driver = k;
    return q;
}

// above : termes déjà trouvés dans un dossier parent (affichage à plat seulement)
bool matches(const Volume& v, u32 e, const Query& q, bool flat = false, u16 above = 0) {
    u8 a = v.attr[e];
    if (a & A_DEAD || (q.only == 1 && a & A_DIR) || (q.only == 2 && !(a & A_DIR))) return false;
    if (q.sized && ((a & A_DIR && q.only != 2) || v.size[e] < q.szMin || v.size[e] > q.szMax)) return false;
    if (q.dated && (v.mtime[e] < q.tMin || v.mtime[e] > q.tMax)) return false;
    string_view f = v.fold(e); string path;
    for (int i = 0; i < (int)q.terms.size(); i++) {
        if (i == q.driver && !flat) continue;  // déjà trouvé par le balayage du texte
        const Term& t = q.terms[i]; bool ok = false;
        switch (t.kind) {
        case Term::Sub: ok = contains(f, t.s) || (i < 12 && above >> i & 1); break;
        case Term::Glob: ok = glob(f.data(), f.data() + f.size(), t.s.data(), t.s.data() + t.s.size()); break;
        case Term::Path: if (path.empty()) path = v.foldPath(e); ok = contains(path, t.s); break;
        case Term::Ext:
            if (!(a & A_DIR)) for (auto& x : t.exts) if (f.size() > x.size() + 1 && f[f.size() - x.size() - 1] == '.' && f.ends_with(x)) { ok = true; break; }
        }
        if (ok == t.neg) return false;
    }
    return true;
}

// 0 = nom exact, 1 = préfixe, 2 = début de mot, 3 = ailleurs
int score(string_view f, string_view n) {
    int best = 3;
    for (size_t p = f.find(n); p != string_view::npos; p = f.find(n, p + 1)) {
        if (p == 0) return f.size() == n.size() || (f[n.size()] == '.' && f.find('.', n.size() + 1) == string_view::npos) ? 0 : 1;
        u8 c = (u8)f[p - 1];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c >= 0x80)) best = 2;
    }
    return best;
}
string_view extKey(string_view f, bool dir) {  // même règle que extOf
    if (dir) return "/"; size_t d = f.rfind('.'); return d == string_view::npos || d == 0 || d + 1 >= f.size() ? string_view{} : f.substr(d + 1);
}
// Affichage à plat : état d'un dossier, calculé une fois puis partagé par tout son contenu.
// Bits 0-11 : termes trouvés dans son nom ou au-dessus ; puis hors périmètre, masqué, connu.
enum : u16 { F_OUT = 1 << 12, F_HIDE = 1 << 13, F_KNOWN = 1 << 14 };
struct FlatDirs {
    const Volume& v; const Query& q; const SearchReq& rq; vector<std::atomic<u16>> st;
    FlatDirs(const Volume& v, const Query& q, const SearchReq& rq) : v(v), q(q), rq(rq), st(v.count()) {}
    bool hide(u8 a) const { bool h = a & A_HIDDEN, s = h && a & A_SYSTEM; return s ? rq.noSystem : h && rq.noHidden; }
    u16 of(u32 e, int depth = 0) {  // deux threads peuvent calculer le même dossier : ils écrivent la même valeur
        if (e == NONE || depth > 255) return F_OUT; u16 s = st[e].load(std::memory_order_relaxed); if (s) return s;
        if (v.id[e] == rq.scopeId) s = 0;
        else if (v.id[e] == ROOT_ID || v.attr[e] & (A_DEAD | A_TRASH)) s = F_OUT;
        else if (s = of(v.find(v.parent[e]), depth + 1) & ~F_KNOWN; !(s & F_OUT)) {
            if (hide(v.attr[e])) s |= F_HIDE; string_view f = v.fold(e);
            for (int i = 0; i < (int)q.terms.size() && i < 12; i++) if (q.terms[i].kind == Term::Sub && contains(f, q.terms[i].s)) s |= 1 << i;
        }
        st[e].store(s |= F_KNOWN, std::memory_order_relaxed); return s;
    }
};
u64 typeKey(const Volume& v, u32 e) {
    if (v.attr[e] & A_DIR) return 0;
    auto f = v.fold(e); size_t d = f.rfind('.'); char x[8] = {1}; u64 k;
    if (d != string_view::npos) memcpy(x + 1, f.data() + d + 1, std::min<size_t>(7, f.size() - d - 1));
    memcpy(&k, x, 8); return _byteswap_uint64(k);
}
}

bool Engine::search(const SearchReq& rq, SearchRes& out, const std::atomic<u64>* cancel, u64 gen) {
    double t0 = nowMs(); Query q = parse(rq.text); out = {};
    auto stop = [&] { return cancel && cancel->load(std::memory_order_relaxed) != gen; };
    for (auto& t : q.terms) if (!t.neg && t.kind == Term::Sub) out.terms.push_back(toWide(t.s));

    struct Hit { u64 key; u32 ref; };
    struct Chunk { u32 v, a, b; vector<Hit> h; u32 total = 0; std::unordered_map<string_view, u32> ext; };
    const u32 C = 16384;
    ReadGuard g(lock);
    out.version = version; out.vols = vols;
    vector<Chunk> ch;
    for (u32 v = 0; v < vols.size(); v++) {
        if (rq.scoped && vols[v]->letter != rq.scopeVol) continue;
        for (u32 a = 1, n = vols[v]->count(); a < n; a += C) ch.push_back({v, a, std::min(n, a + C), {}});
    }
    std::unique_ptr<FlatDirs> dirs; if (rq.flat) { if (!rq.scoped) return false; for (auto& v : vols) if (v->letter == rq.scopeVol) dirs = std::make_unique<FlatDirs>(*v, q, rq); if (!dirs) return false; }
    std::unordered_set<string_view> keep(rq.kinds.begin(), rq.kinds.end());
    const string* drv = q.driver >= 0 ? &q.terms[q.driver].s : nullptr;
    parallelFor((int)ch.size(), [&](int ci) {
        if (stop()) return;
        Chunk& c = ch[ci]; const Volume& v = *vols[c.v];
        auto emit = [&](u32 e) {
            int r = 1; bool named = true;
            if (dirs) {
                if (v.attr[e] & (A_DIR | A_DEAD | A_TRASH) || dirs->hide(v.attr[e])) return;
                u16 s = dirs->of(v.find(v.parent[e])); if (s & (F_OUT | F_HIDE)) return;
                c.total++; if (!matches(v, e, q, true, s & 0xFFF)) return; named = !drv || contains(v.fold(e), *drv);
            } else { if (!matches(v, e, q)) return; r = v.reach(e, rq.scoped ? rq.scopeId : ROOT_ID); if (!r) return; c.total++; }
            if (rq.tally || !keep.empty()) { string_view x = extKey(v.fold(e), v.attr[e] & A_DIR); if (rq.tally) c.ext[x]++; if (!keep.empty() && !keep.count(x)) return; }
            u64 k = 0;
            switch (rq.sort) {
            case Sort::Relevance: k = (u64)((!named ? 4 : drv ? score(v.fold(e), *drv) : 0) + (r == 2 ? 3 : 0)) << 40 | (u64)(v.attr[e] & A_DIR ? 0 : 1) << 36 | v.rank[e]; break;
            case Sort::Name: k = v.rank[e]; break;
            case Sort::Size: k = v.size[e]; break;
            case Sort::Date: k = v.mtime[e]; break;
            case Sort::Type: k = typeKey(v, e); break;
            case Sort::Path: { u32 p = v.find(v.parent[e]); k = p == NONE ? 0 : (u64)v.rank[p] << 32 | v.rank[e]; break; }
            }
            c.h.push_back({rq.desc ? ~k : k, c.v << 28 | e});
        };
        if (!drv || dirs) { for (u32 e = c.a; e < c.b; e++) emit(e); return; }
        const char* base = v.folds.data(); u32 cur = c.a;
        scanText(base + v.foldOff[c.a], base + v.foldOff[c.b], drv->data(), drv->size(), [&](const char* p) {
            // recherche galopante : l'entrée suivante est en général toute proche
            u32 off = (u32)(p - base), step = 1, hi = cur + 1;
            while (hi < c.b && v.foldOff[hi] <= off) { cur = hi; hi += step; step *= 2; }
            hi = std::min(hi, c.b);
            cur = (u32)(std::upper_bound(v.foldOff.begin() + cur, v.foldOff.begin() + hi, off) - v.foldOff.begin()) - 1;
            emit(cur);
            return base + v.foldOff[cur + 1];
        });
    });
    if (stop()) return false;

    vector<size_t> at(ch.size() + 1);
    for (size_t i = 0; i < ch.size(); i++) at[i + 1] = at[i] + ch[i].h.size();
    vector<Hit> all(at.back());
    parallelFor((int)ch.size(), [&](int i) { if (!ch[i].h.empty()) memcpy(all.data() + at[i], ch[i].h.data(), ch[i].h.size() * sizeof(Hit)); });
    auto lt = [](const Hit& a, const Hit& b) { return a.key != b.key ? a.key < b.key : a.ref < b.ref; };
    if (all.size() > 20000) std::sort(std::execution::par_unseq, all.begin(), all.end(), lt);
    else std::sort(all.begin(), all.end(), lt);
    if (stop()) return false;
    std::unordered_map<string_view, u32> ext; for (auto& c : ch) { out.total += c.total; for (auto& [x, n] : c.ext) ext[x] += n; }
    for (auto& [x, n] : ext) out.exts.push_back({toWide(x), n}); out.tallied = rq.tally;
    out.refs.resize(all.size());
    for (size_t i = 0; i < all.size(); i++) out.refs[i] = all[i].ref;
    out.ms = nowMs() - t0; out.ok = true;
    return true;
}
